#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <intrin.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "types.h"
#include "Tactical Placement GUI.h"
#include "Animation Control.h"
#include "Game Clock.h"
#include "Interface.h"
#include "Isometric Utils.h"
#include "LaptopSave.h"
#include "Map Information.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "strategicmap.h"
#include "worlddef.h"

// Desync check and partial resync.
//
// Checkpoints: every CHECK_INTERVAL of the host's tactical time, and after each action and turn change 
// (DesyncCheckNow from CombatFlush when an attack resolved, the team changed or combat started or ended; the interval
// then starts again), the host first sends what it would send soon anyway
// (sight changes, soldiers coming and going, changed state groups, the clock), then DESYNC_CHECK: the sector, clock
// and balance, and for every soldier in the sector one hash per state group (CoopGroups.cpp: vitals, stats, sight,
// place, inventory, identity). The client applies the check from its playback queue at the host's
// tactical time of it, so after every earlier result: both sides hash the same moment. A soldier whose animation on
// the host is a moving one is compared without its place: the client walks it locally and reaches each tile a few ms
// before or after the host.
//
// A client that finds differences reports, per soldier, the groups that differ with its field values; the host keeps
// the field values of its last KEPT_CHECKS checks and logs each field that differs ("vitals life: 99 here, 89 on
// Bob"). Repair, per group (the group's own way, CoopGroups.cpp): STATE marked as repair (vitals, stats, place), that
// soldier's SIGHT row (sight), the differing slots as SLOT (inventory), the full resync (identity). The environment (CoopEnv.cpp) is one hash: a difference makes the host
// send ENV again. The client re-hashes a repaired group and logs whether it matches the host's hash
// sent with it. A soldier missing or extra on the client, or one repaired MAX_REPAIRS times within REPAIR_WINDOW:
// the full resync. Clock or balance different: logged only (no repair yet). A full resync is a safety net: under
// normal play it should not happen; each one is a bug to find.
//
// Chat: "/check" (anyone): counts. "/corrupt <soldier> <life|breath|item|tile|dir|sight>" (client, test aid): change a
// value here so the next check finds it. "/corrupt world <items|vis|door|smoke|light|struct> <x> <y>", "/corrupt
// world map" (the next map records are not applied), "/corrupt world corpse": the same for a world group;
// "/worldcheck <label>" (anyone): the world groups' check values.
//
// World groups: a difference in a world group is repaired in that group's own way, never by the full resync
// unless it cannot be: environment (ENV again), item visibility (every item's values again, marked as a repair),
// doors and the effect groups (the full list, marked as a repair: the client logs each entry it changes), world items
// and corpses (the host's whole table to that client, which changes only the entries that differ, CoopItems.cpp), map
// change records (the numbers the client misses, MAP_FIX, CoopMapState.cpp). Every difference is logged as "WORLD
// DIFFERS" (a bug to find).
//
// Random-call log (COOP_DEBUG_RANDOM=1): every Random() of the engine reports its caller (hook in sgp/Random.cpp);
// every RANDOM_LOG_INTERVAL the counts per caller go to coop.log as offsets from the exe's start (RVA), for
// llvm-symbolizer with JA2UB.pdb (add the exe's preferred base). On a client every call is a sign of local
// logic; the host's list shows what draws numbers.

#define CHECK_INTERVAL			1000	// ms of host tactical time
#define KEPT_CHECKS				8
#define MAX_REPAIRS				3		// partial resyncs of one soldier...
#define REPAIR_WINDOW			10000	// ms: ... within this long, then the full resync
#define FULL_RESYNC_GAP			30000	// ms between full resyncs started by the check, per client
#define MAX_REPORT_SOLDIERS		64
#define MAX_FIELDS				512
#define RANDOM_LOG_INTERVAL		5000	// ms
#define RANDOM_LOG_LINES		20		// host: the callers with the most calls


// Engine state without a header (Strategic/Game Clock.cpp).
extern UINT32 guiGameClock;
// sgp/Random.cpp: called on every Random() when set.
extern void (*gpCoopRandomCall)( UINT32 uiRange, UINT32 uiResult, void *pCaller );

namespace coop
{
	enum ReportKind
	{
		REPORT_DIFFERS = 0,		// with the client's field values
		REPORT_MISSING,			// the host has it, the client not
		REPORT_EXTRA,			// the client has it, the host not
	};

	enum GlobalFlags
	{
		GLOBAL_SECTOR = 1,
		GLOBAL_CLOCK = 2,
		GLOBAL_BALANCE = 4,
		GLOBAL_ITEMS = 8,		// world items (CoopItems.cpp)
		GLOBAL_CORPSES = 16,
		GLOBAL_ENV = 32,		// light, temperature, weather, lamps (CoopEnv.cpp): repaired by sending ENV again
		GLOBAL_ITEM_VIS = 64,	// world item visibility: repaired by sending every item's values again
		GLOBAL_DOORS = 128,		// door statuses and lock entries (CoopMapState.cpp): repaired by the full door list
		GLOBAL_MAP = 256,		// map change records (count, hash): the records the client misses (MAP_FIX)
		GLOBAL_SMOKE = 512,		// CoopEffects.cpp: smoke and gas tiles, repaired by the full list
		GLOBAL_LIGHTS = 1024,	// light effects (flares, fire), the same
		GLOBAL_STRUCTS = 2048,	// structure hit points and decals, the same
	};

	struct FIELDS
	{
		std::vector<std::string>	names;
		std::vector<INT32>			values;
	};

	struct HOST_SOLDIER
	{
		UINT32					uiUnique;
		BOOLEAN					fMoving;
		std::map<UINT8, FIELDS>	groups;		// group -> its compared fields (CoopGroups.cpp)
	};

	struct HOST_CHECK
	{
		UINT32							uiCheck;
		UINT32							uiClock;
		INT32							iBalance;
		std::map<UINT16, HOST_SOLDIER>	soldiers;
	};

	struct COUNTS
	{
		UINT32	uiChecks;			// client: compared; host: sent
		UINT32	uiDiffers;			// soldiers found different (host: reported)
		UINT32	uiMissing;			// soldiers missing or extra
		UINT32	uiGlobal;			// checks with clock, balance or sector different
		UINT32	uiRepairs;			// client: partial resyncs applied; host: sent
		UINT32	uiRepairsMatched;	// client: hash the same as the host's afterwards
		UINT32	uiFull;				// full resyncs asked for
	};

	// Host.
	static UINT32					guiCheck = 0;
	static UINT32					guiLastCheckTac = 0;
	static BOOLEAN					gfCheckTacValid = FALSE;
	static std::deque<HOST_CHECK>	gChecks;
	static std::map<UINT32, std::deque<UINT32> >	gRepairTimes;	// (player << 16 | soldier) -> GetTickCount of each
	static std::map<UINT8, UINT32>	gLastFull;						// player -> GetTickCount
	static std::map<UINT32, UINT32>	gWorldRepairAfter;				// (player << 16 | world flag) -> the last check sent before its repair

	// Both.
	static COUNTS					gCounts;

	// Random-call log.
	struct RANDOM_CALLER
	{
		UINT32	uiCount;
		UINT32	uiLastRange;
	};
	static std::mutex						gRandomLock;
	static std::map<UINT32, RANDOM_CALLER>	gRandomCalls;		// caller (offset from the exe's start) -> counts
	static UINT32							guiRandomTotal = 0;
	static UINT32							guiLastRandomLog = 0;
	static UINT32							guiModuleBase = 0;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	// Walking, or a special move (thrown back by a hit, a roll): the place is in transit, not compared (a
	// check taken during FALLBACK HIT STAND found the tile different). Also the crossing animations: they are
	// ANIM_STATIONARY but their scripts move the soldier to the next tile or level mid-animation (codes 408, 411,
	// 444, 453-456; a check during JUMPDOWNWALL found level and tile different). The list is the
	// engine's own "bad anims" list in SOLDIERTYPE::CreateSoldierCommon (Soldier Control.cpp ~2490).
	static BOOLEAN IsMoving( UINT16 usAnim )
	{
		if ( usAnim >= NUMANIMATIONSTATES )
			return FALSE;
		if ( gAnimControl[ usAnim ].uiFlags & ( ANIM_MOVING | ANIM_SPECIALMOVE ) )
			return TRUE;
		switch ( usAnim )
		{
			case CLIMBUPROOF:
			case CLIMBDOWNROOF:
			case JUMPUPWALL:
			case JUMPDOWNWALL:
			case HOPFENCE:
			case JUMPWINDOWS:
			case FALLOFF:
			case FALLFORWARD_ROOF:
				return TRUE;
		}
		return FALSE;
	}

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return WideToUtf8( pSoldier->GetName() );
	}

	static BOOLEAN InSector( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && ( pSoldier->bTeam != OUR_TEAM || MercInLoadedSector( pSoldier ) );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: checkpoints

	// pWhy: NULL for the interval check, else the event (logged).
	static void HostCheck( const char *pWhy )
	{
		// What would go out soon anyway goes out now, before the check, so the client has it when it compares.
		// A corpse made just before (SOLDIER_GONE) was in the check's hash but went out after it (full resync).
		WorldFlushSight();
		SoldiersFlush();
		ItemsFlush();
		ItemsVisFlush();
		MapStateFlush();
		EffectsFlush();
		GroupsFlush( "DESYNC_CHECK" );
		StratGroupsFlushMoney( "DESYNC_CHECK" );		// the balance it compares
		WorldFlushClock();
		EnvFlush();

		HOST_CHECK check;
		check.uiCheck = ++guiCheck;
		check.uiClock = guiGameClock;
		check.iBalance = LaptopSaveInfo.iCurrentBalance;

		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			if ( !InSector( pSoldier ) )
				continue;
			HOST_SOLDIER &rec = check.soldiers[i];
			rec.uiUnique = pSoldier->uiUniqueSoldierIdValue;
			rec.fMoving = IsMoving( pSoldier->usAnimState ) || SkillsIsDragged( pSoldier );
			std::vector< std::pair<UINT8, UINT32> > hashes;
			GroupsCheckHashes( pSoldier, rec.fMoving, hashes );
			for ( size_t g = 0; g < hashes.size(); g++ )
			{
				FIELDS &fields = rec.groups[ hashes[g].first ];
				GroupsCheckValues( pSoldier, hashes[g].first, fields.values, &fields.names );
			}
		}

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_DESYNC_CHECK, uiSeq );

		msg.U32( check.uiCheck );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		UINT32 uiItems = 0, uiCorpses = 0;
		ItemsCheckHashes( uiItems, uiCorpses );
		msg.U32( check.uiClock );
		msg.U32( (UINT32)check.iBalance );
		msg.U32( uiItems );
		msg.U32( uiCorpses );
		msg.U32( EnvHash() );
		UINT32 uiMapCount = 0, uiMapHash = 0;
		MapStateMapValues( uiMapCount, uiMapHash );
		msg.U32( ItemsVisHash() );
		msg.U32( MapStateDoorHash() );
		msg.U32( uiMapCount );
		msg.U32( uiMapHash );
		for ( UINT8 g = 0; g < 3; g++ )
			msg.U32( EffectsHash( g ) );		// smoke, lights, structures
		msg.U16( (UINT16)check.soldiers.size() );
		for ( std::map<UINT16, HOST_SOLDIER>::iterator it = check.soldiers.begin(); it != check.soldiers.end(); ++it )
		{
			std::vector< std::pair<UINT8, UINT32> > hashes;
			GroupsCheckHashes( MercPtrs[ it->first ], it->second.fMoving, hashes );
			msg.U16( it->first );
			msg.U32( it->second.uiUnique );
			msg.U8( it->second.fMoving ? 1 : 0 );
			msg.U8( (UINT8)hashes.size() );
			for ( size_t g = 0; g < hashes.size(); g++ )
			{
				msg.U8( hashes[g].first );
				msg.U32( hashes[g].second );
			}
		}
		SendToClients( msg );
		gCounts.uiChecks++;
		Log( "host: seq %u DESYNC_CHECK %u, %u soldiers, clock %u%s%s", uiSeq, check.uiCheck, (UINT32)check.soldiers.size(), check.uiClock,
			pWhy ? ", " : "", pWhy ? pWhy : "" );

		gChecks.push_back( check );
		while ( gChecks.size() > KEPT_CHECKS )
			gChecks.pop_front();
	}

	static void HostFullResync( UINT8 ubPlayer, const char *pWhy )
	{
		UINT32 uiNow = GetTickCount();
		std::map<UINT8, UINT32>::iterator it = gLastFull.find( ubPlayer );

		if ( it != gLastFull.end() && uiNow - it->second < FULL_RESYNC_GAP )
		{
			Log( "host: full resync for %s (%s) skipped, the last one was %u ms ago", PlayerName( ubPlayer ).c_str(), pWhy,
				uiNow - it->second );
			return;
		}
		gLastFull[ ubPlayer ] = uiNow;
		gCounts.uiFull++;
		Log( "host: full resync for %s: %s", PlayerName( ubPlayer ).c_str(), pWhy );
		ShowStatus( "Desync check: sending the game to %s again (%s).", PlayerName( ubPlayer ).c_str(), pWhy );
		SyncRepair( ubPlayer, ( std::string( "desync check: " ) + pWhy ).c_str() );
	}

	// TRUE: repaired too often lately, take the full resync.
	static BOOLEAN HostTooManyRepairs( UINT8 ubPlayer, UINT16 usID )
	{
		UINT32				uiNow = GetTickCount();
		std::deque<UINT32>	&times = gRepairTimes[ (UINT32)ubPlayer << 16 | usID ];

		while ( !times.empty() && uiNow - times.front() > REPAIR_WINDOW )
			times.pop_front();
		if ( times.size() >= MAX_REPAIRS )
		{
			times.clear();
			return TRUE;
		}
		times.push_back( uiNow );
		return FALSE;
	}

	static void HostLogDifferences( UINT8 ubPlayer, UINT32 uiCheck, UINT16 usID, UINT8 ubGroup, const HOST_SOLDIER *pHost,
		const std::vector<INT32> &values )
	{
		std::string		sPlayer = PlayerName( ubPlayer );
		const char		*pGroup = GroupsName( ubGroup );
		const FIELDS	*pFields = NULL;

		if ( pHost != NULL )
		{
			std::map<UINT8, FIELDS>::const_iterator it = pHost->groups.find( ubGroup );
			if ( it != pHost->groups.end() )
				pFields = &it->second;
		}
		if ( pFields == NULL )
		{
			Log( "host: check %u soldier %u %s differs on %s (check no longer kept, fields not compared)", uiCheck, usID, pGroup,
				sPlayer.c_str() );
			return;
		}
		if ( pFields->values.size() != values.size() )
			Log( "host: check %u soldier %u %s: %u fields here, %u on %s", uiCheck, usID, pGroup, (UINT32)pFields->values.size(),
				(UINT32)values.size(), sPlayer.c_str() );

		size_t uiCount = (std::min)( pFields->values.size(), values.size() );
		for ( size_t i = 0; i < uiCount; i++ )
		{
			if ( pFields->values[i] == values[i] )
				continue;
			const std::string &sName = pFields->names[i];
			if ( sName.compare( 0, 3, "inv" ) == 0 )
				Log( "host: check %u soldier %u %s: item %d here, slot %d item %d on %s", uiCheck, usID, sName.c_str(),
					pFields->values[i] & 0xFFFF, values[i] >> 16, values[i] & 0xFFFF, sPlayer.c_str() );
			else
				Log( "host: check %u soldier %u %s %s: %d here, %d on %s", uiCheck, usID, pGroup, sName.c_str(), pFields->values[i],
					values[i], sPlayer.c_str() );
		}
	}

	static void HostReceivedReport( UINT8 ubPlayer, CoopReader &msg )
	{
		UINT32	uiCheck = msg.U32();
		UINT16	ubGlobal = msg.U16();
		UINT32	uiClock = msg.U32();
		INT32	iBalance = (INT32)msg.U32();
		UINT32	uiClientMapCount = msg.U32();		// the client's map records and the numbers it misses
		UINT16	usMissing = msg.U16();
		std::vector<UINT32> mapMissing;
		for ( UINT16 n = 0; n < usMissing && n < 1024 && msg.OK(); n++ )
			mapMissing.push_back( msg.U32() );
		UINT16	usCount = msg.U16();

		if ( !msg.OK() || usCount > MAX_REPORT_SOLDIERS )
		{
			Log( "host: bad DESYNC_REPORT from %s", PlayerName( ubPlayer ).c_str() );
			return;
		}

		const HOST_CHECK *pCheck = NULL;
		for ( size_t i = 0; i < gChecks.size(); i++ )
			if ( gChecks[i].uiCheck == uiCheck )
				pCheck = &gChecks[i];

		BOOLEAN fFull = FALSE;
		std::string sFullWhy;
		// each world group that differs is repaired in its own way; every difference is logged as a bug to find
		// (a repair is only a safety net). A report for a check sent before the group's last repair
		// went out shows the difference that repair is fixing: not repaired again. A group repaired MAX_REPAIRS times
		// within REPAIR_WINDOW takes the full resync, as a soldier does.
		static const struct { UINT16 usFlag; const char *pName; } aWorld[] =
		{
			{ GLOBAL_ENV, "environment" }, { GLOBAL_ITEM_VIS, "world item visibility" }, { GLOBAL_DOORS, "doors" },
			{ GLOBAL_SMOKE, "smoke" }, { GLOBAL_LIGHTS, "lights" }, { GLOBAL_STRUCTS, "structures" },
			{ GLOBAL_MAP, "map changes" }, { GLOBAL_ITEMS, "world items" }, { GLOBAL_CORPSES, "corpses" },
		};
		BOOLEAN fItems = FALSE, fCorpses = FALSE;
		for ( size_t w = 0; w < sizeof(aWorld) / sizeof(aWorld[0]); w++ )
		{
			UINT16 usFlag = aWorld[w].usFlag;
			if ( !( ubGlobal & usFlag ) )
				continue;
			const char	*pName = aWorld[w].pName;
			UINT32		uiKey = (UINT32)ubPlayer << 16 | usFlag;
			std::map<UINT32, UINT32>::iterator after = gWorldRepairAfter.find( uiKey );
			if ( after != gWorldRepairAfter.end() && uiCheck <= after->second )
			{
				Log( "host: check %u on %s: %s differ; its repair after check %u was on its way (not repaired again)", uiCheck,
					PlayerName( ubPlayer ).c_str(), pName, after->second );
				continue;
			}
			// The lines the tests read (one per group).
			std::string sMore;
			switch ( usFlag )
			{
				case GLOBAL_ENV:		Log( "host: check %u on %s: environment differs (here %s)", uiCheck, PlayerName( ubPlayer ).c_str(), EnvText().c_str() );	break;
				case GLOBAL_ITEM_VIS:	Log( "host: check %u on %s: world item visibility differs", uiCheck, PlayerName( ubPlayer ).c_str() );	break;
				case GLOBAL_DOORS:		Log( "host: check %u on %s: doors differ (here %s)", uiCheck, PlayerName( ubPlayer ).c_str(), MapStateDoorText().c_str() );	break;
				case GLOBAL_SMOKE:
				case GLOBAL_LIGHTS:
				case GLOBAL_STRUCTS:
					Log( "host: check %u on %s: effects differ (group %u; here %s)", uiCheck, PlayerName( ubPlayer ).c_str(),
						usFlag == GLOBAL_SMOKE ? 0 : usFlag == GLOBAL_LIGHTS ? 1 : 2, EffectsText().c_str() );
					break;
				case GLOBAL_MAP:
				{
					UINT32 uiMapCount = 0, uiMapHash = 0;
					MapStateMapValues( uiMapCount, uiMapHash );
					Log( "host: check %u on %s: map changes differ (%u records here, %u there, %u missing there)", uiCheck,
						PlayerName( ubPlayer ).c_str(), uiMapCount, uiClientMapCount, (UINT32)mapMissing.size() );
					break;
				}
				default:
				{
					std::string sCounts;
					ItemsCountText( sCounts );
					Log( "host: check %u on %s: %s differ (here %s)", uiCheck, PlayerName( ubPlayer ).c_str(), pName, sCounts.c_str() );
					break;
				}
			}
			if ( HostTooManyRepairs( ubPlayer, (UINT16)( 0xF000 | w ) ) )
			{
				Log( "host: WORLD DIFFERS on %s: %s repaired %u times within %u ms; full resync", PlayerName( ubPlayer ).c_str(), pName,
					MAX_REPAIRS, REPAIR_WINDOW );
				fFull = TRUE;
				sFullWhy = std::string( pName ) + " differ again and again";
				continue;
			}
			const char *pRepair = "";
			switch ( usFlag )
			{
				case GLOBAL_ENV:		EnvResend( "the check found a difference" );				pRepair = "ENV again";						break;
				case GLOBAL_ITEM_VIS:	ItemsVisResend( "the check found a difference" );			pRepair = "every item's values again";		break;
				case GLOBAL_DOORS:		MapStateResendDoors( "the check found a difference" );	pRepair = "the full door list";				break;
				case GLOBAL_SMOKE:		EffectsResend( 0, "the check found a difference" );		pRepair = "the full smoke list";			break;
				case GLOBAL_LIGHTS:		EffectsResend( 1, "the check found a difference" );		pRepair = "the full light list";			break;
				case GLOBAL_STRUCTS:	EffectsResend( 2, "the check found a difference" );		pRepair = "the full structure list";		break;
				case GLOBAL_ITEMS:		fItems = TRUE;												pRepair = "the host's items, compared there";	break;
				case GLOBAL_CORPSES:	fCorpses = TRUE;											pRepair = "the host's corpses, compared there";	break;
				case GLOBAL_MAP:
					if ( MapStateSendFix( ubPlayer, mapMissing ) )
						pRepair = "the missing records (MAP_FIX)";
					else
					{
						fFull = TRUE;
						sFullWhy = "map changes differ";
						pRepair = "the full resync";
					}
					break;
			}
			gWorldRepairAfter[ uiKey ] = guiCheck;		// the repair goes out before the next check
			Log( "host: WORLD DIFFERS check %u on %s: %s (a bug to find); repair: %s", uiCheck, PlayerName( ubPlayer ).c_str(), pName, pRepair );
		}
		if ( fItems || fCorpses )
			ItemsSendRepair( ubPlayer, fItems, fCorpses );
		if ( ubGlobal )
		{
			gCounts.uiGlobal++;
			Log( "host: check %u on %s:%s%s%s clock %u there, %u here; balance %d there, %d here", uiCheck, PlayerName( ubPlayer ).c_str(),
				( ubGlobal & GLOBAL_SECTOR ) ? " sector" : "", ( ubGlobal & GLOBAL_CLOCK ) ? " clock" : "",
				( ubGlobal & GLOBAL_BALANCE ) ? " balance" : "", uiClock, pCheck ? pCheck->uiClock : 0, iBalance,
				pCheck ? pCheck->iBalance : 0 );
		}

		for ( UINT16 n = 0; n < usCount; n++ )
		{
			UINT16	usID = msg.U16();
			UINT32	uiUnique = msg.U32();
			UINT8	ubKind = msg.U8();
			std::vector< std::pair< UINT8, std::vector<INT32> > > groups;

			if ( ubKind == REPORT_DIFFERS )
			{
				UINT8 ubGroups = msg.U8();
				for ( UINT8 g = 0; g < ubGroups && msg.OK(); g++ )
				{
					UINT8	ubGroup = msg.U8();
					UINT16	usFields = msg.U16();
					if ( !msg.OK() || usFields > MAX_FIELDS )
						break;
					groups.push_back( std::make_pair( ubGroup, std::vector<INT32>( usFields ) ) );
					for ( UINT16 i = 0; i < usFields; i++ )
						groups.back().second[i] = (INT32)msg.U32();
				}
			}
			if ( !msg.OK() || usID >= TOTAL_SOLDIERS )
			{
				Log( "host: bad DESYNC_REPORT from %s", PlayerName( ubPlayer ).c_str() );
				return;
			}

			if ( ubKind != REPORT_DIFFERS )
			{
				gCounts.uiMissing++;
				Log( "host: check %u soldier %u (unique %u) %s on %s", uiCheck, usID, uiUnique,
					ubKind == REPORT_MISSING ? "missing" : "extra", PlayerName( ubPlayer ).c_str() );
				fFull = TRUE;
				continue;
			}

			gCounts.uiDiffers++;
			const HOST_SOLDIER *pHost = NULL;
			if ( pCheck != NULL )
			{
				std::map<UINT16, HOST_SOLDIER>::const_iterator it = pCheck->soldiers.find( usID );
				if ( it != pCheck->soldiers.end() )
					pHost = &it->second;
			}
			SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
			std::string sGroups;
			for ( size_t g = 0; g < groups.size(); g++ )
				sGroups += std::string( g == 0 ? "" : ", " ) + GroupsName( groups[g].first );
			Log( "host: check %u soldier %u (%s) differs on %s: %s", uiCheck, usID, InSector( pSoldier ) ? Name( pSoldier ).c_str() : "?",
				PlayerName( ubPlayer ).c_str(), sGroups.c_str() );
			for ( size_t g = 0; g < groups.size(); g++ )
				HostLogDifferences( ubPlayer, uiCheck, usID, groups[g].first, pHost, groups[g].second );

			if ( !InSector( pSoldier ) || pSoldier->uiUniqueSoldierIdValue != uiUnique )
			{
				Log( "host: soldier %u is no longer here, no repair", usID );
				continue;
			}
			if ( HostTooManyRepairs( ubPlayer, usID ) )
			{
				Log( "host: soldier %u repaired %u times within %u ms", usID, MAX_REPAIRS, REPAIR_WINDOW );
				fFull = TRUE;
				continue;
			}
			// Repair each group that differs, the way that group is repaired (CoopGroups.cpp).
			gCounts.uiRepairs++;
			for ( size_t g = 0; g < groups.size(); g++ )
			{
				switch ( GroupsRepairKind( groups[g].first ) )
				{
					case REPAIR_STATE:		GroupsSendRepair( ubPlayer, pSoldier, groups[g].first );	break;
					case REPAIR_SIGHT:
						WorldSendSightOf( ubPlayer, pSoldier );
						GroupsSendRepair( ubPlayer, pSoldier, groups[g].first );		// the client compares after the row
						break;
					case REPAIR_INVENTORY:	GroupsSendInventoryRepair( ubPlayer, pSoldier, groups[g].second );	break;
					default:				fFull = TRUE;												break;
				}
			}
		}
		if ( fFull )
			HostFullResync( ubPlayer, sFullWhy.empty() ? "soldiers differ" : sFullWhy.c_str() );
	}

	static void HostUpdate()
	{
		// during the merc placement a client shows only the pieces (no enemies, no AI): no checks.
		if ( !HostSends() || !gfWorldLoaded || gfTacticalPlacementGUIActive )
		{
			gfCheckTacValid = FALSE;
			return;
		}

		UINT32 uiTac = PlaybackLocalTac();
		if ( !gfCheckTacValid )
		{
			guiLastCheckTac = uiTac;
			gfCheckTacValid = TRUE;
			return;
		}
		if ( uiTac - guiLastCheckTac < CHECK_INTERVAL )
			return;
		guiLastCheckTac = uiTac;
		HostCheck( NULL );
	}

	// Host: a check now, after an action or a turn change (CombatFlush); the interval starts again.
	void DesyncCheckNow( const char *pWhy )
	{
		if ( !HostSends() || !gfWorldLoaded || gfTacticalPlacementGUIActive )
			return;
		HostCheck( pWhy );
		guiLastCheckTac = PlaybackLocalTac();
		gfCheckTacValid = TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: compare, report, repair

	// A command of mine that shows here at once (an item command, CMD_HAND_ANIM's animation) makes this soldier differ from
	// every check the host took before it ran the command. Such checks arrive after it: they wait in the playback queue
	// (applied at the host's time), the answer does not (seen: a check came 260 ms after the answer, the
	// client 367 ms behind after its chat box). So a soldier's inventory, vitals, key ring and place are left out of a
	// check while my command is unanswered, and of every check older than the answer (its seq below the answer's).
	struct OWN_CMD { UINT32 uiTime, uiSeq; };
	static std::map<UINT16, OWN_CMD>	gOwnCmdSent;	// soldier -> my newest unanswered command
	static std::map<UINT16, UINT32>	gOwnCmdAnswer;		// soldier -> the host's seq of the newest answer
#define OWN_CMD_TIMEOUT		5000	// ms: an answer that never came (logged)

	void DesyncOwnCommandSent( UINT16 usID, UINT32 uiOrder )
	{
		OWN_CMD cmd = { GetTickCount(), uiOrder };
		gOwnCmdSent[ usID ] = cmd;
	}

	// The answer to an older one (a mode's, a hand animation's) leaves the newest waiting.
	void DesyncOwnCommandAnswered( UINT16 usID, UINT32 uiSeq, UINT32 uiOrder )
	{
		std::map<UINT16, OWN_CMD>::iterator it = gOwnCmdSent.find( usID );
		if ( it != gOwnCmdSent.end() && it->second.uiSeq == uiOrder )
			gOwnCmdSent.erase( it );
		gOwnCmdAnswer[ usID ] = uiSeq;
	}

	static BOOLEAN OwnCommandShows( UINT16 usID, UINT32 uiCheckSeq )
	{
		std::map<UINT16, OWN_CMD>::iterator it = gOwnCmdSent.find( usID );
		if ( it != gOwnCmdSent.end() )
		{
			if ( GetTickCount() - it->second.uiTime < OWN_CMD_TIMEOUT )
				return TRUE;
			Log( "client: my command for soldier %u got no answer in %u ms", usID, OWN_CMD_TIMEOUT );
			gOwnCmdSent.erase( it );
		}
		std::map<UINT16, UINT32>::iterator a = gOwnCmdAnswer.find( usID );
		return a != gOwnCmdAnswer.end() && (INT32)( uiCheckSeq - a->second ) < 0;
	}

	static void ClientApplyCheck( CoopReader &msg )
	{
		UINT32	uiCheck = msg.U32();
		INT16	sSectorX = (INT16)msg.U16();
		INT16	sSectorY = (INT16)msg.U16();
		INT8	bSectorZ = (INT8)msg.U8();
		UINT32	uiClock = msg.U32();
		INT32	iBalance = (INT32)msg.U32();
		UINT32	uiHostItems = msg.U32();
		UINT32	uiHostCorpses = msg.U32();
		UINT32	uiHostEnv = msg.U32();
		UINT32	uiHostVis = msg.U32();
		UINT32	uiHostDoors = msg.U32();
		UINT32	uiHostMapCount = msg.U32();
		UINT32	uiHostMapHash = msg.U32();
		UINT32	auiHostEffects[3];
		for ( UINT8 g = 0; g < 3; g++ )
			auiHostEffects[g] = msg.U32();
		UINT16	usCount = msg.U16();

		if ( !msg.OK() || usCount > TOTAL_SOLDIERS )
		{
			Log( "client: bad DESYNC_CHECK from the host" );
			return;
		}

		UINT16 ubGlobal = 0;
		UINT32 uiMapCount = 0, uiMapHash = 0;
		std::vector<UINT32> mapMissing;
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
			ubGlobal |= GLOBAL_SECTOR;
		if ( uiClock != guiGameClock )
			ubGlobal |= GLOBAL_CLOCK;
		if ( iBalance != LaptopSaveInfo.iCurrentBalance )
			ubGlobal |= GLOBAL_BALANCE;
		if ( !( ubGlobal & GLOBAL_SECTOR ) )
		{
			UINT32 uiItems = 0, uiCorpses = 0;
			ItemsCheckHashes( uiItems, uiCorpses );
			if ( uiItems != uiHostItems )
				ubGlobal |= GLOBAL_ITEMS;
			if ( uiCorpses != uiHostCorpses )
				ubGlobal |= GLOBAL_CORPSES;
			if ( EnvHash() != uiHostEnv )
				ubGlobal |= GLOBAL_ENV;
			if ( ItemsVisHash() != uiHostVis )
				ubGlobal |= GLOBAL_ITEM_VIS;
			if ( MapStateDoorHash() != uiHostDoors )
				ubGlobal |= GLOBAL_DOORS;
			MapStateMissing( uiHostMapCount, mapMissing );		// the numbers the host's MAP_FIX would send
			MapStateMapValues( uiMapCount, uiMapHash );
			// (A check of the map itself, limited to the tiles the records touched, would go here.)
			if ( uiMapCount != uiHostMapCount || uiMapHash != uiHostMapHash )
				ubGlobal |= GLOBAL_MAP;
			else
				mapMissing.clear();
			if ( EffectsHash( 0 ) != auiHostEffects[0] )
				ubGlobal |= GLOBAL_SMOKE;
			if ( EffectsHash( 1 ) != auiHostEffects[1] )
				ubGlobal |= GLOBAL_LIGHTS;
			if ( EffectsHash( 2 ) != auiHostEffects[2] )
				ubGlobal |= GLOBAL_STRUCTS;
			// the visibility hash runs over the paired items, so an item missing here shows in both; the items repair
			// carries the visibility of each entry it adds or replaces. A difference left after it shows at the next check.
			if ( ( ubGlobal & GLOBAL_ITEMS ) && ( ubGlobal & GLOBAL_ITEM_VIS ) )
			{
				ubGlobal &= ~GLOBAL_ITEM_VIS;
				Log( "client: check %u: item visibility differs too; left to the world items repair", uiCheck );
			}
		}

		gCounts.uiChecks++;

		struct REPORT_ENTRY
		{
			UINT16	usID;
			UINT32	uiUnique;
			UINT8	ubKind;
			std::vector< std::pair< UINT8, std::vector<INT32> > >	groups;		// the groups that differ, with this side's values
		};
		std::vector<REPORT_ENTRY>	report;
		std::vector<UINT8>			listed( TOTAL_SOLDIERS, 0 );
		std::string					sDiffers;

		for ( UINT16 n = 0; n < usCount; n++ )
		{
			UINT16	usID = msg.U16();
			UINT32	uiUnique = msg.U32();
			UINT8	ubFlags = msg.U8();
			UINT8	ubGroups = msg.U8();
			std::vector< std::pair<UINT8, UINT32> > hashes;
			for ( UINT8 g = 0; g < ubGroups && msg.OK(); g++ )
			{
				UINT8 ubGroup = msg.U8();
				hashes.push_back( std::make_pair( ubGroup, msg.U32() ) );
			}
			(void)ubFlags;

			if ( !msg.OK() || usID >= TOTAL_SOLDIERS )
			{
				Log( "client: bad DESYNC_CHECK from the host" );
				return;
			}
			listed[ usID ] = 1;
			if ( ubGlobal & GLOBAL_SECTOR )
				continue;

			SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
			REPORT_ENTRY entry;
			entry.usID = usID;
			entry.uiUnique = uiUnique;
			if ( pSoldier == NULL )
			{
				entry.ubKind = REPORT_MISSING;
				report.push_back( entry );
				gCounts.uiMissing++;
				continue;
			}
			std::string sGroups;
			// a check the host took before it ran my inventory commands for this soldier (their answers
			// come after it) compares the host's older inventory and action points with mine, which show the commands at
			// once. Only this side knows what it has sent: leave those two groups out until the answers (ItemCmdsPending).
			// The care group too: worn camouflage follows the worn items, and kits, food and drugs are item commands (run
			// the client took off a vest with camo 15, the host's older check still had worncamo 15).
			BOOLEAN fPending = ItemCmdsPending( pSoldier );
			BOOLEAN fOwn = OwnCommandShows( usID, msg.Seq() );
			if ( fPending )
				Log( "client: check %u: soldier %u inventory and vitals left out (a command of mine for its items is on its way; care and the key ring too)",
					uiCheck, usID );
			else if ( fOwn )
				Log( "client: check %u: soldier %u inventory, vitals, care, key ring and place left out (taken before the host ran my command)", uiCheck,
					usID );
			for ( size_t g = 0; g < hashes.size(); g++ )
			{
				if ( ( fPending || fOwn ) && ( hashes[g].first == GROUP_INVENTORY || hashes[g].first == GROUP_VITALS || hashes[g].first == GROUP_KEYRING ||
					hashes[g].first == GROUP_CARE || hashes[g].first == GROUP_MODES ) )
					continue;
				if ( fOwn && hashes[g].first == GROUP_PLACE )
					continue;
				UINT32 uiHere = GroupsHashOf( pSoldier, hashes[g].first );
				if ( uiHere == hashes[g].second )
					continue;
				if ( GroupsIsInfo( hashes[g].first ) )
				{
					// morale as information only: logged, not reported, not repaired.
					Log( "client: check %u: soldier %u (%s) %s differs (information only): %d here, %d on the host", uiCheck, usID,
						Name( pSoldier ).c_str(), GroupsName( hashes[g].first ), (INT32)uiHere, (INT32)hashes[g].second );
					continue;
				}
				entry.groups.push_back( std::make_pair( hashes[g].first, std::vector<INT32>() ) );
				GroupsCheckValues( pSoldier, hashes[g].first, entry.groups.back().second, NULL );
				sGroups += std::string( sGroups.empty() ? "" : " " ) + GroupsName( hashes[g].first );
			}
			if ( entry.groups.empty() )
				continue;
			entry.ubKind = REPORT_DIFFERS;
			report.push_back( entry );
			gCounts.uiDiffers++;
			char zLine[64];
			_snprintf( zLine, sizeof(zLine), " %u (%s: %s)", usID, Name( pSoldier ).c_str(), sGroups.c_str() );
			zLine[ sizeof(zLine) - 1 ] = '\0';
			sDiffers += zLine;
		}

		if ( !( ubGlobal & GLOBAL_SECTOR ) )
		{
			for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
			{
				SOLDIERTYPE *pSoldier = MercPtrs[i];
				if ( listed[i] || !InSector( pSoldier ) )
					continue;
				REPORT_ENTRY entry;
				entry.usID = i;
				entry.uiUnique = pSoldier->uiUniqueSoldierIdValue;
				entry.ubKind = REPORT_EXTRA;
				report.push_back( entry );
				gCounts.uiMissing++;
			}
		}
		if ( ubGlobal )
			gCounts.uiGlobal++;

		if ( report.empty() && !ubGlobal )
		{
			Log( "client: seq %u check %u: %u soldiers match", msg.Seq(), uiCheck, usCount );
			return;
		}
		if ( report.size() > MAX_REPORT_SOLDIERS )
			report.resize( MAX_REPORT_SOLDIERS );

		Log( "client: seq %u check %u: %u of %u soldiers differ or are missing%s%s%s%s%s%s%s%s%s", msg.Seq(), uiCheck, (UINT32)report.size(),
			usCount, sDiffers.empty() ? "" : ", differ:", sDiffers.c_str(), ( ubGlobal & GLOBAL_SECTOR ) ? ", other sector" : "",
			( ubGlobal & GLOBAL_CLOCK ) ? ", clock" : "", ( ubGlobal & GLOBAL_BALANCE ) ? ", balance" : "",
			( ubGlobal & GLOBAL_ITEMS ) ? ", world items" : "", ( ubGlobal & GLOBAL_CORPSES ) ? ", corpses" : "",
			( ubGlobal & GLOBAL_ENV ) ? ", environment: here " : "", ( ubGlobal & GLOBAL_ENV ) ? EnvText().c_str() : "" );
		if ( ubGlobal & ( GLOBAL_SMOKE | GLOBAL_LIGHTS | GLOBAL_STRUCTS ) )
			Log( "client: seq %u check %u: effects differ:%s%s%s (here %s)", msg.Seq(), uiCheck, ( ubGlobal & GLOBAL_SMOKE ) ? " smoke" : "",
				( ubGlobal & GLOBAL_LIGHTS ) ? " lights" : "", ( ubGlobal & GLOBAL_STRUCTS ) ? " structures" : "", EffectsText().c_str() );
		if ( ubGlobal & ( GLOBAL_ITEM_VIS | GLOBAL_DOORS | GLOBAL_MAP ) )
			Log( "client: seq %u check %u: world state differs:%s%s%s (map records %u here, %u on the host, %u missing here; %s)", msg.Seq(), uiCheck,
				( ubGlobal & GLOBAL_ITEM_VIS ) ? " item visibility" : "", ( ubGlobal & GLOBAL_DOORS ) ? " doors" : "",
				( ubGlobal & GLOBAL_MAP ) ? " map changes" : "", uiMapCount, uiHostMapCount, (UINT32)mapMissing.size(), MapStateDoorText().c_str() );

		CoopWriter out( COOP_MSG_DESYNC_REPORT, NextSeq() );
		out.U32( uiCheck );
		out.U16( ubGlobal );
		out.U32( guiGameClock );
		out.U32( (UINT32)LaptopSaveInfo.iCurrentBalance );
		out.U32( uiMapCount );
		out.U16( (UINT16)mapMissing.size() );
		for ( size_t i = 0; i < mapMissing.size(); i++ )
			out.U32( mapMissing[i] );
		out.U16( (UINT16)report.size() );
		for ( size_t i = 0; i < report.size(); i++ )
		{
			out.U16( report[i].usID );
			out.U32( report[i].uiUnique );
			out.U8( report[i].ubKind );
			if ( report[i].ubKind == REPORT_DIFFERS )
			{
				out.U8( (UINT8)report[i].groups.size() );
				for ( size_t g = 0; g < report[i].groups.size(); g++ )
				{
					const std::vector<INT32> &values = report[i].groups[g].second;
					UINT16 usFields = (UINT16)(std::min)( values.size(), (size_t)MAX_FIELDS );
					out.U8( report[i].groups[g].first );
					out.U16( usFields );
					for ( UINT16 j = 0; j < usFields; j++ )
						out.U32( (UINT32)values[j] );
				}
			}
		}
		SendToHost( out );
	}

	// Client: one group repaired (CoopGroups.cpp: STATE or SLOT repair); fSame: its hash is the host's now.
	void DesyncCountRepair( BOOLEAN fSame )
	{
		gCounts.uiRepairs++;
		if ( fSame )
			gCounts.uiRepairsMatched++;
	}

	BOOLEAN DesyncClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_DESYNC_CHECK:		ClientApplyCheck( msg );	return TRUE;
			default:						return FALSE;
		}
	}

	void DesyncHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		if ( IsHost() && msg.Type() == COOP_MSG_DESYNC_REPORT )
			HostReceivedReport( ubPlayer, msg );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat: /check, /corrupt

	// "/corrupt world <items|vis|door|smoke|light|struct> <x> <y>", "/corrupt world map", "/corrupt world corpse":
	// break one world group here only (CoopItems.cpp, CoopMapState.cpp, CoopEffects.cpp), so the next check finds it
	// and the host repairs that group alone.
	static void CorruptWorld( const std::string &sArgs )
	{
		char	zKind[16] = "";
		INT32	iX = -1, iY = -1;
		INT32	iRead = sscanf( sArgs.c_str(), "%15s %d %d", zKind, &iX, &iY );
		std::string sKind = zKind;
		INT32	sGridNo = -1;
		if ( iRead == 3 && iX >= 0 && iY >= 0 && iX < WORLD_COLS && iY < WORLD_ROWS )
			sGridNo = iY * WORLD_COLS + iX;
		BOOLEAN fTile = ( sKind == "items" || sKind == "vis" || sKind == "door" || sKind == "smoke" || sKind == "light" || sKind == "struct" );
		if ( iRead < 1 || ( fTile && sGridNo < 0 ) || ( !fTile && sKind != "map" && sKind != "corpse" ) )
		{
			ShowStatus( "Usage: /corrupt world <items|vis|door|smoke|light|struct> <x> <y>, /corrupt world <map|corpse>" );
			return;
		}
		BOOLEAN fDone = FALSE;
		if ( sKind == "items" || sKind == "vis" || sKind == "corpse" )
			fDone = ItemsCorrupt( sKind, sGridNo );
		else if ( sKind == "door" || sKind == "map" )
			fDone = MapStateCorrupt( sKind, sGridNo );
		else
			fDone = EffectsCorrupt( sKind, sGridNo );
		if ( fDone )
			ShowStatus( "/corrupt world %s changed here.", sKind.c_str() );
		else
			Log( "client: /corrupt world %s: nothing changed", sArgs.c_str() );
	}

	static void Corrupt( const std::string &sArgs )
	{
		INT32		iID = -1;
		char		zWhat[16] = "";

		if ( sArgs.compare( 0, 6, "world " ) == 0 )
		{
			CorruptWorld( sArgs.substr( 6 ) );
			return;
		}

		if ( sscanf( sArgs.c_str(), "%d %15s", &iID, zWhat ) != 2 || iID < 0 || iID >= TOTAL_SOLDIERS || !InSector( MercPtrs[ iID ] ) )
		{
			ShowStatus( "Usage: /corrupt <soldier> <life|breath|item|tile|dir|sight>" );
			return;
		}
		SOLDIERTYPE *pSoldier = MercPtrs[ iID ];

		if ( _stricmp( zWhat, "life" ) == 0 )
		{
			pSoldier->stats.bLife = pSoldier->stats.bLife > 11 ? pSoldier->stats.bLife - 10 : 1;
			Log( "client: /corrupt soldier %d life -> %d", iID, pSoldier->stats.bLife );
		}
		else if ( _stricmp( zWhat, "breath" ) == 0 )
		{
			pSoldier->bBreath = pSoldier->bBreath > 21 ? pSoldier->bBreath - 20 : 1;
			Log( "client: /corrupt soldier %d breath -> %d", iID, pSoldier->bBreath );
		}
		else if ( _stricmp( zWhat, "item" ) == 0 )
		{
			UINT32 i;
			for ( i = 0; i < pSoldier->inv.size(); i++ )
				if ( pSoldier->inv[i].usItem != NOTHING && pSoldier->inv[i].ubNumberOfObjects > 0 && pSoldier->inv[i][0] != NULL )
					break;
			if ( i == pSoldier->inv.size() )
			{
				ShowStatus( "/corrupt: soldier %d carries nothing.", iID );
				return;
			}
			StackedObjectData *pData = pSoldier->inv[i][0];
			pData->data.objectStatus = pData->data.objectStatus > 20 ? pData->data.objectStatus - 10 : 90;
			Log( "client: /corrupt soldier %d slot %u item %u status -> %d", iID, i, pSoldier->inv[i].usItem, pData->data.objectStatus );
		}
		else if ( _stricmp( zWhat, "tile" ) == 0 )
		{
			INT32 sGridNo = pSoldier->sGridNo + 1;
			if ( TileIsOutOfBounds( sGridNo ) )
				sGridNo = pSoldier->sGridNo - 1;
			Log( "client: /corrupt soldier %d tile %d -> %d", iID, pSoldier->sGridNo, sGridNo );
			WorldPutSoldier( pSoldier, sGridNo );
		}
		else if ( _stricmp( zWhat, "sight" ) == 0 )
		{
			pSoldier->bVisible = pSoldier->bVisible == 0 ? 1 : 0;
			Log( "client: /corrupt soldier %d visible -> %d", iID, pSoldier->bVisible );
		}
		else if ( _stricmp( zWhat, "dir" ) == 0 )
		{
			UINT8 ubDirection = (UINT8)( ( pSoldier->ubDirection + 2 ) % NUM_WORLD_DIRECTIONS );
			Log( "client: /corrupt soldier %d facing %u -> %u", iID, pSoldier->ubDirection, ubDirection );
			pSoldier->EVENT_SetSoldierDirection( ubDirection );
			pSoldier->pathing.bDesiredDirection = ubDirection;
		}
		else
		{
			ShowStatus( "Usage: /corrupt <soldier> <life|breath|item|tile|dir|sight>" );
			return;
		}
		ShowStatus( "/corrupt: %s (soldier %d) %s changed here.", Name( pSoldier ).c_str(), iID, zWhat );
	}

	static std::string CountsText()
	{
		char zText[256];
		char zMatched[32] = "";

		if ( IsClient() )
			_snprintf( zMatched, sizeof(zMatched), " (%u matched)", gCounts.uiRepairsMatched );
		_snprintf( zText, sizeof(zText), "checks %u, differed %u, missing/extra %u, other clock/balance/sector %u, repairs %u%s, full resyncs %u",
			gCounts.uiChecks, gCounts.uiDiffers, gCounts.uiMissing, gCounts.uiGlobal, gCounts.uiRepairs, zMatched, gCounts.uiFull );
		zMatched[ sizeof(zMatched) - 1 ] = '\0';
		zText[ sizeof(zText) - 1 ] = '\0';
		return zText;
	}

	BOOLEAN DesyncChatCommand( const std::string &sText )
	{
		if ( sText == "/check" )
		{
			std::string sCounts = CountsText();
			ShowStatus( "Desync check: %s", sCounts.c_str() );
			return TRUE;
		}
		if ( sText.compare( 0, 11, "/worldcheck" ) == 0 && ( sText.size() == 11 || sText[11] == ' ' ) )
		{
			// both: the world groups' check values here, with a label (the test's block markers).
			UINT32 uiItems = 0, uiCorpses = 0, uiMapCount = 0, uiMapHash = 0;
			ItemsCheckHashes( uiItems, uiCorpses );
			MapStateMapValues( uiMapCount, uiMapHash );
			std::string sLabel = sText.size() > 12 ? sText.substr( 12 ) : "";
			Log( "%s: /worldcheck %s: items %08x, corpses %08x, visibility %08x, doors %08x, map %u/%08x, smoke %08x, lights %08x, structures %08x",
				IsHost() ? "host" : "client", sLabel.c_str(), uiItems, uiCorpses, ItemsVisHash(), MapStateDoorHash(), uiMapCount, uiMapHash,
				EffectsHash( 0 ), EffectsHash( 1 ), EffectsHash( 2 ) );
			ShowStatus( "/worldcheck %s: items %08x, map %u/%08x, doors %08x", sLabel.c_str(), uiItems, uiMapCount, uiMapHash, MapStateDoorHash() );
			return TRUE;
		}
		if ( sText.compare( 0, 8, "/corrupt" ) == 0 && ( sText.size() == 8 || sText[8] == ' ' ) )
		{
			if ( IsClient() )
				Corrupt( sText.size() > 9 ? sText.substr( 9 ) : "" );
			else
				ShowStatus( "/corrupt is a client's test aid (the host's game is the real one)." );
			return TRUE;
		}
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Random-call log

	static void RandomCalled( UINT32 uiRange, UINT32 /*uiResult*/, void *pCaller )
	{
		// The loaded exe may be relocated (the loader then also changes ImageBase in the loaded header): offsets only.
		UINT32 uiCaller = (UINT32)(size_t)pCaller - guiModuleBase;

		std::lock_guard<std::mutex> lock( gRandomLock );
		RANDOM_CALLER &caller = gRandomCalls[ uiCaller ];
		caller.uiCount++;
		caller.uiLastRange = uiRange;
		guiRandomTotal++;
	}

	static void RandomStart()
	{
		guiModuleBase = (UINT32)(size_t)GetModuleHandle( NULL );
		guiLastRandomLog = GetTickCount();
		gpCoopRandomCall = RandomCalled;
		Log( "random-call log on: exe loaded at %08x, callers logged as offsets from there", guiModuleBase );
	}

	static void RandomLog()
	{
		std::map<UINT32, RANDOM_CALLER>	calls;
		UINT32							uiTotal;
		{
			std::lock_guard<std::mutex> lock( gRandomLock );
			calls.swap( gRandomCalls );
			uiTotal = guiRandomTotal;
			guiRandomTotal = 0;
		}
		if ( uiTotal == 0 )
			return;

		std::vector<std::pair<UINT32, UINT32> > order;		// count, caller
		for ( std::map<UINT32, RANDOM_CALLER>::iterator it = calls.begin(); it != calls.end(); ++it )
			order.push_back( std::make_pair( it->second.uiCount, it->first ) );
		std::sort( order.rbegin(), order.rend() );

		size_t uiLines = IsClient() ? order.size() : (std::min)( order.size(), (size_t)RANDOM_LOG_LINES );
		Log( "random: %u calls from %u callers in the last %u ms%s", uiTotal, (UINT32)order.size(), RANDOM_LOG_INTERVAL,
			uiLines < order.size() ? " (the most frequent below)" : "" );
		for ( size_t i = 0; i < uiLines; i++ )
			Log( "random:   +%08x x%u (last range %u)", order[i].second, order[i].first, calls[ order[i].second ].uiLastRange );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void DesyncUpdate()
	{
		if ( IsHost() )
			HostUpdate();

		if ( GetSettings().fDebugRandom )
		{
			if ( gpCoopRandomCall == NULL )
				RandomStart();
			if ( GetTickCount() - guiLastRandomLog >= RANDOM_LOG_INTERVAL )
			{
				guiLastRandomLog = GetTickCount();
				RandomLog();
			}
		}
	}

	void DesyncStop()
	{
		gpCoopRandomCall = NULL;
		gChecks.clear();
		gRepairTimes.clear();
		gLastFull.clear();
		gWorldRepairAfter.clear();
		gfCheckTacValid = FALSE;
		Log( "desync check: %s", CountsText().c_str() );
	}
}
