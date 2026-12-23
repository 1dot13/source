#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "Handle UI.h"
#include "input.h"
#include "Interface.h"
#include "Interface Control.h"
#include "Interface Items.h"
#include "Map Information.h"
#include "message.h"
#include "Overhead.h"
#include "Points.h"
#include "jascreens.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "TeamTurns.h"
#include "Text.h"
#include "Timer Control.h"
#include "Map Information.h"
#include "Meanwhile.h"
#include "Music Control.h"
#include "PreBattle Interface.h"
#include "Button System.h"
#include "mousesystem.h"

// Co-op combat state: the host's turn-based state
// on the clients.
//
// Host: every frame, compares what a client's UI and animations read (attack busy too since replication step R4:
// the client sets ubAttackBusyCount to 1 or 0 and never counts it itself): the INCOMBAT / TURNBASED / REALTIME flags (the
// walk pace halves in turn-based combat, SetSoldierAniSpeed; stance routes check INCOMBAT), the team whose turn it
// is, the top message (turn bar) and bMoved of our team's soldiers (an interrupt sets it on everyone who may not
// act), the interrupt list (the client's UI reads it, OK_INTERRUPT_MERC; CoopInterrupt.cpp), and the engine's fast forward mode (the host sets it in enemy turns with unseen
// soldiers, UpdateFastForwardMode, BeginTeamTurn, EndTurn, dialogue, or by its fast forward key; it makes the clock run
// ~20x and every frame an overhead run). When something changed: COMBAT with all of it.
// Client: the turn and combat logic does not run there (EnterCombatMode, ExitCombatMode, CheckForEndOfCombatMode,
// EndTurn, BeginTeamTurn, StartPlayerTeamTurn, EndAllAITurns, EndTurnEvents, StartInterrupt, EndInterrupt return at
// once: ClientSkipsHostLogic). COMBAT is applied at the host's time (playback): the values above, the UI parts of
// entering and leaving combat, the top message, and the UI lock while another team acts (as BeginTeamTurn and
// StartPlayerTeamTurn do: LU_BEGINUILOCK / LU_ENDUILOCK), and the fast forward mode. A client's own calls of
// SetFastForwardMode (dialogue, loading a save, ...) are refused and logged, its fast forward key does nothing
// (FastForwardRefused, Timer Control.cpp). A save does not hold the mode: the host sends COMBAT again after taking a
// sync, and a client turns it off when it loads one until that COMBAT comes.
//
// End-turn vote: all players act at once in the players' turn, so ending it is a vote. Every
// end turn of a player (button, key, turn time limit: UIHandleEndTurn) is a vote; a client sends CMD_END_TURN. The
// host ends the turn (the engine's own UIHandleEndTurn, from tactical's frame) once every voter has voted and
// nobody of our team walks or attacks. Voters: players with a merc in the sector that may act (alive, conscious,
// not left out by an interrupt; so in a players' interrupt only the interrupters' players vote). A voter whose
// mercs all lack the action points for one step counts as voted, but one real vote is needed
// (as in single player, where the player presses end turn). "/endturn" on the host forces it. Votes are cleared
// whenever our team stops acting (turn end, an enemy interrupt); a vote is withdrawn when that player's next order
// is done. With no client joined, the host's end turn runs at once. The button and key are a toggle: a player who has voted and presses again withdraws the vote; the turn time limit only votes.

extern SoldierID gubLastInterruptedGuy;		// Tactical/TeamTurns.cpp

#define COMBAT_FLAGS		( INCOMBAT | TURNBASED | REALTIME )
#define MAX_TOP_TEXT		64		// bytes (UTF-8); the engine keeps 19 characters

namespace coop
{
	struct COMBAT_STATE
	{
		UINT32						uiFlags = 0;
		UINT8						ubCurrentTeam = 0;
		UINT8						ubTopMessage = 0;	// 0: none
		UINT8						ubTopType = 0;
		std::string					sTop;
		std::vector<UINT16>			moved;				// our team's soldiers in the sector with bMoved set
		UINT8						ubAttackBusy = 0;	// an attack resolves (gTacticalStatus.ubAttackBusyCount > 0)
		UINT8						ubFastForward = 0;	// IsFastForwardMode()
		std::vector<UINT16>			outOfTurn;			// the interrupt list, gubOutOfTurnOrder[1..gubOutOfTurnPersons]
		UINT16						usInterrupted = 0;	// gubLastInterruptedGuy
		UINT8						ubEnemyInSector = 0;	// gTacticalStatus.fEnemyInSector: set and cleared by host logic only
												// (SetEnemyPresence, CheckForEndOfBattle); a client's stayed set after a won battle
												// and refused time compression with the pre-battle screen
		UINT8						ubBattleLocator = 0;	// gfBlitBattleSectorLocator (the map's battle mark; cleared by host logic,
												// CheckForEndOfBattle: the client's stayed after a won battle)
		UINT8						ubMusic = 0;			// GetMusicMode() in tactical (the battle's end music is host logic)

		bool operator==( const COMBAT_STATE &o ) const
		{
			return uiFlags == o.uiFlags && ubCurrentTeam == o.ubCurrentTeam && ubTopMessage == o.ubTopMessage &&
				ubTopType == o.ubTopType && sTop == o.sTop && moved == o.moved && ubAttackBusy == o.ubAttackBusy &&
				ubFastForward == o.ubFastForward && outOfTurn == o.outOfTurn && usInterrupted == o.usInterrupted &&
				ubEnemyInSector == o.ubEnemyInSector && ubBattleLocator == o.ubBattleLocator && ubMusic == o.ubMusic;
		}
	};

	static COMBAT_STATE		gHostSent;				// host: the last state sent
	static BOOLEAN			gfHostSentAny = FALSE;
	static BOOLEAN			gfClientLocked = FALSE;	// client: our UI lock for another team's turn is on
	static BOOLEAN			gfClientSetting = FALSE;	// client: the host's fast forward mode is being set
	static BOOLEAN			gfClientFastForward = FALSE;	// client: fast forward was set from the host

	// Client: the host's fast forward mode, at the host's time.
	static void ClientSetFastForward( BOOLEAN fOn, const char *pWhy )
	{
		if ( ( IsFastForwardMode() ? TRUE : FALSE ) == fOn )
			return;
		gfClientSetting = TRUE;
		SetFastForwardMode( fOn );
		gfClientSetting = FALSE;
		gfClientFastForward = fOn;
		Log( "client: fast forward %s (%s)", fOn ? "on" : "off", pWhy );
	}

	static COMBAT_STATE CurrentState()
	{
		COMBAT_STATE state;

		state.uiFlags = gTacticalStatus.uiFlags & COMBAT_FLAGS;
		state.ubCurrentTeam = gTacticalStatus.ubCurrentTeam;
		state.ubTopMessage = gTacticalStatus.fInTopMessage ? 1 : 0;
		state.ubTopType = state.ubTopMessage ? gTacticalStatus.ubTopMessageType : 0;
		if ( state.ubTopMessage )
			state.sTop = WideToUtf8( gTacticalStatus.zTopMessageString );
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->bInSector && pSoldier->aiData.bMoved )
				state.moved.push_back( (UINT16)pSoldier->ubID );
		}
		state.ubAttackBusy = gTacticalStatus.ubAttackBusyCount > 0 ? 1 : 0;
		state.ubFastForward = IsFastForwardMode() ? 1 : 0;
		for ( UINT16 i = 1; i <= gubOutOfTurnPersons && i < MAXMERCS; i++ )
			state.outOfTurn.push_back( gubOutOfTurnOrder[i] );
		state.usInterrupted = (UINT16)gubLastInterruptedGuy;
		state.ubEnemyInSector = gTacticalStatus.fEnemyInSector ? 1 : 0;
		state.ubBattleLocator = gfBlitBattleSectorLocator ? 1 : 0;
		state.ubMusic = guiCurrentScreen == GAME_SCREEN ? GetMusicMode() : 0;		// 0 (MUSIC_NONE): not in tactical, not applied
		return state;
	}

	static std::string Describe( const COMBAT_STATE &state )
	{
		char zText[256];
		sprintf( zText, "%s%s%s, team %u, top %s'%s', %u moved%s%s, interrupt list %u%s%s, music %u", ( state.uiFlags & INCOMBAT ) ? "in combat" : "no combat",
			( state.uiFlags & TURNBASED ) ? " turn-based" : "", ( state.uiFlags & REALTIME ) ? " real-time" : "", state.ubCurrentTeam,
			state.ubTopMessage ? std::to_string( state.ubTopType ).c_str() : "-", state.sTop.c_str(), (UINT32)state.moved.size(),
			state.ubAttackBusy ? ", attack busy" : "", state.ubFastForward ? ", fast forward" : "", (UINT32)state.outOfTurn.size(),
			state.ubEnemyInSector ? ", enemy in sector" : "", state.ubBattleLocator ? ", battle mark" : "", state.ubMusic );
		return zText;
	}

	static void HostSend( const COMBAT_STATE &state )
	{
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_COMBAT, uiSeq );

		msg.U32( state.uiFlags );
		msg.U8( state.ubCurrentTeam );
		msg.U8( state.ubTopMessage );
		msg.U8( state.ubTopType );
		msg.Str( state.sTop, MAX_TOP_TEXT );
		msg.U16( (UINT16)state.moved.size() );
		for ( size_t i = 0; i < state.moved.size(); i++ )
			msg.U16( state.moved[i] );
		msg.U8( state.ubAttackBusy );
		msg.U8( state.ubFastForward );
		msg.U16( (UINT16)state.outOfTurn.size() );
		for ( size_t i = 0; i < state.outOfTurn.size(); i++ )
			msg.U16( state.outOfTurn[i] );
		msg.U16( state.usInterrupted );
		msg.U8( state.ubEnemyInSector );
		msg.U8( state.ubBattleLocator );
		msg.U8( state.ubMusic );
		SendToClients( msg );
		Log( "host: seq %u COMBAT %s", uiSeq, Describe( state ).c_str() );
	}

	// Host: send the combat state now if it changed (also before a sync, so a joining client starts from it).
	void CombatFlush()
	{
		if ( !IsHost() || !gfWorldLoaded )
			return;

		COMBAT_STATE state = CurrentState();
		if ( gfHostSentAny && state == gHostSent )
			return;
		// a desync check after each action (an attack resolved) and at each turn change or combat start or end,
		// right after this COMBAT and before AttackUpdate may start a held attack in this frame. Not after a sync
		// (gfHostSentAny FALSE): the client has just loaded the host's state.
		const char *pCheck = NULL;
		if ( gfHostSentAny )
		{
			if ( gHostSent.ubAttackBusy && !state.ubAttackBusy )
				pCheck = "attack resolved";
			else if ( gHostSent.uiFlags != state.uiFlags )
				pCheck = "combat mode changed";
			else if ( gHostSent.ubCurrentTeam != state.ubCurrentTeam )
				pCheck = "turn changed";
		}
		gHostSent = state;
		gfHostSentAny = TRUE;
		HostSend( state );
		if ( pCheck != NULL )
			DesyncCheckNow( pCheck );
	}

	// Host: a sync was taken. The save does not hold the fast forward mode: send the state again after it.
	void CombatSyncTaken()
	{
		gfHostSentAny = FALSE;
	}

	// Client, from SetFastForwardMode: TRUE: refuse the call (the host decides; logged when it would change the mode).
	BOOLEAN FastForwardRefused( BOOLEAN fEnable, BOOLEAN fNow )
	{
		if ( gfClientSetting || !ClientSkipsHostLogic() )
			return FALSE;
		if ( ( fEnable ? TRUE : FALSE ) != ( fNow ? TRUE : FALSE ) )
			Log( "client: fast forward %s refused here (the host's mode is %s)", fEnable ? "on" : "off", fNow ? "on" : "off" );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// End-turn vote (host)

	static std::set<UINT8>		gVotes;						// players who ended the players' turn
	static BOOLEAN				gfForceEndTurn = FALSE;		// "/endturn"
	static BOOLEAN				gfRunningEndTurn = FALSE;	// the host runs the engine's end turn now
	static BOOLEAN				gfEndTurnTimeLimit = FALSE;	// UIHandleEndTurn runs for the turn time limit (a vote, no toggle)
	static std::string			gsLastWaiting;				// the last "waiting for" line shown
	static std::string			gsLastHold;					// the last "end turn waits" reason logged

	static BOOLEAN PlayersActNow()
	{
		return ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT ) &&
			gTacticalStatus.ubCurrentTeam == OUR_TEAM;
	}

	// Voters: player -> TRUE if one of their mercs can still take a step (FALSE: counts as voted).
	static std::map<UINT8, BOOLEAN> Voters()
	{
		std::map<UINT8, BOOLEAN> voters;

		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( !pSoldier->bActive || !pSoldier->bInSector || pSoldier->stats.bLife < OKLIFE || pSoldier->bCollapsed ||
				pSoldier->aiData.bMoved )
				continue;
			// One step: the cheapest tile around in the UI's movement mode (MinPtsToMove, as the engine's interrupt check
			// uses it) plus the stance change for that mode, the parts HostCanAffordFirstStep adds. MinAPsToStartMovement
			// is only a stance change (0 for a standing walker): with it a merc with 2 AP still could step (R4 run).
			INT32 iStep = MinPtsToMove( pSoldier ) + GetAPsToChangeStance( pSoldier, gAnimControl[ pSoldier->usUIMovementMode ].ubHeight );
			BOOLEAN fCanStep = iStep < 32767 && EnoughPoints( pSoldier, (INT16)iStep, 0, FALSE );
			UINT8 ubPlayer = ControlOwnerOf( pSoldier );
			voters[ ubPlayer ] = voters[ ubPlayer ] || fCanStep;
		}
		return voters;
	}

	// The voters who have not voted and can still act; empty: every voter is done.
	static std::vector<UINT8> StillPlaying()
	{
		std::vector<UINT8>			waiting;
		std::map<UINT8, BOOLEAN>	voters = Voters();

		for ( std::map<UINT8, BOOLEAN>::iterator it = voters.begin(); it != voters.end(); ++it )
		{
			if ( it->second && !gVotes.count( it->first ) )
				waiting.push_back( it->first );
		}
		return waiting;
	}

	// Nothing of our team is under way: a walk or an attack. Single player's UI is locked then (SetUIBusy), so its end
	// turn never comes during one. A walker halted for lack of action points keeps its walking animation and only gets
	// fNoAPToFinishMove (HaltMoveForSoldierOutOfPoints, TacticalAI/Movement.cpp): that one stands.
	// sWhy: what is under way.
	static BOOLEAN OurTeamIsCalm( std::string &sWhy )
	{
		if ( gTacticalStatus.ubAttackBusyCount > 0 )
		{
			sWhy = "an attack";
			return FALSE;
		}
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->bInSector && ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) &&
				!pSoldier->flags.fNoAPToFinishMove )
			{
				sWhy = WideToUtf8( pSoldier->GetName() ) + " walks";
				return FALSE;
			}
		}
		return TRUE;
	}

	// A line for every player (the status line here, NOTICE to the clients).
	static void TellAll( const std::string &sText )
	{
		std::vector<UINT8> clients = ClientPlayerIDs();
		for ( size_t i = 0; i < clients.size(); i++ )
			SendNotice( clients[i], "%s", sText.c_str() );
		ShowStatus( "%s", sText.c_str() );
	}

	// After a vote: who still plays (once per change).
	static void TellWaiting()
	{
		std::vector<UINT8> waiting = StillPlaying();
		if ( waiting.empty() )
			return;
		std::string sText = "End turn: waiting for ";
		for ( size_t i = 0; i < waiting.size(); i++ )
			sText += ( i == 0 ? "" : ( i + 1 == waiting.size() ? " and " : ", " ) ) + PlayerName( waiting[i] ) + TimePlayerAwayText( waiting[i] );
		sText += ".";
		if ( sText == gsLastWaiting )
			return;
		gsLastWaiting = sText;
		TellAll( sText );
	}

	static void ClearVotes( const char *pWhy )
	{
		if ( gVotes.empty() && !gfForceEndTurn )
			return;
		Log( "host: end-turn votes cleared (%s)", pWhy );
		gVotes.clear();
		gfForceEndTurn = FALSE;
		gsLastWaiting.clear();
	}

	static BOOLEAN ReadyToEndTurn()
	{
		if ( !PlayersActNow() || ( gVotes.empty() && !gfForceEndTurn ) )
			return FALSE;
		return gfForceEndTurn || StillPlaying().empty();
	}

	static void Vote( UINT8 ubPlayer )
	{
		if ( gVotes.insert( ubPlayer ).second )
			Log( "host: %s ends the turn (votes %u)", PlayerName( ubPlayer ).c_str(), (UINT32)gVotes.size() );
		TellWaiting();
	}

	// The button or key: a vote, or with the vote already given, its withdrawal. TRUE: withdrawn.
	static BOOLEAN ToggleVote( UINT8 ubPlayer, BOOLEAN fTimeLimit )
	{
		if ( fTimeLimit || gVotes.count( ubPlayer ) == 0 )
		{
			Vote( ubPlayer );
			return FALSE;
		}
		gVotes.erase( ubPlayer );
		Log( "host: %s takes the end-turn vote back (votes %u)", PlayerName( ubPlayer ).c_str(), (UINT32)gVotes.size() );
		TellAll( PlayerName( ubPlayer ) + " plays on: end turn taken back." );
		gsLastWaiting.clear();
		return TRUE;
	}

	void EndTurnByTimeLimit( BOOLEAN fOn )
	{
		gfEndTurnTimeLimit = fOn;
	}

	// The end-turn button shows the player's vote (feedback for the toggle): pressed while it stands.
	// The host sends the voters whenever they change (a vote, a take-back, an order, the turn's end, an interrupt all
	// change them), and again every second while any stands (a client that loaded a sync meanwhile gets it too).
	static UINT32	guiVotesSent = 0xFFFFFFFF;		// host: the mask last sent
	static UINT32	guiVotesSentAt = 0;
	static UINT32	guiClientVotes = 0;				// client: the host's last mask
	static INT8		gbClientWish = -1;				// client: my vote as sent, shown until the host's mask agrees (-1: none)
	static UINT32	guiClientWishAt = 0;			// client: when it was sent (given up after CLIENT_WISH_MS)
	static const UINT32 CLIENT_WISH_MS = 3000;

	static UINT32 VoteMask()
	{
		UINT32 uiMask = 0;
		if ( PlayersActNow() )
			for ( std::set<UINT8>::const_iterator it = gVotes.begin(); it != gVotes.end(); ++it )
				if ( *it < 32 )
					uiMask |= 1u << *it;
		return uiMask;
	}

	static void HostSendVotes()
	{
		if ( !IsHost() || !SessionIsConnected() || ClientPlayerIDs().empty() )
			return;
		UINT32 uiMask = VoteMask();
		UINT32 uiNow = GetJA2Clock();
		if ( uiMask == guiVotesSent && ( uiMask == 0 || uiNow - guiVotesSentAt < 1000 ) )
			return;
		if ( uiMask != guiVotesSent )
			Log( "host: end-turn votes now %08x", uiMask );
		guiVotesSent = uiMask;
		guiVotesSentAt = uiNow;
		CoopWriter msg( COOP_MSG_END_TURN_VOTES, NextSeq() );
		msg.U32( uiMask );
		SendToClients( msg );
	}

	void CombatClientVotes( CoopReader &msg )
	{
		UINT32 uiMask = msg.U32();
		if ( !msg.OK() )
			return;
		if ( uiMask != guiClientVotes )
			Log( "client: seq %u END_TURN_VOTES %08x (mine %d)", msg.Seq(), uiMask, ( uiMask >> LocalPlayerID() ) & 1 );
		guiClientVotes = uiMask;
		if ( gbClientWish >= 0 && (INT8)( ( uiMask >> LocalPlayerID() ) & 1 ) == gbClientWish )
			gbClientWish = -1;		// the host has it
	}

	void EndTurnButtonLook( INT32 iButton )
	{
		GUI_BUTTON *pButton = GetButtonPtr( iButton );
		if ( pButton == NULL || !IsActive() || !SessionIsConnected() )
			return;
		BOOLEAN fVoted;
		if ( IsHost() )
			fVoted = gVotes.count( LocalPlayerID() ) != 0 && PlayersActNow();
		else
		{
			// My click shows at once (the button came up after the click and went down again only
			// with the host's mask, a relay round trip later): my vote as sent until the host's mask agrees, or 3 s.
			if ( gbClientWish >= 0 && gTacticalStatus.ubCurrentTeam != OUR_TEAM )
				gbClientWish = -1;		// the turn ended (my vote was the last: the host cleared the votes, its mask never had it)
			if ( gbClientWish >= 0 && GetTickCount() - guiClientWishAt > CLIENT_WISH_MS )
			{
				Log( "client: end-turn vote %d not in the host's mask after %u ms: the host's mask shows", (int)gbClientWish, CLIENT_WISH_MS );
				gbClientWish = -1;
			}
			BOOLEAN fMine = gbClientWish >= 0 ? gbClientWish == 1 : ( ( guiClientVotes >> LocalPlayerID() ) & 1 ) != 0;
			fVoted = fMine && ( gTacticalStatus.uiFlags & INCOMBAT ) && ( gTacticalStatus.uiFlags & TURNBASED ) &&
				gTacticalStatus.ubCurrentTeam == OUR_TEAM;
		}
		// The mouse held on the button: its own callback shows the press.
		if ( gfLeftButtonState && ( pButton->Area.uiFlags & MSYS_MOUSE_IN_AREA ) )
			return;
		BOOLEAN fShown = ( pButton->uiFlags & BUTTON_CLICKED_ON ) != 0;
		if ( fShown == fVoted )
			return;
		if ( fVoted )
			pButton->uiFlags |= BUTTON_CLICKED_ON;
		else
			pButton->uiFlags &= ~BUTTON_CLICKED_ON;
		MarkAButtonDirty( iButton );
	}

	// Host, every frame: end the turn once ready, from tactical's frame (not from the chat box or a message box).
	static void HostEndTurnUpdate()
	{
		if ( !PlayersActNow() )
		{
			ClearVotes( "the players' team does not act" );
			return;
		}
		if ( !ReadyToEndTurn() )
			return;
		std::string sWhy;
		if ( guiCurrentScreen != GAME_SCREEN && !( guiCurrentScreen == MAP_SCREEN && StrategicHostBackground() ) )
			sWhy = "screen " + std::to_string( guiCurrentScreen );
		else
			OurTeamIsCalm( sWhy );
		if ( !sWhy.empty() )
		{
			if ( sWhy != gsLastHold )		// diagnostic: what holds a ready end turn back (once per change)
				Log( "host: end turn waits: %s", sWhy.c_str() );
			gsLastHold = sWhy;
			return;
		}
		gsLastHold.clear();

		Log( "host: ending the players' turn (%s)", gfForceEndTurn ? "/endturn" : "every player voted" );
		ClearVotes( "turn ends" );
		gfRunningEndTurn = TRUE;
		UIHandleEndTurn( NULL );
		gfRunningEndTurn = FALSE;
	}

	BOOLEAN UIEndTurn()
	{
		if ( gfRunningEndTurn || !PlayersActNow() )
			return FALSE;

		if ( IsClient() && SessionIsConnected() )
		{
			if ( SyncHoldsCommand( "CMD_END_TURN" ) )
				return TRUE;
			CoopWriter msg( COOP_MSG_CMD_END_TURN, NextSeq() );
			msg.U8( gfEndTurnTimeLimit ? 1 : 0 );
			SendToHost( msg );
			BOOLEAN fShown = gbClientWish >= 0 ? gbClientWish == 1 : ( ( guiClientVotes >> LocalPlayerID() ) & 1 ) != 0;
			gbClientWish = ( gfEndTurnTimeLimit || !fShown ) ? 1 : 0;		// the time limit votes, button and key toggle
			guiClientWishAt = GetTickCount();
			Log( "client: end turn -> CMD_END_TURN (%s)", gfEndTurnTimeLimit ? "turn time limit: a vote" : "button or key: a toggle" );
			return TRUE;
		}
		if ( !IsHost() || ClientPlayerIDs().empty() )
			return FALSE;		// the host plays alone: single player's end turn

		if ( ToggleVote( LocalPlayerID(), gfEndTurnTimeLimit ) )
			return TRUE;
		std::string sWhy;
		if ( ReadyToEndTurn() && OurTeamIsCalm( sWhy ) )
		{
			Log( "host: ending the players' turn (every player voted)" );
			ClearVotes( "turn ends" );
			return FALSE;		// the engine's end turn runs now, from this UI event
		}
		return TRUE;
	}

	void CombatHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_CMD_END_TURN )
			return;

		UINT8 ubKind = msg.U8();
		std::string sWhy;
		if ( !msg.OK() )
			sWhy = "The host could not read the end turn.";
		else if ( !PlayersActNow() )
			sWhy = "It is not the players' turn.";
		else
			ToggleVote( ubPlayer, ubKind == 1 );

		CoopWriter result( COOP_MSG_CMD_RESULT, NextSeq() );
		result.U16( COOP_MSG_CMD_END_TURN );
		result.U16( 0xFFFF );
		result.U8( sWhy.empty() ? 1 : 0 );
		result.Str( sWhy, COOP_MAX_TEXT_LENGTH );
		SendToPlayer( ubPlayer, result );
		Log( "host: CMD_RESULT to player %u: CMD_END_TURN seq %u %s%s%s", ubPlayer, msg.Seq(), sWhy.empty() ? "done" : "refused",
			sWhy.empty() ? "" : ": ", sWhy.c_str() );
	}

	void CombatOrderGiven( UINT8 ubPlayer )
	{
		if ( gVotes.erase( ubPlayer ) )
		{
			Log( "host: %s gave an order, end-turn vote withdrawn", PlayerName( ubPlayer ).c_str() );
			gsLastWaiting.clear();
			TellWaiting();
		}
	}

	BOOLEAN CombatChatCommand( const std::string &sText )
	{
		if ( sText != "/endturn" )
			return FALSE;
		if ( !IsHost() )
			ShowStatus( "/endturn: only the host can force the end of the turn." );
		else if ( !PlayersActNow() )
			ShowStatus( "/endturn: it is not the players' turn." );
		else
		{
			gfForceEndTurn = TRUE;
			Log( "host: /endturn" );
			ShowStatus( "/endturn: the turn ends once nobody walks or shoots." );
		}
		return TRUE;
	}


	void CombatUpdate()
	{
		if ( !IsHost() )
			return;
		HostEndTurnUpdate();
		HostSendVotes();
		CombatFlush();
	}

	// Client: the music the sector's state asks for (host logic: CommonEnterCombatMode, ExitCombatMode). The host sends its
	// mode only from tactical, and a sync save carries what the host hears then, on the laptop the laptop's. A victory's music plays on.
	void CombatClientMusic( const char *pWhy )
	{
		if ( !ClientSkipsHostLogic() || !gfWorldLoaded || gfInMeanwhile )
			return;
		UINT8 ubMode = ( gTacticalStatus.uiFlags & INCOMBAT ) ? MUSIC_TACTICAL_BATTLE : gTacticalStatus.fEnemyInSector ? MUSIC_TACTICAL_ENEMYPRESENT :
			MUSIC_TACTICAL_NOTHING;
		if ( GetMusicMode() == ubMode || ( ubMode == MUSIC_TACTICAL_NOTHING && GetMusicMode() == MUSIC_TACTICAL_VICTORY ) )
			return;
		Log( "client: music %u -> %u from the combat state (%s)", (UINT32)GetMusicMode(), (UINT32)ubMode, pWhy );
		SetMusicMode( ubMode );
	}

	static void ClientApplyCombat( CoopReader &msg )
	{
		COMBAT_STATE state;

		state.uiFlags = msg.U32() & COMBAT_FLAGS;
		state.ubCurrentTeam = msg.U8();
		state.ubTopMessage = msg.U8();
		state.ubTopType = msg.U8();
		state.sTop = msg.Str( MAX_TOP_TEXT );
		UINT16 usMoved = msg.U16();
		for ( UINT16 i = 0; i < usMoved && msg.OK(); i++ )
			state.moved.push_back( msg.U16() );
		state.ubAttackBusy = msg.U8();
		state.ubFastForward = msg.U8();
		UINT16 usOut = msg.U16();
		for ( UINT16 i = 0; i < usOut && msg.OK(); i++ )
			state.outOfTurn.push_back( msg.U16() );
		state.usInterrupted = msg.U16();
		state.ubEnemyInSector = msg.U8();
		state.ubBattleLocator = msg.U8();
		state.ubMusic = msg.U8();
		if ( !msg.OK() || !gfWorldLoaded || state.outOfTurn.size() >= MAXMERCS )
			return;

		BOOLEAN fWasInCombat = ( gTacticalStatus.uiFlags & INCOMBAT ) ? TRUE : FALSE;
		BOOLEAN fInCombat = ( state.uiFlags & INCOMBAT ) ? TRUE : FALSE;
		// The panel shows AP only in turn-based combat: the host's turn functions (BeginTeamTurn, EndTurn, ...,
		// Tactical/TeamTurns.cpp) redraw it whenever the turn state changes; they do not run here (the AP of
		// the VITALS sent before this COMBAT stayed hidden until another redraw).
		BOOLEAN fTurnChanged = ( gTacticalStatus.uiFlags & COMBAT_FLAGS ) != state.uiFlags ||
			gTacticalStatus.ubCurrentTeam != state.ubCurrentTeam;

		BOOLEAN fMusicState = ( ( gTacticalStatus.uiFlags ^ state.uiFlags ) & INCOMBAT ) || ( gTacticalStatus.fEnemyInSector ? 1 : 0 ) != state.ubEnemyInSector;
		gTacticalStatus.uiFlags = ( gTacticalStatus.uiFlags & ~COMBAT_FLAGS ) | state.uiFlags;
		gTacticalStatus.ubCurrentTeam = state.ubCurrentTeam;
		if ( ( gTacticalStatus.fEnemyInSector ? 1 : 0 ) != state.ubEnemyInSector )
			Log( "client: seq %u enemy in sector: %u here, %u on the host: taken", msg.Seq(), gTacticalStatus.fEnemyInSector ? 1U : 0U,
				(UINT32)state.ubEnemyInSector );
		gTacticalStatus.fEnemyInSector = state.ubEnemyInSector ? TRUE : FALSE;
		if ( ( gfBlitBattleSectorLocator ? 1 : 0 ) != state.ubBattleLocator )
			Log( "client: seq %u battle mark: %u here, %u on the host: taken", msg.Seq(), gfBlitBattleSectorLocator ? 1U : 0U,
				(UINT32)state.ubBattleLocator );
		gfBlitBattleSectorLocator = state.ubBattleLocator ? TRUE : FALSE;
		// The host's tactical music (its battle end sets victory, then nothing; host logic here). Only in tactical on both.
		if ( state.ubMusic != MUSIC_NONE && guiCurrentScreen == GAME_SCREEN && GetMusicMode() != state.ubMusic )
		{
			Log( "client: seq %u music %u here, %u on the host: taken", msg.Seq(), (UINT32)GetMusicMode(), (UINT32)state.ubMusic );
			SetMusicMode( state.ubMusic );
		}
		else if ( state.ubMusic == MUSIC_NONE && fMusicState && guiCurrentScreen == GAME_SCREEN )
			CombatClientMusic( "the host is not in tactical" );
		// Attack busy (R4): the engine's UI reads the count (~120 places); only whether it is above 0 matters there.
		BOOLEAN fWasBusy = gTacticalStatus.ubAttackBusyCount > 0;
		gTacticalStatus.ubAttackBusyCount = state.ubAttackBusy ? 1 : 0;
		if ( fTurnChanged )
			fInterfacePanelDirty = DIRTYLEVEL2;

		// The UI parts of CommonEnterCombatModeCode and ExitCombatMode (Tactical/Overhead.cpp).
		if ( fInCombat && !fWasInCombat )
		{
			CancelItemPointer();
			ResetInterfaceAndUI();
			ResetMultiSelection();
		}
		else if ( !fInCombat && fWasInCombat )
		{
			ScreenMsg( FONT_MCOLOR_LTYELLOW, MSG_INTERFACE, pMessageStrings[ MSG_FTM_EXIT_COMBAT ] );
			// A halted merc's destination is forgotten (ExitCombatMode does it for everyone). Not a merc still walking here: this
			// game may be a moment behind the host, and its path ends by itself.
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			{
				SOLDIERTYPE *pSoldier = id;
				if ( pSoldier->bActive && pSoldier->bInSector && pSoldier->pathing.usPathIndex >= pSoldier->pathing.usPathDataSize )
					pSoldier->pathing.sFinalDestination = pSoldier->sGridNo;
			}
		}

		// The turn bar, as the host shows it.
		std::wstring sTop = Utf8ToWide( state.sTop );
		if ( state.ubTopMessage )
		{
			if ( !gTacticalStatus.fInTopMessage || gTacticalStatus.ubTopMessageType != state.ubTopType ||
				wcsncmp( gTacticalStatus.zTopMessageString, sTop.c_str(), 19 ) != 0 )
				AddTopMessage( state.ubTopType, (STR16)sTop.c_str() );
		}
		else if ( gTacticalStatus.fInTopMessage )
			EndTopMessage();

		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->bInSector )
				pSoldier->aiData.bMoved = FALSE;
		}
		for ( size_t i = 0; i < state.moved.size(); i++ )
		{
			if ( state.moved[i] < TOTAL_SOLDIERS && MercPtrs[ state.moved[i] ] != NULL )
				MercPtrs[ state.moved[i] ]->aiData.bMoved = TRUE;
		}

		// The interrupt list, for the UI only (OK_INTERRUPT_MERC greys out who may not act).
		gubOutOfTurnPersons = (UINT16)state.outOfTurn.size();
		gubOutOfTurnOrder[0] = 255;		// END_OF_INTERRUPTS
		for ( size_t i = 0; i < state.outOfTurn.size(); i++ )
			gubOutOfTurnOrder[ i + 1 ] = state.outOfTurn[i];
		gubLastInterruptedGuy = state.usInterrupted;

		// UI lock while another team acts in turn-based combat (an interrupt changes the current team too), and in a
		// players' interrupt without a merc of mine.
		BOOLEAN fLock = fInCombat && ( state.uiFlags & TURNBASED ) && ( state.ubCurrentTeam != OUR_TEAM || InterruptLocksMe() );
		if ( fLock != gfClientLocked )
		{
			gfClientLocked = fLock;
			guiPendingOverrideEvent = fLock ? LU_BEGINUILOCK : LU_ENDUILOCK;
		}
		InterruptListApplied();

		Log( "client: seq %u COMBAT %s%s", msg.Seq(), Describe( state ).c_str(), fLock ? ", UI locked" : "" );
		// My attack order: its UI lock ends with the host's attack or with the players' turn.
		if ( !( fInCombat && ( state.uiFlags & TURNBASED ) && state.ubCurrentTeam == OUR_TEAM ) )
			ControlClientAttackOver( TRUE );
		else if ( fWasBusy && !state.ubAttackBusy )
			ControlClientAttackOver( FALSE );
		ClientSetFastForward( state.ubFastForward ? TRUE : FALSE, "the host's" );
	}

	BOOLEAN CombatClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_COMBAT )
			return FALSE;
		ClientApplyCombat( msg );
		return TRUE;
	}

	// Client: a loaded sync has the host's flags and current team, but the UI lock is this game's own: set it from
	// them (COMBAT messages older than the sync are not applied again).
	void CombatSyncLoaded()
	{
		gfClientLocked = ( gTacticalStatus.uiFlags & INCOMBAT ) && ( gTacticalStatus.uiFlags & TURNBASED ) &&
			( gTacticalStatus.ubCurrentTeam != OUR_TEAM || InterruptLocksMe() );
		if ( gfClientLocked )
			guiPendingOverrideEvent = LU_BEGINUILOCK;
		Log( "client: combat state from the sync: %s", Describe( CurrentState() ).c_str() );
		ClientSetFastForward( FALSE, "a save does not hold it; the host's next COMBAT sets it" );
		CombatClientMusic( "a sync was loaded" );
	}

	// Client: switching to turn-based is the host's (EnterCombatMode does not run here, so the key would at most change
	// this game's option). Ctrl+T: forced turn mode (ToggleTurnMode); Ctrl+X: turn-based while sneaking
	// (HandleTBEnterTurnbased). Both from the tactical key switch in Turn Based Input.cpp.
	BOOLEAN CombatTacticalKey( UINT16 usEvent, UINT32 usParam, UINT16 usKeyState )
	{
		if ( !ClientSkipsHostLogic() || usEvent != KEY_DOWN || !( usKeyState & CTRL_DOWN ) || ( usKeyState & ALT_DOWN ) )
			return FALSE;
		if ( usParam != 't' && usParam != 'x' )
			return FALSE;
		Log( "client: Ctrl+%c refused (turn mode is the host's)", (char)( usParam - 'a' + 'A' ) );
		ShowStatus( "Co-op: only the host can switch to turn-based." );
		return TRUE;
	}

	BOOLEAN ClientAttackBusyCall( const char *pWhat )
	{
		if ( !ClientSkipsHostLogic() )
			return FALSE;
		Log( "client: %s called here, ignored (attack busy is the host's)", pWhat );
		return TRUE;
	}

	void CombatStop()
	{
		if ( gfClientFastForward )
			ClientSetFastForward( FALSE, "co-op stopped" );
		gfClientFastForward = FALSE;
		gfHostSentAny = FALSE;
		gHostSent = COMBAT_STATE();
		gfClientLocked = FALSE;
		gVotes.clear();
		gfForceEndTurn = FALSE;
		gfRunningEndTurn = FALSE;
		gsLastWaiting.clear();
		gsLastHold.clear();
	}
}

// DEBUG.H's DebugAttackBusy (the engine's notes at the attack busy count's changes): a co-op host logs them with the
// count (attack busy from the merc placement's end kept the battle from ending).
void CoopAttackBusyNote( const char *pText )
{
	if ( !coop::IsHost() || !coop::IsActive() || pText == NULL )
		return;
	std::string s( pText );
	while ( !s.empty() && ( s.back() == '\n' || s.back() == '\r' ) )
		s.pop_back();
	coop::Log( "host: attack busy %u: %s", gTacticalStatus.ubAttackBusyCount, s.c_str() );
}
