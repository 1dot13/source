#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "Interface.h"
#include "Dialogue Control.h"
#include "Isometric Utils.h"
#include "Items.h"
#include "Map Information.h"
#include "opplist.h"
#include "Overhead.h"
#include "Soldier Add.h"
#include "Soldier Control.h"
#include "Soldier Create.h"
#include "Soldier Functions.h"
#include "strategic.h"
#include "strategicmap.h"
#include "worlddef.h"
#include "Timer Control.h"
#include "Vehicles.h"
#include "Squads.h"
#include "Assignments.h"
#include "GameSettings.h"
#include "Interface Panels.h"

extern UINT32 guiLastTacticalRealTime;		// Strategic/Strategic Turns.cpp (no header): the last real-time turn

// Soldiers on the clients, beside CoopWorld.cpp's tiles, stops and sight. Facing and stance (POSE
// before) come as the host's animations and facing changes: CoopAnim.cpp.
//
// - Vitals (life, max life, bleeding, breath, max breath, breath loss, action points of every soldier, all teams) are
//   the vitals group of STATE (CoopGroups.cpp). They are results: on a client DeductPoints does
//   nothing (ClientSkipsHostLogic), and the real-time turn that restores breath and makes wounds bleed runs only on
//   the host. Not cosmetic: walk speed depends on breath and life (CalculateSoldierAniSpeed).
// - SOLDIER_NEW / SOLDIER_GONE: soldiers of the other teams (enemies, creatures, militia, civilians) that come into
//   the host's sector during play (reinforcements, "/enemy") or leave it (removed, killed: no corpse on the client
//   yet). NEW carries the savegame's data of the soldier (SyncSoldierToBytes); the client makes it and places it
//   at the host's tile. Player mercs are not sent this way (recruiting: MERC_NEW, CoopLaptop.cpp); vehicles neither.
// - MERC_PLACED: a player merc the host's engine put into the loaded sector (a group's arrival, a hired merc's arrival,
//   reinforcements, ...: every caller ends in UpdateMercInSector, Strategic/strategicmap.cpp:3241, whose tile comes
//   from a search over the occupied tiles). The client has the soldier already (save, MERC_NEW, STRAT): it gets the
//   host's tile, level and facing and places it there. Leaving is STRAT's "insector" 1 -> 0 (CoopStratGroups.cpp).
//   A player soldier the clients do not have yet (a recruited NPC or a vehicle taken over in tactical: the engine's
//   ChangeSoldierTeam makes a new soldier) goes first: the host flushes the team's strategic kinds
//   (StratGroupsFlushTeam: MERC_NEW, then squads, merc, vehicle entries), the client places a MERC_NEW soldier that
//   is in its loaded sector (CoopLaptop.cpp). The old soldier's SOLDIER_GONE goes before (HostCheckGone;
//   other teams' vehicles are tracked like any soldier).
// - VEHICLE_SEAT: a player merc's seat (vehicle, driver) changed, whatever the cause (tactical entry and
//   exit, an assignment, strategic code): the host's check runs in the scan and before each ANIM of the merc
//   (SoldiersHostAnnounce), so the seat comes before the animations of the exit. After the team flush (the vehicle
//   kind carries the passenger list). The client takes the merc off its tile (in) or places it at the host's (out).
// - NOISE: feedback only the host's logic makes (noise is host-only): "X hears a noise". The client replays the
//   engine's own function (its quote comes as QUOTE, CoopQuotes.cpp). Sent after the SIGHT changes of the same moment
//   and not kept for a sync. (Quotes on spotting enemies: QUOTE.)
//
// The host's records follow the game even with no client, so a client that joins misses nothing between the sync
// save and the next check. A new sector starts them over without sending (a client gets a new sector by sync).
//
// Chat test aids (host): "/pose <soldier> <direction 0-7> <stand|crouch|prone>", "/noise <x> <y> [volume]",
// "/remove <soldier>" (not a player merc), "/quote <soldier> <quote>" (a merc says that line).

#define PRESENCE_INTERVAL		100		// ms

// Engine functions without a header (Tactical/opplist.cpp).
void TellPlayerAboutNoise( SOLDIERTYPE *pSoldier, SoldierID ubNoiseMaker, INT32 sGridNo, INT8 bLevel, UINT8 ubVolume, UINT8 ubNoiseType, UINT8 ubNoiseDir, STR16 zNoiseMessage );

namespace coop
{
	struct FEEDBACK
	{
		UINT16		usType;			// COOP_MSG_NOISE
		UINT16		usID;
		UINT32		uiUnique;
		UINT16		usNoiseMaker;
		INT32		sGridNo;
		INT8		bLevel;
		UINT8		ubVolume;
		UINT8		ubNoiseType;
		UINT8		ubNoiseDir;
		BOOLEAN		fText;
		std::string	sText;
	};

	// Host.
	static BOOLEAN					gfShadowValid = FALSE;
	static INT16					gsShadowSectorX = -1, gsShadowSectorY = -1;
	static INT8						gbShadowSectorZ = -1;
	static std::vector<UINT8>		gPresent;			// [soldier] a non-player soldier in the sector...
	static std::vector<UINT32>		gPresentUnique;		// ... with this unique id
	static std::vector<UINT8>		gMercPresent;		// [soldier] a player merc in the sector that the clients have placed
	static std::vector<UINT32>		gMercUnique;		// ... with this unique id
	static std::vector<INT32>		gMercSeat;			// ... in this seat (MercSeat)
	static UINT32					guiLastScan = 0;
	static std::vector<FEEDBACK>	gFeedback;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static const char *HeightName( UINT8 ubHeight )
	{
		return ubHeight == ANIM_STAND ? "stand" : ubHeight == ANIM_CROUCH ? "crouch" : ubHeight == ANIM_PRONE ? "prone" : "?";
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: soldiers coming and going

	static void HostSendNew( SOLDIERTYPE *pSoldier )
	{
		std::vector<UINT8> data;

		if ( !SyncSoldierToBytes( pSoldier, data ) )
		{
			Log( "host: soldier %u could not be written for the clients", (UINT16)pSoldier->ubID );
			return;
		}

		// A vehicle: its list entry first. Creating it reads pVehicleList[ bVehicleID ] (HandleVehicleMovementSound); without the entry the client faulted
		// halfway: the vehicle was there, but on no tile and not drawn.
		if ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE )
			StratGroupsFlushTeam( "SOLDIER_NEW" );
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_SOLDIER_NEW, uiSeq );

		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.Bytes( data.data(), (UINT32)data.size() );
		SendToClients( msg );
		GroupsTakeAsSent( pSoldier );		// the clients have the whole soldier now
		Log( "host: seq %u SOLDIER_NEW %u (team %d) at %d, %u bytes", uiSeq, (UINT16)pSoldier->ubID, pSoldier->bTeam,
			pSoldier->sGridNo, (UINT32)data.size() );
	}

	static void HostSendPlaced( SOLDIERTYPE *pSoldier )
	{
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_MERC_PLACED, uiSeq );

		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.U8( (UINT8)pSoldier->pathing.bLevel );
		msg.U8( pSoldier->ubDirection );
		SendToClients( msg );
		Log( "host: seq %u MERC_PLACED %s (%u) at %d, level %d, direction %u, insertion code %u", uiSeq,
			WideToUtf8( pSoldier->GetName() ).c_str(), (UINT16)pSoldier->ubID, pSoldier->sGridNo, pSoldier->pathing.bLevel,
			pSoldier->ubDirection, pSoldier->ubStrategicInsertionCode );
	}

	// A player merc's seat: -1 on foot, else vehicle id * 2 (+1 driving).
	static INT32 MercSeat( SOLDIERTYPE *pSoldier )
	{
		if ( !( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) || pSoldier->iVehicleId < 0 )
			return -1;
		return pSoldier->iVehicleId * 2 + ( ( pSoldier->flags.uiStatusFlags & SOLDIER_DRIVER ) ? 1 : 0 );
	}

	static void HostSendSeat( SOLDIERTYPE *pSoldier, INT32 iSeat )
	{
		INT8	bVehicle = iSeat < 0 ? -1 : (INT8)( iSeat / 2 );
		UINT8	ubSeat = 0xFF;
		if ( bVehicle >= 0 && pVehicleList != NULL && bVehicle < ubNumberOfVehicles )
		{
			for ( UINT8 i = 0; i < MAXPASSENGERS; i++ )
			{
				if ( pVehicleList[ bVehicle ].pPassengers[i] == pSoldier )
					ubSeat = i;
			}
		}
		StratGroupsFlushTeam( "VEHICLE_SEAT" );		// the vehicle's passenger list and the squads first
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_VEHICLE_SEAT, uiSeq );

		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U8( (UINT8)bVehicle );
		msg.U8( ubSeat );
		msg.U8( iSeat >= 0 && ( iSeat & 1 ) ? 1 : 0 );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.U8( (UINT8)pSoldier->pathing.bLevel );
		msg.U8( pSoldier->ubDirection );
		SendToClients( msg );
		Log( "host: seq %u VEHICLE_SEAT %s (%u): %s vehicle %d, seat %u%s, at %d", uiSeq, WideToUtf8( pSoldier->GetName() ).c_str(),
			(UINT16)pSoldier->ubID, bVehicle >= 0 ? "in" : "out of", bVehicle >= 0 ? bVehicle : pSoldier->iVehicleId, ubSeat,
			iSeat >= 0 && ( iSeat & 1 ) ? " (driver)" : "", pSoldier->sGridNo );
	}

	// A player soldier coming into the sector, or changing seat (fSend: tell the clients). Its values and slots
	// (CoopGroups.cpp) wait for this: SoldiersClientsHave is FALSE until it is sent.
	static void HostCheckMerc( UINT16 usID, BOOLEAN fSend )
	{
		SOLDIERTYPE	*pSoldier = MercPtrs[ usID ];
		BOOLEAN		fHere = MercInLoadedSector( pSoldier ) && pSoldier->bTeam == OUR_TEAM;

		if ( !fHere )
		{
			gMercPresent[ usID ] = 0;
			return;
		}
		INT32 iSeat = MercSeat( pSoldier );
		if ( gMercPresent[ usID ] && gMercUnique[ usID ] == pSoldier->uiUniqueSoldierIdValue )
		{
			if ( gMercSeat[ usID ] == iSeat )
				return;
			gMercSeat[ usID ] = iSeat;		// before sending: the send's ANIM comes back here
			if ( fSend )
				HostSendSeat( pSoldier, iSeat );
			return;
		}
		gMercPresent[ usID ] = 1;
		gMercUnique[ usID ] = pSoldier->uiUniqueSoldierIdValue;
		gMercSeat[ usID ] = iSeat;
		if ( !fSend )
			return;
		// A soldier the clients may not have (recruited, a vehicle taken over): MERC_NEW and its entries first. A merc
		// they have: MERC_PLACED first, then its entries (the client places it from MERC_PLACED;
		// a merc entry with "insector" 1 before it is not applied there. Seen: the team's
		// flush here sent the arriving merc's entry, "insector" 1, first).
		BOOLEAN fKnown = StratGroupsMercKnown( pSoldier ) && iSeat < 0 && !TileIsOutOfBounds( pSoldier->sGridNo );
		if ( !fKnown )
			StratGroupsFlushTeam( "MERC_PLACED" );
		if ( iSeat >= 0 )
		{
			HostSendSeat( pSoldier, iSeat );		// arrived in a vehicle: on no tile
			return;
		}
		if ( TileIsOutOfBounds( pSoldier->sGridNo ) )
		{
			Log( "host: %s (%u) came into the sector on no tile: not sent", WideToUtf8( pSoldier->GetName() ).c_str(), usID );
			return;
		}
		HostSendPlaced( pSoldier );
		if ( fKnown )
			StratGroupsFlushTeam( "after MERC_PLACED" );
		// Its animation now: one set before it was in the sector sent no ANIM (the heli drop's HELIDROP, Merc
		// Entering.cpp: EVENT_InitNewSoldierAnim, then UpdateMercInSector), so the client's merc stood until the desync check.
		AnimChanged( pSoldier );
	}

	static void HostSendGone( UINT16 usID, UINT32 uiUnique )
	{
		GroupsFlush( "SOLDIER_GONE" );		// the last values first, in the host's order
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_SOLDIER_GONE, uiSeq );

		msg.U16( usID );
		msg.U32( uiUnique );
		SendToClients( msg );
		Log( "host: seq %u SOLDIER_GONE %u", uiSeq, usID );
	}

	static BOOLEAN HostTracks( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && pSoldier->bTeam != OUR_TEAM;
	}

	// Every soldier that went; fSend: tell the clients. Always before a coming one: ChangeSoldierTeam removes the old
	// soldier and makes the new one on the same tile, in another slot. A client that still has the old one there finds
	// the tile taken and places the new one beside it.
	static void HostCheckGone( BOOLEAN fSend )
	{
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			if ( !gPresent[i] || ( HostTracks( MercPtrs[i] ) && gPresentUnique[i] == MercPtrs[i]->uiUniqueSoldierIdValue ) )
				continue;
			gPresent[i] = 0;
			if ( fSend )
				HostSendGone( i, gPresentUnique[i] );
		}
	}

	// Soldier usID, if it came; fSend: tell the clients. After HostCheckGone.
	static void HostCheckNew( UINT16 usID, BOOLEAN fSend )
	{
		SOLDIERTYPE	*pSoldier = MercPtrs[ usID ];

		if ( !HostTracks( pSoldier ) || gPresent[ usID ] )
			return;
		gPresent[ usID ] = 1;		// before sending: a vehicle's flush there looks for new soldiers again
		gPresentUnique[ usID ] = pSoldier->uiUniqueSoldierIdValue;
		if ( fSend )
			HostSendNew( pSoldier );
	}

	// Host: the clients have this soldier: a player merc or vehicle (in the save they loaded), or another team's soldier
	// already announced (SOLDIER_NEW, or there when the sector was first seen).
	BOOLEAN SoldiersClientsHave( SOLDIERTYPE *pSoldier )
	{
		UINT16 usID = (UINT16)pSoldier->ubID;
		if ( ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) && pSoldier->bTeam != OUR_TEAM && !gfShadowValid )
			return TRUE;		// from the save (tracked from the first look on)
		if ( pSoldier->bTeam == OUR_TEAM )		// in the sector: once placed there (MERC_PLACED, or there at the first look)
			return !pSoldier->bInSector || !gfShadowValid || !gfWorldLoaded || usID >= gMercPresent.size() || gMercPresent[ usID ];
		return gfShadowValid && usID < gPresent.size() && gPresent[ usID ] && gPresentUnique[ usID ] == pSoldier->uiUniqueSoldierIdValue;
	}

	void SoldiersHostAnnounce( SOLDIERTYPE *pSoldier )
	{
		if ( HostSends() && gfShadowValid && gfWorldLoaded && gsShadowSectorX == gWorldSectorX && gsShadowSectorY == gWorldSectorY &&
			gbShadowSectorZ == gbWorldSectorZ && pSoldier != NULL && pSoldier->ubID < TOTAL_SOLDIERS )
		{
			if ( !SoldiersClientsHave( pSoldier ) )
				HostCheckGone( TRUE );
			HostCheckNew( pSoldier->ubID, TRUE );
			HostCheckMerc( pSoldier->ubID, TRUE );		// a seat change before the merc's animations (VEHICLE_SEAT)
		}
	}

	static void HostScan()
	{
		BOOLEAN fSend = HostSends();

		if ( !gfWorldLoaded || gsShadowSectorX != gWorldSectorX || gsShadowSectorY != gWorldSectorY || gbShadowSectorZ != gbWorldSectorZ )
		{
			gfShadowValid = FALSE;
			gsShadowSectorX = gWorldSectorX;
			gsShadowSectorY = gWorldSectorY;
			gbShadowSectorZ = gbWorldSectorZ;
		}
		if ( !gfWorldLoaded )
			return;

		// First look at this sector: take what is there without sending.
		BOOLEAN fFirst = !gfShadowValid;
		if ( fFirst )
		{
			gPresent.assign( TOTAL_SOLDIERS, 0 );
			gPresentUnique.assign( TOTAL_SOLDIERS, 0 );
			gMercPresent.assign( TOTAL_SOLDIERS, 0 );
			gMercUnique.assign( TOTAL_SOLDIERS, 0 );
			gMercSeat.assign( TOTAL_SOLDIERS, -1 );
			gfShadowValid = TRUE;
		}
		fSend = fSend && !fFirst;

		// Every going first (HostCheckGone), then the coming ones, then the player soldiers.
		HostCheckGone( fSend );
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
			HostCheckNew( i, fSend );
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
			HostCheckMerc( i, fSend );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: feedback

	void HeardNoise( SOLDIERTYPE *pSoldier, UINT16 usNoiseMaker, INT32 sGridNo, INT8 bLevel, UINT8 ubVolume, UINT8 ubNoiseType,
		UINT8 ubNoiseDir, const CHAR16 *pMessage )
	{
		if ( !HostSends() || pSoldier == NULL || !pSoldier->bActive )
			return;

		FEEDBACK f;
		f.usType = COOP_MSG_NOISE;
		f.usID = pSoldier->ubID;
		f.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		f.usNoiseMaker = usNoiseMaker;
		f.sGridNo = sGridNo;
		f.bLevel = bLevel;
		f.ubVolume = ubVolume;
		f.ubNoiseType = ubNoiseType;
		f.ubNoiseDir = ubNoiseDir;
		f.fText = pMessage != NULL;
		f.sText = pMessage != NULL ? WideToUtf8( pMessage ) : "";
		gFeedback.push_back( f );
	}

	static void HostSendFeedback()
	{
		if ( gFeedback.empty() )
			return;
		if ( !HostSends() )
		{
			gFeedback.clear();
			return;
		}

		// Who sees whom first. The groups too: send order = host order.
		WorldFlushSight();
		GroupsFlush( "NOISE" );

		for ( size_t i = 0; i < gFeedback.size(); i++ )
		{
			const FEEDBACK	&f = gFeedback[i];
			UINT32			uiSeq = NextSeq();
			CoopWriter		msg( f.usType, uiSeq );

			msg.U16( f.usID );
			msg.U32( f.uiUnique );
			msg.U16( f.usNoiseMaker );
			msg.U32( (UINT32)f.sGridNo );
			msg.U8( (UINT8)f.bLevel );
			msg.U8( f.ubVolume );
			msg.U8( f.ubNoiseType );
			msg.U8( f.ubNoiseDir );
			msg.U8( f.fText ? 1 : 0 );
			msg.Str( f.sText, COOP_MAX_TEXT_LENGTH );
			Log( "host: seq %u NOISE soldier %u heard %u at %d, volume %u, type %u, dir %u", uiSeq, f.usID, f.usNoiseMaker,
				f.sGridNo, f.ubVolume, f.ubNoiseType, f.ubNoiseDir );
			SendToClients( msg );
		}
		gFeedback.clear();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientApplyNew( CoopReader &msg )
	{
		UINT16		usID = msg.U16();
		UINT32		uiUnique = msg.U32();
		INT16		sSectorX = (INT16)msg.U16();
		INT16		sSectorY = (INT16)msg.U16();
		INT8		bSectorZ = (INT8)msg.U8();
		INT32		sGridNo = (INT32)msg.U32();
		UINT32		uiLength = 0;
		const UINT8	*pData = msg.Bytes( uiLength, 1024 * 1024 );

		if ( !msg.OK() || usID >= TOTAL_SOLDIERS || TileIsOutOfBounds( sGridNo ) || pData == NULL )
		{
			Log( "client: bad SOLDIER_NEW from the host" );
			return;
		}
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
		{
			Log( "client: seq %u SOLDIER_NEW %u for another sector, skipped", msg.Seq(), usID );
			return;
		}

		SOLDIERTYPE *pOld = MercPtrs[ usID ];
		if ( pOld->bActive && pOld->uiUniqueSoldierIdValue == uiUnique )
		{
			Log( "client: seq %u SOLDIER_NEW %u: already here", msg.Seq(), usID );
			return;
		}
		if ( pOld->bActive && pOld->bTeam == OUR_TEAM )
		{
			Log( "client: seq %u SOLDIER_NEW %u: that slot holds a player merc here, skipped", msg.Seq(), usID );
			return;
		}

		SOLDIERTYPE *pSoldier = SyncSoldierFromBytes( pData, uiLength );
		if ( pSoldier == NULL )
			return;
		if ( pSoldier->ubID != usID || pSoldier->uiUniqueSoldierIdValue != uiUnique )
			Log( "client: seq %u SOLDIER_NEW %u came out as soldier %u, unique %u (host %u)", msg.Seq(), usID,
				(UINT16)pSoldier->ubID, pSoldier->uiUniqueSoldierIdValue, uiUnique );

		// Into the world at the host's tile, as a soldier placed by grid number.
		pSoldier->sInsertionGridNo = sGridNo;
		pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
		pSoldier->ubInsertionDirection = pSoldier->ubDirection;
		AddSoldierToSectorNoCalculateDirection( pSoldier->ubID );
		Log( "client: seq %u SOLDIER_NEW %u (team %d) placed at %d (host %d), %u bytes", msg.Seq(), (UINT16)pSoldier->ubID,
			pSoldier->bTeam, pSoldier->sGridNo, sGridNo, uiLength );
	}

	// A player merc the host's engine put into the loaded sector. As ClientApplyNew, by grid number: with
	// INSERTION_CODE_GRIDNO InternalAddSoldierToSector (Tactical/Soldier Add.cpp:1134) searches from the host's tile
	// (free here: it is the tile) and keeps the soldier's own direction and animation (:1323).
	static void ClientApplyPlaced( CoopReader &msg )
	{
		UINT16		usID = msg.U16();
		UINT32		uiUnique = msg.U32();
		INT16		sSectorX = (INT16)msg.U16();
		INT16		sSectorY = (INT16)msg.U16();
		INT8		bSectorZ = (INT8)msg.U8();
		INT32		sGridNo = (INT32)msg.U32();
		INT8		bLevel = (INT8)msg.U8();
		UINT8		ubDirection = msg.U8();

		if ( !msg.OK() || usID >= TOTAL_SOLDIERS || TileIsOutOfBounds( sGridNo ) || ubDirection >= NUM_WORLD_DIRECTIONS )
		{
			Log( "client: bad MERC_PLACED from the host" );
			return;
		}
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
		{
			Log( "client: seq %u MERC_PLACED %u for another sector, skipped (that sector comes by sync)", msg.Seq(), usID );
			return;
		}
		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		if ( !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != uiUnique )
		{
			Log( "client: seq %u MERC_PLACED %u: no such merc here (active %d, team %d, unique %u, host %u)", msg.Seq(), usID,
				pSoldier->bActive, pSoldier->bTeam, pSoldier->uiUniqueSoldierIdValue, uiUnique );
			return;
		}
		if ( MercInLoadedSector( pSoldier ) )
		{
			Log( "client: seq %u MERC_PLACED %s: already in the sector here, at %d (host %d)", msg.Seq(),
				WideToUtf8( pSoldier->GetName() ).c_str(), pSoldier->sGridNo, sGridNo );
			return;
		}

		// Its sector now, not with the STRAT entry that follows: the engine's placement calls CheckForAndAddMercToTeamPanel,
		// which takes a merc of another sector out of MercSlots again. Without its slot no frame ran: an arrived merc stood
		// or walked on the spot here and was put on the host's tile once a second.
		pSoldier->sSectorX = sSectorX;
		pSoldier->sSectorY = sSectorY;
		pSoldier->bSectorZ = bSectorZ;
		pSoldier->flags.fBetweenSectors = FALSE;
		pSoldier->pathing.bLevel = bLevel;
		pSoldier->ubDirection = ubDirection;
		pSoldier->ubInsertionDirection = ubDirection;
		pSoldier->sInsertionGridNo = sGridNo;
		pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
		pSoldier->usStrategicInsertionData = (UINT16)sGridNo;
		AddSoldierToSectorNoCalculateDirection( pSoldier->ubID );
		Log( "client: seq %u MERC_PLACED %s (%u) placed at %d, level %d, direction %u (host %d, %d, %u)%s", msg.Seq(),
			WideToUtf8( pSoldier->GetName() ).c_str(), usID, pSoldier->sGridNo, pSoldier->pathing.bLevel, pSoldier->ubDirection,
			sGridNo, bLevel, ubDirection, pSoldier->sGridNo != sGridNo ? ": ANOTHER TILE" : "" );
	}

	// What the engine does with the player's view when its merc gets in (AddSoldierToVehicle, EnterVehicle) or out
	// (ExitVehicle): the vehicle's squad on the team panel, the selected merc again.
	static void ClientSeatView( SOLDIERTYPE *pSoldier, BOOLEAN fIn, INT8 bVehicle )
	{
		fInterfacePanelDirty = DIRTYLEVEL2;
		if ( guiCurrentScreen != GAME_SCREEN )
			return;
		SOLDIERTYPE	*pVehicle = fIn ? GetSoldierStructureForVehicle( bVehicle ) : NULL;
		SoldierID	usSelected = gusSelectedSoldier;
		BOOLEAN		fMine = ControlOwnerOf( pSoldier ) == LocalPlayerID();
		INT8		bSquad = fIn ? ( pVehicle != NULL ? pVehicle->bAssignment : NO_ASSIGNMENT ) : pSoldier->bAssignment;
		if ( bSquad >= ON_DUTY )
			return;
		if ( fIn && fMine && usSelected == pSoldier->ubID )
		{
			SetCurrentInterfacePanel( TEAM_PANEL );
			SetCurrentSquad( bSquad, TRUE );
		}
		else if ( !fIn && fMine && ( usSelected == pSoldier->ubID || gGameExternalOptions.fPassengerLeavingSwitchToNewSquad ) )
		{
			SetCurrentSquad( bSquad, TRUE );		// the vehicle's squad may be gone
			usSelected = pSoldier->ubID;
		}
		else
			SetCurrentSquad( CurrentSquad(), TRUE );		// its slots on the panel
		if ( usSelected != NOBODY )
			SelectSoldier( usSelected, FALSE, TRUE );
		Log( "client: my view: squad %d, selected %d", CurrentSquad(), gusSelectedSoldier != NOBODY ? (INT32)(UINT16)gusSelectedSoldier : -1 );
	}

	// The host's seat change (VEHICLE_SEAT). Display only, as the engine's AddSoldierToVehicle and ExitVehicle leave the
	// soldier: in: off its tile, the seat flag, its vehicle; out: no flag, placed at the host's tile. The passenger list
	// and the squads came just before (the team flush's STRAT entries).
	static void ClientApplySeat( CoopReader &msg )
	{
		UINT16		usID = msg.U16();
		UINT32		uiUnique = msg.U32();
		INT16		sSectorX = (INT16)msg.U16();
		INT16		sSectorY = (INT16)msg.U16();
		INT8		bSectorZ = (INT8)msg.U8();
		INT8		bVehicle = (INT8)msg.U8();
		UINT8		ubSeat = msg.U8();
		BOOLEAN		fDriver = msg.U8() ? TRUE : FALSE;
		INT32		sGridNo = (INT32)msg.U32();
		INT8		bLevel = (INT8)msg.U8();
		UINT8		ubDirection = msg.U8();

		if ( !msg.OK() || usID >= TOTAL_SOLDIERS || ubDirection >= NUM_WORLD_DIRECTIONS )
		{
			Log( "client: bad VEHICLE_SEAT from the host" );
			return;
		}
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
		{
			Log( "client: seq %u VEHICLE_SEAT %u for another sector, skipped (that sector comes by sync)", msg.Seq(), usID );
			return;
		}
		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		if ( !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != uiUnique )
		{
			Log( "client: seq %u VEHICLE_SEAT %u: no such merc here", msg.Seq(), usID );
			return;
		}
		if ( bVehicle >= 0 )
		{
			if ( pVehicleList == NULL || bVehicle >= ubNumberOfVehicles || !pVehicleList[ bVehicle ].fValid )
			{
				Log( "client: seq %u VEHICLE_SEAT %s: vehicle %d not here", msg.Seq(), WideToUtf8( pSoldier->GetName() ).c_str(), bVehicle );
				return;
			}
			if ( !( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) )
				pSoldier->RemoveSoldierFromGridNo();
			pSoldier->flags.uiStatusFlags &= ~( SOLDIER_DRIVER | SOLDIER_PASSENGER );
			pSoldier->flags.uiStatusFlags |= fDriver ? SOLDIER_DRIVER : SOLDIER_PASSENGER;
			pSoldier->iVehicleId = bVehicle;
			pSoldier->bInSector = TRUE;
			if ( ubSeat < MAXPASSENGERS )
				pVehicleList[ bVehicle ].pPassengers[ ubSeat ] = pSoldier;
			if ( fDriver )
				pVehicleList[ bVehicle ].ubDriver = pSoldier->ubID;
			if ( !TileIsOutOfBounds( sGridNo ) )
				pSoldier->sGridNo = sGridNo;
			if ( GetSoldierStructureForVehicle( bVehicle ) != NULL )
				UpdateAllVehiclePassengersGridNo( GetSoldierStructureForVehicle( bVehicle ) );
			ClientSeatView( pSoldier, TRUE, bVehicle );
			Log( "client: seq %u VEHICLE_SEAT %s (%u) in vehicle %d, seat %u%s", msg.Seq(), WideToUtf8( pSoldier->GetName() ).c_str(),
				usID, bVehicle, ubSeat, fDriver ? " (driver)" : "" );
			return;
		}

		// Out: off the seat, then onto the host's tile as a placed merc (as ClientApplyPlaced).
		if ( pVehicleList != NULL && pSoldier->iVehicleId >= 0 && pSoldier->iVehicleId < ubNumberOfVehicles )
		{
			VEHICLETYPE &v = pVehicleList[ pSoldier->iVehicleId ];
			for ( int i = 0; i < MAXPASSENGERS; i++ )
			{
				if ( v.pPassengers[i] == pSoldier )
					v.pPassengers[i] = NULL;
			}
			if ( v.ubDriver == pSoldier->ubID )
				v.ubDriver = NOBODY;
		}
		BOOLEAN fWasSeated = ( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) != 0;
		pSoldier->flags.uiStatusFlags &= ~( SOLDIER_DRIVER | SOLDIER_PASSENGER );
		pSoldier->iVehicleId = -1;
		if ( TileIsOutOfBounds( sGridNo ) )
		{
			// Killed in it: dead in a destroyed vehicle, a merc is on no tile and has no corpse (TurnSoldierIntoCorpse, NO_CORPSE).
			pSoldier->RemoveSoldierFromGridNo();
			Log( "client: seq %u VEHICLE_SEAT %s out of the vehicle on no tile", msg.Seq(), WideToUtf8( pSoldier->GetName() ).c_str() );
			return;
		}
		if ( fWasSeated && pSoldier->bInSector )
		{
			// As the engine (ExitVehicle): onto exactly that tile, its seat's, also where a placed merc would look for a free one.
			INT16 sX, sY;
			ConvertGridNoToCenterCellXY( sGridNo, &sX, &sY );
			pSoldier->pathing.bLevel = bLevel;
			pSoldier->EVENT_SetSoldierPosition( sX, sY );
			pSoldier->EVENT_SetSoldierDirection( ubDirection );
		}
		else if ( !pSoldier->bInSector )
		{
			pSoldier->bInSector = FALSE;
			pSoldier->pathing.bLevel = bLevel;
			pSoldier->ubDirection = ubDirection;
			pSoldier->ubInsertionDirection = ubDirection;
			pSoldier->sInsertionGridNo = sGridNo;
			pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
			pSoldier->usStrategicInsertionData = (UINT16)sGridNo;
			AddSoldierToSectorNoCalculateDirection( pSoldier->ubID );
		}
		ClientSeatView( pSoldier, FALSE, -1 );
		Log( "client: seq %u VEHICLE_SEAT %s (%u) out, at %d (host %d)", msg.Seq(), WideToUtf8( pSoldier->GetName() ).c_str(), usID,
			pSoldier->sGridNo, sGridNo );
	}

	static void ClientApplyGone( CoopReader &msg )
	{
		UINT16 usID = msg.U16();
		UINT32 uiUnique = msg.U32();

		if ( !msg.OK() || usID >= TOTAL_SOLDIERS )
			return;

		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		if ( !pSoldier->bActive || pSoldier->uiUniqueSoldierIdValue != uiUnique || pSoldier->bTeam == OUR_TEAM )
		{
			Log( "client: seq %u SOLDIER_GONE %u: not here", msg.Seq(), usID );
			return;
		}
		UINT16 usWasAnim = pSoldier->usAnimState, usWasStep = pSoldier->usAniCode;		// diagnostic: a death not played out
		UINT16 usWasCode = usWasStep < MAX_FRAMES_PER_ANIM ? gusAnimInst[ usWasAnim ][ usWasStep ] : 0;
		TacticalRemoveSoldier( usID );
		Log( "client: seq %u SOLDIER_GONE %u removed (was animation %u at step %u, code %u)", msg.Seq(), usID, usWasAnim,
			usWasStep, usWasCode );
	}

	// The engine's own function, with the host's arguments.
	static void ClientApplyNoise( CoopReader &msg )
	{
		UINT16		usID = msg.U16();
		UINT32		uiUnique = msg.U32();
		UINT16		usNoiseMaker = msg.U16();
		INT32		sGridNo = (INT32)msg.U32();
		INT8		bLevel = (INT8)msg.U8();
		UINT8		ubVolume = msg.U8();
		UINT8		ubNoiseType = msg.U8();
		UINT8		ubNoiseDir = msg.U8();
		UINT8		ubText = msg.U8();
		std::string	sText = msg.Str( COOP_MAX_TEXT_LENGTH );

		if ( !msg.OK() || usNoiseMaker > TOTAL_SOLDIERS || ubNoiseType >= MAX_NOISES || ubNoiseDir >= NUM_WORLD_DIRECTIONS )
		{
			Log( "client: bad NOISE from the host" );
			return;
		}
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL || pSoldier->bTeam != OUR_TEAM )
			return;

		std::wstring sWide = Utf8ToWide( sText );
		Log( "client: seq %u NOISE soldier %u heard %u at %d, volume %u, type %u", msg.Seq(), usID, usNoiseMaker, sGridNo, ubVolume, ubNoiseType );
		TellPlayerAboutNoise( pSoldier, SoldierID( usNoiseMaker ), sGridNo, bLevel, ubVolume, ubNoiseType, ubNoiseDir,
			ubText ? &sWide[0] : NULL );
	}

	BOOLEAN SoldiersClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_SOLDIER_NEW:	ClientApplyNew( msg );			return TRUE;
			case COOP_MSG_SOLDIER_GONE:	ClientApplyGone( msg );			return TRUE;
			case COOP_MSG_MERC_PLACED:	ClientApplyPlaced( msg );		return TRUE;
			case COOP_MSG_VEHICLE_SEAT:	ClientApplySeat( msg );			return TRUE;
			case COOP_MSG_NOISE:		ClientApplyNoise( msg );		return TRUE;
			default:					return FALSE;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat test aids (host)

	static SOLDIERTYPE *ChatSoldier( INT32 iID )
	{
		if ( iID < 0 || iID >= TOTAL_SOLDIERS || !gfWorldLoaded )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ iID ];
		return ( pSoldier->bActive && pSoldier->bInSector ) ? pSoldier : NULL;
	}

	// As the AI turns a soldier and changes its stance.
	static void HostPose( const std::string &sArgs )
	{
		INT32		iID = -1, iDirection = -1;
		char		zStance[16] = "";
		SOLDIERTYPE	*pSoldier;

		if ( sscanf( sArgs.c_str(), "%d %d %15s", &iID, &iDirection, zStance ) != 3 || ( pSoldier = ChatSoldier( iID ) ) == NULL ||
			iDirection < 0 || iDirection >= NUM_WORLD_DIRECTIONS )
		{
			ShowStatus( "Usage: /pose <soldier> <direction 0-7> <stand|crouch|prone>" );
			return;
		}
		// "fallen", "fallenback": as UB's crash landing leaves the mercs (Soldier Add.cpp:1687-1696, Ja25_Tactical.cpp
		// HandleInitialEventsInHeliCrash: no APs); the host's real-time turn gets them up (BeginSoldierGetup).
		BOOLEAN fBack = _stricmp( zStance, "fallenback" ) == 0;
		if ( fBack || _stricmp( zStance, "fallen" ) == 0 )
		{
			pSoldier->EVENT_SetSoldierDirection( (UINT16)iDirection );
			pSoldier->pathing.bDesiredDirection = (INT8)iDirection;
			pSoldier->EVENT_InitNewSoldierAnim( fBack ? FALLBACKHIT_STOP : STAND_FALLFORWARD_STOP, 1, TRUE );
			pSoldier->bCollapsed = TRUE;
			pSoldier->bActionPoints = 0;
			// The next real-time turn (it gets them up) a full turn away, as after a sector load (Strategic Turns.cpp:29).
			guiLastTacticalRealTime = GetJA2Clock();
			ShowStatus( "Soldier %d: direction %d, %s.", iID, iDirection, zStance );
			return;
		}
		UINT8 ubHeight = _stricmp( zStance, "stand" ) == 0 ? ANIM_STAND : _stricmp( zStance, "crouch" ) == 0 ? ANIM_CROUCH :
			_stricmp( zStance, "prone" ) == 0 ? ANIM_PRONE : 0;
		if ( ubHeight == 0 )
		{
			ShowStatus( "Usage: /pose <soldier> <direction 0-7> <stand|crouch|prone|fallen|fallenback>" );
			return;
		}
		if ( gAnimControl[ pSoldier->usAnimState ].ubEndHeight != ubHeight )
		{
			if ( !IsValidStance( pSoldier, (INT8)ubHeight ) )
			{
				ShowStatus( "/pose: soldier %d cannot %s there.", iID, zStance );
				return;
			}
			pSoldier->ChangeSoldierStance( ubHeight );
		}
		pSoldier->EVENT_SetSoldierDesiredDirection( (UINT16)iDirection );
		ShowStatus( "Soldier %d: direction %d, %s.", iID, iDirection, HeightName( ubHeight ) );
	}

	static void HostNoise( const std::string &sArgs )
	{
		INT32 iX = -1, iY = -1, iVolume = 6;

		if ( sscanf( sArgs.c_str(), "%d %d %d", &iX, &iY, &iVolume ) < 2 || iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS ||
			iVolume < 1 || iVolume > 50 || !gfWorldLoaded )
		{
			ShowStatus( "Usage: /noise <x> <y> [volume 1-50] (a tile of the loaded sector)" );
			return;
		}
		INT32 sGridNo = iY * WORLD_COLS + iX;
		MakeNoise( NOBODY, sGridNo, 0, gpWorldLevelData[ sGridNo ].ubTerrainID, (UINT8)iVolume, NOISE_UNKNOWN );
		ShowStatus( "Noise at %d,%d, volume %d.", iX, iY, iVolume );
	}

	static void HostRemove( const std::string &sArgs )
	{
		INT32		iID = -1;
		SOLDIERTYPE	*pSoldier;

		if ( sscanf( sArgs.c_str(), "%d", &iID ) != 1 || ( pSoldier = ChatSoldier( iID ) ) == NULL || pSoldier->bTeam == OUR_TEAM )
		{
			ShowStatus( "Usage: /remove <soldier> (not a player merc)" );
			return;
		}
		TacticalRemoveSoldier( (UINT16)iID );
		ShowStatus( "Soldier %d removed.", iID );
	}

	// Test aid: put a new item into a slot of a soldier here; the clients get it as SLOT.
	static void HostItem( const std::string &sArgs )
	{
		INT32		iID = -1, iSlot = -1, iItem = -1;
		SOLDIERTYPE	*pSoldier;

		if ( sscanf( sArgs.c_str(), "%d %d %d", &iID, &iSlot, &iItem ) != 3 || ( pSoldier = ChatSoldier( iID ) ) == NULL ||
			iSlot < 0 || iSlot >= (INT32)pSoldier->inv.size() || iItem < 0 || iItem >= MAXITEMS )
		{
			ShowStatus( "Usage: /item <soldier> <slot> <item> (item 0: empty the slot)" );
			return;
		}
		if ( iItem == 0 )
			pSoldier->inv[ iSlot ].initialize();
		else if ( !CreateItem( (UINT16)iItem, 100, &pSoldier->inv[ iSlot ] ) )
		{
			ShowStatus( "/item: item %d could not be made.", iItem );
			return;
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		ShowStatus( "/item: soldier %d slot %d now item %d.", iID, iSlot, iItem );
	}

	static void HostQuote( const std::string &sArgs )
	{
		INT32		iID = -1, iQuote = -1;
		SOLDIERTYPE	*pSoldier;

		if ( sscanf( sArgs.c_str(), "%d %d", &iID, &iQuote ) != 2 || ( pSoldier = ChatSoldier( iID ) ) == NULL || pSoldier->bTeam != OUR_TEAM || iQuote < 0 )
		{
			ShowStatus( "Usage: /quote <soldier> <quote> (a player merc)" );
			return;
		}
		ShowStatus( "/quote: soldier %d quote %d: %s.", iID, iQuote, TacticalCharacterDialogue( pSoldier, (UINT16)iQuote ) ? "queued" : "not queued" );
	}

	BOOLEAN SoldiersChatCommand( const std::string &sText )
	{
		static const struct { const char *pName; void (*pfnRun)( const std::string & ); } commands[] =
		{
			{ "/pose", HostPose },
			{ "/noise", HostNoise },
			{ "/remove", HostRemove },
			{ "/item", HostItem },
			{ "/quote", HostQuote },
		};

		for ( size_t i = 0; i < sizeof(commands) / sizeof(commands[0]); i++ )
		{
			size_t uiLength = strlen( commands[i].pName );

			if ( sText.compare( 0, uiLength, commands[i].pName ) != 0 || ( sText.size() > uiLength && sText[ uiLength ] != ' ' ) )
				continue;
			if ( IsHost() )
				commands[i].pfnRun( sText.size() > uiLength + 1 ? sText.substr( uiLength + 1 ) : "" );
			else
				ShowStatus( "Only the host can use %s.", commands[i].pName );
			return TRUE;
		}
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void SoldiersUpdate()
	{
		if ( IsHost() )
		{
			if ( GetTickCount() - guiLastScan >= PRESENCE_INTERVAL )
			{
				guiLastScan = GetTickCount();
				HostScan();
			}
			HostSendFeedback();
		}
	}

	void SoldiersFlush()
	{
		if ( !IsHost() )
			return;
		guiLastScan = GetTickCount();
		HostScan();
	}

	void SoldiersStop()
	{
		gfShadowValid = FALSE;
		gFeedback.clear();
	}
}
