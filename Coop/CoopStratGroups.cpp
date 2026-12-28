#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

// By path: sgp/ has an old zlib 1.0.4 header of the same name; the library linked is ext/zlib (1.2.8).
#include "../ext/zlib/zlib.h"

#include "types.h"
#include "BufferMan.h"
#include "Campaign Types.h"
#include "Facilities.h"
#include "Game Clock.h"
#include "Interface.h"
#include "LaptopSave.h"
#include "screenids.h"
#include "mapscreen.h"
#include "Overhead.h"
#include "PreBattle Interface.h"
#include "Quests.h"
#include "Soldier Add.h"
#include "Soldier Control.h"
#include "Squads.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Strategic Movement.h"
#include "Strategic Pathing.h"
#include "Strategic Status.h"
#include "Strategic Town Loyalty.h"
#include "Vehicles.h"
#include "email.h"
#include "FileMan.h"
#include "finances.h"
#include "history.h"
#include "Soldier Profile.h"
#include "PostalService.h"
#include "Map Screen Interface.h"
#include "Map Screen Helicopter.h"
#include "Queen Command.h"
#include "CampaignStats.h"
#include "laptop.h"
#include "MilitiaIndividual.h"
#include "PMC.h"
#include "Intelmarket.h"
#include "Rebel Command.h"

// Strategic state groups.
//
// Kinds of entities the map screen shows, each a list of entities by key: time (one), money (one), merc (each active
// soldier of the player's team, in the sector or not; key: soldier id + unique id), sector (the 256 SECTORINFO
// entries with their StrategicMap entry; key: sector index), town (gTownLoyalty; key: town id), status
// (gStrategicStatus), quests (gubQuest + gubFact). Field kinds (time, money, merc) list named values as the tactical
// groups do (CoopGroups.cpp: GROUP_FIELDS, the same hash and wire format); byte kinds (sector, town, status, quests)
// are plain structs without pointers, sent as their bytes (zlib-packed above STRAT_PACK_OVER).
//
// Host: while its screen mode is strategic (map screen, laptop) it hashes every entity every STRAT_INTERVAL and sends
// the ones whose hash differs from what it sent last (gShadow) as STRAT entries, plus removals (an entity gone); also
// before every SCREEN (StratGroupsFlush), before each STRAT_CHECK and right after a sync's save (StratGroupsSyncTaken:
// the clients that do not load the sync get what changed before it; the first sync takes the shadow as sent). In
// tactical the scan runs too, every STRAT_INTERVAL_TACTICAL (clients
// on their map screen or laptop while the host plays; before, nothing was scanned there). On the map screen the
// "time" kind carries the game clock and CLOCK is not sent (CoopWorld.cpp).
//
// Client: STRAT goes through the playback queue like SCREEN (in order with it; off tactical applied on arrival,
// StrategicAppliesOnArrival) and is kept for re-queueing after a sync load. Apply = copy, then the map screen's dirty
// flags. Not applied: a merc's removal (a merc leaving is a command or a world event) and the time's pause lock
//
// Lists: group (each movement group, key: its id; the GROUP fields, waypoints, player profiles or enemy counts),
// squads (one: Squad[][] members as soldier ids, SquadMovementGroups), path (each player soldier's and valid vehicle's
// strategic path as its nodes), and the merc kind's place fields (assignment, movement group, sector, between sectors,
// in the loaded sector, vehicle). These field kinds carry their list counts, so the client builds the template from the
// payload (KIND pfnShape). A client applies them as copies, never through the engine's list functions (those post
// events and touch the strategic AI): groups are created, updated in place (the node keeps its address) and removed
// quietly (GroupWrite, QuietRemoveGroup); squads and paths are rebuilt as the save loaders do. Order: groups, squads,
// mercs, paths in each scan, removals last (gKinds).
//
// vote (key: player id; each player's time wish, screen and busy state, CoopTime.cpp) and the time kind's
// "pausedby". Neither is in the savegame: kinds marked fNotInSave are sent again after every sync.
//
// Check: every STRAT_CHECK_INTERVAL in strategic the host flushes, then sends STRAT_CHECK with one hash per kind; the
// client applies it in order (after the flushed entries) and, for the kinds that differ, reports the hash of each of
// its entities (STRAT_REPORT). The host sends the differing entities to that player as STRAT marked as repair (with
// its hash: the client re-hashes and logs whether it matches now), and removals for entities only the client has.

// Engine state without a header.
extern UINT32	guiGameClock;
extern BOOLEAN	gfGamePaused;
extern BOOLEAN	gfTimeCompressionOn;
extern BOOLEAN	gfLockPauseState;
extern BOOLEAN	fMapScreenBottomDirty;
extern BOOLEAN	fExitingLaptopFlag;		// Laptop/laptop.cpp
extern UINT32	guiCurrentScreen;
extern UINT8	gubScreenCount;			// Strategic/Game Init.cpp
#ifdef JA2UB
extern BOOLEAN	gfProcessCustomMaps;	// Laptop/laptop.cpp
#endif
// Movement groups (Strategic/Strategic Movement.cpp, strategicmap.cpp) and squads (Tactical/Squads.cpp).
extern UINT32	uniqueIDMask[8];
extern GROUP	*gpPendingSimultaneousGroup;
extern GROUP	*gpGroupPrompting;
extern GROUP	*gpInitPrebattleGroup;
extern GROUP	*gpAdjacentGroup;
extern INT8		SquadMovementGroups[ NUMBER_OF_SQUADS ];
// the postal service (Laptop/PostalService.cpp) and the Bobby Ray pages' shipment table (BobbyRMailOrder.cpp,
// BobbyRShipments.cpp).
extern CPostalService				gPostalService;
extern std::vector<PShipmentStruct>	gShipmentTable;
extern INT32						giBobbyRShipmentSelectedShipment;

#define STRAT_INTERVAL			250				// ms: host scan while in strategic
#define STRAT_INTERVAL_TACTICAL	1000			// ms: host scan while in tactical
#define STRAT_CHECK_INTERVAL	2000			// ms: STRAT_CHECK while in strategic
#define STRAT_STATS_INTERVAL	60000			// ms: bytes per kind to the log
#define STRAT_PACK_OVER			1024			// bytes: larger entries are zlib-packed
#define STRAT_MAX_MSG_BYTES		( 16 * 1024 )	// entries per message up to about this many bytes
#define STRAT_MAX_RAW			( 1024 * 1024 )	// one entity
#define STRAT_REPAIR			1				// STRAT flags: a repair after a check (with the host's hash per entry)
#define MAX_REPORT_ENTITIES		4096

#define FNV_OFFSET				14695981039346656037ULL
#define FNV_PRIME				1099511628211ULL

extern INT32 gubModderLuaData[ MODDER_LUA_DATA_MAX ];		// Strategic/Quests.cpp
void PMCPageRefresh( BOOLEAN fOrderDone );					// Laptop/PMC.cpp
void ShowNPCEncyclopediaEntry( UINT8 ubNPC, BOOLEAN hidden );	// Laptop/BriefingRoom_Data.cpp (its header needs NUM_PROFILES first)
extern INT16 gsMercArriveSectorX, gsMercArriveSectorY;		// Tactical/Merc Hiring.cpp
namespace coop
{
	enum
	{
		KIND_TIME = 1,
		KIND_MONEY,
		KIND_MERC,
		KIND_SECTOR,
		KIND_TOWN,
		KIND_STATUS,
		KIND_QUESTS,
		KIND_GROUP,
		KIND_SQUADS,
		KIND_PATH,
		KIND_VOTE,
		KIND_LAPTOP,
		KIND_PROFILE,
		KIND_PERSONNEL,
		KIND_EMAIL,
		KIND_LOG,
		KIND_BOBBYR,
		KIND_SHIPMENT,
		KIND_UNDERGROUND,	// base JA2
		KIND_VEHICLE,
		KIND_HELI,
		KIND_NAMES,			// which NPC names the players know
		KIND_CAMPAIGN,		// the campaign history site
		KIND_OPINION,		// what the team's mercs think of the others (the merc comparison site)
		KIND_LUAFACTS,		// the Lua scripts' own facts (factories and others)
		KIND_PMC,
		KIND_MILITIA,		// individual militia records
		KIND_MILPATH,		// the militia groups' routes (gMilitiaPath)
		KIND_ARC,			// A.R.C. (Rebel Command) and its missions
		KIND_INTEL,			// the intel market's offers and what it bought
		KIND_LAST = KIND_INTEL,
	};
	#define CAMPAIGN_TOTALS_KEY	0xFFFFFFFF	// campaign kind: the totals; the incidents have their index
	#define MAX_RECORDS			100000		// sanity limit for incidents and militia records
	#define PATH_VEHICLE_KEY	0x10000		// path kind: vehicle i has key PATH_VEHICLE_KEY + i (soldiers: their id)
	#define MAX_GROUP_WAYPOINTS	1024		// sanity limits for a received list
	#define MAX_GROUP_PLAYERS	64
	#define MAX_PATH_NODES		1024
	enum
	{
		OP_SET = 0,
		OP_REMOVE,
	};

	typedef std::pair<UINT32, UINT32> KEY;		// entity key and second key (merc: unique id; else 0)

	struct KIND
	{
		UINT8		ubID;
		const char	*pName;
		BOOLEAN		fFields;		// named fields; else the bytes of a struct
		void		(*pfnKeys)( std::vector<KEY> &keys );		// every entity now, in key order
		// Field kinds fill f, byte kinds fill bytes. FALSE: no such entity here.
		BOOLEAN		(*pfnRead)( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &bytes );
		// Client: the host's values (field kinds: f, read into this side's template; byte kinds: pBytes, size checked).
		void		(*pfnWrite)( const KEY &key, const GROUP_FIELDS &f, const UINT8 *pBytes, UINT32 uiLength );
		// Field kinds with lists: the template from the host's payload itself (its counts), not from this side's
		// entity, whose lists may be longer or shorter. NULL: this side's entity is the template.
		BOOLEAN		(*pfnShape)( const UINT8 *pData, UINT32 uiLength, GROUP_FIELDS &f );
		// Client: an entity the host removed. NULL: logged, not applied.
		void		(*pfnRemove)( const KEY &key );
		BOOLEAN		fCreates;		// the client makes an entity it does not have (pfnWrite creates it)
		BOOLEAN		fNotInSave;		// (some of) its values are not in the savegame: sent again after every sync
		BOOLEAN		fVarBytes;		// byte kind whose entities differ in size (email, log)
	};

	static void HashBytes( UINT64 &uiHash, const void *pData, size_t uiSize )
	{
		const UINT8 *pBytes = (const UINT8 *)pData;
		for ( size_t i = 0; i < uiSize; i++ )
		{
			uiHash ^= pBytes[i];
			uiHash *= FNV_PRIME;
		}
	}

	static UINT32 Fold( UINT64 uiHash )
	{
		return (UINT32)( uiHash ^ ( uiHash >> 32 ) );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The kinds

	static void OneKey( std::vector<KEY> &keys )
	{
		keys.push_back( KEY( 0, 0 ) );
	}

	// The clock and its state. The pause lock travels for the log only: locks and votes are CoopTime.cpp's,
	// and a client's own lock (its dialogue) must not be lifted by the host's. gfGamePaused is sent and applied (the map
	// screen's compression display reads it) but not compared: local UI pauses it too (the laptop on entry and exit,
	// Laptop/laptop.cpp:924, 1212; the load screen on entry, Ja2/SaveLoadScreen.cpp:332: the client had 1 after
	// its join and on its laptop), and the host's per-frame correction (mapscreen.cpp:13088) is gated on a client.
	static BOOLEAN TimeRead( const KEY &/*key*/, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		GroupFieldAdd( f, "clock", (INT32)guiGameClock, 4 );
		GroupFieldAdd( f, "mode", giTimeCompressMode, 1 );
		GroupFieldAdd( f, "compressing", gfTimeCompressionOn, 1 );
		GroupFieldAdd( f, "paused", gfGamePaused, 1, GROUP_FIELD_NOCHECK );
		GroupFieldAdd( f, "playerpause", gfPauseDueToPlayerGamePause, 1 );
		GroupFieldAdd( f, "locked", gfLockPauseState, 1, GROUP_FIELD_NOHASH );
		// not in the save. Nobody: -1 (1-byte fields are read back signed, CoopGroups.cpp ReadFields).
		GroupFieldAdd( f, "pausedby", TimePausedBy() == TIME_NOBODY ? -1 : (INT32)TimePausedBy(), 1 );
		// The map's battle mark: a client's panel sets it, but what clears it (autoresolve, retreat, the battle's end) runs on the
		// host only. COMBAT carries it too, but only with a sector loaded.
		GroupFieldAdd( f, "battlemark", gfBlitBattleSectorLocator ? 1 : 0, 1 );
		GroupFieldAdd( f, "markx", gfBlitBattleSectorLocator ? gubPBSectorX : 0, 1 );
		GroupFieldAdd( f, "marky", gfBlitBattleSectorLocator ? gubPBSectorY : 0, 1 );
		GroupFieldAdd( f, "markz", gfBlitBattleSectorLocator ? gubPBSectorZ : 0, 1 );
		return TRUE;
	}

	static void TimeWrite( const KEY &/*key*/, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		WorldSetClock( (UINT32)f[0].iValue );
		giTimeCompressMode = f[1].iValue;
		gfTimeCompressionOn = f[2].iValue ? TRUE : FALSE;
		gfGamePaused = f[3].iValue ? TRUE : FALSE;
		gfPauseDueToPlayerGamePause = f[4].iValue ? TRUE : FALSE;
		TimeSetPausedBy( f[6].iValue < 0 ? TIME_NOBODY : (UINT8)f[6].iValue );
		BOOLEAN fMark = f[7].iValue ? TRUE : FALSE;
		if ( ( gfBlitBattleSectorLocator ? TRUE : FALSE ) != fMark )
		{
			Log( "client: battle mark %s", fMark ? "on" : "off" );
			fMapPanelDirty = TRUE;
		}
		gfBlitBattleSectorLocator = fMark;
		if ( fMark )
		{
			gubPBSectorX = (UINT8)f[8].iValue;
			gubPBSectorY = (UINT8)f[9].iValue;
			gubPBSectorZ = (UINT8)f[10].iValue;
		}
		fMapScreenBottomDirty = TRUE;
	}

	// each player's time wish, screen and busy state (key: player id; CoopTime.cpp keeps the table, the host's is
	// mirrored on the clients). Not in the savegame.
	static void VoteKeys( std::vector<KEY> &keys )
	{
		std::vector<UINT8> players;
		TimeVoteKeys( players );
		for ( size_t i = 0; i < players.size(); i++ )
			keys.push_back( KEY( players[i], 0 ) );
	}

	static void VoteFields( GROUP_FIELDS &f, const INT32 *piValues )
	{
		GroupFieldAdd( f, "wish", piValues[0], 1 );
		GroupFieldAdd( f, "nexthour", piValues[1], 1 );
		GroupFieldAdd( f, "screen", piValues[2], 1 );
		GroupFieldAdd( f, "busy", piValues[3], 1 );
		GroupFieldAdd( f, "mode", piValues[4], 1 );		// tactical or strategic
	}

	static BOOLEAN VoteRead( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		INT32 values[ TIME_VOTE_VALUES ];
		if ( !TimeVoteGet( (UINT8)key.first, values ) )
			return FALSE;
		VoteFields( f, values );
		return TRUE;
	}

	// A player the client has no entry for yet: the fixed fields.
	static BOOLEAN VoteShape( const UINT8 * /*pData*/, UINT32 /*uiLength*/, GROUP_FIELDS &f )
	{
		INT32 values[ TIME_VOTE_VALUES ] = { 0 };
		f.clear();
		VoteFields( f, values );
		return TRUE;
	}

	static void VoteWrite( const KEY &key, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		INT32 values[ TIME_VOTE_VALUES ];
		for ( size_t i = 0; i < TIME_VOTE_VALUES; i++ )
			values[i] = f[i].iValue;
		TimeVoteSet( (UINT8)key.first, values );
	}

	static void VoteRemove( const KEY &key )
	{
		TimeVoteRemove( (UINT8)key.first );
	}

	static BOOLEAN MoneyRead( const KEY &/*key*/, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		GroupFieldAdd( f, "balance", LaptopSaveInfo.iCurrentBalance, 4 );
		GroupFieldAdd( f, "facilitiesowed", giTotalOwedForFacilityOperationsToday, 4 );
		GroupFieldAdd( f, "facilitydebt", gfOutstandingFacilityDebt ? 1 : 0, 1 );
		return TRUE;
	}

	static void MoneyWrite( const KEY &/*key*/, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		LaptopSaveInfo.iCurrentBalance = f[0].iValue;
		giTotalOwedForFacilityOperationsToday = f[1].iValue;
		gfOutstandingFacilityDebt = f[2].iValue ? TRUE : FALSE;
		fMapScreenBottomDirty = TRUE;
	}

	static SOLDIERTYPE *TeamMerc( const KEY &key )
	{
		if ( key.first >= TOTAL_SOLDIERS )
			return NULL;
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			if ( i != key.first )
				continue;
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->uiUniqueSoldierIdValue != key.second )
				return NULL;
			return pSoldier;
		}
		return NULL;
	}

	static void MercKeys( std::vector<KEY> &keys )
	{
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			if ( pSoldier != NULL && pSoldier->bActive )
				keys.push_back( KEY( i, pSoldier->uiUniqueSoldierIdValue ) );
		}
	}

	// What the map screen shows of a merc, in the sector or not: the tactical vitals and stats groups' values (those
	// groups cover only soldiers in the sector), morale, sleep, assignment details, contract and insurance, arrival.
	// the place and list fields (assignment = squad number for squads, movement group, sector, between sectors,
	// in the loaded sector, vehicle, previous sector). They agree with the squads and group kinds (AddCharacterToSquad
	// sets the group id together with the group's player list, Tactical/Squads.cpp:303-305), which come first in each
	// message (gKinds order).
	static const UINT32 ORDER_FLAGS = SOLDIER_SNITCHING_OFF | SOLDIER_PREVENT_MISBEHAVIOUR_OFF | SOLDIER_INTERROGATE_ALL |
		SOLDIER_MERC_POW_LOCATIONKNOWN;
	static void MercLeftLoadedSector( SOLDIERTYPE *p );
	static BOOLEAN MercRead( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		SOLDIERTYPE *p = TeamMerc( key );
		if ( p == NULL )
			return FALSE;
		GroupFieldAdd( f, "life", p->stats.bLife, 1 );
		GroupFieldAdd( f, "lifemax", p->stats.bLifeMax, 1 );
		GroupFieldAdd( f, "bleeding", p->bBleeding, 1 );
		GroupFieldAdd( f, "breath", p->bBreath, 1 );
		GroupFieldAdd( f, "breathmax", p->bBreathMax, 1 );
		GroupFieldAdd( f, "explevel", p->stats.bExpLevel, 1 );
		GroupFieldAdd( f, "strength", p->stats.bStrength, 1 );
		GroupFieldAdd( f, "agility", p->stats.bAgility, 1 );
		GroupFieldAdd( f, "dexterity", p->stats.bDexterity, 1 );
		GroupFieldAdd( f, "wisdom", p->stats.bWisdom, 1 );
		GroupFieldAdd( f, "leadership", p->stats.bLeadership, 1 );
		GroupFieldAdd( f, "marksmanship", p->stats.bMarksmanship, 1 );
		GroupFieldAdd( f, "mechanical", p->stats.bMechanical, 1 );
		GroupFieldAdd( f, "explosives", p->stats.bExplosive, 1 );
		GroupFieldAdd( f, "medical", p->stats.bMedical, 1 );
		GroupFieldAdd( f, "morale", p->aiData.bMorale, 1 );
		GroupFieldAdd( f, "asleep", p->flags.fMercAsleep, 1 );
		GroupFieldAdd( f, "trainstat", p->bTrainStat, 1 );
		GroupFieldAdd( f, "facility", p->sFacilityTypeOperated, 2 );
		GroupFieldAdd( f, "assignmentmin", (INT32)p->uiLastAssignmentChangeMin, 4 );
		GroupFieldAdd( f, "contractend", p->iEndofContractTime, 4 );
		GroupFieldAdd( f, "contractstart", p->iStartContractTime, 4 );
		GroupFieldAdd( f, "contractlength", p->iTotalContractLength, 4 );
		GroupFieldAdd( f, "contracttype", p->bTypeOfLastContract, 1 );
		GroupFieldAdd( f, "insurance", p->usLifeInsurance, 2 );
		GroupFieldAdd( f, "insurancestart", p->iStartOfInsuranceContract, 4 );
		GroupFieldAdd( f, "insurancelength", p->iTotalLengthOfInsuranceContract, 4 );
		GroupFieldAdd( f, "arrival", (INT32)p->uiTimeSoldierWillArrive, 4 );
		GroupFieldAdd( f, "assignment", p->bAssignment, 1 );
		GroupFieldAdd( f, "oldassignment", p->bOldAssignment, 1 );
		GroupFieldAdd( f, "group", p->ubGroupID, 2 );
		GroupFieldAdd( f, "sectorx", p->sSectorX, 2 );
		GroupFieldAdd( f, "sectory", p->sSectorY, 2 );
		GroupFieldAdd( f, "sectorz", p->bSectorZ, 1 );
		GroupFieldAdd( f, "between", p->flags.fBetweenSectors, 1 );
		GroupFieldAdd( f, "insector", MercInLoadedSector( p ) ? 1 : 0, 1 );
		GroupFieldAdd( f, "vehicleid", p->iVehicleId, 4 );
		GroupFieldAdd( f, "vehicle", p->bVehicleID, 1 );
		GroupFieldAdd( f, "prevsector", p->ubPrevSectorID, 2 );
		GroupFieldAdd( f, "healable", p->iHealableInjury, 4 );
		GroupFieldAdd( f, "fixsam", p->flags.fFixingSAMSite, 1 );
		GroupFieldAdd( f, "fixrobot", p->flags.fFixingRobot, 1 );
		GroupFieldAdd( f, "fixvehicle", p->bVehicleUnderRepairID, 1 );
		GroupFieldAdd( f, "itemsfrom", p->usItemMoveSectorID, 2 );
		GroupFieldAdd( f, "nomilitiagear", ( p->usSoldierFlagMask & SOLDIER_MOVEITEM_RESTRICTED ) ? 1 : 0, 1 );
		GroupFieldAdd( f, "orders", (INT32)( p->usSoldierFlagMask2 & ORDER_FLAGS ), 4 );
		GroupFieldAdd( f, "minieventhours", p->ubHoursRemainingOnMiniEvent, 2 );
		return TRUE;
	}

	static void MercWrite( const KEY &key, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		SOLDIERTYPE *p = TeamMerc( key );
		if ( p == NULL )
			return;
		size_t i = 0;
		p->stats.bLife = (INT8)f[i++].iValue;
		p->stats.bLifeMax = (INT8)f[i++].iValue;
		p->bBleeding = (INT8)f[i++].iValue;
		p->bBreath = (INT8)f[i++].iValue;
		p->bBreathMax = (INT8)f[i++].iValue;
		p->stats.bExpLevel = (INT8)f[i++].iValue;
		p->stats.bStrength = (INT8)f[i++].iValue;
		p->stats.bAgility = (INT8)f[i++].iValue;
		p->stats.bDexterity = (INT8)f[i++].iValue;
		p->stats.bWisdom = (INT8)f[i++].iValue;
		p->stats.bLeadership = (INT8)f[i++].iValue;
		p->stats.bMarksmanship = (INT8)f[i++].iValue;
		p->stats.bMechanical = (INT8)f[i++].iValue;
		p->stats.bExplosive = (INT8)f[i++].iValue;
		p->stats.bMedical = (INT8)f[i++].iValue;
		p->aiData.bMorale = (INT8)f[i++].iValue;
		p->flags.fMercAsleep = f[i++].iValue ? TRUE : FALSE;
		p->bTrainStat = (INT8)f[i++].iValue;
		p->sFacilityTypeOperated = (INT16)f[i++].iValue;
		p->uiLastAssignmentChangeMin = (UINT32)f[i++].iValue;
		p->iEndofContractTime = f[i++].iValue;
		p->iStartContractTime = f[i++].iValue;
		p->iTotalContractLength = f[i++].iValue;
		p->bTypeOfLastContract = (INT8)f[i++].iValue;
		p->usLifeInsurance = (UINT16)f[i++].iValue;
		p->iStartOfInsuranceContract = f[i++].iValue;
		p->iTotalLengthOfInsuranceContract = f[i++].iValue;
		p->uiTimeSoldierWillArrive = (UINT32)f[i++].iValue;
		p->bAssignment = (INT8)f[i++].iValue;
		p->bOldAssignment = (INT8)f[i++].iValue;
		p->ubGroupID = (UINT8)f[i++].iValue;
		p->sSectorX = (INT16)f[i++].iValue;
		p->sSectorY = (INT16)f[i++].iValue;
		p->bSectorZ = (INT8)f[i++].iValue;
		p->flags.fBetweenSectors = f[i++].iValue ? TRUE : FALSE;
		INT32 iInSector = f[i++].iValue;
		p->iVehicleId = f[i++].iValue;
		p->bVehicleID = (INT8)f[i++].iValue;
		p->ubPrevSectorID = (UINT8)f[i++].iValue;
		p->iHealableInjury = f[i++].iValue;
		p->flags.fFixingSAMSite = (UINT8)f[i++].iValue;
		p->flags.fFixingRobot = (UINT8)f[i++].iValue;
		p->bVehicleUnderRepairID = (INT8)f[i++].iValue;
		p->usItemMoveSectorID = (UINT8)f[i++].iValue;
		if ( f[i++].iValue )
			p->usSoldierFlagMask |= SOLDIER_MOVEITEM_RESTRICTED;
		else
			p->usSoldierFlagMask &= ~SOLDIER_MOVEITEM_RESTRICTED;
		p->usSoldierFlagMask2 = ( p->usSoldierFlagMask2 & ~ORDER_FLAGS ) | ( (UINT32)f[i++].iValue & ORDER_FLAGS );
		p->ubHoursRemainingOnMiniEvent = (UINT16)f[i++].iValue;
		if ( !iInSector && p->bInSector )
			MercLeftLoadedSector( p );
		else if ( iInSector && !p->bInSector )
			Log( "client: %s is in the loaded sector on the host, not here: not applied (MERC_PLACED places it; none "
				"came before this entry)", WideToUtf8( p->GetName() ).c_str() );
		fTeamPanelDirty = TRUE;
		fCharacterInfoPanelDirty = TRUE;
		fMapPanelDirty = TRUE;
		DirtyMercPanelInterface( p, DIRTYLEVEL1 );
	}

	// The host's engine took the merc out of the loaded sector's tactical world: a group leaving it
	// (InitiateGroupMovementToNextSector, Strategic/Strategic Movement.cpp:2993-2999: fBetweenSectors, then
	// RemoveSoldierFromTacticalSector( pSoldier, TRUE ); Tactical/Overhead.cpp:10091: opplist reset, off its tile, merc
	// slot freed, bInSector FALSE, the selection moved). The same call here keeps the client's tactical world equal to
	// the host's (the tactical groups list only soldiers in the sector). The host's CheckAndHandleUnloadingOfCurrentWorld
	// that follows (:3002) is gated on a client: the client keeps its world until the host's next sync.
	static void MercLeftLoadedSector( SOLDIERTYPE *p )
	{
		Log( "client: %s left the loaded sector on the host: RemoveSoldierFromTacticalSector here too", WideToUtf8( p->GetName() ).c_str() );
		RemoveSoldierFromTacticalSector( p, TRUE );
	}

	static UINT32 NumSectors()
	{
		return SectorInfo.size() < 256 ? (UINT32)SectorInfo.size() : 256;
	}

	static void SectorKeys( std::vector<KEY> &keys )
	{
		for ( UINT32 i = 0; i < NumSectors(); i++ )
			keys.push_back( KEY( i, 0 ) );
	}

	static StrategicMapElement &MapEntry( UINT32 uiSector )
	{
		INT32 iX = (INT32)( uiSector % 16 ) + 1, iY = (INT32)( uiSector / 16 ) + 1;
		return StrategicMap[ CALCULATE_STRATEGIC_INDEX( iX, iY ) ];
	}

	// The SF_*_TEMP_FILE(S)_EXISTS bits of SECTORINFO.uiFlags (Strategic/Campaign Types.h:106-115) say which files this
	// machine's Temp folder holds: each side sets and clears them with its own files (TileEngine/SaveLoadMap.cpp:249,
	// 289 set, 556 clears after loading a sector with nothing left to keep; seen: H9's 0x40000000 set on the host,
	// clear on the client after its join). They are neither sent nor compared; the client keeps its own.
	#define SECTOR_LOCAL_FLAGS	( SF_SMOKE_EFFECTS_TEMP_FILE_EXISTS | SF_LIGHTING_EFFECTS_TEMP_FILE_EXISTS | \
		SF_REVEALED_STATUS_TEMP_FILE_EXISTS | SF_DOOR_STATUS_TEMP_FILE_EXISTS | SF_ENEMY_PRESERVED_TEMP_FILE_EXISTS | \
		SF_CIV_PRESERVED_TEMP_FILE_EXISTS | SF_ITEM_TEMP_FILE_EXISTS | SF_ROTTING_CORPSE_TEMP_FILE_EXISTS | \
		SF_MAP_MODIFICATIONS_TEMP_FILE_EXISTS | SF_DOOR_TABLE_TEMP_FILES_EXISTS )

	// SECTORINFO and the StrategicMap entry: plain structs (Strategic/Campaign Types.h, strategic.h), saved and loaded as
	// bytes (strategicmap.cpp SaveStrategicInfoToSavedFile / LoadStrategicInfoFromSavedFile).
	static BOOLEAN SectorRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		if ( key.first >= NumSectors() )
			return FALSE;
		SECTORINFO sector = SectorInfo[ key.first ];
		sector.uiFlags &= ~SECTOR_LOCAL_FLAGS;
		MilitiaBoxGarrisonRead( key.first, sector.ubNumberOfCivsAtLevel );		// this client's open militia box
		bytes.resize( sizeof(SECTORINFO) + sizeof(StrategicMapElement) );
		memcpy( &bytes[0], &sector, sizeof(SECTORINFO) );
		memcpy( &bytes[ sizeof(SECTORINFO) ], &MapEntry( key.first ), sizeof(StrategicMapElement) );
		return TRUE;
	}

	static void SectorWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		UINT32 uiOwn = SectorInfo[ key.first ].uiFlags & SECTOR_LOCAL_FLAGS;
		UINT16 ausPlanned[ MAX_MILITIA_LEVELS ];
		memcpy( ausPlanned, SectorInfo[ key.first ].ubNumberOfCivsAtLevel, sizeof(ausPlanned) );
		memcpy( &SectorInfo[ key.first ], pBytes, sizeof(SECTORINFO) );
		MilitiaBoxGarrisonWritten( key.first, ausPlanned );
		SectorInfo[ key.first ].uiFlags = ( SectorInfo[ key.first ].uiFlags & ~SECTOR_LOCAL_FLAGS ) | uiOwn;
		memcpy( &MapEntry( key.first ), pBytes + sizeof(SECTORINFO), sizeof(StrategicMapElement) );
		fMapPanelDirty = TRUE;
	}

	// Underground sectors: the UNDERGROUND_SECTORINFO list (Strategic/Campaign Types.h:597), built at the
	// game's start and kept in the savegame, so both sides have the same nodes. Key: x | y << 8 | z << 16. Its bytes
	// without the next pointer and this machine's temp file flags (as the sector kind).
	static void UndergroundKeys( std::vector<KEY> &keys )
	{
		for ( UNDERGROUND_SECTORINFO *p = gpUndergroundSectorInfoHead; p != NULL; p = p->next )
			keys.push_back( KEY( (UINT32)p->ubSectorX | ( (UINT32)p->ubSectorY << 8 ) | ( (UINT32)p->ubSectorZ << 16 ), 0 ) );
	}

	static UNDERGROUND_SECTORINFO *UndergroundNode( const KEY &key )
	{
		return FindUnderGroundSector( (INT16)( key.first & 0xFF ), (INT16)( ( key.first >> 8 ) & 0xFF ), (UINT8)( ( key.first >> 16 ) & 0xFF ) );
	}

	static BOOLEAN UndergroundRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		UNDERGROUND_SECTORINFO *p = UndergroundNode( key );
		if ( p == NULL )
			return FALSE;
		UNDERGROUND_SECTORINFO copy = *p;
		copy.next = NULL;
		copy.uiFlags &= ~SECTOR_LOCAL_FLAGS;
		bytes.assign( (const UINT8 *)&copy, (const UINT8 *)&copy + sizeof(copy) );
		return TRUE;
	}

	static void UndergroundWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		UNDERGROUND_SECTORINFO *p = UndergroundNode( key );
		if ( p == NULL )
			return;
		UNDERGROUND_SECTORINFO	*pNext = p->next;
		UINT32					uiOwn = p->uiFlags & SECTOR_LOCAL_FLAGS;
		memcpy( p, pBytes, sizeof(UNDERGROUND_SECTORINFO) );
		p->next = pNext;
		p->uiFlags = ( p->uiFlags & ~SECTOR_LOCAL_FLAGS ) | uiOwn;
		fMapPanelDirty = TRUE;
	}

	// Vehicles: each pVehicleList entry (Tactical/Vehicles.h VEHICLETYPE) with its gubVehicleMovementGroups
	// entry; key: the index. The path is the path kind's; passengers and the driver go as soldier ids (as the savegame
	// turns them into profiles, Vehicles.cpp SaveVehicleInformationToSaveGameFile); iMovementSoundID is this machine's.
	// A client grows its list for a vehicle the host added (AddVehicleToList grows it the same way, MemRealloc).
	#define VEHICLE_FIELDS_HIT		( NUMBER_OF_EXTERNAL_HIT_LOCATIONS_ON_VEHICLE )
	#define VEHICLE_FIELDS_CRIT		( NUMBER_OF_INTERNAL_HIT_LOCATIONS_IN_VEHICLE )

	static void VehicleFields( const VEHICLETYPE &v, INT32 iGroup, GROUP_FIELDS &f )
	{
		GroupFieldAdd( f, "valid", v.fValid, 1 );
		GroupFieldAdd( f, "group", v.ubMovementGroup, 1 );
		GroupFieldAdd( f, "groups", iGroup, 1 );
		GroupFieldAdd( f, "type", v.ubVehicleType, 1 );
		GroupFieldAdd( f, "x", v.sSectorX, 2 );
		GroupFieldAdd( f, "y", v.sSectorY, 2 );
		GroupFieldAdd( f, "z", v.sSectorZ, 2 );
		GroupFieldAdd( f, "between", v.fBetweenSectors, 1 );
		GroupFieldAdd( f, "gridno", v.sGridNo, 4 );
		for ( int i = 0; i < MAXPASSENGERS; i++ )
			GroupFieldAdd( f, "passenger", v.pPassengers[i] != NULL ? (INT32)v.pPassengers[i]->ubID : (INT32)NOBODY, 2 );
		GroupFieldAdd( f, "driver", (UINT16)v.ubDriver, 2 );
		for ( int i = 0; i < VEHICLE_FIELDS_HIT; i++ )
			GroupFieldAdd( f, "hit", v.sInternalHitLocations[i], 2 );
		GroupFieldAdd( f, "armour", v.sArmourType, 2 );
		for ( int i = 0; i < VEHICLE_FIELDS_HIT; i++ )
			GroupFieldAdd( f, "armourstatus", v.sExternalArmorLocationsStatus[i], 2 );
		for ( int i = 0; i < VEHICLE_FIELDS_CRIT; i++ )
			GroupFieldAdd( f, "crit", v.sCriticalHits[i], 2 );
		GroupFieldAdd( f, "onsound", v.iOnSound, 4 );
		GroupFieldAdd( f, "offsound", v.iOffSound, 4 );
		GroupFieldAdd( f, "movesound", v.iMoveSound, 4 );
		GroupFieldAdd( f, "outofsound", v.iOutOfSound, 4 );
		GroupFieldAdd( f, "functional", v.fFunctional, 1 );
		GroupFieldAdd( f, "destroyed", v.fDestroyed, 1 );
		GroupFieldAdd( f, "profile", v.ubProfileID, 1 );
	}

	static void VehicleKeys( std::vector<KEY> &keys )
	{
		for ( UINT32 v = 0; pVehicleList != NULL && v < ubNumberOfVehicles; v++ )
			keys.push_back( KEY( v, 0 ) );
	}

	static BOOLEAN VehicleRead( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		if ( pVehicleList == NULL || key.first >= ubNumberOfVehicles )
			return FALSE;
		VehicleFields( pVehicleList[ key.first ], key.first < gubVehicleMovementGroups.size() ? gubVehicleMovementGroups[ key.first ] : 0, f );
		return TRUE;
	}

	// The template for a vehicle this side does not have yet (the fields are fixed).
	static BOOLEAN VehicleShape( const UINT8 * /*pData*/, UINT32 /*uiLength*/, GROUP_FIELDS &f )
	{
		VEHICLETYPE zero;
		memset( &zero, 0, sizeof(zero) );
		f.clear();
		VehicleFields( zero, 0, f );
		return TRUE;
	}

	static SOLDIERTYPE *VehicleSoldier( INT32 iID )
	{
		return ( iID >= 0 && iID < TOTAL_SOLDIERS ) ? MercPtrs[ iID ] : NULL;
	}

	static void VehicleWrite( const KEY &key, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		if ( key.first >= 255 )
			return;
		if ( pVehicleList == NULL || key.first >= ubNumberOfVehicles )
		{
			UINT8		ubOld = pVehicleList != NULL ? ubNumberOfVehicles : 0;
			UINT8		ubNew = (UINT8)( key.first + 1 );
			VEHICLETYPE	*pNew = (VEHICLETYPE *)MemRealloc( pVehicleList, sizeof(VEHICLETYPE) * ubNew );
			if ( pNew == NULL )
			{
				Log( "client: vehicle %u: the list could not grow", key.first );
				return;
			}
			memset( &pNew[ ubOld ], 0, sizeof(VEHICLETYPE) * ( ubNew - ubOld ) );
			for ( UINT8 v = ubOld; v < ubNew; v++ )
				pNew[v].ubDriver = NOBODY;
			pVehicleList = pNew;
			ubNumberOfVehicles = ubNew;
			Log( "client: vehicle list grown from %u to %u (the host's)", ubOld, ubNew );
		}
		if ( gubVehicleMovementGroups.size() <= key.first )
			gubVehicleMovementGroups.resize( key.first + 1, 0 );

		VEHICLETYPE &v = pVehicleList[ key.first ];
		size_t i = 0;
		v.fValid = f[i++].iValue ? TRUE : FALSE;
		v.ubMovementGroup = (UINT8)f[i++].iValue;
		gubVehicleMovementGroups[ key.first ] = (INT8)f[i++].iValue;
		v.ubVehicleType = (UINT8)f[i++].iValue;
		v.sSectorX = (INT16)f[i++].iValue;
		v.sSectorY = (INT16)f[i++].iValue;
		v.sSectorZ = (INT16)f[i++].iValue;
		v.fBetweenSectors = f[i++].iValue ? TRUE : FALSE;
		v.sGridNo = f[i++].iValue;
		for ( int p = 0; p < MAXPASSENGERS; p++ )
			v.pPassengers[p] = VehicleSoldier( f[i++].iValue );
		v.ubDriver = SoldierID( (UINT16)f[i++].iValue );
		for ( int h = 0; h < VEHICLE_FIELDS_HIT; h++ )
			v.sInternalHitLocations[h] = (INT16)f[i++].iValue;
		v.sArmourType = (INT16)f[i++].iValue;
		for ( int h = 0; h < VEHICLE_FIELDS_HIT; h++ )
			v.sExternalArmorLocationsStatus[h] = (INT16)f[i++].iValue;
		for ( int c = 0; c < VEHICLE_FIELDS_CRIT; c++ )
			v.sCriticalHits[c] = (INT16)f[i++].iValue;
		v.iOnSound = f[i++].iValue;
		v.iOffSound = f[i++].iValue;
		v.iMoveSound = f[i++].iValue;
		v.iOutOfSound = f[i++].iValue;
		v.fFunctional = f[i++].iValue ? TRUE : FALSE;
		v.fDestroyed = f[i++].iValue ? TRUE : FALSE;
		v.ubProfileID = (UINT8)f[i++].iValue;
		fMapPanelDirty = TRUE;
		fTeamPanelDirty = TRUE;
	}

	// The helicopter: Skyrider's globals the savegame keeps (Ja2/SaveLoadGame.cpp general info,
	// Strategic/Map Screen Helicopter.h). Refuel site positions come from the data files; their flags are state.
	static BOOLEAN HeliRead( const KEY &/*key*/, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		GroupFieldAdd( f, "available", fHelicopterAvailable, 1 );
		GroupFieldAdd( f, "vehicleid", iHelicopterVehicleId, 4 );
		GroupFieldAdd( f, "hovering", fHoveringHelicopter, 1 );
		GroupFieldAdd( f, "destroyed", fHelicopterDestroyed, 1 );
		GroupFieldAdd( f, "straighttobase", fHeliReturnStraightToBase, 1 );
		GroupFieldAdd( f, "airborne", fHelicopterIsAirBorne, 1 );
		GroupFieldAdd( f, "distance", iTotalHeliDistanceSinceRefuel, 4 );
		GroupFieldAdd( f, "cost", iTotalAccumulatedCostByPlayer, 4 );
		GroupFieldAdd( f, "skyrider", fSkyRiderAvailable, 1 );
		GroupFieldAdd( f, "hoverstart", (INT32)uiStartHoverTime, 4 );
		GroupFieldAdd( f, "talkstate", (INT32)guiHelicopterSkyriderTalkState, 4 );
		GroupFieldAdd( f, "estoni", fShowEstoniRefuelHighLight, 1 );
		GroupFieldAdd( f, "othersam", fShowOtherSAMHighLight, 1 );
		GroupFieldAdd( f, "drassensam", fShowDrassenSAMHighLight, 1 );
		GroupFieldAdd( f, "cambria", fShowCambriaHospitalHighLight, 1 );
		GroupFieldAdd( f, "monologue", (INT32)guiTimeOfLastSkyriderMonologue, 4 );
		GroupFieldAdd( f, "setup", fSkyRiderSetUp, 1 );
		GroupFieldAdd( f, "hits", gubHelicopterHitsTaken, 1 );
		GroupFieldAdd( f, "repairhours", gubHelicopterHoursToRepair, 1 );
		GroupFieldAdd( f, "basicrepairs", gubHelicopterBasicRepairsSoFar, 1 );
		GroupFieldAdd( f, "seriousrepairs", gubHelicopterSeriousRepairsSoFar, 1 );
		GroupFieldAdd( f, "hovertime", gubHelicopterHoverTime, 1 );
		GroupFieldAdd( f, "refueltime", gubHelicopterTimeToFullRefuel, 1 );
		GroupFieldAdd( f, "samcongrats", gfSkyriderSaidCongratsOnTakingSAM, 1 );
		GroupFieldAdd( f, "progresscomment", gubPlayerProgressSkyriderLastCommentedOn, 1 );
		GroupFieldAdd( f, "skyriderbalance", gMercProfiles[ SKYRIDER ].iBalance, 4 );
		GroupFieldAdd( f, "arrivalx", gsMercArriveSectorX, 2 );
		GroupFieldAdd( f, "arrivaly", gsMercArriveSectorY, 2 );
		for ( int i = 0; i < NUMBER_OF_REFUEL_SITES && i < MAX_NUMBER_OF_REFUEL_SITES; i++ )
		{
			GroupFieldAdd( f, "refuelopen", fRefuelingSiteAvailable[i], 1 );
			GroupFieldAdd( f, "refuelknown", fRefuelingSiteKnown[i], 1 );
		}
		return TRUE;
	}

	static void HeliWrite( const KEY &/*key*/, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		size_t i = 0;
		fHelicopterAvailable = f[i++].iValue ? TRUE : FALSE;
		iHelicopterVehicleId = f[i++].iValue;
		fHoveringHelicopter = f[i++].iValue ? TRUE : FALSE;
		fHelicopterDestroyed = f[i++].iValue ? TRUE : FALSE;
		fHeliReturnStraightToBase = f[i++].iValue ? TRUE : FALSE;
		fHelicopterIsAirBorne = f[i++].iValue ? TRUE : FALSE;
		iTotalHeliDistanceSinceRefuel = f[i++].iValue;
		iTotalAccumulatedCostByPlayer = f[i++].iValue;
		fSkyRiderAvailable = f[i++].iValue ? TRUE : FALSE;
		uiStartHoverTime = (UINT32)f[i++].iValue;
		guiHelicopterSkyriderTalkState = (UINT32)f[i++].iValue;
		fShowEstoniRefuelHighLight = f[i++].iValue ? TRUE : FALSE;
		fShowOtherSAMHighLight = f[i++].iValue ? TRUE : FALSE;
		fShowDrassenSAMHighLight = f[i++].iValue ? TRUE : FALSE;
		fShowCambriaHospitalHighLight = f[i++].iValue ? TRUE : FALSE;
		guiTimeOfLastSkyriderMonologue = (UINT32)f[i++].iValue;
		fSkyRiderSetUp = f[i++].iValue ? TRUE : FALSE;
		gubHelicopterHitsTaken = (UINT8)f[i++].iValue;
		gubHelicopterHoursToRepair = (UINT8)f[i++].iValue;
		gubHelicopterBasicRepairsSoFar = (UINT8)f[i++].iValue;
		gubHelicopterSeriousRepairsSoFar = (UINT8)f[i++].iValue;
		gubHelicopterHoverTime = (UINT8)f[i++].iValue;
		gubHelicopterTimeToFullRefuel = (UINT8)f[i++].iValue;
		gfSkyriderSaidCongratsOnTakingSAM = f[i++].iValue ? TRUE : FALSE;
		gubPlayerProgressSkyriderLastCommentedOn = (UINT8)f[i++].iValue;
		gMercProfiles[ SKYRIDER ].iBalance = f[i++].iValue;
		gsMercArriveSectorX = (INT16)f[i++].iValue;
		gsMercArriveSectorY = (INT16)f[i++].iValue;
		for ( int s = 0; s < NUMBER_OF_REFUEL_SITES && s < MAX_NUMBER_OF_REFUEL_SITES; s++ )
		{
			fRefuelingSiteAvailable[s] = f[i++].iValue ? TRUE : FALSE;
			fRefuelingSiteKnown[s] = f[i++].iValue ? TRUE : FALSE;
		}
		fMapPanelDirty = TRUE;
	}

	static void TownKeys( std::vector<KEY> &keys )
	{
		for ( UINT32 i = 0; i < MAX_TOWNS; i++ )
			keys.push_back( KEY( i, 0 ) );
	}

	static BOOLEAN TownRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		if ( key.first >= MAX_TOWNS )
			return FALSE;
		const UINT8 *p = (const UINT8 *)&gTownLoyalty[ key.first ];
		bytes.assign( p, p + sizeof(TOWN_LOYALTY) );
		return TRUE;
	}

	static void TownWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		memcpy( &gTownLoyalty[ key.first ], pBytes, sizeof(TOWN_LOYALTY) );
		fMapPanelDirty = TRUE;
	}

	// gStrategicStatus: 16 KB, nearly all of it fWeaponDroppedAlready[ MAXITEMS ] (zlib packs it small).
	static BOOLEAN StatusRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		const UINT8 *p = (const UINT8 *)&gStrategicStatus;
		bytes.assign( p, p + sizeof(STRATEGIC_STATUS) );
		return TRUE;
	}

	static void StatusWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		memcpy( &gStrategicStatus, pBytes, sizeof(STRATEGIC_STATUS) );
	}

	// The NPC names the players know (zHiddenNames: "???" until met). Only the host's Converse (NPC.cpp) reveals a name,
	// so a client showed "???" for an NPC the host's talk (or the client's own, run on the host) had named.
	// One byte per profile; also scanned from tactical (StratGroupsUpdate), where names are met.
	static BOOLEAN NamesRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		const size_t uiCount = sizeof(zHiddenNames) / sizeof(zHiddenNames[0]);
		bytes.resize( uiCount );
		for ( size_t i = 0; i < uiCount; i++ )
			bytes[i] = zHiddenNames[i].Hidden ? 1 : 0;
		return TRUE;
	}

	static void NamesWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		const size_t uiCount = sizeof(zHiddenNames) / sizeof(zHiddenNames[0]);
		UINT32 uiNamed = 0;
		for ( size_t i = 0; i < uiCount; i++ )
		{
			BOOLEAN fHidden = pBytes[i] ? TRUE : FALSE;
			if ( zHiddenNames[i].Hidden && !fHidden && i < 256 )
			{
				ShowNPCEncyclopediaEntry( (UINT8)i, TRUE );		// as Converse does when it names an NPC
				uiNamed++;
			}
			zHiddenNames[i].Hidden = fHidden;
		}
		if ( uiNamed > 0 )
			Log( "client: names: %u NPC name(s) now known", uiNamed );
	}

	static BOOLEAN QuestsRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		bytes.assign( gubQuest, gubQuest + MAX_QUESTS );
		bytes.insert( bytes.end(), gubFact, gubFact + NUM_FACTS );
		return TRUE;
	}

	static void QuestsWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		memcpy( gubQuest, pBytes, MAX_QUESTS );
		memcpy( gubFact, pBytes + MAX_QUESTS, NUM_FACTS );
		fMapPanelDirty = TRUE;
		WebSitesPageRedraw( LAPTOP_MODE_WHO_CONTRACT, LAPTOP_MODE_WHO_CONTRACT );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// movement groups, squads, strategic paths (kinds with lists)

	struct FIELD_CURSOR
	{
		const GROUP_FIELDS	&f;
		size_t				i;
		FIELD_CURSOR( const GROUP_FIELDS &fields ) : f( fields ), i( 0 ) {}
		INT32 Next() { return i < f.size() ? f[ i++ ].iValue : 0; }
	};

	static UINT32 FieldsSize( const GROUP_FIELDS &f )
	{
		UINT32 uiSize = 0;
		for ( size_t i = 0; i < f.size(); i++ )
			uiSize += f[i].ubSize;
		return uiSize;
	}

	// Reads the template's values from the start of a longer payload (a list kind's fixed part).
	static BOOLEAN ReadPrefix( GROUP_FIELDS &f, const UINT8 *pData, UINT32 uiLength )
	{
		UINT32 uiSize = FieldsSize( f );
		return uiSize <= uiLength && GroupFieldsRead( f, pData, uiSize );
	}

	static INT32 FieldValue( const GROUP_FIELDS &f, const char *pName )
	{
		for ( size_t i = 0; i < f.size(); i++ )
		{
			if ( strcmp( f[i].pName, pName ) == 0 )
				return f[i].iValue;
		}
		return 0;
	}

	// A movement group (Strategic/Strategic Movement.h GROUP) as named fields: the struct's fields (not fDebugGroup, not
	// the pointers), the counts of its lists, then the lists: waypoints (x, y), the player list's profiles (what the
	// save keeps, Strategic Movement.cpp LoadPlayerGroupListBuffer: the soldier comes from the profile; PLAYERGROUP's
	// bFlags is not sent: only ever set to 0, :243, and left uninitialised by that loader) or the enemy counts
	// (ENEMYGROUP, plain). Sector ids and profiles go as 2 bytes (UINT8 values over 127).
	static void GroupFixedFields( const GROUP &g, UINT32 uiWaypoints, UINT32 uiPlayers, UINT8 ubEnemy, GROUP_FIELDS &f )
	{
		GroupFieldAdd( f, "team", g.usGroupTeam, 1 );
		GroupFieldAdd( f, "vehicle", g.fVehicle, 1 );
		GroupFieldAdd( f, "persistent", g.fPersistant, 1 );
		GroupFieldAdd( f, "size", g.ubGroupSize, 2 );
		GroupFieldAdd( f, "x", g.ubSectorX, 1 );
		GroupFieldAdd( f, "y", g.ubSectorY, 1 );
		GroupFieldAdd( f, "z", g.ubSectorZ, 1 );
		GroupFieldAdd( f, "nextx", g.ubNextX, 1 );
		GroupFieldAdd( f, "nexty", g.ubNextY, 1 );
		GroupFieldAdd( f, "prevx", g.ubPrevX, 1 );
		GroupFieldAdd( f, "prevy", g.ubPrevY, 1 );
		GroupFieldAdd( f, "original", g.ubOriginalSector, 2 );
		GroupFieldAdd( f, "between", g.fBetweenSectors, 1 );
		GroupFieldAdd( f, "movetype", g.ubMoveType, 1 );
		GroupFieldAdd( f, "nextwaypoint", g.ubNextWaypointID, 2 );
		GroupFieldAdd( f, "fatigue", g.ubFatigueLevel, 2 );
		GroupFieldAdd( f, "restat", g.ubRestAtFatigueLevel, 2 );
		GroupFieldAdd( f, "restto", g.ubRestToFatigueLevel, 2 );
		GroupFieldAdd( f, "arrival", (INT32)g.uiArrivalTime, 4 );
		GroupFieldAdd( f, "traverse", (INT32)g.uiTraverseTime, 4 );
		GroupFieldAdd( f, "restatnight", g.fRestAtNight, 1 );
		GroupFieldAdd( f, "cancelled", g.fWaypointsCancelled, 1 );
		GroupFieldAdd( f, "transport", g.ubTransportationMask, 2 );
		GroupFieldAdd( f, "flags", (INT32)g.uiFlags, 4 );
		GroupFieldAdd( f, "created", g.ubCreatedSectorID, 2 );
		GroupFieldAdd( f, "reassigned", g.ubSectorIDOfLastReassignment, 2 );
		GroupFieldAdd( f, "waypoints", (INT32)uiWaypoints, 2 );
		GroupFieldAdd( f, "players", (INT32)uiPlayers, 2 );
		GroupFieldAdd( f, "enemy", ubEnemy, 1 );
	}

	// pGroup NULL: the template (zeros).
	static void GroupListFields( const GROUP *pGroup, UINT32 uiWaypoints, UINT32 uiPlayers, UINT8 ubEnemy, GROUP_FIELDS &f )
	{
		const WAYPOINT *pWay = pGroup != NULL ? pGroup->pWaypoints : NULL;
		for ( UINT32 i = 0; i < uiWaypoints; i++ )
		{
			GroupFieldAdd( f, "wpx", pWay != NULL ? pWay->x : 0, 1 );
			GroupFieldAdd( f, "wpy", pWay != NULL ? pWay->y : 0, 1 );
			pWay = pWay != NULL ? pWay->next : NULL;
		}
		const PLAYERGROUP *pPlayer = pGroup != NULL && pGroup->usGroupTeam == OUR_TEAM ? pGroup->pPlayerList : NULL;
		for ( UINT32 i = 0; i < uiPlayers; i++ )
		{
			GroupFieldAdd( f, "profile", pPlayer != NULL ? pPlayer->ubProfileID : 0, 2 );
			pPlayer = pPlayer != NULL ? pPlayer->next : NULL;
		}
		if ( !ubEnemy )
			return;
		ENEMYGROUP zero;
		memset( &zero, 0, sizeof(zero) );
		const ENEMYGROUP *e = pGroup != NULL && pGroup->usGroupTeam != OUR_TEAM && pGroup->pEnemyGroup != NULL ? pGroup->pEnemyGroup : &zero;
		GroupFieldAdd( f, "troops", e->ubNumTroops, 2 );
		GroupFieldAdd( f, "elites", e->ubNumElites, 2 );
		GroupFieldAdd( f, "admins", e->ubNumAdmins, 2 );
		GroupFieldAdd( f, "leader", e->ubLeaderProfileID, 2 );
		GroupFieldAdd( f, "pending", e->ubPendingReinforcements, 2 );
		GroupFieldAdd( f, "adminsinbattle", e->ubAdminsInBattle, 2 );
		GroupFieldAdd( f, "intention", e->ubIntention, 2 );
		GroupFieldAdd( f, "troopsinbattle", e->ubTroopsInBattle, 2 );
		GroupFieldAdd( f, "elitesinbattle", e->ubElitesInBattle, 2 );
		GroupFieldAdd( f, "tanks", e->ubNumTanks, 2 );
		GroupFieldAdd( f, "tanksinbattle", e->ubTanksInBattle, 2 );
		GroupFieldAdd( f, "jeeps", e->ubNumJeeps, 2 );
		GroupFieldAdd( f, "jeepsinbattle", e->ubJeepsInBattle, 2 );
		GroupFieldAdd( f, "turncoatadmins", e->ubNumAdmins_Turncoat, 2 );
		GroupFieldAdd( f, "turncoattroops", e->ubNumTroops_Turncoat, 2 );
		GroupFieldAdd( f, "turncoatelites", e->ubNumElites_Turncoat, 2 );
		GroupFieldAdd( f, "robots", e->ubNumRobots, 2 );
		GroupFieldAdd( f, "robotsinbattle", e->ubRobotsInBattle, 2 );
	}

	static void GroupKeys( std::vector<KEY> &keys )
	{
		for ( GROUP *pGroup = gpGroupList; pGroup != NULL; pGroup = pGroup->next )
			keys.push_back( KEY( pGroup->ubGroupID, 0 ) );
		std::sort( keys.begin(), keys.end() );
	}

	static BOOLEAN GroupRead( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		if ( key.first == 0 || key.first > 255 )
			return FALSE;
		GROUP *pGroup = GetGroup( (UINT8)key.first );
		if ( pGroup == NULL )
			return FALSE;
		UINT32 uiWaypoints = 0, uiPlayers = 0;
		for ( WAYPOINT *pWay = pGroup->pWaypoints; pWay != NULL; pWay = pWay->next )
			uiWaypoints++;
		if ( pGroup->usGroupTeam == OUR_TEAM )
		{
			for ( PLAYERGROUP *pPlayer = pGroup->pPlayerList; pPlayer != NULL; pPlayer = pPlayer->next )
				uiPlayers++;
		}
		UINT8 ubEnemy = pGroup->usGroupTeam != OUR_TEAM && pGroup->pEnemyGroup != NULL ? 1 : 0;
		GroupFixedFields( *pGroup, uiWaypoints, uiPlayers, ubEnemy, f );
		GroupListFields( pGroup, uiWaypoints, uiPlayers, ubEnemy, f );
		return TRUE;
	}

	static BOOLEAN GroupShape( const UINT8 *pData, UINT32 uiLength, GROUP_FIELDS &f )
	{
		GROUP zero;
		memset( &zero, 0, sizeof(zero) );
		f.clear();
		GroupFixedFields( zero, 0, 0, 0, f );
		if ( !ReadPrefix( f, pData, uiLength ) )
			return FALSE;
		UINT32	uiWaypoints = (UINT16)FieldValue( f, "waypoints" );
		UINT32	uiPlayers = (UINT16)FieldValue( f, "players" );
		INT32	iEnemy = FieldValue( f, "enemy" );
		if ( uiWaypoints > MAX_GROUP_WAYPOINTS || uiPlayers > MAX_GROUP_PLAYERS || iEnemy < 0 || iEnemy > 1 )
			return FALSE;
		GroupListFields( NULL, uiWaypoints, uiPlayers, (UINT8)iEnemy, f );
		return TRUE;
	}

	static void FreeWaypoints( GROUP *pGroup )
	{
		while ( pGroup->pWaypoints != NULL )
		{
			WAYPOINT *pWay = pGroup->pWaypoints;
			pGroup->pWaypoints = pWay->next;
			MemFree( pWay );
		}
	}

	static void FreePlayers( GROUP *pGroup )
	{
		while ( pGroup->pPlayerList != NULL )
		{
			PLAYERGROUP *pPlayer = pGroup->pPlayerList;
			pGroup->pPlayerList = pPlayer->next;
			MemFree( pPlayer );
		}
	}

	// The engine's own removal (RemovePGroup, Strategic Movement.cpp:3081) also deletes the group's arrival event and (not
	// in UB) its strategic AI links, and refuses persistent groups; the save loader frees only the GROUP nodes
	// (RemoveGroupFromList, :954; waypoints and player lists leak). This one frees everything the node owns, unlinks it,
	// clears its id bit (as both do) and every cached pointer to it, and touches nothing else: a client runs no strategic
	// events (UpdateClock is gated) and no strategic AI. Cached group pointers (every file-scope GROUP * in the engine):
	// gpBattleGroup, gpTacticalTraversalGroup (PreBattle Interface.cpp:118, 66), gpAdjacentGroup (strategicmap.cpp:162),
	// gpPendingSimultaneousGroup, gpGroupPrompting, gpInitPrebattleGroup (Strategic Movement.cpp:78, 105, 119). Group ids
	// kept elsewhere: soldiers' ubGroupID (merc kind), SquadMovementGroups (squads kind), vehicles' ubMovementGroup and
	// militia paths (not mirrored yet), the tactical placement's group ids, strategic events (host only).
	static void QuietRemoveGroup( GROUP *pGroup )
	{
		UINT8 ubID = pGroup->ubGroupID;
		if ( gpGroupList == pGroup )
			gpGroupList = pGroup->next;
		else
		{
			GROUP *pPrev = gpGroupList;
			while ( pPrev != NULL && pPrev->next != pGroup )
				pPrev = pPrev->next;
			if ( pPrev != NULL )
				pPrev->next = pGroup->next;
		}
		FreeWaypoints( pGroup );
		if ( pGroup->usGroupTeam == OUR_TEAM )
			FreePlayers( pGroup );
		else if ( pGroup->pEnemyGroup != NULL )
		{
			MemFree( pGroup->pEnemyGroup );
			pGroup->pEnemyGroup = NULL;
		}
		uniqueIDMask[ ubID / 32 ] &= ~( 1u << ( ubID % 32 ) );

		struct { GROUP **ppGroup; const char *pName; } cached[] = {
			{ &gpBattleGroup, "gpBattleGroup" }, { &gpTacticalTraversalGroup, "gpTacticalTraversalGroup" },
			{ &gpAdjacentGroup, "gpAdjacentGroup" }, { &gpPendingSimultaneousGroup, "gpPendingSimultaneousGroup" },
			{ &gpGroupPrompting, "gpGroupPrompting" }, { &gpInitPrebattleGroup, "gpInitPrebattleGroup" },
		};
		for ( size_t i = 0; i < sizeof(cached) / sizeof(cached[0]); i++ )
		{
			if ( *cached[i].ppGroup != pGroup )
				continue;
			*cached[i].ppGroup = NULL;
			Log( "client: group %u was %s here: cleared", ubID, cached[i].pName );
		}
		MemFree( pGroup );
	}

	static void GroupRemove( const KEY &key )
	{
		GROUP *pGroup = key.first > 0 && key.first <= 255 ? GetGroup( (UINT8)key.first ) : NULL;
		if ( pGroup == NULL )
		{
			Log( "client: group %u gone on the host, not here either", key.first );
			return;
		}
		QuietRemoveGroup( pGroup );
		Log( "client: group %u gone on the host: removed quietly here", key.first );
		fMapPanelDirty = TRUE;
	}

	// Create or update in place (the GROUP node keeps its address: cached pointers stay valid), lists rebuilt. A group
	// whose id the host reused for the other side (player <-> not player: the union holds the other list) is made new.
	static void GroupWrite( const KEY &key, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		if ( key.first == 0 || key.first > 255 )
			return;
		UINT8			ubID = (UINT8)key.first;
		FIELD_CURSOR	c( f );
		GROUP			g;
		memset( &g, 0, sizeof(g) );
		g.usGroupTeam = (UINT8)c.Next();
		g.fVehicle = (BOOLEAN)c.Next();
		g.fPersistant = (BOOLEAN)c.Next();
		g.ubGroupSize = (UINT16)c.Next();
		g.ubSectorX = (UINT8)c.Next();
		g.ubSectorY = (UINT8)c.Next();
		g.ubSectorZ = (UINT8)c.Next();
		g.ubNextX = (UINT8)c.Next();
		g.ubNextY = (UINT8)c.Next();
		g.ubPrevX = (UINT8)c.Next();
		g.ubPrevY = (UINT8)c.Next();
		g.ubOriginalSector = (UINT8)c.Next();
		g.fBetweenSectors = (BOOLEAN)c.Next();
		g.ubMoveType = (UINT8)c.Next();
		g.ubNextWaypointID = (UINT8)c.Next();
		g.ubFatigueLevel = (UINT8)c.Next();
		g.ubRestAtFatigueLevel = (UINT8)c.Next();
		g.ubRestToFatigueLevel = (UINT8)c.Next();
		g.uiArrivalTime = (UINT32)c.Next();
		g.uiTraverseTime = (UINT32)c.Next();
		g.fRestAtNight = (BOOLEAN)c.Next();
		g.fWaypointsCancelled = (BOOLEAN)c.Next();
		g.ubTransportationMask = (UINT8)c.Next();
		g.uiFlags = (UINT32)c.Next();
		g.ubCreatedSectorID = (UINT8)c.Next();
		g.ubSectorIDOfLastReassignment = (UINT8)c.Next();
		UINT32	uiWaypoints = (UINT16)c.Next();
		UINT32	uiPlayers = (UINT16)c.Next();
		BOOLEAN	fEnemy = c.Next() != 0;

		GROUP *pGroup = GetGroup( ubID );
		if ( pGroup != NULL && ( pGroup->usGroupTeam == OUR_TEAM ) != ( g.usGroupTeam == OUR_TEAM ) )
		{
			Log( "client: group %u is of team %u here, %u on the host: made new", ubID, pGroup->usGroupTeam, g.usGroupTeam );
			QuietRemoveGroup( pGroup );
			pGroup = NULL;
		}
		BOOLEAN fNew = pGroup == NULL;
		if ( fNew )
		{
			pGroup = (GROUP *)MemAlloc( sizeof(GROUP) );
			memset( pGroup, 0, sizeof(GROUP) );
			pGroup->ubGroupID = ubID;
		}
		pGroup->usGroupTeam = g.usGroupTeam;
		pGroup->fVehicle = g.fVehicle;
		pGroup->fPersistant = g.fPersistant;
		pGroup->ubGroupSize = g.ubGroupSize;
		pGroup->ubSectorX = g.ubSectorX;
		pGroup->ubSectorY = g.ubSectorY;
		pGroup->ubSectorZ = g.ubSectorZ;
		pGroup->ubNextX = g.ubNextX;
		pGroup->ubNextY = g.ubNextY;
		pGroup->ubPrevX = g.ubPrevX;
		pGroup->ubPrevY = g.ubPrevY;
		pGroup->ubOriginalSector = g.ubOriginalSector;
		pGroup->fBetweenSectors = g.fBetweenSectors;
		pGroup->ubMoveType = g.ubMoveType;
		pGroup->ubFatigueLevel = g.ubFatigueLevel;
		pGroup->ubRestAtFatigueLevel = g.ubRestAtFatigueLevel;
		pGroup->ubRestToFatigueLevel = g.ubRestToFatigueLevel;
		pGroup->uiArrivalTime = g.uiArrivalTime;
		pGroup->uiTraverseTime = g.uiTraverseTime;
		pGroup->fRestAtNight = g.fRestAtNight;
		pGroup->fWaypointsCancelled = g.fWaypointsCancelled;
		pGroup->ubTransportationMask = g.ubTransportationMask;
		pGroup->uiFlags = g.uiFlags;
		pGroup->ubCreatedSectorID = g.ubCreatedSectorID;
		pGroup->ubSectorIDOfLastReassignment = g.ubSectorIDOfLastReassignment;

		// Waypoints: rebuilt (not RemovePGroupWaypoints: that also zeroes ubNextWaypointID, set from the host's below).
		FreeWaypoints( pGroup );
		WAYPOINT *pLast = NULL;
		for ( UINT32 i = 0; i < uiWaypoints; i++ )
		{
			WAYPOINT *pWay = (WAYPOINT *)MemAlloc( sizeof(WAYPOINT) );
			memset( pWay, 0, sizeof(WAYPOINT) );
			pWay->x = (UINT8)c.Next();
			pWay->y = (UINT8)c.Next();
			if ( pLast == NULL )
				pGroup->pWaypoints = pWay;
			else
				pLast->next = pWay;
			pLast = pWay;
		}
		pGroup->ubNextWaypointID = g.ubNextWaypointID;

		if ( pGroup->usGroupTeam == OUR_TEAM )
		{
			// Player list: rebuilt from the profiles, as the save loader does (LoadPlayerGroupListBuffer).
			FreePlayers( pGroup );
			PLAYERGROUP *pTail = NULL;
			for ( UINT32 i = 0; i < uiPlayers; i++ )
			{
				UINT8		ubProfile = (UINT8)c.Next();
				SoldierID	sID = GetSoldierIDFromMercID( ubProfile );
				if ( sID == NOBODY )
				{
					Log( "client: group %u: profile %u is in it on the host, no active merc of it here: left out", ubID, ubProfile );
					continue;
				}
				PLAYERGROUP *pPlayer = (PLAYERGROUP *)MemAlloc( sizeof(PLAYERGROUP) );
				memset( pPlayer, 0, sizeof(PLAYERGROUP) );
				pPlayer->ubProfileID = ubProfile;
				pPlayer->ubID = sID;
				pPlayer->pSoldier = sID;
				pPlayer->bFlags = 0;
				pPlayer->next = NULL;
				if ( pTail == NULL )
					pGroup->pPlayerList = pPlayer;
				else
					pTail->next = pPlayer;
				pTail = pPlayer;
			}
		}
		else if ( fEnemy )
		{
			if ( pGroup->pEnemyGroup == NULL )
			{
				pGroup->pEnemyGroup = (ENEMYGROUP *)MemAlloc( sizeof(ENEMYGROUP) );
				memset( pGroup->pEnemyGroup, 0, sizeof(ENEMYGROUP) );
			}
			ENEMYGROUP *e = pGroup->pEnemyGroup;
			e->ubNumTroops = (UINT16)c.Next();
			e->ubNumElites = (UINT16)c.Next();
			e->ubNumAdmins = (UINT16)c.Next();
			e->ubLeaderProfileID = (UINT8)c.Next();
			e->ubPendingReinforcements = (UINT16)c.Next();
			e->ubAdminsInBattle = (UINT16)c.Next();
			e->ubIntention = (UINT8)c.Next();
			e->ubTroopsInBattle = (UINT16)c.Next();
			e->ubElitesInBattle = (UINT16)c.Next();
			e->ubNumTanks = (UINT16)c.Next();
			e->ubTanksInBattle = (UINT16)c.Next();
			e->ubNumJeeps = (UINT16)c.Next();
			e->ubJeepsInBattle = (UINT16)c.Next();
			e->ubNumAdmins_Turncoat = (UINT8)c.Next();
			e->ubNumTroops_Turncoat = (UINT8)c.Next();
			e->ubNumElites_Turncoat = (UINT8)c.Next();
			e->ubNumRobots = (UINT16)c.Next();
			e->ubRobotsInBattle = (UINT16)c.Next();
		}
		else if ( pGroup->pEnemyGroup != NULL )
		{
			MemFree( pGroup->pEnemyGroup );
			pGroup->pEnemyGroup = NULL;
		}

		if ( fNew )
		{
			// Appended, as AddGroupToList does (Strategic Movement.cpp:889), with the host's id.
			pGroup->next = NULL;
			if ( gpGroupList == NULL )
				gpGroupList = pGroup;
			else
			{
				GROUP *pTail = gpGroupList;
				while ( pTail->next != NULL )
					pTail = pTail->next;
				pTail->next = pGroup;
			}
			uniqueIDMask[ ubID / 32 ] |= 1u << ( ubID % 32 );
			Log( "client: group %u made here (quietly)", ubID );
		}
		fMapPanelDirty = TRUE;
		fTeamPanelDirty = TRUE;
		fCharacterInfoPanelDirty = TRUE;
	}

	// Squads (Tactical/Squads.cpp): the members as squad, slot, soldier id (what the saver keeps, :1167, by ubID), then
	// each squad's movement group id (SquadMovementGroups, INT8 holding a UINT8 id). Only filled slots are sent.
	static void SquadsTemplate( UINT32 uiMembers, GROUP_FIELDS &f )
	{
		GroupFieldAdd( f, "members", (INT32)uiMembers, 2 );
		for ( UINT32 i = 0; i < uiMembers; i++ )
		{
			GroupFieldAdd( f, "squad", 0, 1 );
			GroupFieldAdd( f, "slot", 0, 1 );
			GroupFieldAdd( f, "soldier", 0, 2 );
		}
		for ( UINT32 s = 0; s < NUMBER_OF_SQUADS; s++ )
			GroupFieldAdd( f, "group", 0, 2 );
	}

	static BOOLEAN SquadsRead( const KEY &/*key*/, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		UINT32 uiMembers = 0;
		for ( UINT32 s = 0; s < NUMBER_OF_SQUADS; s++ )
		{
			for ( UINT32 i = 0; i < NUMBER_OF_SOLDIERS_PER_SQUAD; i++ )
			{
				if ( Squad[s][i] != NULL )
					uiMembers++;
			}
		}
		GroupFieldAdd( f, "members", (INT32)uiMembers, 2 );
		for ( UINT32 s = 0; s < NUMBER_OF_SQUADS; s++ )
		{
			for ( UINT32 i = 0; i < NUMBER_OF_SOLDIERS_PER_SQUAD; i++ )
			{
				if ( Squad[s][i] == NULL )
					continue;
				GroupFieldAdd( f, "squad", (INT32)s, 1 );
				GroupFieldAdd( f, "slot", (INT32)i, 1 );
				GroupFieldAdd( f, "soldier", (UINT16)Squad[s][i]->ubID, 2 );
			}
		}
		for ( UINT32 s = 0; s < NUMBER_OF_SQUADS; s++ )
			GroupFieldAdd( f, "group", (UINT8)SquadMovementGroups[s], 2 );
		return TRUE;
	}

	static BOOLEAN SquadsShape( const UINT8 *pData, UINT32 uiLength, GROUP_FIELDS &f )
	{
		f.clear();
		GROUP_FIELDS count;
		GroupFieldAdd( count, "members", 0, 2 );
		if ( !ReadPrefix( count, pData, uiLength ) )
			return FALSE;
		UINT32 uiMembers = (UINT16)count[0].iValue;
		if ( uiMembers > NUMBER_OF_SQUADS * NUMBER_OF_SOLDIERS_PER_SQUAD )
			return FALSE;
		SquadsTemplate( uiMembers, f );
		return TRUE;
	}

	// As the save loader (LoadSquadInfoFromSavedGameFile, Squads.cpp:1212): every slot from the ids, then the group ids.
	static void SquadsWrite( const KEY &/*key*/, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		FIELD_CURSOR c( f );
		UINT32 uiMembers = (UINT16)c.Next();
		for ( UINT32 s = 0; s < NUMBER_OF_SQUADS; s++ )
		{
			for ( UINT32 i = 0; i < NUMBER_OF_SOLDIERS_PER_SQUAD; i++ )
				Squad[s][i] = NULL;
		}
		for ( UINT32 m = 0; m < uiMembers; m++ )
		{
			UINT32 uiSquad = (UINT8)c.Next(), uiSlot = (UINT8)c.Next(), uiSoldier = (UINT16)c.Next();
			if ( uiSquad >= NUMBER_OF_SQUADS || uiSlot >= NUMBER_OF_SOLDIERS_PER_SQUAD || uiSoldier >= TOTAL_SOLDIERS )
			{
				Log( "client: squads: member %u/%u soldier %u out of range: left out", uiSquad, uiSlot, uiSoldier );
				continue;
			}
			Squad[ uiSquad ][ uiSlot ] = MercPtrs[ uiSoldier ];
		}
		for ( UINT32 s = 0; s < NUMBER_OF_SQUADS; s++ )
			SquadMovementGroups[s] = (INT8)(UINT8)c.Next();
		fTeamPanelDirty = TRUE;
		fCharacterInfoPanelDirty = TRUE;
		fMapPanelDirty = TRUE;
	}

	// Strategic paths (PathSt lists, Tactical/Soldier Control.h:311): each player soldier's pMercPath and each valid
	// vehicle's (Tactical/Vehicles.h VEHICLETYPE). The list is kept at its head by the engine (MoveToBeginningOfPathList
	// after every change, Map Screen Interface Map.cpp:1949-1955); uiEta is set only when a node is made (Strategic
	// Pathing.cpp:498, 627, 651; copied at 1350).
	static PathStPtr *PathSlot( const KEY &key )
	{
		if ( key.first >= PATH_VEHICLE_KEY )
		{
			UINT32 uiVehicle = key.first - PATH_VEHICLE_KEY;
			if ( pVehicleList == NULL || uiVehicle >= ubNumberOfVehicles || !pVehicleList[ uiVehicle ].fValid )
				return NULL;
			if ( (INT32)uiVehicle == iHelicopterVehicleId && HeliPathHeld() != NULL )
				return HeliPathHeld();
			return &pVehicleList[ uiVehicle ].pMercPath;
		}
		SOLDIERTYPE *p = TeamMerc( key );
		return p != NULL ? &p->pMercPath : NULL;
	}

	static void PathKeys( std::vector<KEY> &keys )
	{
		MercKeys( keys );
		for ( UINT32 v = 0; pVehicleList != NULL && v < ubNumberOfVehicles; v++ )
		{
			if ( pVehicleList[v].fValid )
				keys.push_back( KEY( PATH_VEHICLE_KEY + v, 0 ) );
		}
	}

	static void PathTemplate( UINT32 uiNodes, GROUP_FIELDS &f )
	{
		GroupFieldAdd( f, "nodes", (INT32)uiNodes, 2 );
		for ( UINT32 i = 0; i < uiNodes; i++ )
		{
			GroupFieldAdd( f, "sector", 0, 2 );
			GroupFieldAdd( f, "eta", 0, 4 );
			GroupFieldAdd( f, "speed", 0, 1 );
		}
	}

	static void PathFields( PathStPtr pHead, GROUP_FIELDS &f );
	static BOOLEAN PathRead( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		PathStPtr *ppPath = PathSlot( key );
		if ( ppPath == NULL )
			return FALSE;
		PathStPtr pHead = *ppPath;
		while ( pHead != NULL && pHead->pPrev != NULL )		// the head, without moving the engine's pointer
			pHead = pHead->pPrev;
		PathFields( pHead, f );
		return TRUE;
	}

	static void PathFields( PathStPtr pHead, GROUP_FIELDS &f )
	{
		UINT32 uiNodes = 0;
		for ( PathStPtr pNode = pHead; pNode != NULL; pNode = pNode->pNext )
			uiNodes++;
		GroupFieldAdd( f, "nodes", (INT32)uiNodes, 2 );
		for ( PathStPtr pNode = pHead; pNode != NULL; pNode = pNode->pNext )
		{
			GroupFieldAdd( f, "sector", (INT32)pNode->uiSectorId, 2 );
			GroupFieldAdd( f, "eta", (INT32)pNode->uiEta, 4 );
			GroupFieldAdd( f, "speed", pNode->fSpeed, 1 );
		}
	}

	static BOOLEAN PathShape( const UINT8 *pData, UINT32 uiLength, GROUP_FIELDS &f )
	{
		f.clear();
		GROUP_FIELDS count;
		GroupFieldAdd( count, "nodes", 0, 2 );
		if ( !ReadPrefix( count, pData, uiLength ) )
			return FALSE;
		UINT32 uiNodes = (UINT16)count[0].iValue;
		if ( uiNodes > MAX_PATH_NODES )
			return FALSE;
		PathTemplate( uiNodes, f );
		return TRUE;
	}

	// The old list freed with ClearStrategicPathList( head, -1 ) (Strategic Pathing.cpp:854: -1 leaves the group's
	// waypoints alone; those come with the group kind), the host's nodes built in order.
	static void PathBuild( PathStPtr *ppPath, FIELD_CURSOR &c );
	static void PathWrite( const KEY &key, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		PathStPtr *ppPath = PathSlot( key );
		if ( ppPath == NULL )
			return;
		FIELD_CURSOR	c( f );
		PathBuild( ppPath, c );
		if ( key.first < PATH_VEHICLE_KEY )
			MapCmdsClientPathApplied( (UINT16)key.first );		// the host's path while this player plots
	}

	static void PathBuild( PathStPtr *ppPath, FIELD_CURSOR &c )
	{
		*ppPath = ClearStrategicPathList( MoveToBeginningOfPathList( *ppPath ), -1 );
		UINT32			uiNodes = (UINT16)c.Next();
		PathStPtr		pLast = NULL;
		for ( UINT32 i = 0; i < uiNodes; i++ )
		{
			PathStPtr pNode = (PathStPtr)MemAlloc( sizeof(PathSt) );
			memset( pNode, 0, sizeof(PathSt) );
			pNode->uiSectorId = (UINT16)c.Next();
			pNode->uiEta = (UINT32)c.Next();
			pNode->fSpeed = (BOOLEAN)c.Next();
			pNode->pPrev = pLast;
			pNode->pNext = NULL;
			if ( pLast == NULL )
				*ppPath = pNode;
			else
				pLast->pNext = pNode;
			pLast = pNode;
		}
		fMapPanelDirty = TRUE;
		fTeamPanelDirty = TRUE;
	}

	// The militia groups' routes: gMilitiaPath, key: the slot. A slot whose group is gone, or is no militia group any more, is empty
	// (the engine leaves both the old id and the old path in it). While this client draws a route, the host's path is kept aside
	// (MilitiaPathOfSlot).
	static void MilPathKeys( std::vector<KEY> &keys )
	{
		for ( UINT32 i = 0; i < MILITIA_PATROLS_MAX; i++ )
			keys.push_back( KEY( i, 0 ) );
	}

	static BOOLEAN MilPathRead( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		if ( key.first >= MILITIA_PATROLS_MAX )
			return FALSE;
		INT16 sGroup = gMilitiaPath[ key.first ].sGroupid;
		GROUP *pGroup = sGroup > 0 && sGroup <= 255 ? GetGroup( (UINT8)sGroup ) : NULL;
		BOOLEAN fUsed = pGroup != NULL && pGroup->usGroupTeam == MILITIA_TEAM;
		GroupFieldAdd( f, "group", fUsed ? sGroup : -1, 2 );
		PathFields( fUsed ? MoveToBeginningOfPathList( *MilitiaPathOfSlot( (INT32)key.first ) ) : NULL, f );
		return TRUE;
	}

	static BOOLEAN MilPathShape( const UINT8 *pData, UINT32 uiLength, GROUP_FIELDS &f )
	{
		f.clear();
		GROUP_FIELDS count;
		GroupFieldAdd( count, "group", 0, 2 );
		GroupFieldAdd( count, "nodes", 0, 2 );
		if ( !ReadPrefix( count, pData, uiLength ) )
			return FALSE;
		UINT32 uiNodes = (UINT16)count[1].iValue;
		if ( uiNodes > MAX_PATH_NODES )
			return FALSE;
		GroupFieldAdd( f, "group", 0, 2 );
		PathTemplate( uiNodes, f );
		return TRUE;
	}

	static void MilPathWrite( const KEY &key, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		if ( key.first >= MILITIA_PATROLS_MAX )
			return;
		FIELD_CURSOR c( f );
		gMilitiaPath[ key.first ].sGroupid = (INT16)c.Next();
		PathBuild( MilitiaPathOfSlot( (INT32)key.first ), c );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the laptop. One shared laptop state: what the
	// savegame keeps (email read flags, bookmarks) is the host's and mirrored; only UI state that is not saved (page,
	// scroll, the open email) stays local.

	static INT32 FloatBits( FLOAT f )
	{
		INT32 i = 0;
		memcpy( &i, &f, sizeof(i) );
		return i;
	}

	static FLOAT BitsFloat( INT32 i )
	{
		FLOAT f = 0;
		memcpy( &f, &i, sizeof(f) );
		return f;
	}

	// The non-UI fields of LaptopSaveInfo (Laptop/LaptopSave.h) the pages and the hiring read: M.E.R.C. account, site
	// flags, IMP, the last hired merc's arrival time, militia pools (floats as their bits), the bookmarks (shared).
	// Left out: page numbers, visited flags, Speck's said-quote flags (the client's own UI writes them), the last hired
	// merc's id (sLastHiredMerc.iIdOfMerc: every laptop entry resets it, laptop.cpp:5008 -> EnterInitAimMembers,
	// AimMembers.cpp:742, for the "just hired" popup of that visit; before, the client's entry reset it, the
	// check differed twice), Bobby Ray stock (bobbyr kind; its two list lengths are here), orders (shipment kind),
	// insurance payouts (not mirrored: the host's death events), the departed lists (personnel kind). "newmercs" is
	// cleared by a visit to the M.E.R.C. site on either side: sent, not compared.
	// the host left the new-game laptop (its first exit: laptop.cpp LeaveLapTopScreen runs
	// InitNewGame( FALSE ), whose second call only sets gubScreenCount = 2, Strategic/Game Init.cpp; UB sets
	// gfProcessCustomMaps). A client does the same without a load and leaves its laptop for the map screen; its own
	// exit skips InitNewGame (ClientSkipsHostLogicAt) and goes the normal way once gfNewGameLaptop is cleared.
	static void ClientCampaignStarted()
	{
		gubScreenCount = 2;
#ifdef JA2UB
		gfProcessCustomMaps = TRUE;
#endif
		Log( "client: the host started the campaign (left the new-game laptop)%s", guiCurrentScreen == LAPTOP_SCREEN ? ", leaving my laptop" : "" );
		ShowStatus( "The host started the game." );
		StrategicPulledIn( "the campaign's start" );		// the start takes everyone in
		if ( guiCurrentScreen == LAPTOP_SCREEN )
			fExitingLaptopFlag = TRUE;
	}

	static BOOLEAN LaptopRead( const KEY &/*key*/, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		LaptopSaveInfoStruct &l = LaptopSaveInfo;
		GroupFieldAdd( f, "mercaccount", l.gubPlayersMercAccountStatus, 2 );
		GroupFieldAdd( f, "mercaccountno", (INT32)l.guiPlayersMercAccountNumber, 4 );
		GroupFieldAdd( f, "lastmercindex", l.gubLastMercIndex, 2 );
		GroupFieldAdd( f, "bobbyr", l.fBobbyRSiteCanBeAccessed, 1 );
		GroupFieldAdd( f, "newmercs", l.fNewMercsAvailableAtMercSite, 1, GROUP_FIELD_NOCHECK );
		GroupFieldAdd( f, "mercdown", l.fMercSiteHasGoneDownYet, 1 );
		GroupFieldAdd( f, "imp", l.fIMPCompletedFlag, 1 );
		GroupFieldAdd( f, "impwarned", l.fSentImpWarningAlready, 1 );
		GroupFieldAdd( f, "impindex", l.iIMPIndex, 4 );
		GroupFieldAdd( f, "lasthiredtime", (INT32)l.sLastHiredMerc.uiArrivalTime, 4 );
		GroupFieldAdd( f, "mercpaydays", (INT32)l.guiNumberOfMercPaymentsInDays, 4 );
		GroupFieldAdd( f, "speckpaid", (INT32)l.uiTotalMoneyPaidToSpeck, 4 );
		GroupFieldAdd( f, "lastmercavail", l.ubLastMercAvailableId, 2 );
		GroupFieldAdd( f, "flowers", (INT32)l.uiFlowerOrderNumber, 4 );
		GroupFieldAdd( f, "volunteers", FloatBits( l.dMilitiaVolunteerPool ), 4 );
		GroupFieldAdd( f, "guns", FloatBits( l.dMilitiaGunPool ), 4 );
		GroupFieldAdd( f, "armour", FloatBits( l.dMilitiaArmourPool ), 4 );
		GroupFieldAdd( f, "misc", FloatBits( l.dMilitiaMiscPool ), 4 );
		GroupFieldAdd( f, "intel", FloatBits( l.dIntelPool ), 4 );
		for ( UINT32 i = 0; i < MAX_BOOKMARKS; i++ )
			GroupFieldAdd( f, "bookmark", l.iBookMarkList[i], 4 );
		GroupFieldAdd( f, "brnewlen", l.usInventoryListLength[ BOBBY_RAY_NEW ], 2 );
		GroupFieldAdd( f, "brusedlen", l.usInventoryListLength[ BOBBY_RAY_USED ], 2 );
		GroupFieldAdd( f, "newgame", l.gfNewGameLaptop, 1 );		// its end is the joint start
		// Not in LaptopSaveInfo, but its company: set only by HireMerc (Merc Hiring.cpp:405) on the host. A client that
		// joined before the first hire has FALSE from the sync save and gets its mercs by MERC_NEW, so its
		// AllowedToTimeCompress stayed FALSE and held the time (base JA2 run).
		GroupFieldAdd( f, "hired", gfAtLeastOneMercWasHired, 1 );
		return TRUE;
	}

	static void LaptopWrite( const KEY &/*key*/, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		LaptopSaveInfoStruct &l = LaptopSaveInfo;
		FIELD_CURSOR c( f );
		l.gubPlayersMercAccountStatus = (UINT8)c.Next();
		l.guiPlayersMercAccountNumber = (UINT32)c.Next();
		l.gubLastMercIndex = (UINT8)c.Next();
		l.fBobbyRSiteCanBeAccessed = (BOOLEAN)c.Next();
		l.fNewMercsAvailableAtMercSite = (BOOLEAN)c.Next();
		l.fMercSiteHasGoneDownYet = (BOOLEAN)c.Next();
		l.fIMPCompletedFlag = (BOOLEAN)c.Next();
		l.fSentImpWarningAlready = (BOOLEAN)c.Next();
		l.iIMPIndex = c.Next();
		l.sLastHiredMerc.uiArrivalTime = (UINT32)c.Next();
		l.guiNumberOfMercPaymentsInDays = (UINT32)c.Next();
		l.uiTotalMoneyPaidToSpeck = (UINT32)c.Next();
		l.ubLastMercAvailableId = (UINT8)c.Next();
		l.uiFlowerOrderNumber = (UINT32)c.Next();
		l.dMilitiaVolunteerPool = BitsFloat( c.Next() );
		l.dMilitiaGunPool = BitsFloat( c.Next() );
		l.dMilitiaArmourPool = BitsFloat( c.Next() );
		l.dMilitiaMiscPool = BitsFloat( c.Next() );
		FLOAT dIntel = BitsFloat( c.Next() );
		if ( l.dIntelPool != dIntel )		// both pages show it
		{
			l.dIntelPool = dIntel;
			IntelmarketStateChanged();
			RebelCommand::StateChanged();
		}
		for ( UINT32 i = 0; i < MAX_BOOKMARKS; i++ )
			l.iBookMarkList[i] = c.Next();
		l.usInventoryListLength[ BOBBY_RAY_NEW ] = (UINT16)c.Next();
		l.usInventoryListLength[ BOBBY_RAY_USED ] = (UINT16)c.Next();
		BOOLEAN fNewGame = (BOOLEAN)c.Next();
		if ( l.gfNewGameLaptop && !fNewGame && IsClient() )
			ClientCampaignStarted();
		l.gfNewGameLaptop = fNewGame;
		gfAtLeastOneMercWasHired = (BOOLEAN)c.Next();
	}

	// The merc profiles the laptop sites show and hire (A.I.M., M.E.R.C., IMP): status, availability, contract and
	// prices, the hire refusal reasons (morale hangover, hate times, learn-to counts). Not the profile's gear (each
	// side's kit choice writes it; a hire order carries the kit) nor the stats.
	static void ProfileKeys( std::vector<KEY> &keys )
	{
		for ( UINT32 i = 0; i < NUM_PROFILES; i++ )
		{
			UINT8 ubType = gMercProfiles[i].Type;
			if ( ubType == PROFILETYPE_AIM || ubType == PROFILETYPE_MERC || ubType == PROFILETYPE_IMP )
				keys.push_back( KEY( i, 0 ) );
		}
	}

	// The stat changes the personnel page shows.
	static std::vector<INT8 *> ProfileDeltas( MERCPROFILESTRUCT &m )
	{
		INT8 *ap[] = { &m.bExpLevelDelta, &m.bLifeDelta, &m.bAgilityDelta, &m.bDexterityDelta, &m.bWisdomDelta, &m.bMarksmanshipDelta,
			&m.bMedicalDelta, &m.bMechanicDelta, &m.bExplosivesDelta, &m.bStrengthDelta, &m.bLeadershipDelta };
		return std::vector<INT8 *>( ap, ap + sizeof(ap) / sizeof(ap[0]) );
	}

	static BOOLEAN ProfileRead( const KEY &key, GROUP_FIELDS &f, std::vector<UINT8> &/*bytes*/ )
	{
		if ( key.first >= NUM_PROFILES )
			return FALSE;
		MERCPROFILESTRUCT &m = gMercProfiles[ key.first ];
		GroupFieldAdd( f, "status", m.bMercStatus, 1 );
		GroupFieldAdd( f, "available", (INT32)m.uiDayBecomesAvailable, 4 );
		GroupFieldAdd( f, "mercdays", m.iMercMercContractLength, 4 );
		GroupFieldAdd( f, "misc", m.ubMiscFlags, 2 );
		GroupFieldAdd( f, "misc2", m.ubMiscFlags2, 2 );
		GroupFieldAdd( f, "misc3", m.ubMiscFlags3, 2 );
		GroupFieldAdd( f, "salary", m.sSalary, 2 );
		GroupFieldAdd( f, "weekly", (INT32)m.uiWeeklySalary, 4 );
		GroupFieldAdd( f, "biweekly", (INT32)m.uiBiWeeklySalary, 4 );
		GroupFieldAdd( f, "deposit", m.bMedicalDeposit, 1 );
		GroupFieldAdd( f, "depositamount", m.sMedicalDepositAmount, 2 );
		GroupFieldAdd( f, "hangover", m.ubDaysOfMoraleHangover, 2 );
		GroupFieldAdd( f, "explevel", m.bExpLevel, 1 );
		for ( UINT32 i = 0; i < 5; i++ )
			GroupFieldAdd( f, "hatedtime", m.bHatedTime[i], 1 );
		GroupFieldAdd( f, "learnlike", m.bLearnToLikeCount, 1 );
		GroupFieldAdd( f, "learnhate", m.bLearnToHateCount, 1 );
		GroupFieldAdd( f, "snitchexposed", m.ubSnitchExposedCooldown, 2 );
		std::vector<INT8 *> deltas = ProfileDeltas( m );
		for ( size_t i = 0; i < deltas.size(); i++ )
			GroupFieldAdd( f, "delta", *deltas[i], 1 );
		// A mini event teaches a trait (MiniEvents.cpp l_AddSkill): four to a field.
		for ( size_t i = 0; i < sizeof(m.bSkillTraits); i += 4 )
		{
			INT32 iFour = 0;
			memcpy( &iFour, &m.bSkillTraits[i], min( (size_t)4, sizeof(m.bSkillTraits) - i ) );
			GroupFieldAdd( f, "traits", iFour, 4 );
		}
		return TRUE;
	}

	static void ProfileWrite( const KEY &key, const GROUP_FIELDS &f, const UINT8 * /*pBytes*/, UINT32 /*uiLength*/ )
	{
		if ( key.first >= NUM_PROFILES )
			return;
		MERCPROFILESTRUCT &m = gMercProfiles[ key.first ];
		FIELD_CURSOR c( f );
		m.bMercStatus = (INT8)c.Next();
		m.uiDayBecomesAvailable = (UINT32)c.Next();
		m.iMercMercContractLength = c.Next();
		m.ubMiscFlags = (UINT8)c.Next();
		m.ubMiscFlags2 = (UINT8)c.Next();
		m.ubMiscFlags3 = (UINT8)c.Next();
		m.sSalary = (INT16)c.Next();
		m.uiWeeklySalary = (UINT32)c.Next();
		m.uiBiWeeklySalary = (UINT32)c.Next();
		m.bMedicalDeposit = (INT8)c.Next();
		m.sMedicalDepositAmount = (UINT16)c.Next();
		m.ubDaysOfMoraleHangover = (UINT8)c.Next();
		m.bExpLevel = (INT8)c.Next();
		for ( UINT32 i = 0; i < 5; i++ )
			m.bHatedTime[i] = (INT8)c.Next();
		m.bLearnToLikeCount = (INT8)c.Next();
		m.bLearnToHateCount = (INT8)c.Next();
		m.ubSnitchExposedCooldown = (UINT8)c.Next();
		std::vector<INT8 *> deltas = ProfileDeltas( m );
		for ( size_t i = 0; i < deltas.size(); i++ )
			*deltas[i] = (INT8)c.Next();
		for ( size_t i = 0; i < sizeof(m.bSkillTraits); i += 4 )
		{
			INT32 iFour = c.Next();
			memcpy( &m.bSkillTraits[i], &iFour, min( (size_t)4, sizeof(m.bSkillTraits) - i ) );
		}
	}

	// The personnel page's departed lists (dead, left, other): HireMerc takes a merc off them
	// (RemoveNewlyHiredMercFromPersonnelDepartedList).
	static BOOLEAN PersonnelRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		const LaptopSaveInfoStruct &l = LaptopSaveInfo;
		bytes.resize( sizeof(l.ubDeadCharactersList) + sizeof(l.ubLeftCharactersList) + sizeof(l.ubOtherCharactersList) );
		memcpy( &bytes[0], l.ubDeadCharactersList, sizeof(l.ubDeadCharactersList) );
		memcpy( &bytes[ sizeof(l.ubDeadCharactersList) ], l.ubLeftCharactersList, sizeof(l.ubLeftCharactersList) );
		memcpy( &bytes[ sizeof(l.ubDeadCharactersList) + sizeof(l.ubLeftCharactersList) ], l.ubOtherCharactersList, sizeof(l.ubOtherCharactersList) );
		return TRUE;
	}

	static void PersonnelWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		LaptopSaveInfoStruct &l = LaptopSaveInfo;
		memcpy( l.ubDeadCharactersList, pBytes, sizeof(l.ubDeadCharactersList) );
		memcpy( l.ubLeftCharactersList, pBytes + sizeof(l.ubDeadCharactersList), sizeof(l.ubLeftCharactersList) );
		memcpy( l.ubOtherCharactersList, pBytes + sizeof(l.ubDeadCharactersList) + sizeof(l.ubLeftCharactersList), sizeof(l.ubOtherCharactersList) );
	}

	// Emails (key: the email id), the fields the savegame keeps (SaveEmailToSavedGame), the read flag included (shared); fNew is the list's "new" mark (UI). Packed by hand: no padding bytes in the hash.
	#pragma pack( push, 1 )
	struct EMAIL_WIRE
	{
		UINT16	usOffset, usLength;
		UINT8	ubSender, fRead, ubVersion;
		UINT32	uiDate;
		INT32	iFirstData;
		UINT32	uiSecondData;
		INT32	iThirdData, iFourthData;
		UINT32	uiFifthData, uiSixData;
		INT32	iCurrentIMPPosition;
		INT16	iShipmentDestination;
		UINT32	uiEmailType;
		UINT16	usSubjectChars, usBodyChars;
	};
	#pragma pack( pop )
	#define MAX_EMAIL_BODY_CHARS	0x8000

	static void EmailKeys( std::vector<KEY> &keys )
	{
		for ( EmailPtr p = pEmailList; p != NULL; p = p->Next )
			keys.push_back( KEY( (UINT32)p->iId, 0 ) );
		std::sort( keys.begin(), keys.end() );
	}

	static BOOLEAN EmailRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		EmailPtr p = GetEmailMessage( (INT32)key.first );
		if ( p == NULL )
			return FALSE;
		EMAIL_WIRE w;
		memset( &w, 0, sizeof(w) );
		w.usOffset = p->usOffset;
		w.usLength = p->usLength;
		w.ubSender = p->ubSender;
		w.fRead = p->fRead ? 1 : 0;
		w.ubVersion = p->EmailVersion;
		w.uiDate = p->iDate;
		w.iFirstData = p->iFirstData;
		w.uiSecondData = p->uiSecondData;
		w.iThirdData = p->iThirdData;
		w.iFourthData = p->iFourthData;
		w.uiFifthData = p->uiFifthData;
		w.uiSixData = p->uiSixData;
		w.iCurrentIMPPosition = p->iCurrentIMPPosition;
		w.iShipmentDestination = p->iCurrentShipmentDestinationID;
		w.uiEmailType = p->EmailType;
		w.usSubjectChars = p->pSubject != NULL ? (UINT16)wcsnlen( p->pSubject, EMAIL_SUBJECT_LENGTH - 1 ) : 0;
		w.usBodyChars = p->pOrderBody != NULL ? (UINT16)wcsnlen( p->pOrderBody, MAX_EMAIL_BODY_CHARS - 1 ) : 0;
		bytes.resize( sizeof(w) + 2 * ( w.usSubjectChars + w.usBodyChars ) );
		memcpy( &bytes[0], &w, sizeof(w) );
		for ( UINT32 i = 0; i < w.usSubjectChars; i++ )
		{
			UINT16 ch = (UINT16)p->pSubject[i];
			memcpy( &bytes[ sizeof(w) + 2 * i ], &ch, 2 );
		}
		for ( UINT32 i = 0; i < w.usBodyChars; i++ )
		{
			UINT16 ch = (UINT16)p->pOrderBody[i];
			memcpy( &bytes[ sizeof(w) + 2 * ( w.usSubjectChars + i ) ], &ch, 2 );
		}
		return TRUE;
	}

	// Client: the host's email; a new one goes at the end of the list as AddEmailMessage puts it (new mail flag, pages),
	// with the host's id (AddEmailMessage would take the highest id + 1: the same while the lists match).
	static void EmailWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		EMAIL_WIRE w;
		if ( uiLength < sizeof(w) || key.first >= EMAIL_VAL )
			return;
		memcpy( &w, pBytes, sizeof(w) );
		if ( uiLength != sizeof(w) + 2 * ( (UINT32)w.usSubjectChars + w.usBodyChars ) || w.usSubjectChars >= EMAIL_SUBJECT_LENGTH )
		{
			Log( "client: email %u: %u bytes do not fit", key.first, uiLength );
			return;
		}
		EmailPtr p = GetEmailMessage( (INT32)key.first );
		BOOLEAN fNew = p == NULL;
		if ( fNew )
		{
			p = (EmailPtr)MemAlloc( sizeof(Email) );
			memset( p, 0, sizeof(Email) );
			p->pSubject = (STR16)MemAlloc( EMAIL_SUBJECT_LENGTH * sizeof(CHAR16) );
			p->iId = (INT32)key.first;
			EmailPtr pLast = pEmailList;
			while ( pLast != NULL && pLast->Next != NULL )
				pLast = pLast->Next;
			if ( pLast == NULL )
				pEmailList = p;
			else
			{
				pLast->Next = p;
				p->Prev = pLast;
			}
			p->fNew = TRUE;
		}
		memset( p->pSubject, 0, EMAIL_SUBJECT_LENGTH * sizeof(CHAR16) );
		for ( UINT32 i = 0; i < w.usSubjectChars; i++ )
		{
			UINT16 ch;
			memcpy( &ch, pBytes + sizeof(w) + 2 * i, 2 );
			p->pSubject[i] = (CHAR16)ch;
		}
		if ( p->pOrderBody != NULL )
		{
			MemFree( p->pOrderBody );
			p->pOrderBody = NULL;
			p->uiOrderBodyLen = 0;
		}
		if ( w.usBodyChars > 0 )
		{
			p->pOrderBody = (STR16)MemAlloc( ( w.usBodyChars + 1 ) * sizeof(CHAR16) );
			for ( UINT32 i = 0; i < w.usBodyChars; i++ )
			{
				UINT16 ch;
				memcpy( &ch, pBytes + sizeof(w) + 2 * ( w.usSubjectChars + i ), 2 );
				p->pOrderBody[i] = (CHAR16)ch;
			}
			p->pOrderBody[ w.usBodyChars ] = 0;
			p->uiOrderBodyLen = w.usBodyChars;
		}
		p->usOffset = w.usOffset;
		p->usLength = w.usLength;
		p->ubSender = w.ubSender;
		p->fRead = w.fRead ? TRUE : FALSE;
		p->EmailVersion = w.ubVersion;
		p->iDate = w.uiDate;
		p->iFirstData = w.iFirstData;
		p->uiSecondData = w.uiSecondData;
		p->iThirdData = w.iThirdData;
		p->iFourthData = w.iFourthData;
		p->uiFifthData = w.uiFifthData;
		p->uiSixData = w.uiSixData;
		p->iCurrentIMPPosition = w.iCurrentIMPPosition;
		p->iCurrentShipmentDestinationID = w.iShipmentDestination;
		p->EmailType = w.uiEmailType;
		gEmailT[ key.first ].EmailVersion = w.ubVersion;
		gEmailT[ key.first ].EmailType = w.uiEmailType;
		if ( fNew )
		{
			fNewMailFlag = TRUE;
			AddMessageToPages( p->iId );
			Log( "client: email %u made (the host's; sender %u, offset %u)", key.first, w.ubSender, w.usOffset );
		}
		fReDrawNewMailFlag = TRUE;
	}

	static void EmailRemove( const KEY &key )
	{
		RemoveEmailMessage( (INT32)key.first );
	}

	// The finances and history logs: files in TEMP the laptop pages read (the host's whole file when it changes).
	static const char *LogFile( UINT32 uiKey )
	{
		return uiKey == 0 ? FINANCES_DATA_FILE : HISTORY_DATA_FILE;
	}

	static void LogKeys( std::vector<KEY> &keys )
	{
		keys.push_back( KEY( 0, 0 ) );
		keys.push_back( KEY( 1, 0 ) );
	}

	static BOOLEAN LogRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		bytes.clear();
		if ( key.first > 1 || !FileExists( (STR)LogFile( key.first ) ) )
			return key.first <= 1;
		HWFILE hFile = FileOpen( (STR)LogFile( key.first ), FILE_ACCESS_READ | FILE_OPEN_EXISTING, FALSE );
		if ( !hFile )
			return TRUE;
		UINT32 uiRead = 0;
		bytes.resize( FileGetSize( hFile ) );
		if ( !bytes.empty() && ( !FileRead( hFile, bytes.data(), (UINT32)bytes.size(), &uiRead ) || uiRead != bytes.size() ) )
			bytes.clear();
		FileClose( hFile );
		return TRUE;
	}

	static void LogWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		if ( key.first > 1 )
			return;
		const char *pName = LogFile( key.first );
		if ( FileExists( (STR)pName ) && !FileDelete( (STR)pName ) )
		{
			Log( "client: %s could not be replaced", pName );
			return;
		}
		HWFILE hFile = FileOpen( (STR)pName, FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE );
		UINT32 uiWritten = 0;
		if ( !hFile || ( uiLength > 0 && ( !FileWrite( hFile, pBytes, uiLength, &uiWritten ) || uiWritten != uiLength ) ) )
			Log( "client: %s could not be written", pName );
		if ( hFile )
			FileClose( hFile );
	}

	// Bobby Ray's stock, LaptopSaveInfo.BobbyRayInventory and BobbyRayUsedInventory (MAXITEMS STORE_INVENTORY each,
	// the list order fixed by InitBobbyRayNew/UsedInventory). Key: list * BOBBYR_CHUNKS + chunk of BOBBYR_CHUNK entries,
	// so an order sends only its chunk. Payload per entry: item, on hand, on order, quality, previously eligible (6 bytes;
	// not the struct: its filler and padding byte are not set by every writer). Who changes it: the host's orders (now
	// at once, CoopSites.cpp), the daily update (DailyUpdateOfBobbyRaysNew/UsedInventory: other customers, reorders;
	// Game Event Hook.cpp:193-194), arrivals (AddFreshBobbyRayInventory by EVENT_UPDATE_BOBBY_RAY_INVENTORY), the
	// eligibility flag (ItemTransactionOccurs, ArmsDealerInvInit.cpp:1179-1184), a new game (InitBobbyRayInventory). A
	// client's own UI does not write it: its only writer there, RemovePurchasedItemsFromBobbyRayInventory, runs after a
	// purchase of this side (gfRemoveItemsFromStock is set only by PurchaseBobbyOrder, which a client's hook leaves
	// early; the confirm region it is also called from is enabled only there).
	#define BOBBYR_CHUNK		1024
	#define BOBBYR_CHUNKS		( ( MAXITEMS + BOBBYR_CHUNK - 1 ) / BOBBYR_CHUNK )
	#define BOBBYR_ENTRY		6

	static STORE_INVENTORY *BobbyRList( UINT32 uiList )
	{
		return uiList == 0 ? LaptopSaveInfo.BobbyRayInventory : LaptopSaveInfo.BobbyRayUsedInventory;
	}

	static void BobbyRKeys( std::vector<KEY> &keys )
	{
		for ( UINT32 i = 0; i < 2 * BOBBYR_CHUNKS; i++ )
			keys.push_back( KEY( i, 0 ) );
	}

	static BOOLEAN BobbyRRange( const KEY &key, STORE_INVENTORY *&pFirst, UINT32 &uiCount )
	{
		if ( key.first >= 2 * BOBBYR_CHUNKS )
			return FALSE;
		UINT32 uiStart = ( key.first % BOBBYR_CHUNKS ) * BOBBYR_CHUNK;
		pFirst = BobbyRList( key.first / BOBBYR_CHUNKS ) + uiStart;
		uiCount = (UINT32)MAXITEMS - uiStart < BOBBYR_CHUNK ? (UINT32)MAXITEMS - uiStart : BOBBYR_CHUNK;
		return TRUE;
	}

	static BOOLEAN BobbyRRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		STORE_INVENTORY	*p = NULL;
		UINT32			uiCount = 0;
		if ( !BobbyRRange( key, p, uiCount ) )
			return FALSE;
		bytes.resize( uiCount * BOBBYR_ENTRY );
		UINT8 *b = bytes.data();
		for ( UINT32 i = 0; i < uiCount; i++, b += BOBBYR_ENTRY )
		{
			b[0] = (UINT8)( p[i].usItemIndex & 0xFF );
			b[1] = (UINT8)( p[i].usItemIndex >> 8 );
			b[2] = p[i].ubQtyOnHand;
			b[3] = p[i].ubQtyOnOrder;
			b[4] = p[i].ubItemQuality;
			b[5] = p[i].fPreviouslyEligible;
		}
		return TRUE;
	}

	static void BobbyRWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		STORE_INVENTORY	*p = NULL;
		UINT32			uiCount = 0;
		if ( !BobbyRRange( key, p, uiCount ) || uiLength != uiCount * BOBBYR_ENTRY )
			return;
		for ( UINT32 i = 0; i < uiCount; i++, pBytes += BOBBYR_ENTRY )
		{
			p[i].usItemIndex = (UINT16)( pBytes[0] | ( pBytes[1] << 8 ) );
			p[i].ubQtyOnHand = pBytes[2];
			p[i].ubQtyOnOrder = pBytes[3];
			p[i].ubItemQuality = pBytes[4];
			p[i].fPreviouslyEligible = pBytes[5];
		}
	}

	// the postal service's shipments (Bobby Ray's orders on their way; the shipments page lists them), one entity
	// in the savegame's format (CPostalService::SaveShipmentListToSaveGameFile: header, then per shipment its data and
	// packages), applied with the savegame's loader (LoadShipmentListFromSaveGame clears the list first). The client's
	// shipments page keeps pointers into the list (gShipmentTable, built by EnterBobbyR): rebuilt after each apply. The
	// old order list (gpNewBobbyrShipments, NewWayOfSavingBobbyRMailOrdersToSaveGameFile) is not written by the new
	// order path (PurchaseBobbyOrder -> AddNewBobbyRShipment, UINT16 overload): not mirrored. A client's UI does not
	// write the list (deliveries are the host's events).
	static BOOLEAN ShipmentRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		RefToShipmentList list = gPostalService.LookupShipmentList();
		ShipmentListSaveFileDataHeaderStruct sls;
		memset( &sls, 0, sizeof(sls) );
		sls.uiNumberOfShipments = (UINT32)list.size();
		sls.uiPackageDataSize = sizeof(ShipmentPackageStruct);
		sls.uiShipmentDataSize = sizeof(ShipmentSaveFileDataStruct);
		bytes.assign( (const UINT8 *)&sls, (const UINT8 *)&sls + sizeof(sls) );
		for ( ShipmentListIterator sli = list.begin(); sli != list.end(); ++sli )
		{
			ShipmentSaveFileDataStruct sfs;
			memset( &sfs, 0, sizeof(sfs) );
			sfs.ShipmentStatus			= SHIPMENT(sli).ShipmentStatus;
			sfs.sReceiverID				= SHIPMENT(sli).sReceiverID;
			sfs.sSenderID				= SHIPMENT(sli).sSenderID;
			sfs.ubDeliveryMethodIndex	= SHIPMENT(sli).pDestinationDeliveryInfo->ubParentDeliveryMethodIndex;
			sfs.uiNumberOfPackages		= (UINT32)SHIPMENT(sli).ShipmentPackages.size();
			sfs.usDestinationID			= SHIPMENT(sli).pDestination->usID;
			sfs.usID					= SHIPMENT(sli).usID;
			sfs.uiOrderDate				= SHIPMENT(sli).uiOrderDate;
			bytes.insert( bytes.end(), (const UINT8 *)&sfs, (const UINT8 *)&sfs + sizeof(sfs) );
			for ( size_t i = 0; i < SHIPMENT(sli).ShipmentPackages.size(); i++ )
			{
				ShipmentPackageStruct sps;
				memset( &sps, 0, sizeof(sps) );
				sps.bItemQuality	= SHIPMENT(sli).ShipmentPackages[i].bItemQuality;
				sps.ubNumber		= SHIPMENT(sli).ShipmentPackages[i].ubNumber;
				sps.usItemIndex		= SHIPMENT(sli).ShipmentPackages[i].usItemIndex;
				bytes.insert( bytes.end(), (const UINT8 *)&sps, (const UINT8 *)&sps + sizeof(sps) );
			}
		}
		return TRUE;
	}

	static void ShipmentWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		// The savegame loader reads without bounds: check the whole layout first.
		ShipmentListSaveFileDataHeaderStruct sls;
		if ( uiLength < sizeof(sls) )
			return;
		memcpy( &sls, pBytes, sizeof(sls) );
		if ( sls.uiPackageDataSize != sizeof(ShipmentPackageStruct) || sls.uiShipmentDataSize != sizeof(ShipmentSaveFileDataStruct) ||
			sls.uiNumberOfShipments > MAX_SHIPMENTS )
		{
			Log( "client: shipments from the host do not fit (%u shipments, sizes %u, %u)", sls.uiNumberOfShipments, sls.uiShipmentDataSize,
				sls.uiPackageDataSize );
			return;
		}
		UINT32 uiAt = sizeof(sls);
		std::string sText;
		for ( UINT32 n = 0; n < sls.uiNumberOfShipments; n++ )
		{
			ShipmentSaveFileDataStruct sfs;
			if ( uiAt + sizeof(sfs) > uiLength )
				return;
			memcpy( &sfs, pBytes + uiAt, sizeof(sfs) );
			uiAt += sizeof(sfs);
			if ( sfs.uiNumberOfPackages > 1024 || uiAt + sfs.uiNumberOfPackages * sizeof(ShipmentPackageStruct) > uiLength )
				return;
			uiAt += sfs.uiNumberOfPackages * sizeof(ShipmentPackageStruct);
			sText += ( n ? ", " : "" ) + std::string( "id " ) + std::to_string( sfs.usID ) + " to " + std::to_string( sfs.usDestinationID ) +
				" status " + std::to_string( (INT32)sfs.ShipmentStatus ) + " (" + std::to_string( sfs.uiNumberOfPackages ) + " packages)";
		}
		if ( uiAt != uiLength )
			return;
		std::vector<CHAR8> copy( pBytes, pBytes + uiLength );
		CHAR8 *pBuffer = copy.data();
		// The loader reads through the save loader's bounds check, which uses the load buffer the globals describe
		// (sgp/BufferMan.cpp, 4-argument LoadDataFromBuffer): point them at this copy for the call (as CoopSync.cpp's
		// ReadSoldier). Without it the check used the last save's buffer and failed after the list was cleared.
		CHAR8	*pOldStart = gpLoadBufferStart;
		INT32	iOldSize = giLoadBufferSize;
		BOOLEAN	fOldFailed = gfBufferLoadFailed;
		gpLoadBufferStart = pBuffer;
		giLoadBufferSize = (INT32)copy.size();
		gfBufferLoadFailed = FALSE;
		BOOLEAN fLoaded = gPostalService.LoadShipmentListFromSaveGame( &pBuffer ) && !gfBufferLoadFailed;
		gpLoadBufferStart = pOldStart;
		giLoadBufferSize = iOldSize;
		gfBufferLoadFailed = fOldFailed;
		if ( !fLoaded )
			Log( "client: shipments from the host could not be loaded" );
		// The Bobby Ray pages' pointers into the list (EnterBobbyR's lines) and the shipments page's selection.
		gShipmentTable.clear();
		for ( ShipmentListIterator sli = gPostalService.LookupShipmentList().begin(); sli != gPostalService.LookupShipmentList().end(); ++sli )
			gShipmentTable.push_back( &SHIPMENT(sli) );
		if ( giBobbyRShipmentSelectedShipment >= (INT32)gShipmentTable.size() )
			giBobbyRShipmentSelectedShipment = -1;
		if ( fLoaded )
			Log( "client: shipments applied: %u (in the list: %u)%s%s", sls.uiNumberOfShipments, (UINT32)gShipmentTable.size(),
				sText.empty() ? "" : ": ", sText.c_str() );
	}

	// Records without the structs' padding, which differs between the sides (a load reads field by field).
	template<typename T> static void PutRaw( std::vector<UINT8> &bytes, const T &value )
	{
		const UINT8 *p = (const UINT8 *)&value;
		bytes.insert( bytes.end(), p, p + sizeof(T) );
	}

	struct RAW_READER
	{
		const UINT8	*p;
		UINT32		uiLeft;
		BOOLEAN		fOK;
		RAW_READER( const UINT8 *pBytes, UINT32 uiLength ) : p( pBytes ), uiLeft( uiLength ), fOK( TRUE ) {}
		template<typename T> void Get( T &value )
		{
			if ( uiLeft < sizeof(T) )
			{
				fOK = FALSE;
				uiLeft = 0;
				return;
			}
			memcpy( &value, p, sizeof(T) );
			p += sizeof(T);
			uiLeft -= sizeof(T);
		}
	};

	// The campaign history (gCampaignStats): the incidents, then the totals, whose count the pages use as the list's
	// bound. The incident under way (gCurrentIncident) is on no page and is the host's alone.
	static void CampaignKeys( std::vector<KEY> &keys )
	{
		for ( size_t i = 0; i < gCampaignStats.mIncidentVector.size(); i++ )
			keys.push_back( KEY( (UINT32)i, 0 ) );
		keys.push_back( KEY( CAMPAIGN_TOTALS_KEY, 0 ) );
	}

	static BOOLEAN CampaignRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		bytes.clear();
		if ( key.first == CAMPAIGN_TOTALS_KEY )
		{
			const Campaign_Stats &s = gCampaignStats;
			PutRaw( bytes, s.usKills );
			PutRaw( bytes, s.usWounds );
			PutRaw( bytes, s.usPrisoners );
			PutRaw( bytes, s.usShots );
			PutRaw( bytes, s.sMoneyEarned );
			PutRaw( bytes, s.usConsumed );
			PutRaw( bytes, s.usNumIncidents );
			PutRaw( bytes, s.usHighestID );
			return TRUE;
		}
		if ( key.first >= gCampaignStats.mIncidentVector.size() )
			return FALSE;
		const Incident_Stats &i = gCampaignStats.mIncidentVector[ key.first ];
		PutRaw( bytes, i.usID );
		PutRaw( bytes, i.usTime );
		PutRaw( bytes, i.usSector );
		PutRaw( bytes, i.usLevel );
		PutRaw( bytes, i.usInterestRating );
		PutRaw( bytes, i.usNPCDied );
		PutRaw( bytes, i.usCivFactionFought );
		PutRaw( bytes, i.usIncidentFlags );
		PutRaw( bytes, i.usOneTimeEventFlags );
		PutRaw( bytes, i.usKills );
		PutRaw( bytes, i.usWounds );
		PutRaw( bytes, i.usPrisoners );
		PutRaw( bytes, i.usShots );
		PutRaw( bytes, i.usParticipants );
		PutRaw( bytes, i.usPromotions );
		return TRUE;
	}

	static void CampaignRoom( UINT32 uiCount )
	{
		Incident_Stats empty;
		empty.clear();
		memset( empty.usFiller, 0, sizeof(empty.usFiller) );
		if ( gCampaignStats.mIncidentVector.size() < uiCount )
			gCampaignStats.mIncidentVector.resize( uiCount, empty );
	}

	static void CampaignWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		RAW_READER r( pBytes, uiLength );
		if ( key.first == CAMPAIGN_TOTALS_KEY )
		{
			Campaign_Stats &s = gCampaignStats;
			UINT32 uiIncidents = 0;
			r.Get( s.usKills );
			r.Get( s.usWounds );
			r.Get( s.usPrisoners );
			r.Get( s.usShots );
			r.Get( s.sMoneyEarned );
			r.Get( s.usConsumed );
			r.Get( uiIncidents );
			r.Get( s.usHighestID );
			if ( r.fOK && uiIncidents <= MAX_RECORDS )
			{
				CampaignRoom( uiIncidents );	// a page never reads past the list
				s.usNumIncidents = uiIncidents;
			}
		}
		else if ( key.first < MAX_RECORDS )
		{
			CampaignRoom( key.first + 1 );
			Incident_Stats &i = gCampaignStats.mIncidentVector[ key.first ];
			r.Get( i.usID );
			r.Get( i.usTime );
			r.Get( i.usSector );
			r.Get( i.usLevel );
			r.Get( i.usInterestRating );
			r.Get( i.usNPCDied );
			r.Get( i.usCivFactionFought );
			r.Get( i.usIncidentFlags );
			r.Get( i.usOneTimeEventFlags );
			r.Get( i.usKills );
			r.Get( i.usWounds );
			r.Get( i.usPrisoners );
			r.Get( i.usShots );
			r.Get( i.usParticipants );
			r.Get( i.usPromotions );
		}
		WebSitesPageRedraw( LAPTOP_MODE_CAMPAIGNHISTORY_SUMMARY, LAPTOP_MODE_CAMPAIGNHISTORY_LATESTNEWS );
	}

	static void CampaignRemove( const KEY &key )
	{
		if ( key.first < gCampaignStats.mIncidentVector.size() )
			gCampaignStats.mIncidentVector.resize( key.first );
		if ( gCampaignStats.usNumIncidents > gCampaignStats.mIncidentVector.size() )
			gCampaignStats.usNumIncidents = (UINT32)gCampaignStats.mIncidentVector.size();
	}

	// Opinions of each merc of the team: the last days' events, the long-term sum and the profile's own values (they
	// change with the time together).
	static void OpinionKeys( std::vector<KEY> &keys )
	{
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			if ( pSoldier != NULL && pSoldier->bActive && pSoldier->ubProfile < NUM_PROFILES )
				keys.push_back( KEY( pSoldier->ubProfile, 0 ) );
		}
		std::sort( keys.begin(), keys.end() );
		keys.erase( std::unique( keys.begin(), keys.end() ), keys.end() );
	}

	static BOOLEAN OpinionRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		bytes.clear();
		if ( key.first >= NUM_PROFILES )
			return FALSE;
		const MERCPROFILESTRUCT &m = gMercProfiles[ key.first ];
		PutRaw( bytes, m.usDynamicOpinionFlagmask );
		PutRaw( bytes, m.sDynamicOpinionLongTerm );
		PutRaw( bytes, m.bMercOpinion );
		return TRUE;
	}

	static void OpinionWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		MERCPROFILESTRUCT &m = gMercProfiles[ key.first ];		// OpinionRead checked the key
		RAW_READER r( pBytes, uiLength );
		r.Get( m.usDynamicOpinionFlagmask );
		r.Get( m.sDynamicOpinionLongTerm );
		r.Get( m.bMercOpinion );
		WebSitesPageRedraw( LAPTOP_MODE_MERCCOMPARE_MATRIX, LAPTOP_MODE_MERCCOMPARE_ANALYZE );
	}

	// The scripts' own facts (SetModderLUAFact): the factories' progress and more.
	static BOOLEAN LuaFactsRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		bytes.assign( (const UINT8 *)gubModderLuaData, (const UINT8 *)gubModderLuaData + sizeof(gubModderLuaData) );
		return TRUE;
	}

	static void LuaFactsWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 /*uiLength*/ )
	{
		memcpy( gubModderLuaData, pBytes, sizeof(gubModderLuaData) );
		WebSitesPageRedraw( LAPTOP_MODE_FACILITY_PRODUCTION, LAPTOP_MODE_FACILITY_PRODUCTION );
		IntelmarketStateChanged();		// the photos are script facts
	}

	// The PMC: its numbers, then the hired groups on their way.
	static BOOLEAN PmcRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		bytes.clear();
		PutRaw( bytes, gPMCData.usTotalMoneyEarned );
		PutRaw( bytes, gPMCData.usRegularsHired );
		PutRaw( bytes, gPMCData.usVeteransHired );
		PutRaw( bytes, gPMCData.usRegularsAvailable );
		PutRaw( bytes, gPMCData.usVeteransAvailable );
		for ( size_t i = 0; i < gPMCHiringEvents.size(); i++ )
		{
			PutRaw( bytes, gPMCHiringEvents[i].usId );
			PutRaw( bytes, gPMCHiringEvents[i].usSectorToArrive );
			PutRaw( bytes, gPMCHiringEvents[i].usRegulars );
			PutRaw( bytes, gPMCHiringEvents[i].usVeterans );
			PutRaw( bytes, gPMCHiringEvents[i].usTimeToArrive );
		}
		return TRUE;
	}

	static void PmcWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		RAW_READER r( pBytes, uiLength );
		r.Get( gPMCData.usTotalMoneyEarned );
		r.Get( gPMCData.usRegularsHired );
		r.Get( gPMCData.usVeteransHired );
		r.Get( gPMCData.usRegularsAvailable );
		r.Get( gPMCData.usVeteransAvailable );
		gPMCHiringEvents.clear();
		while ( r.fOK && r.uiLeft > 0 )
		{
			PMCReinforcesHireEvent e;
			r.Get( e.usId );
			r.Get( e.usSectorToArrive );
			r.Get( e.usRegulars );
			r.Get( e.usVeterans );
			r.Get( e.usTimeToArrive );
			if ( r.fOK )
				gPMCHiringEvents.push_back( e );
		}
		PMCPageRefresh( FALSE );
	}

	// Individual militia records, key: the militia's id (its place in the list + 1; records are never removed).
	static void MilitiaKeys( std::vector<KEY> &keys )
	{
		for ( size_t i = 0; i < gIndividualMilitiaVector.size(); i++ )
			keys.push_back( KEY( (UINT32)i + 1, 0 ) );
	}

	static BOOLEAN MilitiaRead( const KEY &key, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		bytes.clear();
		if ( key.first == 0 || key.first > gIndividualMilitiaVector.size() )
			return FALSE;
		const MILITIA &m = gIndividualMilitiaVector[ key.first - 1 ];
		PutRaw( bytes, m.id );
		PutRaw( bytes, m.flagmask );
		PutRaw( bytes, m.origin );
		PutRaw( bytes, m.originsector );
		PutRaw( bytes, m.sector );
		PutRaw( bytes, m.age );
		PutRaw( bytes, m.militiarank );
		PutRaw( bytes, m.bodytype );
		PutRaw( bytes, m.skin );
		PutRaw( bytes, m.hair );
		PutRaw( bytes, m.forename );
		PutRaw( bytes, m.surname );
		PutRaw( bytes, m.callsign );
		PutRaw( bytes, m.healthratio );
		PutRaw( bytes, m.kills );
		PutRaw( bytes, m.assists );
		PutRaw( bytes, m.promotionpoints );
		for ( size_t i = 0; i < m.history.size(); i++ )
		{
			PutRaw( bytes, m.history[i].id );
			PutRaw( bytes, m.history[i].flagmask );
		}
		return TRUE;
	}

	static void MilitiaWrite( const KEY &key, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		if ( key.first == 0 || key.first > MAX_RECORDS )
			return;
		MILITIA m;
		RAW_READER r( pBytes, uiLength );
		r.Get( m.id );
		r.Get( m.flagmask );
		r.Get( m.origin );
		r.Get( m.originsector );
		r.Get( m.sector );
		r.Get( m.age );
		r.Get( m.militiarank );
		r.Get( m.bodytype );
		r.Get( m.skin );
		r.Get( m.hair );
		r.Get( m.forename );
		r.Get( m.surname );
		r.Get( m.callsign );
		r.Get( m.healthratio );
		r.Get( m.kills );
		r.Get( m.assists );
		r.Get( m.promotionpoints );
		while ( r.fOK && r.uiLeft > 0 )
		{
			MILITIA_BATTLEREPORT report;
			r.Get( report.id );
			r.Get( report.flagmask );
			if ( r.fOK )
				m.history.push_back( report );
		}
		if ( !r.fOK )
		{
			Log( "client: militia %u: %u bytes do not fit", key.first, uiLength );
			return;
		}
		// The host sends them in the order of their ids: at most this one is new.
		if ( gIndividualMilitiaVector.size() < key.first )
			gIndividualMilitiaVector.resize( key.first, m );
		gIndividualMilitiaVector[ key.first - 1 ] = m;
		WebSitesMilitiaRedraw();
	}

	static void MilitiaRemove( const KEY &key )
	{
		if ( key.first > 0 && key.first <= gIndividualMilitiaVector.size() )
			gIndividualMilitiaVector.resize( key.first - 1, MILITIA() );
	}

	static BOOLEAN ArcRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		ArcStateRead( bytes );
		return TRUE;
	}

	static void ArcWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		ArcStateWrite( pBytes, uiLength );
		fMapPanelDirty = TRUE;
	}

	static BOOLEAN IntelRead( const KEY &/*key*/, GROUP_FIELDS &/*f*/, std::vector<UINT8> &bytes )
	{
		IntelStateRead( bytes );
		return TRUE;
	}

	static void IntelWrite( const KEY &/*key*/, const GROUP_FIELDS &/*f*/, const UINT8 *pBytes, UINT32 uiLength )
	{
		IntelStateWrite( pBytes, uiLength );
		fMapPanelDirty = TRUE;
	}

	// Kinds in the order the host scans and sends them (and so the client applies them within a message): movement groups
	// before squads (SquadMovementGroups names groups) before mercs (ubGroupID, assignment = squad) before paths.
	// Removals go after every set of a scan (HostScan), so a group is gone only after nothing names it any more.
	static const KIND gKinds[] = {
		{ KIND_TIME,	"time",		TRUE,	OneKey,		TimeRead,	TimeWrite,		NULL,			NULL,			FALSE,	TRUE },
		{ KIND_VOTE,	"vote",		TRUE,	VoteKeys,	VoteRead,	VoteWrite,		VoteShape,		VoteRemove,		TRUE,	TRUE },
		{ KIND_MONEY,	"money",	TRUE,	OneKey,		MoneyRead,	MoneyWrite,		NULL,			NULL,			FALSE },
		{ KIND_GROUP,	"group",	TRUE,	GroupKeys,	GroupRead,	GroupWrite,		GroupShape,		GroupRemove,	TRUE },
		{ KIND_SQUADS,	"squads",	TRUE,	OneKey,		SquadsRead,	SquadsWrite,	SquadsShape,	NULL,			FALSE },
		{ KIND_MERC,	"merc",		TRUE,	MercKeys,	MercRead,	MercWrite,		NULL,			NULL,			FALSE },
		{ KIND_VEHICLE,	"vehicle",	TRUE,	VehicleKeys,	VehicleRead,	VehicleWrite,	VehicleShape,	NULL,			TRUE },
		{ KIND_PATH,	"path",		TRUE,	PathKeys,	PathRead,	PathWrite,		PathShape,		NULL,			FALSE },
		{ KIND_MILPATH,	"milpath",	TRUE,	MilPathKeys,	MilPathRead,	MilPathWrite,	MilPathShape,	NULL,		FALSE },
		{ KIND_SECTOR,	"sector",	FALSE,	SectorKeys,	SectorRead,	SectorWrite,	NULL,			NULL,			FALSE },
		{ KIND_UNDERGROUND, "underground", FALSE, UndergroundKeys, UndergroundRead, UndergroundWrite, NULL,	NULL,			FALSE },
		{ KIND_HELI,	"heli",		TRUE,	OneKey,		HeliRead,	HeliWrite,		NULL,			NULL,			FALSE },
		{ KIND_NAMES,	"names",	FALSE,	OneKey,		NamesRead,	NamesWrite,		NULL,			NULL,			FALSE },
		{ KIND_TOWN,	"town",		FALSE,	TownKeys,	TownRead,	TownWrite,		NULL,			NULL,			FALSE },
		{ KIND_STATUS,	"status",	FALSE,	OneKey,		StatusRead,	StatusWrite,	NULL,			NULL,			FALSE },
		{ KIND_QUESTS,	"quests",	FALSE,	OneKey,		QuestsRead,	QuestsWrite,	NULL,			NULL,			FALSE },
		{ KIND_LAPTOP,	"laptop",	TRUE,	OneKey,		LaptopRead,	LaptopWrite,	NULL,			NULL,			FALSE,	TRUE },	// not in save: the sync save leaves COOP_BOOKMARK out (before, the client had no bookmark 18 after the join)
		{ KIND_PROFILE,	"profile",	TRUE,	ProfileKeys,	ProfileRead,	ProfileWrite,	NULL,		NULL,			FALSE },
		{ KIND_PERSONNEL, "personnel", FALSE, OneKey,	PersonnelRead,	PersonnelWrite,	NULL,		NULL,			FALSE },
		{ KIND_EMAIL,	"email",	FALSE,	EmailKeys,	EmailRead,	EmailWrite,		NULL,			EmailRemove,	TRUE,	FALSE,	TRUE },
		{ KIND_LOG,		"log",		FALSE,	LogKeys,	LogRead,	LogWrite,		NULL,			NULL,			FALSE,	FALSE,	TRUE },
		{ KIND_BOBBYR,	"bobbyr",	FALSE,	BobbyRKeys,	BobbyRRead,	BobbyRWrite,	NULL,			NULL,			FALSE },
		{ KIND_SHIPMENT, "shipment", FALSE,	OneKey,		ShipmentRead,	ShipmentWrite,	NULL,		NULL,			FALSE,	FALSE,	TRUE },
		{ KIND_CAMPAIGN, "campaign", FALSE,	CampaignKeys,	CampaignRead,	CampaignWrite,	NULL,	CampaignRemove,	TRUE,	FALSE,	TRUE },
		{ KIND_OPINION,	"opinion",	FALSE,	OpinionKeys,	OpinionRead,	OpinionWrite,	NULL,	NULL,			FALSE },
		{ KIND_LUAFACTS, "luafacts", FALSE,	OneKey,		LuaFactsRead,	LuaFactsWrite,	NULL,		NULL,			FALSE },
		{ KIND_PMC,		"pmc",		FALSE,	OneKey,		PmcRead,	PmcWrite,		NULL,			NULL,			FALSE,	FALSE,	TRUE },
		{ KIND_MILITIA,	"militia",	FALSE,	MilitiaKeys,	MilitiaRead,	MilitiaWrite,	NULL,	MilitiaRemove,	TRUE,	FALSE,	TRUE },
		// Sent after each sync: a client keeps the mission events and the offers apart from its save's.
		{ KIND_ARC,		"arc",		FALSE,	OneKey,		ArcRead,	ArcWrite,		NULL,			NULL,			FALSE,	TRUE,	TRUE },
		{ KIND_INTEL,	"intel",	FALSE,	OneKey,		IntelRead,	IntelWrite,		NULL,			NULL,			FALSE,	TRUE,	TRUE },
	};
	static const size_t NUM_KINDS = sizeof(gKinds) / sizeof(gKinds[0]);

	static const KIND *FindKind( UINT8 ubID )
	{
		for ( size_t k = 0; k < NUM_KINDS; k++ )
		{
			if ( gKinds[k].ubID == ubID )
				return &gKinds[k];
		}
		return NULL;
	}

	static std::string KeyText( const KIND &kind, const KEY &key )
	{
		char zText[64];
		zText[0] = '\0';
		if ( kind.ubID == KIND_PATH && key.first >= PATH_VEHICLE_KEY )
			_snprintf( zText, sizeof(zText), " vehicle %u", key.first - PATH_VEHICLE_KEY );
		else if ( kind.ubID == KIND_GROUP || kind.ubID == KIND_MILPATH )
			_snprintf( zText, sizeof(zText), " %u", key.first );
		else if ( kind.ubID == KIND_MERC || kind.ubID == KIND_PATH )
		{
			SOLDIERTYPE *pSoldier = TeamMerc( key );
			if ( pSoldier != NULL )
				_snprintf( zText, sizeof(zText), " %s (%u)", WideToUtf8( pSoldier->GetName() ).c_str(), key.first );
			else
				_snprintf( zText, sizeof(zText), " soldier %u (unique %u)", key.first, key.second );
		}
		else if ( kind.ubID == KIND_SECTOR )
			_snprintf( zText, sizeof(zText), " %c%u", 'A' + key.first / 16, key.first % 16 + 1 );
		else if ( kind.ubID == KIND_VOTE )
			_snprintf( zText, sizeof(zText), " %s (%u)", PlayerName( (UINT8)key.first ).c_str(), key.first );
		else if ( kind.ubID == KIND_TOWN )
			_snprintf( zText, sizeof(zText), " town %u", key.first );
		else if ( kind.ubID == KIND_PROFILE && key.first < NUM_PROFILES )
			_snprintf( zText, sizeof(zText), " %s (%u)", WideToUtf8( gMercProfiles[ key.first ].zNickname ).c_str(), key.first );
		else if ( kind.ubID == KIND_EMAIL )
			_snprintf( zText, sizeof(zText), " %u", key.first );
		else if ( kind.ubID == KIND_LOG )
			_snprintf( zText, sizeof(zText), " %s", key.first == 0 ? "finances" : "history" );
		else if ( kind.ubID == KIND_BOBBYR )
			_snprintf( zText, sizeof(zText), " %s %u-%u", key.first / BOBBYR_CHUNKS == 0 ? "new" : "used",
				( key.first % BOBBYR_CHUNKS ) * BOBBYR_CHUNK, ( key.first % BOBBYR_CHUNKS ) * BOBBYR_CHUNK + BOBBYR_CHUNK - 1 );
		zText[ sizeof(zText) - 1 ] = '\0';
		return zText;
	}

	struct ENTITY
	{
		KEY					key;
		GROUP_FIELDS		fields;
		std::vector<UINT8>	bytes;		// the payload
		UINT64				uiHash;		// sent when it changes
		UINT32				uiCheck;	// compared by the check (without GROUP_FIELD_NOCHECK fields)
	};

	static BOOLEAN MakeEntity( const KIND &kind, const KEY &key, ENTITY &e )
	{
		e.key = key;
		e.fields.clear();
		e.bytes.clear();
		if ( !kind.pfnRead( key, e.fields, e.bytes ) )
			return FALSE;
		if ( kind.fFields )
		{
			GroupFieldsWrite( e.fields, e.bytes );
			e.uiHash = GroupFieldsHash( e.fields );
			GROUP_FIELDS checked;
			for ( size_t i = 0; i < e.fields.size(); i++ )
			{
				if ( !( e.fields[i].ubFlags & GROUP_FIELD_NOCHECK ) )
					checked.push_back( e.fields[i] );
			}
			e.uiCheck = Fold( GroupFieldsHash( checked ) );
		}
		else
		{
			e.uiHash = FNV_OFFSET;
			HashBytes( e.uiHash, e.bytes.data(), e.bytes.size() );
			e.uiCheck = Fold( e.uiHash );
		}
		return TRUE;
	}

	// One hash over every entity of a kind (key, second key, entity hash), in key order; uiCount: entities.
	static UINT32 KindHash( const KIND &kind, UINT32 &uiCount, std::vector<ENTITY> *pEntities )
	{
		std::vector<KEY>	keys;
		UINT64				uiHash = FNV_OFFSET;
		ENTITY				e;

		uiCount = 0;
		kind.pfnKeys( keys );
		for ( size_t i = 0; i < keys.size(); i++ )
		{
			if ( !MakeEntity( kind, keys[i], e ) )
				continue;
			UINT32 uiValues[3] = { keys[i].first, keys[i].second, e.uiCheck };
			HashBytes( uiHash, uiValues, sizeof(uiValues) );
			uiCount++;
			if ( pEntities != NULL )
				pEntities->push_back( e );
		}
		return Fold( uiHash );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	struct OUT_ENTRY
	{
		const KIND			*pKind;
		KEY					key;
		UINT8				ubOp;
		UINT8				ubPacked;
		UINT32				uiRaw;
		std::vector<UINT8>	data;
		UINT32				uiHash;		// repair: the host's entity hash
		std::string			sText;
	};

	static std::map< std::pair<UINT8, KEY>, UINT64 >	gShadow;	// what the clients have: kind and key -> hash
	static BOOLEAN		gfShadowValid = FALSE;
	static UINT32		guiLastScan = 0;
	static UINT32		guiLastCheck = 0;
	static UINT32		guiCheck = 0;
	static BOOLEAN		gfWasStrategic = FALSE;
	// Diagnostic: bytes per kind.
	static UINT32		guiStatsSince = 0;
	static UINT32		guiStatEntries[ KIND_LAST + 1 ] = {};
	static UINT32		guiStatBytes[ KIND_LAST + 1 ] = {};
	static UINT32		guiStatRepairEntries = 0;
	static UINT32		guiStatRepairBytes = 0;
	static UINT32		guiStatHeaderBytes = 0;
	static UINT32		guiStatChecks = 0;
	static UINT32		guiStatCheckBytes = 0;
	static UINT32		guiStatScans = 0;
	static double		gdStatScanMaxUs = 0;
	// Client: counts for the log.
	static UINT32		guiClientChecks = 0;
	static UINT32		guiClientChecksMatched = 0;
	static UINT32		guiClientRepairs = 0;
	static UINT32		guiClientRepairsMatched = 0;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static OUT_ENTRY MakeOut( const KIND &kind, const ENTITY &e, UINT8 ubOp )
	{
		OUT_ENTRY out;
		out.pKind = &kind;
		out.key = e.key;
		out.ubOp = ubOp;
		out.ubPacked = 0;
		out.uiRaw = 0;
		out.uiHash = e.uiCheck;
		if ( ubOp == OP_REMOVE )
		{
			out.sText = "removed";
			return out;
		}
		out.uiRaw = (UINT32)e.bytes.size();
		out.data = e.bytes;
		if ( e.bytes.size() > STRAT_PACK_OVER )
		{
			uLongf				uiPacked = compressBound( (uLong)e.bytes.size() );
			std::vector<UINT8>	packed( uiPacked );
			if ( compress2( packed.data(), &uiPacked, e.bytes.data(), (uLong)e.bytes.size(), 1 ) == Z_OK && uiPacked < e.bytes.size() )
			{
				packed.resize( uiPacked );
				out.data.swap( packed );
				out.ubPacked = 1;
			}
		}
		if ( kind.fFields )
			out.sText = GroupFieldsText( e.fields );
		else
			out.sText = std::to_string( out.uiRaw ) + " bytes" + ( out.ubPacked ? ", packed to " + std::to_string( out.data.size() ) : "" );
		return out;
	}

	static UINT32 EntrySize( const OUT_ENTRY &e, UINT8 ubFlags )
	{
		UINT32 uiSize = 1 + 4 + 4 + 1;
		if ( e.ubOp == OP_SET )
			uiSize += 1 + 4 + 4 + (UINT32)e.data.size();
		if ( ubFlags & STRAT_REPAIR )
			uiSize += 4;
		return uiSize;
	}

	// iPlayer: only to that player (repairs), -1: to every client.
	static void SendEntries( const std::vector<OUT_ENTRY> &entries, UINT8 ubFlags, INT32 iPlayer, const char *pWhy )
	{
		size_t i = 0;
		while ( i < entries.size() )
		{
			size_t	uiEnd = i;
			UINT32	uiBytes = 0;
			while ( uiEnd < entries.size() && uiEnd - i < 0xFFFF &&
				( uiEnd == i || uiBytes + EntrySize( entries[ uiEnd ], ubFlags ) <= STRAT_MAX_MSG_BYTES ) )
				uiBytes += EntrySize( entries[ uiEnd++ ], ubFlags );

			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_STRAT, uiSeq );
			msg.U8( ubFlags );
			msg.U16( (UINT16)( uiEnd - i ) );
			for ( size_t j = i; j < uiEnd; j++ )
			{
				const OUT_ENTRY &e = entries[j];
				msg.U8( e.pKind->ubID );
				msg.U32( e.key.first );
				msg.U32( e.key.second );
				msg.U8( e.ubOp );
				if ( e.ubOp == OP_SET )
				{
					msg.U8( e.ubPacked );
					msg.U32( e.uiRaw );
					msg.Bytes( e.data.data(), (UINT32)e.data.size() );
				}
				if ( ubFlags & STRAT_REPAIR )
					msg.U32( e.uiHash );
				UINT32 uiSize = EntrySize( e, ubFlags );
				if ( ubFlags & STRAT_REPAIR )
				{
					guiStatRepairEntries++;
					guiStatRepairBytes += uiSize;
				}
				else
				{
					guiStatEntries[ e.pKind->ubID ]++;
					guiStatBytes[ e.pKind->ubID ] += uiSize;
				}
				Log( "host: seq %u STRAT %s%s: %s%s", uiSeq, e.pKind->pName, KeyText( *e.pKind, e.key ).c_str(), e.sText.c_str(), pWhy );
			}
			if ( iPlayer >= 0 )
				SendToPlayer( (UINT8)iPlayer, msg );
			else
				SendToClients( msg );
			guiStatHeaderBytes += (UINT32)msg.Data().size() - uiBytes;
			i = uiEnd;
		}
	}

	// Every entity of every kind against what the clients have; fSend: send the differences (else only take them).
	// iOnlyKind: scan only that kind (-1: all; the tactical flush of the balance, StratGroupsFlushMoney).
	static void HostScan( BOOLEAN fSend, const char *pWhy, INT32 iOnlyKind = -1 )
	{
		// A merc the engine put into the loaded sector: its MERC_PLACED before the merc entry with "insector" 1
		// (CoopSoldiers.cpp; the client places it from that message, MercWrite only logs a 0 -> 1).
		if ( fSend )
			SoldiersFlush();

		LARGE_INTEGER liStart, liEnd, liFreq;
		QueryPerformanceCounter( &liStart );

		std::vector<OUT_ENTRY>	out, removals;		// removals after every set (gKinds comment)
		ENTITY					e;
		for ( size_t k = 0; k < NUM_KINDS; k++ )
		{
			const KIND		&kind = gKinds[k];
			if ( iOnlyKind >= 0 && kind.ubID != (UINT8)iOnlyKind )
				continue;
			std::vector<KEY>	keys;
			std::set<KEY>		seen;

			kind.pfnKeys( keys );
			for ( size_t i = 0; i < keys.size(); i++ )
			{
				if ( !MakeEntity( kind, keys[i], e ) )
					continue;
				seen.insert( keys[i] );
				std::pair<UINT8, KEY> id( kind.ubID, keys[i] );
				std::map< std::pair<UINT8, KEY>, UINT64 >::iterator it = gShadow.find( id );
				if ( it != gShadow.end() && it->second == e.uiHash )
					continue;
				// a merc the clients do not have (hired): the whole soldier first (MERC_NEW), its entries follow.
				if ( fSend && it == gShadow.end() && kind.ubID == KIND_MERC && TeamMerc( keys[i] ) != NULL )
					LaptopSendNewMerc( TeamMerc( keys[i] ) );
				gShadow[ id ] = e.uiHash;
				if ( fSend )
					out.push_back( MakeOut( kind, e, OP_SET ) );
				// It carries life and breath too. Tactical's vitals may think the clients have what was before it (breath 100, 99
				// here, 100 again before tactical looks): they go again after it.
				if ( fSend && kind.ubID == KIND_MERC )
					GroupsVitalsAgain( (UINT16)keys[i].first );
			}
			// Entities gone since the last scan.
			std::map< std::pair<UINT8, KEY>, UINT64 >::iterator it = gShadow.lower_bound( std::make_pair( kind.ubID, KEY( 0, 0 ) ) );
			while ( it != gShadow.end() && it->first.first == kind.ubID )
			{
				if ( seen.count( it->first.second ) )
				{
					++it;
					continue;
				}
				if ( fSend )
				{
					e.key = it->first.second;
					e.uiHash = 0;
					e.uiCheck = 0;
					removals.push_back( MakeOut( kind, e, OP_REMOVE ) );
				}
				gShadow.erase( it++ );
			}
		}
		out.insert( out.end(), removals.begin(), removals.end() );
		if ( !out.empty() )
			SendEntries( out, 0, -1, pWhy );

		QueryPerformanceCounter( &liEnd );
		QueryPerformanceFrequency( &liFreq );
		double dUs = (double)( liEnd.QuadPart - liStart.QuadPart ) * 1000000.0 / (double)liFreq.QuadPart;
		if ( dUs > gdStatScanMaxUs )
			gdStatScanMaxUs = dUs;
		guiStatScans++;
	}

	static void LogStats( const char *pWhy )
	{
		UINT32 uiNow = GetTickCount();
		if ( guiStatScans == 0 && guiStatChecks == 0 )
		{
			guiStatsSince = uiNow;
			return;
		}
		std::string sKinds;
		for ( size_t k = 0; k < NUM_KINDS; k++ )
		{
			UINT8 ubID = gKinds[k].ubID;
			sKinds += std::string( k == 0 ? "" : ", " ) + gKinds[k].pName + " " + std::to_string( guiStatEntries[ ubID ] ) + " entries " +
				std::to_string( guiStatBytes[ ubID ] ) + " bytes";
		}
		Log( "host: strategic groups, last %u s (%s): %s; repairs %u entries %u bytes; message headers %u bytes; %u checks %u bytes; "
			"%u scans, longest %.0f us", ( uiNow - guiStatsSince ) / 1000, pWhy, sKinds.c_str(), guiStatRepairEntries, guiStatRepairBytes,
			guiStatHeaderBytes, guiStatChecks, guiStatCheckBytes, guiStatScans, gdStatScanMaxUs );
		guiStatsSince = uiNow;
		memset( guiStatEntries, 0, sizeof(guiStatEntries) );
		memset( guiStatBytes, 0, sizeof(guiStatBytes) );
		guiStatRepairEntries = 0;
		guiStatRepairBytes = 0;
		guiStatHeaderBytes = 0;
		guiStatChecks = 0;
		guiStatCheckBytes = 0;
		guiStatScans = 0;
		gdStatScanMaxUs = 0;
	}

	static void HostCheck()
	{
		StratGroupsFlush( "STRAT_CHECK" );

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_STRAT_CHECK, uiSeq );
		std::string	sText;

		msg.U32( ++guiCheck );
		msg.U8( (UINT8)NUM_KINDS );
		for ( size_t k = 0; k < NUM_KINDS; k++ )
		{
			UINT32 uiCount = 0;
			UINT32 uiHash = KindHash( gKinds[k], uiCount, NULL );
			msg.U8( gKinds[k].ubID );
			msg.U32( uiHash );
			msg.U16( (UINT16)uiCount );
			sText += std::string( k == 0 ? "" : ", " ) + gKinds[k].pName + " " + std::to_string( uiCount );
		}
		SendToClients( msg );
		guiStatChecks++;
		guiStatCheckBytes += (UINT32)msg.Data().size();
		Log( "host: seq %u STRAT_CHECK %u (entities: %s; clock %u)", uiSeq, guiCheck, sText.c_str(), guiGameClock );
	}

	void StratGroupsFlush( const char *pBefore )
	{
		if ( !HostSends() || !gfShadowValid )
			return;
		guiLastScan = GetTickCount();
		std::string sWhy = std::string( " (before " ) + pBefore + ")";
		HostScan( TRUE, sWhy.c_str() );
	}

	// The team's kinds from tactical: a player soldier the clients may not have (recruited, a vehicle taken
	// over: MERC_NEW from the merc kind's scan) and a vehicle seat change (the passenger list, squads, groups). Not the
	// time kind: in tactical the clock is CLOCK's (CoopWorld.cpp). The gKinds order: group, squads, merc, vehicle, path.
	// The clients have this merc (its merc entry was sent; else the scan's MERC_NEW brings the whole soldier first).
	BOOLEAN StratGroupsMercKnown( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier == NULL || !gfShadowValid )
			return FALSE;
		return gShadow.count( std::make_pair( (UINT8)KIND_MERC, KEY( (UINT16)pSoldier->ubID, pSoldier->uiUniqueSoldierIdValue ) ) ) > 0;
	}

	void StratGroupsFlushTeam( const char *pBefore )
	{
		if ( !HostSends() || !gfShadowValid )
			return;
		std::string sWhy = std::string( strncmp( pBefore, "after ", 6 ) == 0 ? " (" : " (before " ) + pBefore + ")";
		static const UINT8 kinds[] = { KIND_GROUP, KIND_SQUADS, KIND_MERC, KIND_VEHICLE, KIND_PATH };
		for ( size_t k = 0; k < sizeof(kinds); k++ )
			HostScan( TRUE, sWhy.c_str(), kinds[k] );
	}

	// The host's engine took a merc prisoner (EnemyCapturesPlayerSoldier, Strategic/Queen Command.cpp: the surrender's
	// AttemptToCapturePlayerSoldiers or a lost battle's capture, Overhead.cpp): its items moved to the prison sector, its
	// assignment, sector and life changed, and RemoveSoldierFromTacticalSector took it out of the loaded sector. Neither
	// the live slot scan (only soldiers in the sector) nor the merc kind (scanned on the map screen) sent it, so the
	// tactical desync check found the merc still in the client's sector and sent the whole game again (9 s
	// through a relay). Now: the emptied slots first (the client still has the merc in
	// its sector, where SLOT applies), then the team's kinds: the merc kind's "not in the sector" removes it there
	// (MercLeftLoadedSector), as for a squad leaving the sector.
	void MercCapturedHost( SOLDIERTYPE *pSoldier )
	{
		if ( !HostSends() || !gfShadowValid || pSoldier == NULL )
			return;
		Log( "host: %s taken prisoner: now in %s, assignment %d, life %d; slots and the team's kinds sent",
			WideToUtf8( pSoldier->GetName() ).c_str(), StrategicSectorText( pSoldier->sSectorX, pSoldier->sSectorY, pSoldier->bSectorZ ).c_str(),
			(int)pSoldier->bAssignment, (int)pSoldier->stats.bLife );
		GroupsSendAllSlots( pSoldier, " (taken prisoner: the items went to the prison sector)" );
		StratGroupsFlushTeam( "a capture" );
	}

	// A sector exit without a load (JumpIntoAdjacentSector's NO_LOAD codes: the movers walked off and
	// RemoveSoldierFromTacticalSector took them out, strategicmap.cpp): the team's kinds at once, so the client runs
	// MercLeftLoadedSector before the next tactical desync check (seen: the check came 0.3 s after the
	// removal, found Vinny still on the client and sent the whole game again).
	void MercsLeftSectorHost()
	{
		if ( !HostSends() || !gfShadowValid )
			return;
		Log( "host: mercs left the loaded sector without a load; the team's kinds sent" );
		StratGroupsFlushTeam( "a sector exit" );
	}

	// The balance changes in tactical too (a deposit, the account's money in the description box, payments), while the
	// strategic groups are scanned only on the host's map screen (StratGroupsUpdate): the money kind is sent before each
	// tactical DESYNC_CHECK, which compares the balance (the client kept 26100 while the host had 43100).
	void StratGroupsFlushMoney( const char *pBefore )
	{
		if ( !HostSends() || !gfShadowValid )
			return;
		std::string sWhy = std::string( " (before " ) + pBefore + ")";
		HostScan( TRUE, sWhy.c_str(), KIND_MONEY );
	}

	// Kinds whose values are not (all) in the savegame: a client that loads the sync does not have them, so they are
	// sent again (the next scan: the time kind's pausedby, the vote kind).
	static void ForgetNotInSave()
	{
		UINT32 uiForgot = 0;
		for ( std::map< std::pair<UINT8, KEY>, UINT64 >::iterator it = gShadow.begin(); it != gShadow.end(); )
		{
			const KIND *pKind = FindKind( it->first.first );
			if ( pKind != NULL && pKind->fNotInSave )
			{
				gShadow.erase( it++ );
				uiForgot++;
			}
			else
				++it;
		}
		Log( "host: strategic groups: %u entities not in the save, sent again", uiForgot );
	}

	void StratGroupsSyncTaken( BOOLEAN fEveryClient )
	{
		if ( !IsHost() )
			return;
		if ( !gfShadowValid )
		{
			// The first sync of this session: what its save holds is what the clients have.
			gShadow.clear();
			HostScan( FALSE, "" );
			gfShadowValid = TRUE;
			Log( "host: strategic groups: %u entities taken as sent (the sync's save holds them)", (UINT32)gShadow.size() );
			ForgetNotInSave();
			return;
		}
		if ( ( StrategicHostInStrategic() || StrategicHostInTactical() ) && HostSends() )		// scanned in both modes
		{
			guiLastScan = GetTickCount();
			HostScan( TRUE, " (sync taken)" );
		}
		else if ( fEveryClient )
		{
			// Off strategic nothing is scanned, so the shadow was the last strategic scan's while the save holds the newer
			// state. Seen: sector H10 changed on entry (byte 86 0 -> 1, in the save), back to 0 in
			// tactical after it; the next strategic scan found 0 = the stale shadow, sent nothing, and the client kept 1
			// until the check repaired it. Every client loads this save: take it as sent.
			HostScan( FALSE, "" );
			Log( "host: strategic groups: shadow set from a sync off strategic (its save holds them): %u entities", (UINT32)gShadow.size() );
		}
		// else (off strategic, a sync for some clients only): the shadow stays the last strategic scan's;
		// a client that loads this save may miss a value that went back to the shadow's until the strategic check
		// repairs it. Open (two clients).
		// After the flush, not before it: forgotten entities go out at the next scan, after this sync's message. Before
		// (before) the flush sent them ahead of the sync, the loading client applied them and its load then
		// overwrote them.
		ForgetNotInSave();
	}

	void StratGroupsUpdate()
	{
		if ( !IsHost() )
			return;
		UINT32	uiNow = GetTickCount();
		BOOLEAN	fStrategic = StrategicHostInStrategic();

		if ( guiStatsSince == 0 )
			guiStatsSince = uiNow;
		if ( gfWasStrategic && !fStrategic )
			LogStats( "until the host left strategic" );
		gfWasStrategic = fStrategic;
		// NPC names are met in tactical (a talk): the names kind is scanned there too when a name changed (the other kinds
		// only here; a scan with sending flushes the soldier messages first, so not every interval).
		static UINT32 uiLastNamesScan = 0;
		static BOOLEAN afNamesHidden[ sizeof(zHiddenNames) / sizeof(zHiddenNames[0]) ];
		if ( !fStrategic && HostSends() && gfShadowValid && uiNow - uiLastNamesScan >= STRAT_INTERVAL )
		{
			uiLastNamesScan = uiNow;
			BOOLEAN fChanged = FALSE;
			for ( size_t i = 0; i < sizeof(zHiddenNames) / sizeof(zHiddenNames[0]); i++ )
				if ( afNamesHidden[i] != zHiddenNames[i].Hidden )
				{
					afNamesHidden[i] = zHiddenNames[i].Hidden;
					fChanged = TRUE;
				}
			if ( fChanged )
				HostScan( TRUE, " (a name changed in tactical)", KIND_NAMES );
		}
		// scanned in tactical too, so a client on its map screen or laptop
		// sees the state while the host plays (less often: the breath of the mercs in the sector changes every second).
		if ( !HostSends() || !gfShadowValid || ( !fStrategic && !StrategicHostInTactical() ) )
			return;

		if ( uiNow - guiLastScan >= ( fStrategic ? STRAT_INTERVAL : STRAT_INTERVAL_TACTICAL ) )
		{
			guiLastScan = uiNow;
			HostScan( TRUE, "" );
		}
		if ( uiNow - guiLastCheck >= STRAT_CHECK_INTERVAL )
		{
			guiLastCheck = uiNow;
			HostCheck();
		}
		if ( uiNow - guiStatsSince >= STRAT_STATS_INTERVAL )
			LogStats( fStrategic ? "in strategic" : "in tactical" );
	}

	// A client's report: the hash of each of its entities of the kinds that differ. Repair: the host's entities that
	// differ or are missing there (STRAT marked as repair, with the host's hash), removals for the client's extra ones.
	void StratGroupsHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		if ( !IsHost() || msg.Type() != COOP_MSG_STRAT_REPORT )
			return;

		UINT32					uiCheck = msg.U32();
		UINT8					ubKinds = msg.U8();
		std::vector<OUT_ENTRY>	out, removals;		// removals after every set (gKinds comment)
		ENTITY					e;

		for ( UINT8 k = 0; k < ubKinds; k++ )
		{
			UINT8					ubID = msg.U8();
			UINT16					usCount = msg.U16();
			std::map<KEY, UINT32>	client;

			for ( UINT16 c = 0; c < usCount; c++ )
			{
				KEY key;
				key.first = msg.U32();
				key.second = msg.U32();
				client[ key ] = msg.U32();
			}
			const KIND *pKind = FindKind( ubID );
			if ( !msg.OK() || pKind == NULL )
			{
				Log( "host: bad STRAT_REPORT from %s (kind %u)", PlayerName( ubPlayer ).c_str(), ubID );
				return;
			}
			std::vector<KEY>	keys;
			std::string			sDiff;
			pKind->pfnKeys( keys );
			for ( size_t i = 0; i < keys.size(); i++ )
			{
				if ( !MakeEntity( *pKind, keys[i], e ) )
					continue;
				std::map<KEY, UINT32>::iterator it = client.find( keys[i] );
				BOOLEAN fThere = it != client.end();
				if ( fThere )
				{
					UINT32 uiThere = it->second;
					client.erase( it );
					if ( uiThere == e.uiCheck )
						continue;
				}
				sDiff += KeyText( *pKind, keys[i] ) + ( fThere ? "" : " (missing there)" ) + ";";
				out.push_back( MakeOut( *pKind, e, OP_SET ) );
			}
			for ( std::map<KEY, UINT32>::iterator it = client.begin(); it != client.end(); ++it )
			{
				char zKey[48];
				_snprintf( zKey, sizeof(zKey), " %u/%u (only there);", it->first.first, it->first.second );
				zKey[ sizeof(zKey) - 1 ] = '\0';
				sDiff += zKey;
				e.key = it->first;
				e.uiHash = 0;
				e.uiCheck = 0;
				removals.push_back( MakeOut( *pKind, e, OP_REMOVE ) );
			}
			Log( "host: strat check %u: %s's %s differs:%s", uiCheck, PlayerName( ubPlayer ).c_str(), pKind->pName,
				sDiff.empty() ? " nothing now" : sDiff.c_str() );
		}
		out.insert( out.end(), removals.begin(), removals.end() );
		if ( out.empty() )
			return;
		std::string sWhy = " (repair for " + PlayerName( ubPlayer ) + ")";
		SendEntries( out, STRAT_REPAIR, ubPlayer, sWhy.c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientApplyStrat( CoopReader &msg )
	{
		UINT8	ubFlags = msg.U8();
		UINT16	usCount = msg.U16();
		ENTITY	here, after;

		for ( UINT16 c = 0; c < usCount; c++ )
		{
			UINT8		ubID = msg.U8();
			KEY			key;
			key.first = msg.U32();
			key.second = msg.U32();
			UINT8		ubOp = msg.U8();
			UINT8		ubPacked = 0;
			UINT32		uiRaw = 0, uiLength = 0;
			const UINT8	*pData = NULL;
			if ( ubOp == OP_SET )
			{
				ubPacked = msg.U8();
				uiRaw = msg.U32();
				pData = msg.Bytes( uiLength, STRAT_MAX_RAW );
			}
			UINT32		uiHostHash = ( ubFlags & STRAT_REPAIR ) ? msg.U32() : 0;
			const KIND	*pKind = FindKind( ubID );

			if ( !msg.OK() )
			{
				Log( "client: seq %u bad STRAT entry", msg.Seq() );
				return;
			}
			if ( pKind == NULL )
			{
				Log( "client: seq %u STRAT of unknown kind %u, skipped", msg.Seq(), ubID );
				continue;
			}
			std::string sKey = KeyText( *pKind, key );
			if ( ubOp == OP_REMOVE )
			{
				if ( pKind->pfnRemove != NULL )
				{
					Log( "client: seq %u STRAT %s%s gone on the host%s", msg.Seq(), pKind->pName, sKey.c_str(),
						( ubFlags & STRAT_REPAIR ) ? " (repair)" : "" );
					pKind->pfnRemove( key );
				}
				else
					Log( "client: seq %u STRAT %s%s removed on the host: not applied (a merc leaving is a command or a world event, "
						"steps S5 and S8)%s", msg.Seq(), pKind->pName, sKey.c_str(), ( ubFlags & STRAT_REPAIR ) ? " (repair)" : "" );
				continue;
			}

			std::vector<UINT8> unpacked;
			if ( ubPacked )
			{
				uLongf uiOut = uiRaw;
				unpacked.resize( uiRaw );
				if ( uiRaw > STRAT_MAX_RAW || uncompress( unpacked.data(), &uiOut, pData, uiLength ) != Z_OK || uiOut != uiRaw )
				{
					Log( "client: seq %u STRAT %s%s: could not unpack, skipped", msg.Seq(), pKind->pName, sKey.c_str() );
					continue;
				}
				pData = unpacked.data();
				uiLength = uiRaw;
			}
			BOOLEAN fHere = MakeEntity( *pKind, key, here );
			if ( !fHere && !pKind->fCreates )
			{
				Log( "client: seq %u STRAT %s%s: not here, skipped", msg.Seq(), pKind->pName, sKey.c_str() );
				continue;
			}
			if ( pKind->fFields )
			{
				// Kinds with lists take the template from the payload's counts (pfnShape), the others from this side's entity.
				GROUP_FIELDS f = here.fields;
				if ( ( pKind->pfnShape != NULL && !pKind->pfnShape( pData, uiLength, f ) ) || !GroupFieldsRead( f, pData, uiLength ) )
				{
					Log( "client: seq %u STRAT %s%s: %u bytes do not fit this kind", msg.Seq(), pKind->pName, sKey.c_str(), uiLength );
					continue;
				}
				Log( "client: seq %u STRAT %s%s: %s (here: %s)", msg.Seq(), pKind->pName, sKey.c_str(), GroupFieldsText( f ).c_str(),
					fHere ? GroupFieldsText( here.fields ).c_str() : "none, made new" );
				pKind->pfnWrite( key, f, NULL, 0 );
			}
			else
			{
				if ( uiLength != here.bytes.size() && !pKind->fVarBytes )
				{
					Log( "client: seq %u STRAT %s%s: %u bytes, %u here: skipped", msg.Seq(), pKind->pName, sKey.c_str(), uiLength,
						(UINT32)here.bytes.size() );
					continue;
				}
				UINT32		uiDiffer = 0;
				std::string	sAt;
				for ( UINT32 b = 0; b < uiLength; b++ )
				{
					if ( b < here.bytes.size() && pData[b] == here.bytes[b] )
						continue;
					if ( uiDiffer++ < 8 )
						sAt += ( sAt.empty() ? " at " : ", " ) + std::to_string( b ) + ": " + ( b < here.bytes.size() ? std::to_string( here.bytes[b] ) : std::string( "-" ) ) + " -> " +
							std::to_string( pData[b] );
				}
				Log( "client: seq %u STRAT %s%s: %u bytes, %u differ here%s", msg.Seq(), pKind->pName, sKey.c_str(), uiLength, uiDiffer,
					sAt.c_str() );
				pKind->pfnWrite( key, here.fields, pData, uiLength );
			}
			if ( ubFlags & STRAT_REPAIR )
			{
				BOOLEAN fSame = MakeEntity( *pKind, key, after ) && after.uiCheck == uiHostHash;
				guiClientRepairs++;
				if ( fSame )
					guiClientRepairsMatched++;
				DesyncCountRepair( fSame );
				Log( "client: seq %u strat repair %s%s: %s", msg.Seq(), pKind->pName, sKey.c_str(),
					fSame ? "now the same as the host" : "STILL DIFFERS from the host" );
			}
		}
	}

	static void ClientApplyCheck( CoopReader &msg )
	{
		UINT32						uiCheck = msg.U32();
		UINT8						ubKinds = msg.U8();
		std::vector<const KIND *>	differ;
		std::string					sDiffer;

		for ( UINT8 k = 0; k < ubKinds; k++ )
		{
			UINT8	ubID = msg.U8();
			UINT32	uiHash = msg.U32();
			UINT16	usCount = msg.U16();
			if ( !msg.OK() )
			{
				Log( "client: seq %u bad STRAT_CHECK", msg.Seq() );
				return;
			}
			const KIND *pKind = FindKind( ubID );
			if ( pKind == NULL )
				continue;
			// while this player plots a route its live paths are its plot, not the host's (sent at the confirm).
			if ( pKind->ubID == KIND_PATH && MapCmdsClientPlotting() )
			{
				Log( "client: seq %u strat check %u: path kind not compared (plotting a route here)", msg.Seq(), uiCheck );
				continue;
			}
			UINT32 uiCount = 0;
			if ( KindHash( *pKind, uiCount, NULL ) == uiHash )
				continue;
			differ.push_back( pKind );
			sDiffer += std::string( sDiffer.empty() ? "" : ", " ) + pKind->pName + " (host " + std::to_string( usCount ) + " entities, here " +
				std::to_string( uiCount ) + ")";
		}
		guiClientChecks++;
		if ( differ.empty() )
		{
			guiClientChecksMatched++;
			Log( "client: seq %u strat check %u: %u kinds match", msg.Seq(), uiCheck, (UINT32)ubKinds );
			return;
		}
		Log( "client: seq %u strat check %u: differ: %s", msg.Seq(), uiCheck, sDiffer.c_str() );

		CoopWriter out( COOP_MSG_STRAT_REPORT, NextSeq() );
		out.U32( uiCheck );
		out.U8( (UINT8)differ.size() );
		for ( size_t k = 0; k < differ.size(); k++ )
		{
			std::vector<ENTITY>	entities;
			UINT32				uiCount = 0;
			KindHash( *differ[k], uiCount, &entities );
			if ( entities.size() > MAX_REPORT_ENTITIES )
				entities.resize( MAX_REPORT_ENTITIES );
			out.U8( differ[k]->ubID );
			out.U16( (UINT16)entities.size() );
			for ( size_t i = 0; i < entities.size(); i++ )
			{
				out.U32( entities[i].key.first );
				out.U32( entities[i].key.second );
				out.U32( entities[i].uiCheck );
				if ( differ[k]->fFields )
					Log( "client: strat check %u: here %s%s: %s", uiCheck, differ[k]->pName, KeyText( *differ[k], entities[i].key ).c_str(),
						GroupFieldsText( entities[i].fields ).c_str() );
			}
		}
		SendToHost( out );
	}

	BOOLEAN StratGroupsClientApply( CoopReader &msg )
	{
		if ( msg.Type() == COOP_MSG_STRAT )
			ClientApplyStrat( msg );
		else if ( msg.Type() == COOP_MSG_STRAT_CHECK )
			ClientApplyCheck( msg );
		else
			return FALSE;
		return TRUE;
	}

	void StratGroupsStop()
	{
		if ( IsHost() )
			LogStats( "until co-op stopped" );
		else if ( guiClientChecks > 0 || guiClientRepairs > 0 )
			Log( "client: strat checks %u, %u matched; strat repairs %u, %u matched", guiClientChecks, guiClientChecksMatched,
				guiClientRepairs, guiClientRepairsMatched );
		gShadow.clear();
		gfShadowValid = FALSE;
		guiLastScan = 0;
		guiLastCheck = 0;
		gfWasStrategic = FALSE;
		guiStatsSince = 0;
		guiClientChecks = 0;
		guiClientChecksMatched = 0;
		guiClientRepairs = 0;
		guiClientRepairsMatched = 0;
	}
}
