#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Game Clock.h"
#include "jascreens.h"
#include "MessageBoxScreen.h"
#include "Overhead.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier macros.h"
#include "Squads.h"
#include "Vehicles.h"
#include "Assignments.h"
#include "strategicmap.h"
#include "Soldier Profile.h"
#include "Interface.h"
#include "Strategic Exit GUI.h"
extern BOOLEAN	gfTacticalIsModal;		// gamescreen.cpp (test aid)
#ifdef JA2UB
#include "Ja25_Tactical.h"
#endif

// Sector exits by any player.
//
// Any player opens single player's exit window (Strategic Exit GUI.cpp) with its options and locks: the engine counts
// every player's mercs (one team), so its locks work across players. Its OK goes to CoopSectorExit:
// - a client sends CMD_SECTOR_EXIT (its selected merc, that merc's squad, direction, exit grid data, all or single,
//   "Go to sector");
// - the host's own exit is checked the same way; with no vote needed the engine goes on as in single player.
// The host checks the exit, then the vote:
// - "Go to sector" needs every player with a merc in the sector in tactical (a player on the map screen or laptop
//   with no merc here does not block; spectators are in tactical anyway): else refused with a line.
// - Voters: the owners of the moved mercs other than the exiting player; with "Go to sector" also every player in
//   tactical. The moved mercs are the engine's (JumpIntoAdjacentSector): "all" the exiting merc's squad, "single" the
//   merc alone.
// - While the vote runs the game is paused (PauseGame and a pause lock: the clock stops, as single player's pauses).
//   Each voter gets a yes/no box (EXIT_VOTE; the host its own box). One "no" cancels the exit (they retry without
//   that merc); all yes runs it (JumpIntoAdjacentSector with the exiting player's merc selected and its squad
//   current). A voter who leaves the session: its mercs went to the host, so the host votes in its place.
// One exit at a time; another player's exit is refused while one is being voted.
// With "Go to sector" the new sector loads on the host and every client follows by the planned sync; a player with no
// merc there stays in tactical as a spectator. Without it the movers go onto the map and nothing reloads.

const char *CoopAidSectorExit( UINT8 ubDirection, INT32 sAdditionalData, BOOLEAN fAll, BOOLEAN fGoto );	// Strategic Exit GUI.cpp

#define EXIT_PAUSE_LOCK		0xC00E0001		// LockPauseState's reason id for the vote

namespace coop
{
	struct EXIT_REQ
	{
		UINT32				uiId;
		UINT8				ubPlayer;			// who leaves
		UINT16				usSel;				// the exiting merc
		UINT32				uiSelUnique;
		INT32				iSquad;				// its squad ("all" moves that squad)
		UINT8				ubDir;
		INT32				sAdd;				// exit grid data
		BOOLEAN				fAll;
		BOOLEAN				fGoto;				// "Go to sector" ticked and allowed (the window's fGotoSector && fGotoSectorText)
		std::set<UINT8>		waiting;			// voters who have not answered
		std::set<UINT8>		voters;
		BOOLEAN				fPaused;			// this vote paused the game
		UINT32				uiStart;
	};

	static BOOLEAN		gfExitPending = FALSE;
	static EXIT_REQ		gExit;
	static UINT32		guiNextExit = 1;

	// Client: the vote box on screen.
	static UINT32		guiClientVote = 0;
	static CHAR16		gzVoteText[ 512 ];

	static const char *DirName( UINT8 ubDir )
	{
		switch ( ubDir )
		{
			case NORTH:				return "north";
			case EAST:				return "east";
			case SOUTH:				return "south";
			case WEST:				return "west";
			case DIRECTION_EXITGRID:	return "an exit grid";
			default:				return "?";
		}
	}

	static std::string MercName( SOLDIERTYPE *p )
	{
		return p != NULL ? WideToUtf8( p->GetName() ) : std::string( "?" );
	}

	// The squad a merc leaves with: in a vehicle the vehicle's (its own assignment says only "vehicle"; OKForSectorExit).
	static INT32 SquadOf( SOLDIERTYPE *p )
	{
		if ( p->bAssignment != VEHICLE || p->iVehicleId < 0 )
			return p->bAssignment;
		SOLDIERTYPE *pVehicle = GetSoldierStructureForVehicle( p->iVehicleId );
		return pVehicle != NULL ? pVehicle->bAssignment : p->bAssignment;
	}

	// The mercs the engine moves (JumpIntoAdjacentSector): "all" the squad, "single" the merc alone.
	static std::vector<SOLDIERTYPE *> Moved( SOLDIERTYPE *pSel, INT32 iSquad, BOOLEAN fAll )
	{
		std::vector<SOLDIERTYPE *> moved;
		if ( !fAll )
		{
			if ( pSel != NULL )
				moved.push_back( pSel );
			return moved;
		}
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *p = id;
			if ( OK_CONTROLLABLE_MERC( p ) && !( p->flags.uiStatusFlags & SOLDIER_VEHICLE ) && SquadOf( p ) == iSquad )
				moved.push_back( p );
		}
		return moved;
	}

	// The players in tactical now (the host too).
	static std::vector<UINT8> PlayersInTactical()
	{
		std::vector<UINT8> who;
		if ( TimePlayerInTactical( LocalPlayerID() ) )
			who.push_back( LocalPlayerID() );
		std::vector<UINT8> clients = ClientPlayerIDs();
		for ( size_t i = 0; i < clients.size(); i++ )
			if ( TimePlayerInTactical( clients[i] ) )
				who.push_back( clients[i] );
		return who;
	}

	// "Go to sector": every player with a merc in the sector must be in tactical. "": nobody blocks.
	static std::string GotoBlockers()
	{
		std::set<UINT8> owners;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *p = id;
			if ( p->bActive && p->bInSector && p->stats.bLife > 0 && !( p->flags.uiStatusFlags & SOLDIER_VEHICLE ) )
				owners.insert( ControlOwnerOf( p ) );
		}
		std::string sWho;
		for ( std::set<UINT8>::iterator it = owners.begin(); it != owners.end(); ++it )
			if ( !TimePlayerInTactical( *it ) )
				sWho += ( sWho.empty() ? "" : ", " ) + PlayerName( *it ) + ( *it != LocalPlayerID() ? TimePlayerAwayText( *it ) :
					guiCurrentScreen == LAPTOP_SCREEN ? std::string( " (on the laptop)" ) : std::string( " (on the map screen)" ) );
		return sWho;
	}

	static void TellAll( const char *pText )
	{
		ShowStatus( "%s", pText );
		std::vector<UINT8> clients = ClientPlayerIDs();
		for ( size_t i = 0; i < clients.size(); i++ )
			SendNotice( clients[i], "%s", pText );
	}

	static void Tell( UINT8 ubPlayer, const char *pText )
	{
		if ( ubPlayer == LocalPlayerID() )
			ShowStatus( "%s", pText );
		else
			SendNotice( ubPlayer, "%s", pText );
	}

	static void EndPause()
	{
		if ( !gExit.fPaused )
			return;
		UnLockPauseState();
		UnPauseGame();
		gExit.fPaused = FALSE;
		Log( "host: exit %u: the vote's pause is over (paused now %u, locked %u)", gExit.uiId, (UINT32)GamePaused(), (UINT32)PauseStateLocked() );
	}

	// Host: run the exit as RemoveSectorExitMenu's OK does, with the exiting merc selected and its squad current.
	static void HostApplyExit( const EXIT_REQ &e )
	{
		SOLDIERTYPE *pSel = WorldSoldier( e.usSel, e.uiSelUnique );
		if ( pSel == NULL || !OK_CONTROLLABLE_MERC( pSel ) )
		{
			Log( "host: exit %u: %s's merc %u is gone; not run", e.uiId, PlayerName( e.ubPlayer ).c_str(), e.usSel );
			Tell( e.ubPlayer, "Co-op: the exit did not run: the merc is no longer there." );
			return;
		}
		SoldierID	usOldSel = gusSelectedSoldier;
		INT32		iOldSquad = iCurrentTacticalSquad;
		gusSelectedSoldier = pSel->ubID;
		if ( e.fAll )
			iCurrentTacticalSquad = e.iSquad;
		UINT8 ubCode = e.fAll ? ( e.fGoto ? JUMP_ALL_LOAD_NEW : JUMP_ALL_NO_LOAD ) : ( e.fGoto ? JUMP_SINGLE_LOAD_NEW : JUMP_SINGLE_NO_LOAD );
		Log( "host: exit %u runs: %s, %s %s (merc %u, squad %d), %s", e.uiId, PlayerName( e.ubPlayer ).c_str(), e.fAll ? "squad" : "merc",
			DirName( e.ubDir ), e.usSel, e.iSquad, e.fGoto ? "the new sector loads" : "onto the map" );
#ifdef JA2UB
		if ( gWorldSectorX == 13 && gWorldSectorY == 10 && gbWorldSectorZ == 0 )
			HandleHowPlayerGotThroughFan();		// as RemoveSectorExitMenu
#endif
		JumpIntoAdjacentSector( e.ubDir, ubCode, e.sAdd );
		if ( !e.fGoto )
		{
			// Nothing reloads: the host's own selection and squad back (if they are still here).
			SOLDIERTYPE *pOld = usOldSel != NOBODY ? (SOLDIERTYPE *)usOldSel : NULL;
			if ( pOld != NULL && OK_CONTROLLABLE_MERC( pOld ) )
				gusSelectedSoldier = usOldSel;
			if ( iOldSquad >= 0 && IsSquadOnCurrentTacticalMap( iOldSquad ) )
				iCurrentTacticalSquad = iOldSquad;
		}
	}

	static void HostOwnVoteAnswered( UINT8 ubExit );

	static void HostAsk( UINT8 ubVoter, const EXIT_REQ &e )
	{
		SOLDIERTYPE *pSel = WorldSoldier( e.usSel, e.uiSelUnique );
		std::vector<SOLDIERTYPE *> moved = Moved( pSel, e.iSquad, e.fAll );
		std::string sMine;
		for ( size_t i = 0; i < moved.size(); i++ )
			if ( ControlOwnerOf( moved[i] ) == ubVoter )
				sMine += ( sMine.empty() ? "" : ", " ) + MercName( moved[i] );
		std::string sText = PlayerName( e.ubPlayer ) + " wants to leave the sector to the " + DirName( e.ubDir ) +
			( e.fGoto ? " and load the next sector (everyone goes)" : "" ) + ( sMine.empty() ? "" : ", with your " + sMine ) + ". Agree?";
		if ( ubVoter == LocalPlayerID() )
		{
			guiClientVote = e.uiId;
			swprintf( gzVoteText, 511, L"%hs", sText.c_str() );
			DoScreenIndependantMessageBox( gzVoteText, MSG_BOX_FLAG_YESNO, HostOwnVoteAnswered );
			Log( "host: exit %u: vote asked of the host: %s", e.uiId, sText.c_str() );
			return;
		}
		CoopWriter msg( COOP_MSG_EXIT_VOTE, NextSeq() );
		msg.U32( e.uiId );
		msg.Str( sText, COOP_MAX_TEXT_LENGTH );
		SendToPlayer( ubVoter, msg );
		Log( "host: exit %u: vote asked of %s: %s", e.uiId, PlayerName( ubVoter ).c_str(), sText.c_str() );
	}

	static void HostRunVoted();

	static void HostVoteAnswer( UINT8 ubVoter, UINT32 uiId, BOOLEAN fYes )
	{
		if ( !gfExitPending || gExit.uiId != uiId || !gExit.waiting.count( ubVoter ) )
		{
			Log( "host: exit vote %u from %s (%s): no such vote open", uiId, PlayerName( ubVoter ).c_str(), fYes ? "yes" : "no" );
			return;
		}
		gExit.waiting.erase( ubVoter );
		Log( "host: exit %u: %s votes %s (%u still to vote)", uiId, PlayerName( ubVoter ).c_str(), fYes ? "yes" : "no", (UINT32)gExit.waiting.size() );
		if ( !fYes )
		{
			EXIT_REQ e = gExit;
			gfExitPending = FALSE;
			EndPause();
			std::string sText = "Co-op: " + PlayerName( e.ubPlayer ) + "'s exit is cancelled: " + PlayerName( ubVoter ) + " said no.";
			TellAll( sText.c_str() );
			return;
		}
		if ( gExit.waiting.empty() )
			HostRunVoted();
	}

	// Nobody is left to vote: the exit runs.
	static void HostRunVoted()
	{
		EXIT_REQ e = gExit;
		gfExitPending = FALSE;
		EndPause();
		TellAll( ( "Co-op: everyone agreed: " + PlayerName( e.ubPlayer ) + " leaves the sector." ).c_str() );
		HostApplyExit( e );
	}

	// The host's own vote box (DoScreenIndependantMessageBox's callback).
	static void HostOwnVoteAnswered( UINT8 ubExit )
	{
		HostVoteAnswer( LocalPlayerID(), guiClientVote, ubExit == MSG_BOX_RETURN_YES );
	}

	// Host: an exit asked (its own or a client's). TRUE: co-op took it (refused, voting, or run); FALSE: the engine runs
	// the host's own exit as in single player (no vote needed).
	static BOOLEAN HostExitAsked( UINT8 ubPlayer, SOLDIERTYPE *pSel, INT32 iSquad, UINT8 ubDir, INT32 sAdd, BOOLEAN fAll, BOOLEAN fGoto )
	{
		if ( gfExitPending )
		{
			Tell( ubPlayer, ( "Co-op: " + PlayerName( gExit.ubPlayer ) + "'s exit is being voted; try again after it." ).c_str() );
			Log( "host: exit by %s refused: exit %u is being voted", PlayerName( ubPlayer ).c_str(), gExit.uiId );
			return TRUE;
		}
		if ( fGoto )
		{
			std::string sWho = GotoBlockers();
			if ( !sWho.empty() )
			{
				Log( "host: exit by %s with Go to sector refused: not in tactical: %s", PlayerName( ubPlayer ).c_str(), sWho.c_str() );
				Tell( ubPlayer, ( "Co-op: \"Go to sector\" needs every player with mercs here in tactical (" + sWho +
					"). Leave without it, or wait for them." ).c_str() );
				return TRUE;
			}
		}
		std::vector<SOLDIERTYPE *> moved = Moved( pSel, iSquad, fAll );
		std::set<UINT8> voters;
		for ( size_t i = 0; i < moved.size(); i++ )
			if ( ControlOwnerOf( moved[i] ) != ubPlayer )
				voters.insert( ControlOwnerOf( moved[i] ) );
		if ( fGoto )
		{
			std::vector<UINT8> in = PlayersInTactical();
			for ( size_t i = 0; i < in.size(); i++ )
				if ( in[i] != ubPlayer )
					voters.insert( in[i] );
		}
		EXIT_REQ e;
		e.uiId = guiNextExit++;
		e.ubPlayer = ubPlayer;
		e.usSel = (UINT16)pSel->ubID;
		e.uiSelUnique = pSel->uiUniqueSoldierIdValue;
		e.iSquad = iSquad;
		e.ubDir = ubDir;
		e.sAdd = sAdd;
		e.fAll = fAll;
		e.fGoto = fGoto;
		e.voters = voters;
		e.waiting = voters;
		e.fPaused = FALSE;
		e.uiStart = GetTickCount();
		Log( "host: exit %u asked by %s: %s %s (merc %u %s, squad %d), %u moved, %s; voters %u", e.uiId, PlayerName( ubPlayer ).c_str(),
			fAll ? "squad" : "merc", DirName( ubDir ), e.usSel, MercName( pSel ).c_str(), iSquad, (UINT32)moved.size(),
			fGoto ? "Go to sector" : "onto the map", (UINT32)voters.size() );
		if ( voters.empty() )
		{
			if ( ubPlayer == LocalPlayerID() )
				return FALSE;		// the engine's own OK goes on
			HostApplyExit( e );
			return TRUE;
		}
		gExit = e;
		gfExitPending = TRUE;
		if ( !GamePaused() )
		{
			PauseGame();
			LockPauseState( EXIT_PAUSE_LOCK );
			gExit.fPaused = TRUE;
		}
		TellAll( ( "Co-op: " + PlayerName( ubPlayer ) + " wants to leave the sector; the game is paused for the vote." ).c_str() );
		for ( std::set<UINT8>::iterator it = voters.begin(); it != voters.end(); ++it )
			HostAsk( *it, gExit );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine hooks

	BOOLEAN SectorExitChosen( UINT8 ubDir, INT32 sAdd, BOOLEAN fAll, BOOLEAN fSingle, BOOLEAN fGoto )
	{
		if ( !IsActive() || !SessionIsConnected() || ( !fAll && !fSingle ) )
			return FALSE;
		SOLDIERTYPE *pSel = gusSelectedSoldier != NOBODY ? (SOLDIERTYPE *)gusSelectedSoldier : NULL;
		if ( pSel == NULL )
			return FALSE;
		if ( IsClient() )
		{
			if ( SyncHoldsCommand( "CMD_SECTOR_EXIT" ) )
				return TRUE;
			CoopWriter msg( COOP_MSG_CMD_SECTOR_EXIT, NextSeq() );
			msg.U16( (UINT16)pSel->ubID );
			msg.U32( pSel->uiUniqueSoldierIdValue );
			msg.U32( (UINT32)CurrentSquad() );
			msg.U8( ubDir );
			msg.U32( (UINT32)sAdd );
			msg.U8( ( fAll ? 1 : 0 ) | ( fGoto ? 2 : 0 ) );
			SendToHost( msg );
			Log( "client: CMD_SECTOR_EXIT: %s %s (merc %u, squad %d), %s", fAll ? "squad" : "merc", DirName( ubDir ), (UINT16)pSel->ubID,
				CurrentSquad(), fGoto ? "Go to sector" : "onto the map" );
			return TRUE;
		}
		if ( !IsHost() )
			return FALSE;
		return HostExitAsked( LocalPlayerID(), pSel, CurrentSquad(), ubDir, sAdd, fAll, fGoto );
	}

	// Host: CMD_SECTOR_EXIT, CMD_EXIT_VOTE.
	void ExitHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		if ( !IsHost() )
			return;
		if ( msg.Type() == COOP_MSG_CMD_EXIT_VOTE )
		{
			UINT32	uiId = msg.U32();
			UINT8	ubYes = msg.U8();
			if ( msg.OK() )
				HostVoteAnswer( ubPlayer, uiId, ubYes != 0 );
			return;
		}
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT32	iSquad = (INT32)msg.U32();
		UINT8	ubDir = msg.U8();
		INT32	sAdd = (INT32)msg.U32();
		UINT8	ubFlags = msg.U8();
		if ( !msg.OK() )
		{
			Log( "host: bad CMD_SECTOR_EXIT from player %u", ubPlayer );
			return;
		}
		SOLDIERTYPE *pSel = WorldSoldier( usID, uiUnique );
		std::string sNot;
		if ( pSel == NULL || !OK_CONTROLLABLE_MERC( pSel ) )
			sNot = "that merc is not here";
		else if ( ControlOwnerOf( pSel ) != ubPlayer )
			sNot = MercName( pSel ) + " is not your merc";
		else if ( !TimePlayerInTactical( ubPlayer ) )
			sNot = "you are not in tactical";
		else if ( ( ubFlags & 1 ) && SquadOf( pSel ) != iSquad )
			sNot = MercName( pSel ) + " is not on that squad";
		if ( !sNot.empty() )
		{
			Log( "host: CMD_SECTOR_EXIT seq %u from %s refused: %s", msg.Seq(), PlayerName( ubPlayer ).c_str(), sNot.c_str() );
			SendNotice( ubPlayer, "Co-op: the exit was refused: %s.", sNot.c_str() );
			return;
		}
		Log( "host: CMD_SECTOR_EXIT seq %u from %s", msg.Seq(), PlayerName( ubPlayer ).c_str() );
		HostExitAsked( ubPlayer, pSel, iSquad, ubDir, sAdd, ( ubFlags & 1 ) != 0, ( ubFlags & 2 ) != 0 );
	}

	// Client: EXIT_VOTE (on arrival).
	static void ClientVoteAnswered( UINT8 ubExit )
	{
		CoopWriter msg( COOP_MSG_CMD_EXIT_VOTE, NextSeq() );
		msg.U32( guiClientVote );
		msg.U8( ubExit == MSG_BOX_RETURN_YES ? 1 : 0 );
		SendToHost( msg );
		Log( "client: exit vote %u: %s", guiClientVote, ubExit == MSG_BOX_RETURN_YES ? "yes" : "no" );
	}

	void ExitClientReceived( CoopReader &msg )
	{
		UINT32		uiId = msg.U32();
		std::string	sText = msg.Str( COOP_MAX_TEXT_LENGTH );
		if ( !msg.OK() )
			return;
		guiClientVote = uiId;
		swprintf( gzVoteText, 511, L"%hs", sText.c_str() );
		Log( "client: exit vote %u asked: %s", uiId, sText.c_str() );
		DoScreenIndependantMessageBox( gzVoteText, MSG_BOX_FLAG_YESNO, ClientVoteAnswered );
	}

	// Host, every frame: a voter who left the session (its mercs went to the host): the host votes in its place,
	// unless the host asked for the exit itself.
	static void AidWindowUpdate();

	void ExitUpdate()
	{
		AidWindowUpdate();
		if ( !IsHost() || !gfExitPending )
			return;
		std::vector<UINT8> clients = ClientPlayerIDs();
		std::set<UINT8> here( clients.begin(), clients.end() );
		here.insert( LocalPlayerID() );
		if ( WorldSoldier( gExit.usSel, gExit.uiSelUnique ) == NULL )
		{
			Log( "host: exit %u: the exiting merc %u is gone (died, or a load); the exit is dropped", gExit.uiId, gExit.usSel );
			gfExitPending = FALSE;
			EndPause();
			return;
		}
		if ( !here.count( gExit.ubPlayer ) )
		{
			Log( "host: exit %u: %s left the session; the exit is dropped", gExit.uiId, PlayerName( gExit.ubPlayer ).c_str() );
			gfExitPending = FALSE;
			EndPause();
			return;
		}
		std::vector<UINT8> gone;
		for ( std::set<UINT8>::iterator it = gExit.waiting.begin(); it != gExit.waiting.end(); ++it )
			if ( !here.count( *it ) )
				gone.push_back( *it );
		for ( size_t i = 0; i < gone.size(); i++ )
		{
			Log( "host: exit %u: %s left the session; %s", gExit.uiId, PlayerName( gone[i] ).c_str(),
				gExit.ubPlayer == LocalPlayerID() ? "the host asked for this exit: no vote in its place" : "the host votes in its place" );
			gExit.waiting.erase( gone[i] );
			if ( !gExit.waiting.count( LocalPlayerID() ) && gExit.ubPlayer != LocalPlayerID() )
			{
				gExit.waiting.insert( LocalPlayerID() );
				HostAsk( LocalPlayerID(), gExit );
			}
		}
		if ( gExit.waiting.empty() )
			HostRunVoted();		// the host's own exit, and the last voter left
	}

	// Co-op closes: a running vote ends with it, and its pause (the host may go on alone).
	void ExitStop()
	{
		if ( gfExitPending )
		{
			Log( "host: exit %u: co-op closes; the exit is dropped", gExit.uiId );
			gfExitPending = FALSE;
			EndPause();
		}
		guiClientVote = 0;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aid (either side): "/sectorexit <merc> <n|e|s|w> <all|single> <goto|map>": that merc selected, the engine's
	// exit window opened for it, the choices set within the window's locks, then its OK (CoopAidSectorExit).

	// "/exitwindow <merc> <n|e|s|w> <ms>": the same window, closed by its Cancel after that time (the game runs under it).
	static UINT32	guiAidWindowClose = 0;

	static void AidWindowUpdate()
	{
		if ( guiAidWindowClose == 0 || (INT32)( GetTickCount() - guiAidWindowClose ) < 0 )
			return;
		guiAidWindowClose = 0;
		Log( "%s: /exitwindow: %s", IsHost() ? "host" : "client", gfInSectorExitMenu ? "closed" : "was closed already" );
		RemoveSectorExitMenu( FALSE );
	}

	BOOLEAN ExitChatCommand( const std::string &sText )
	{
		char zWindow[32], zWindowDir[8];
		unsigned int uiMs = 0;
		if ( sscanf( sText.c_str(), "/exitwindow %31s %7s %u", zWindow, zWindowDir, &uiMs ) == 3 )
		{
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			{
				SOLDIERTYPE *p = id;
				if ( !p->bActive || !p->bInSector || p->ubProfile == NO_PROFILE ||
					_stricmp( WideToUtf8( gMercProfiles[ p->ubProfile ].zNickname ).c_str(), zWindow ) != 0 )
					continue;
				SelectSoldier( p->ubID, FALSE, TRUE );
				BOOLEAN fOpen = InitSectorExitMenu( zWindowDir[0] == 'n' ? NORTH : zWindowDir[0] == 'e' ? EAST : zWindowDir[0] == 's' ? SOUTH : WEST, 0 );
				guiAidWindowClose = ( GetTickCount() + uiMs ) | 1;
				Log( "%s: /exitwindow: open %d, modal %d", IsHost() ? "host" : "client", fOpen && gfInSectorExitMenu, gfTacticalIsModal );
			}
			return TRUE;
		}
		if ( sText.compare( 0, 12, "/sectorexit " ) != 0 )
			return FALSE;
		char zMerc[32], zDir[8], zWho[16], zGo[16];
		if ( sscanf( sText.c_str() + 12, "%31s %7s %15s %15s", zMerc, zDir, zWho, zGo ) != 4 )
			return ShowStatus( "Usage: /sectorexit <merc> <n|e|s|w> <all|single> <goto|map>" ), TRUE;
		UINT8 ubDir = zDir[0] == 'n' ? NORTH : zDir[0] == 'e' ? EAST : zDir[0] == 's' ? SOUTH : zDir[0] == 'w' ? WEST : 255;
		if ( ubDir == 255 )
			return ShowStatus( "/sectorexit: direction n, e, s or w." ), TRUE;
		SOLDIERTYPE *pMerc = NULL;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *p = id;
			if ( p->bActive && p->bInSector && p->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ p->ubProfile ].zNickname ).c_str(), zMerc ) == 0 )
				pMerc = p;
		}
		if ( pMerc == NULL )
			return ShowStatus( "/sectorexit: no merc called '%s' here.", zMerc ), TRUE;
		SelectSoldier( pMerc->ubID, FALSE, TRUE );
		BOOLEAN fAll = _stricmp( zWho, "all" ) == 0;
		BOOLEAN fGoto = _stricmp( zGo, "goto" ) == 0;
		const char *pWhy = CoopAidSectorExit( ubDir, 0, fAll, fGoto );
		Log( "%s: /sectorexit %s %s %s %s (selected %u, squad %d): %s", IsHost() ? "host" : "client", zMerc, DirName( ubDir ),
			fAll ? "all" : "single", fGoto ? "goto" : "map", (UINT16)gusSelectedSoldier, CurrentSquad(), *pWhy ? pWhy : "the window's OK ran" );
		ShowStatus( "/sectorexit: %s.", *pWhy ? pWhy : "the window's OK ran" );
		return TRUE;
	}
}
