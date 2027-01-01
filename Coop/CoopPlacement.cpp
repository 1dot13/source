// Per-player merc placement.
//
// After the pre-battle panel's "go to sector" the host enters the tactical placement (InitTacticalPlacementGUI). Its
// sync is taken while the placement runs and marked so (SYNC_BEGIN); a client's load of it opens its own placement
// screen instead of PrepareLoadedSector. Each player's list holds only its own mercs (PlacesHere). A client's piece
// (map click, Spread, Clear) is shown at once and sent (CMD_PLACE); the host puts it down with the engine's own tile
// search (PutDownSoldierPiece: it sees every merc) and sends the result to everyone (PLACEMENT piece); the client
// snaps to it. Done is a toggle vote (like the end-turn button); a player with nothing to place
// counts as voted. When every player has voted the host closes its placement as single player does (its
// KillTacticalPlacementGUI lifts the other players' pieces too, then PrepareLoadedSector) and syncs every client.
//
// Test aids: "/place <merc> <x> <y>" (this player's merc to that tile, as a map click), "/placedone" (the Done button),
// "/placeclear" (the Clear button), "/placelog" (each side logs the pieces it shows).

#include "CoopInternal.h"
#include "CoopLog.h"

#include <set>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Button System.h"
#include "english.h"
#include "input.h"
#include "Isometric Utils.h"
#include "Overhead.h"
#include "overhead map.h"
#include "Soldier Control.h"
#include "strategicmap.h"
#include "strategic.h"
#include "Tactical Placement GUI.h"
#include "worldman.h"

extern void PutDownMercPiece( INT32 iPlacement );					// Tactical Placement GUI.cpp
extern void ClearPlacementsCallback( GUI_BUTTON *btn, INT32 reason );
extern void SpreadPlacementsCallback( GUI_BUTTON *btn, INT32 reason );
extern BOOLEAN gfOverheadMapDirty;									// overhead map.cpp

namespace coop
{
	enum
	{
		PLACE_PIECE = 0,	// both ways: a merc's piece put down or picked up
		PLACE_DONE,			// client -> host: the Done vote on or off
		PLACE_VOTES,		// host -> clients: who has voted, who takes part
		PLACE_END,			// host -> clients: the host closed the placement; its sync follows
	};

	// Both sides.
	static BOOLEAN					gfApplying = FALSE;		// a piece from the host is put here: not sent back
	static BOOLEAN					gfMyVote = FALSE;		// this player's Done vote (the host's VOTES confirm a client's)
	static UINT32					guiVoteBits = 0;		// the players who voted
	static UINT32					guiPartBits = 0;		// the players who take part
	static BOOLEAN					gfWasActive = FALSE;	// the placement screen was open last frame

	// Host.
	static std::set<UINT8>			gVotes;
	static std::set<UINT16>			gRemote;				// other players' mercs whose piece is down (soldier IDs)
	static BOOLEAN					gfFinishing = FALSE;	// every player voted: the close is the host's own

	static BOOLEAN On()
	{
		return IsActive() && SessionIsConnected();
	}

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return WideToUtf8( pSoldier->GetName() );
	}

	static SOLDIERTYPE *PlacementMerc( UINT16 usID, UINT32 uiUnique )
	{
		if ( usID >= TOTAL_SOLDIERS )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != uiUnique )
			return NULL;
		return pSoldier;
	}

	static UINT32 Bit( UINT8 ubPlayer )
	{
		return ubPlayer < 32 ? ( 1u << ubPlayer ) : 0;
	}

	// Host: the players who place mercs in this battle, and those who take part at all (every joined player).
	static UINT32 HostPlacingBits()
	{
		UINT32 uiBits = 0;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( MercTakesPartInPlacement( pSoldier ) )
				uiBits |= Bit( ControlOwnerOf( pSoldier ) );
		}
		return uiBits;
	}

	static UINT32 HostPlayerBits()
	{
		UINT32 uiBits = 0;
		std::vector<UINT8> players = PlayerIDs();
		for ( size_t i = 0; i < players.size(); i++ )
			uiBits |= Bit( players[i] );
		return uiBits;
	}

	// Voted, or nothing to place.
	static UINT32 HostDoneBits()
	{
		UINT32 uiBits = 0;
		for ( std::set<UINT8>::iterator it = gVotes.begin(); it != gVotes.end(); ++it )
			uiBits |= Bit( *it );
		return uiBits | ( HostPlayerBits() & ~HostPlacingBits() );
	}

	static std::string WaitingText( UINT32 uiDone, UINT32 uiPlayers )
	{
		std::string sText;
		std::vector<UINT8> players = PlayerIDs();
		for ( UINT8 ub = 0; ub < 32; ub++ )
		{
			if ( !( uiPlayers & Bit( ub ) ) || ( uiDone & Bit( ub ) ) )
				continue;
			sText += ( sText.empty() ? "" : ", " ) + PlayerName( ub );
		}
		return sText;
	}

	static void WritePiece( CoopWriter &msg, SOLDIERTYPE *pSoldier, BOOLEAN fPlaced )
	{
		msg.U8( PLACE_PIECE );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( fPlaced ? 1 : 0 );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.U8( pSoldier->ubDirection );
		msg.U8( pSoldier->ubStrategicInsertionCode );
		msg.U32( (UINT32)pSoldier->usStrategicInsertionData );
	}

	static void HostSendPiece( SOLDIERTYPE *pSoldier, BOOLEAN fPlaced, INT32 iPlayer )
	{
		UINT32 uiSeq = NextSeq();
		CoopWriter msg( COOP_MSG_PLACEMENT, uiSeq );
		WritePiece( msg, pSoldier, fPlaced );
		if ( iPlayer < 0 )
			SendToClients( msg );
		else
			SendToPlayer( (UINT8)iPlayer, msg );
		Log( "host: seq %u PLACEMENT piece %s (%u) %s%s%s", uiSeq, Name( pSoldier ).c_str(), (UINT16)pSoldier->ubID,
			fPlaced ? ( "at " + std::to_string( pSoldier->sGridNo ) + ", dir " + std::to_string( pSoldier->ubDirection ) ).c_str() : "picked up",
			iPlayer < 0 ? "" : " to player ", iPlayer < 0 ? "" : std::to_string( iPlayer ).c_str() );
	}

	static void HostSendVotes( INT32 iPlayer )
	{
		UINT32 uiDone = HostDoneBits(), uiPlayers = HostPlayerBits();
		UINT32 uiSeq = NextSeq();
		CoopWriter msg( COOP_MSG_PLACEMENT, uiSeq );
		msg.U8( PLACE_VOTES );
		msg.U32( uiDone );
		msg.U32( uiPlayers );
		if ( iPlayer < 0 )
			SendToClients( msg );
		else
			SendToPlayer( (UINT8)iPlayer, msg );
		guiVoteBits = uiDone;
		guiPartBits = uiPlayers;
		Log( "host: seq %u PLACEMENT votes %08x of %08x; waiting for: %s", uiSeq, uiDone, uiPlayers,
			WaitingText( uiDone, uiPlayers ).c_str() );
	}

	// Host: every player done: close as single player does (the engine's Done path, gfKillTacticalGUI).
	static void HostCheckFinish()
	{
		UINT32 uiPlayers = HostPlayerBits();
		if ( !gfTacticalPlacementGUIActive || gfFinishing || ( HostDoneBits() & uiPlayers ) != uiPlayers )
			return;
		gfFinishing = TRUE;
		gfKillTacticalGUI = 1;
		Log( "host: placement: every player is done: closing" );
	}

	static void ShowWaiting( UINT32 uiDone, UINT32 uiPlayers )
	{
		std::string sWaiting = WaitingText( uiDone, uiPlayers );
		if ( !sWaiting.empty() )
			ShowStatus( "Placement: waiting for %s.", sWaiting.c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine hooks

	BOOLEAN PlacesHere( SOLDIERTYPE *pSoldier )
	{
		if ( !On() )
			return TRUE;
		return ControlOwnerOf( pSoldier ) == LocalPlayerID();
	}

	void PlacementPiece( SOLDIERTYPE *pSoldier, BOOLEAN fPlaced )
	{
		if ( !On() || gfApplying || !gfTacticalPlacementGUIActive || pSoldier == NULL )
			return;
		if ( IsHost() )
		{
			HostSendPiece( pSoldier, fPlaced, -1 );
			return;
		}
		CoopWriter msg( COOP_MSG_CMD_PLACE, NextSeq() );
		msg.U8( PLACE_PIECE );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( fPlaced ? 1 : 0 );
		msg.U8( pSoldier->ubStrategicInsertionCode );
		msg.U32( (UINT32)pSoldier->usStrategicInsertionData );
		SendToHost( msg );
		Log( "client: CMD_PLACE %s (%u) %s (code %u, data %d; shown here at %d)", Name( pSoldier ).c_str(), (UINT16)pSoldier->ubID,
			fPlaced ? "put down" : "picked up", pSoldier->ubStrategicInsertionCode, pSoldier->usStrategicInsertionData,
			fPlaced ? pSoldier->sGridNo : -1 );
	}

	BOOLEAN PlacementHoldsDone()
	{
		if ( !On() )
			return FALSE;
		if ( IsHost() )
		{
			if ( gfFinishing )
				return FALSE;		// every player has voted: the host's close
			BOOLEAN fOn = gVotes.count( 0 ) == 0;
			if ( fOn && !PlacementAllPlaced() )
				return TRUE;
			if ( fOn )
				gVotes.insert( 0 );
			else
				gVotes.erase( 0 );
			gfMyVote = fOn;
			Log( "host: placement: my Done vote %s", fOn ? "on" : "off" );
			HostSendVotes( -1 );
			HostCheckFinish();
			if ( gfFinishing )
			{
				gfKillTacticalGUI = FALSE;	// closing now, from this call
				return FALSE;
			}
			if ( fOn )
				ShowWaiting( guiVoteBits, guiPartBits );
			return TRUE;
		}
		BOOLEAN fOn = !gfMyVote;
		if ( fOn && !PlacementAllPlaced() )
			return TRUE;
		gfMyVote = fOn;
		CoopWriter msg( COOP_MSG_CMD_PLACE, NextSeq() );
		msg.U8( PLACE_DONE );
		msg.U8( fOn ? 1 : 0 );
		SendToHost( msg );
		Log( "client: CMD_PLACE Done vote %s", fOn ? "on" : "off" );
		return TRUE;
	}

	BOOLEAN PlacementLocked()
	{
		return On() && gfMyVote;
	}

	void PlacementFrame()
	{
		if ( !On() )
			return;
		if ( !gfWasActive )
		{
			gfWasActive = TRUE;
			gfMyVote = FALSE;
			gVotes.clear();
			gRemote.clear();
			gfFinishing = FALSE;
			Log( "%s: placement screen open", IsHost() ? "host" : "client" );
			if ( IsHost() )
				HostSendVotes( -1 );
		}
		// The Done button looks pressed while this player's vote stands (as the end-turn button, END_TURN_VOTES).
		UINT32 uiButton = PlacementDoneButton();
		if ( uiButton < ButtonList.size() && ButtonList[ uiButton ] != NULL )
		{
			GUI_BUTTON *pButton = ButtonList[ uiButton ];
			BOOLEAN fDown = ( pButton->uiFlags & BUTTON_CLICKED_ON ) != 0;
			if ( fDown != gfMyVote )
			{
				if ( gfMyVote )
					pButton->uiFlags |= BUTTON_CLICKED_ON;
				else
					pButton->uiFlags &= ~BUTTON_CLICKED_ON;
				pButton->uiFlags |= BUTTON_DIRTY;
			}
		}
		if ( IsHost() )
			HostCheckFinish();
	}

	void PlacementClosing()
	{
		if ( !On() )
		{
			gfWasActive = FALSE;
			return;
		}
		if ( IsHost() )
		{
			// PrepareLoadedSector adds every merc of the sector at its insertion code and data: the other players' pieces
			// are lifted as the engine lifts its own; one never put down (its player left) gets a valid code.
			UINT32 uiLifted = 0, uiFixed = 0;
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			{
				SOLDIERTYPE *pSoldier = id;
				if ( !MercTakesPartInPlacement( pSoldier ) || PlacementIndexOf( pSoldier ) >= 0 )
					continue;
				if ( gRemote.count( (UINT16)pSoldier->ubID ) )
				{
					pSoldier->RemoveSoldierFromGridNo();
					pSoldier->bInSector = FALSE;
					uiLifted++;
				}
				else
				{
					PlacementFixInsertion( pSoldier );
					uiFixed++;
				}
			}
			UINT32 uiSeq = NextSeq();
			CoopWriter msg( COOP_MSG_PLACEMENT, uiSeq );
			msg.U8( PLACE_END );
			SendToClients( msg );
			Log( "host: seq %u PLACEMENT end: %u other players' pieces lifted, %u mercs never placed (entry edge)", uiSeq,
				uiLifted, uiFixed );
			SyncHostPlannedForAll( "the merc placement is over" );
		}
		else
			Log( "client: placement screen closed" );
		gVotes.clear();
		gRemote.clear();
		gfFinishing = FALSE;
		gfMyVote = FALSE;
		gfWasActive = FALSE;
	}

	BOOLEAN PlacementKey( UINT16 usEvent, UINT32 usParam, UINT16 usKeyState )
	{
		if ( !On() )
			return FALSE;
		// The chat (Y on release, as in tactical: HandleTacticalKey).
		if ( usEvent == KEY_UP && usParam == 'y' && !( usKeyState & ( ALT_DOWN | CTRL_DOWN ) ) )
		{
			OpenChat();
			return TRUE;
		}
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: a client's CMD_PLACE

	void PlacementHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		UINT8 ubOp = msg.U8();
		if ( !gfTacticalPlacementGUIActive )
		{
			Log( "host: CMD_PLACE op %u from player %u: no placement here (ignored)", ubOp, ubPlayer );
			return;
		}
		if ( ubOp == PLACE_DONE )
		{
			BOOLEAN fOn = msg.U8() != 0;
			if ( !msg.OK() )
				return;
			if ( fOn )
				gVotes.insert( ubPlayer );
			else
				gVotes.erase( ubPlayer );
			Log( "host: CMD_PLACE from player %u: Done vote %s", ubPlayer, fOn ? "on" : "off" );
			HostSendVotes( -1 );
			HostCheckFinish();
			return;
		}
		if ( ubOp != PLACE_PIECE )
			return Log( "host: CMD_PLACE op %u from player %u: unknown", ubOp, ubPlayer );
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		BOOLEAN	fPlaced = msg.U8() != 0;
		UINT8	ubCode = msg.U8();
		INT32	iData = (INT32)msg.U32();
		if ( !msg.OK() )
			return;
		SOLDIERTYPE *pSoldier = PlacementMerc( usID, uiUnique );
		if ( pSoldier == NULL || !MercTakesPartInPlacement( pSoldier ) || ControlOwnerOf( pSoldier ) != ubPlayer )
		{
			Log( "host: CMD_PLACE from player %u: soldier %u is not that player's merc in this battle (refused)", ubPlayer, usID );
			if ( pSoldier != NULL )
				HostSendPiece( pSoldier, gRemote.count( usID ) != 0, ubPlayer );		// the client snaps back
			return;
		}
		if ( gVotes.count( ubPlayer ) )
		{
			Log( "host: CMD_PLACE from player %u: %s, its Done vote stands (refused)", ubPlayer, Name( pSoldier ).c_str() );
			HostSendPiece( pSoldier, gRemote.count( usID ) != 0, ubPlayer );
			return;
		}
		if ( fPlaced && ubCode != INSERTION_CODE_GRIDNO && ubCode != INSERTION_CODE_CHOPPER && ubCode > INSERTION_CODE_WEST )
		{
			Log( "host: CMD_PLACE from player %u: %s, insertion code %u (refused)", ubPlayer, Name( pSoldier ).c_str(), ubCode );
			HostSendPiece( pSoldier, gRemote.count( usID ) != 0, ubPlayer );
			return;
		}
		if ( gRemote.count( usID ) )
		{
			pSoldier->RemoveSoldierFromGridNo();
			pSoldier->bInSector = FALSE;
			gRemote.erase( usID );
		}
		if ( fPlaced )
		{
			pSoldier->ubStrategicInsertionCode = ubCode;
			pSoldier->usStrategicInsertionData = iData;
			if ( PutDownSoldierPiece( pSoldier ) )
				gRemote.insert( usID );
			else
				Log( "host: CMD_PLACE from player %u: %s: no room near %d", ubPlayer, Name( pSoldier ).c_str(), iData );
		}
		Log( "host: CMD_PLACE from player %u: %s (%u) %s", ubPlayer, Name( pSoldier ).c_str(), usID,
			gRemote.count( usID ) ? ( "put down at " + std::to_string( pSoldier->sGridNo ) ).c_str() : "picked up" );
		gfTacticalPlacementGUIDirty = TRUE;
		gfOverheadMapDirty = TRUE;
		HostSendPiece( pSoldier, gRemote.count( usID ) != 0, -1 );
	}

	// Host: a client loaded a sync taken during the placement: the pieces it holds are the save's; all of them again.
	void PlacementPlayerSynced( UINT8 ubPlayer )
	{
		if ( !IsHost() || !gfTacticalPlacementGUIActive )
			return;
		UINT32 uiCount = 0;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( !MercTakesPartInPlacement( pSoldier ) )
				continue;
			HostSendPiece( pSoldier, pSoldier->bInSector, ubPlayer );
			uiCount++;
		}
		HostSendVotes( ubPlayer );
		Log( "host: placement: player %u synced: %u pieces sent", ubPlayer, uiCount );
	}

	void PlacementPlayerLeft( UINT8 ubPlayer )
	{
		if ( !IsHost() || !gfTacticalPlacementGUIActive )
			return;
		gVotes.erase( ubPlayer );
		Log( "host: placement: player %u left (its vote dropped; its mercs are the host's now)", ubPlayer );
		HostSendVotes( -1 );
		HostCheckFinish();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the host's PLACEMENT (on arrival)

	static void ApplyPiece( SOLDIERTYPE *pSoldier, BOOLEAN fPlaced, INT32 sGridNo, UINT8 ubDirection, UINT8 ubCode, INT32 iData )
	{
		INT32 iIndex = PlacementIndexOf( pSoldier );
		gfApplying = TRUE;
		if ( pSoldier->bInSector )
			pSoldier->RemoveSoldierFromGridNo();
		pSoldier->bInSector = FALSE;
		if ( fPlaced && !TileIsOutOfBounds( sGridNo ) )
		{
			INT16 sCellX, sCellY;
			ConvertGridNoToCellXY( sGridNo, &sCellX, &sCellY );
			pSoldier->ubStrategicInsertionCode = ubCode;
			pSoldier->usStrategicInsertionData = iData;
			pSoldier->EVENT_SetSoldierPosition( (FLOAT)sCellX, (FLOAT)sCellY );
			pSoldier->EVENT_SetSoldierDirection( ubDirection );
			pSoldier->bInSector = TRUE;
		}
		if ( iIndex >= 0 )
			PlacementSetPlaced( iIndex, pSoldier->bInSector );
		gfApplying = FALSE;
		gfTacticalPlacementGUIDirty = TRUE;
		gfOverheadMapDirty = TRUE;
	}

	void PlacementClientReceived( CoopReader &msg )
	{
		UINT8 ubOp = msg.U8();
		if ( ubOp == PLACE_END )
		{
			Log( "client: seq %u PLACEMENT end: the host's sync brings the sector", msg.Seq() );
			ShowStatus( "Placement over: the sector loads." );
			return;
		}
		if ( ubOp == PLACE_VOTES )
		{
			UINT32 uiDone = msg.U32(), uiPlayers = msg.U32();
			if ( !msg.OK() )
				return;
			guiVoteBits = uiDone;
			guiPartBits = uiPlayers;
			gfMyVote = ( uiDone & Bit( LocalPlayerID() ) ) != 0 && gfTacticalPlacementGUIActive && PlacementAllPlaced();
			Log( "client: seq %u PLACEMENT votes %08x of %08x; mine %s; waiting for: %s", msg.Seq(), uiDone, uiPlayers,
				gfMyVote ? "on" : "off", WaitingText( uiDone, uiPlayers ).c_str() );
			if ( gfTacticalPlacementGUIActive && gfMyVote )
				ShowWaiting( uiDone, uiPlayers );
			return;
		}
		if ( ubOp != PLACE_PIECE )
			return;
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		BOOLEAN	fPlaced = msg.U8() != 0;
		INT32	sGridNo = (INT32)msg.U32();
		UINT8	ubDirection = msg.U8();
		UINT8	ubCode = msg.U8();
		INT32	iData = (INT32)msg.U32();
		if ( !msg.OK() )
			return;
		SOLDIERTYPE *pSoldier = PlacementMerc( usID, uiUnique );
		if ( pSoldier == NULL )
			return Log( "client: seq %u PLACEMENT piece of soldier %u: not here", msg.Seq(), usID );
		if ( !gfTacticalPlacementGUIActive )
			return Log( "client: seq %u PLACEMENT piece %s: no placement screen here (the host sends all after my load)", msg.Seq(),
				Name( pSoldier ).c_str() );
		BOOLEAN fMine = PlacementIndexOf( pSoldier ) >= 0;
		INT32 sWas = pSoldier->bInSector ? pSoldier->sGridNo : -1;
		ApplyPiece( pSoldier, fPlaced, sGridNo, ubDirection, ubCode, iData );
		Log( "client: seq %u PLACEMENT piece %s (%u, %s) %s%s", msg.Seq(), Name( pSoldier ).c_str(), usID, fMine ? "mine" : "another player's",
			fPlaced ? ( "at " + std::to_string( sGridNo ) ).c_str() : "picked up",
			fMine && fPlaced && sWas != sGridNo ? ( " (was " + std::to_string( sWas ) + " here)" ).c_str() : "" );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids

	static SOLDIERTYPE *AidMerc( const char *zName )
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && _stricmp( Name( pSoldier ).c_str(), zName ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	BOOLEAN PlacementChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 7, "/place " ) == 0 )
		{
			char zWho[64];
			int iX = -1, iY = -1;
			if ( sscanf( sText.c_str() + 7, "%63s %d %d", zWho, &iX, &iY ) != 3 || iX < 0 || iX >= WORLD_COLS || iY < 0 || iY >= WORLD_ROWS )
				return ShowStatus( "Usage: /place <merc> <x> <y>" ), TRUE;
			SOLDIERTYPE *pSoldier = AidMerc( zWho );
			INT32 iIndex = pSoldier != NULL ? PlacementIndexOf( pSoldier ) : -1;
			if ( !gfTacticalPlacementGUIActive || iIndex < 0 )
				return ShowStatus( "/place: %s is not in my placement list.", zWho ), TRUE;
			if ( PlacementLocked() )
				return ShowStatus( "/place: my Done vote stands." ), TRUE;
			// As a map click on that tile (HandleTacticalPlacementClicksInOverheadMap: a gridno insertion there).
			pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
			pSoldier->usStrategicInsertionData = iY * WORLD_COLS + iX;
			PutDownMercPiece( iIndex );
			Log( "%s: /place %s at %d,%d: shown at %d", IsHost() ? "host" : "client", zWho, iX, iY, pSoldier->bInSector ? pSoldier->sGridNo : -1 );
			ShowStatus( "/place: %s at %d,%d.", zWho, iX, iY );
			return TRUE;
		}
		if ( sText == "/placedone" )
		{
			if ( !gfTacticalPlacementGUIActive )
				return ShowStatus( "/placedone: no placement screen." ), TRUE;
			gfKillTacticalGUI = 1;		// as the Done button (DoneOverheadPlacementClickCallback sets 2, then 1)
			Log( "%s: /placedone", IsHost() ? "host" : "client" );
			ShowStatus( "/placedone: Done pressed." );
			return TRUE;
		}
		if ( sText == "/placeclear" )
		{
			if ( !gfTacticalPlacementGUIActive )
				return ShowStatus( "/placeclear: no placement screen." ), TRUE;
			ClearPlacementsCallback( NULL, MSYS_CALLBACK_REASON_LBUTTON_UP );
			Log( "%s: /placeclear", IsHost() ? "host" : "client" );
			ShowStatus( "/placeclear: Clear pressed." );
			return TRUE;
		}
		if ( sText == "/placespread" )
		{
			if ( !gfTacticalPlacementGUIActive )
				return ShowStatus( "/placespread: no placement screen." ), TRUE;
			SpreadPlacementsCallback( NULL, MSYS_CALLBACK_REASON_LBUTTON_UP );		// the engine's edgepoint search per entry
			Log( "%s: /placespread", IsHost() ? "host" : "client" );
			ShowStatus( "/placespread: Spread pressed." );
			return TRUE;
		}
		if ( sText == "/placelog" )
		{
			std::string sText2;
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			{
				SOLDIERTYPE *pSoldier = id;
				if ( !pSoldier->bActive || !MercTakesPartInPlacement( pSoldier ) )
					continue;
				sText2 += ( sText2.empty() ? "" : ", " ) + Name( pSoldier ) + " " +
					( pSoldier->bInSector ? std::to_string( pSoldier->sGridNo ) : std::string( "-" ) ) +
					( PlacementIndexOf( pSoldier ) >= 0 ? " (mine, code " + std::to_string( PlacementEntryCode( PlacementIndexOf( pSoldier ) ) ) + ")" : "" );
			}
			Log( "%s: /placelog: screen %s, vote %s, votes %08x of %08x: %s", IsHost() ? "host" : "client",
				gfTacticalPlacementGUIActive ? "open" : "closed", gfMyVote ? "on" : "off", guiVoteBits, guiPartBits, sText2.c_str() );
			ShowStatus( "/placelog: logged." );
			return TRUE;
		}
		return FALSE;
	}
}
