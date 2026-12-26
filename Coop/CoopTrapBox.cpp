#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <deque>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "gameloop.h"
#include "GameSettings.h"
#include "Handle Items.h"
#include "Interface Control.h"
#include "Isometric Utils.h"
#include "jascreens.h"
#include "Items.h"
#include "MessageBoxScreen.h"
#include "Overhead.h"
#include "overhead map.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "World Items.h"
#include "worlddef.h"

// Co-op does not pause: the stop-time quotes and
// their trap and mine boxes.
//
// The engine: a merc who spots a booby trap on an item (ContinuePastBoobyTrap) or a mine on its way (HandleGotoNewGridNo)
// sets the trap globals (gpBoobyTrapSoldier, gpBoobyTrapItemPool, gsBoobyTrapGridNo, ...), a callback
// (SetStopTimeQuoteCallback) and says a stop-time quote; the quote makes tactical modal (no one moves, no mouse) and its
// end runs the callback, which asks a yes/no box (disarm? / flag the mine?); the box's callback acts with the globals.
// A merc going to a known trap gets the four-button disarm box at once (ExtendedDisarmMessageBox).
//
// Co-op: the quote stops no one (CheckForStopTimeQuotes); the callback is kept per merc with the trap state as it was
// at the spot (StopTimeQuoteSet), so another spot meanwhile cannot change it; the quote's end runs it with that state,
// if the merc still stands on that tile (else the question is dropped). The box (TrapBoxOpening, from DoMessageBox):
// - a client's merc: the host opens no box. It keeps the box's callback with the trap state and
//   sends PLAYER_BOX to the merc's owner (text, flags, the four buttons' texts, the tile for the camera). The owner's
//   client shows it as a real local box when it can (tactical, no other box); the answer comes back as CMD_BOX_ANSWER,
//   a command for that merc: the host checks the merc still stands there and the trapped item still lies there,
//   sets the globals again and runs the engine's callback (its lines go to that player as the command's result).
// - the host's own merc: the engine's box, its callback swapped for one that makes the same checks first.
// The host's UI is not locked and its camera not moved for a client's mine (MineSpottedDialogueCallBack, Overhead.cpp);
// a mine spotted out of combat stops only the finder's player's mercs.
// The map screen's trap box (BoobyTrapInMapScreenMessageBoxCallBack) stays as it is.
//
// Test aids: "/trapbox <yes|no|1-4> [after <ms>]" answers the next trap box on this side; host only: "/trap <x> <y>
// <item> <level>" puts an item with a booby trap of that level on the tile, "/mine <x> <y> <item> <level>" buries an
// armed pressure mine there. "/overhead <ms>" opens the overhead map for that long (back in tactical); "/autoflag <0|1>" (host) sets AUTOMATICALLY_FLAG_MINES_WHEN_SPOTTED.

// Handle Items.cpp (no header).
extern ITEM_POOL	*gpBoobyTrapItemPool;
extern INT8			gbBoobyTrapLevel;
extern BOOLEAN		gfDisarmingBuriedBomb;
extern CHAR16		gzUserDefinedButton1[ 128 ];	// MessageBoxScreen.cpp
extern CHAR16		gzUserDefinedButton2[ 128 ];
extern INT8			gbTrapDifficulty;
extern BOOLEAN		gfJustFoundBoobyTrap;
extern BOOLEAN		gfInItemPickupMenu;			// Interface Items.cpp
extern BOOLEAN		gfStartedFadingOut;			// Fade Screen.cpp
extern BOOLEAN		gfInMsgBox;					// MessageBoxScreen.cpp
ITEM_POOL *GetItemPoolForIndex( INT32 sGridNo, INT32 iItemIndex, UINT8 ubLevel );
void BoobyTrapDialogueCallBack( void );
void MineSpottedDialogueCallBack( void );
void BoobyTrapMessageBoxCallBack( UINT8 ubExitValue );
void ExtendedBoobyTrapMessageBoxCallBack( UINT8 ubExitValue );
void MineSpottedMessageBoxCallBack( UINT8 ubExitValue );

namespace coop
{
	typedef void (*QUOTE_CB)( void );
	typedef void (*BOX_CB)( UINT8 );

	// The trap globals at a moment, and where the merc stood.
	struct TRAP_STATE
	{
		UINT16	usID;
		UINT32	uiUnique;
		INT32	sSoldierGridNo;
		INT8	bSoldierLevel;
		INT32	sGridNo;
		INT8	bLevel;
		INT32	iItemIndex;			// -1: no item (a mine's flag box)
		UINT16	usItem;
		INT8	bDifficulty;
		BOOLEAN	fBuried;
		BOOLEAN	fJustFound;
	};

	struct QUOTE_WAIT
	{
		QUOTE_CB	pCallback;
		TRAP_STATE	state;
		UINT32		uiTac;		// the host's tactical time and the real time at the spot (the log shows the game ran)
		UINT32		uiReal;
	};

	struct HOST_BOX
	{
		UINT32		uiBox;
		UINT8		ubPlayer;
		BOX_CB		pCallback;
		INT32		iKind;		// a box kind of CoopBox.cpp; -1: a trap or mine box (state)
		TRAP_STATE	state;
		BOX_STATE	gen;
		UINT32		uiTac;
		UINT32		uiReal;
	};

	struct CLIENT_BOX
	{
		UINT32					uiBox;
		UINT16					usID;
		UINT32					uiUnique;
		INT32					sGridNo;
		UINT8					ubStyle;
		UINT32					uiFlags;
		UINT8					ubDefault;
		std::wstring			sText;
		std::vector<std::wstring>	buttons;
		std::wstring			button1, button2;
	};

	static std::map<UINT16, QUOTE_WAIT>	gQuoteWaits;		// host: per merc, the spot's callback until its quote ends
	static std::map<UINT32, HOST_BOX>	gHostBoxes;			// host: boxes of clients' mercs, by id
	static std::deque<HOST_BOX>			gLocalBoxes;		// my own boxes with a checked answer, in the order they open
	static UINT32						guiNextBox = 1;
	static std::deque<CLIENT_BOX>		gClientQueue;		// client: boxes to show
	static CLIENT_BOX					gClientShown;
	static BOOLEAN						gfClientShown = FALSE;
	static BOOLEAN						gfClientDrop = FALSE;	// client: the shown box closes without an answer
	static UINT8						gubAidAnswer = 0;		// test aid: the next trap box's answer on this side
	static UINT32						guiAidAfter = 0;
	static UINT32						guiAidShownAt = 0;
	static CHAR16						gzBoxText[ 512 ];
	static UINT32						guiAidOverheadMs = 0;	// test aid: the overhead map's time open (0: none asked)
	static UINT32						guiAidOverheadAt = 0;	// when it opened (0: not open by the aid)
	static UINT32						guiAidOverheadTac = 0;

	static const char *Side()
	{
		return IsHost() ? "host" : "client";
	}

	static std::string MercName( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier == NULL )
			return "?";
		return WideToUtf8( pSoldier->GetName() );
	}

	static const char *TrapName( BOX_CB pCallback )
	{
		if ( pCallback == BoobyTrapMessageBoxCallBack )
			return "disarm";
		if ( pCallback == ExtendedBoobyTrapMessageBoxCallBack )
			return "disarm (four buttons)";
		if ( pCallback == MineSpottedMessageBoxCallBack )
			return "flag the mine";
		return NULL;
	}

	static const char *BoxName( const HOST_BOX &box )
	{
		return box.iKind >= 0 ? BoxKindName( box.iKind ) : TrapName( box.pCallback );
	}

	// The callbacks that act on gpBoobyTrapItemPool's item.
	static BOOLEAN UsesItem( BOX_CB pBox, QUOTE_CB pQuote )
	{
		return pBox == BoobyTrapMessageBoxCallBack || pBox == ExtendedBoobyTrapMessageBoxCallBack || pQuote == BoobyTrapDialogueCallBack;
	}

	static TRAP_STATE Capture( BOOLEAN fItem )
	{
		TRAP_STATE s;
		SOLDIERTYPE *pSoldier = gpBoobyTrapSoldier;
		s.usID = (UINT16)pSoldier->ubID;
		s.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		s.sSoldierGridNo = pSoldier->sGridNo;
		s.bSoldierLevel = pSoldier->pathing.bLevel;
		s.sGridNo = gsBoobyTrapGridNo;
		s.bLevel = gbBoobyTrapLevel;
		s.iItemIndex = fItem && gpBoobyTrapItemPool != NULL ? gpBoobyTrapItemPool->iItemIndex : -1;
		s.usItem = s.iItemIndex >= 0 ? gWorldItems[ s.iItemIndex ].object.usItem : NOTHING;
		s.bDifficulty = gbTrapDifficulty;
		s.fBuried = gfDisarmingBuriedBomb;
		s.fJustFound = gfJustFoundBoobyTrap;
		return s;
	}

	// The checks before a late answer acts, then the globals as they were. "" = OK.
	static std::string Restore( const TRAP_STATE &s )
	{
		SOLDIERTYPE *pSoldier = WorldSoldier( s.usID, s.uiUnique );
		if ( pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector )
			return "the merc is not here";
		if ( pSoldier->stats.bLife < OKLIFE )
			return MercName( pSoldier ) + " is down";
		if ( pSoldier->sGridNo != s.sSoldierGridNo || pSoldier->pathing.bLevel != s.bSoldierLevel )
			return MercName( pSoldier ) + " moved";
		ITEM_POOL *pPool = NULL;
		if ( s.iItemIndex >= 0 )
		{
			if ( !ItemExistsAtLocation( s.sGridNo, s.iItemIndex, (UINT8)s.bLevel ) || gWorldItems[ s.iItemIndex ].object.usItem != s.usItem )
				return "the item is gone";
			pPool = GetItemPoolForIndex( s.sGridNo, s.iItemIndex, s.bLevel );
			if ( pPool == NULL )
				return "the item is gone";
		}
		gpBoobyTrapSoldier = pSoldier;
		gpBoobyTrapItemPool = pPool != NULL ? pPool : gpBoobyTrapItemPool;
		gsBoobyTrapGridNo = s.sGridNo;
		gbBoobyTrapLevel = s.bLevel;
		gbTrapDifficulty = s.bDifficulty;
		gfDisarmingBuriedBomb = s.fBuried;
		gfJustFoundBoobyTrap = s.fJustFound;
		return "";
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The stop-time quote (Dialogue Control.cpp)

	BOOLEAN StopTimeQuoteSet( void (*pCallback)( void ) )
	{
		if ( !IsActive() )
			return FALSE;
		if ( !IsHost() )
		{
			Log( "client: a stop-time quote's callback set here (the host's logic): dropped" );
			return TRUE;
		}
		// The map screen's trap (ContinuePastBoobyTrapInMapScreen: gpBoobyTrapItemPool not set) stays the engine's.
		if ( gpBoobyTrapSoldier == NULL || pCallback == NULL || ( guiTacticalInterfaceFlags & INTERFACE_MAPSCREEN ) )
			return FALSE;
		QUOTE_WAIT w;
		w.pCallback = pCallback;
		w.state = Capture( UsesItem( NULL, pCallback ) );
		w.uiTac = PlaybackLocalTac();
		w.uiReal = GetTickCount();
		if ( gQuoteWaits.count( w.state.usID ) )
			Log( "host: soldier %u: an older stop-time callback was not run (its quote never ended): replaced", w.state.usID );
		gQuoteWaits[ w.state.usID ] = w;
		Log( "host: soldier %u (%s) at %d: stop-time quote for %s at %d level %d (item %d), its callback waits for the quote's end",
			w.state.usID, MercName( gpBoobyTrapSoldier ).c_str(), w.state.sSoldierGridNo,
			pCallback == BoobyTrapDialogueCallBack ? "a booby trap" : pCallback == MineSpottedDialogueCallBack ? "a mine" : "?",
			w.state.sGridNo, w.state.bLevel, w.state.iItemIndex );
		return TRUE;
	}

	BOOLEAN StopTimeQuoteEnded( UINT16 usSoldierID )
	{
		if ( !IsActive() )
			return FALSE;
		std::map<UINT16, QUOTE_WAIT>::iterator it = gQuoteWaits.find( usSoldierID );
		if ( it == gQuoteWaits.end() )
			return FALSE;		// EndModalTactical: no modal to end; an engine callback (the map screen's) runs there
		QUOTE_WAIT w = it->second;
		gQuoteWaits.erase( it );
		std::string sWhy = Restore( w.state );
		Log( "host: soldier %u: stop-time quote ended (tactical time ran %u ms of %u ms), %s%s", usSoldierID, PlaybackLocalTac() - w.uiTac,
			GetTickCount() - w.uiReal, sWhy.empty() ? "its callback runs" : "its question dropped: ", sWhy.c_str() );
		if ( !sWhy.empty() )
			return TRUE;
		w.pCallback();
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The box (MessageBoxScreen.cpp)

	BOOLEAN TrapMercIsClients( SOLDIERTYPE *pSoldier )
	{
		return IsActive() && IsHost() && pSoldier != NULL && ControlOwnerOf( pSoldier ) != LocalPlayerID();
	}

	BOOLEAN SameOwner( SOLDIERTYPE *pA, SOLDIERTYPE *pB )
	{
		if ( !IsActive() || pA == NULL || pB == NULL )
			return TRUE;
		return ControlOwnerOf( pA ) == ControlOwnerOf( pB );
	}

	// The state check of a box, then the globals as they were. "" = OK.
	static std::string BoxRestore( const HOST_BOX &box )
	{
		return box.iKind >= 0 ? BoxKindRestore( box.iKind, box.gen ) : Restore( box.state );
	}

	static UINT16 BoxSoldier( const HOST_BOX &box )
	{
		return box.iKind >= 0 ? box.gen.merc.usID : box.state.usID;
	}

	// My own box (host or client): the answer, checked first (the boxes open in order: the front one is open).
	static void LocalAnswer( UINT8 ubExit )
	{
		if ( gLocalBoxes.empty() )
			return;
		HOST_BOX box = gLocalBoxes.front();
		gLocalBoxes.pop_front();
		std::string sWhy = BoxRestore( box );
		Log( "%s: my box %u (%s) answered %u (tactical time ran %u ms of %u ms): %s%s", Side(), box.uiBox, BoxName( box ), ubExit,
			PlaybackLocalTac() - box.uiTac, GetTickCount() - box.uiReal, sWhy.empty() ? "runs" : "dropped, ", sWhy.c_str() );
		if ( !sWhy.empty() )
		{
			ShowStatus( "The question is gone: %s.", sWhy.c_str() );
			return;
		}
		box.pCallback( ubExit );
	}

	BOOLEAN TrapBoxIsLocalAnswer( void (*pCallback)( UINT8 ) )
	{
		return pCallback == LocalAnswer;
	}

	void TrapBoxLocalDropped()
	{
		if ( !gLocalBoxes.empty() )
		{
			Log( "%s: my box %u (%s) dropped before it opened", Side(), gLocalBoxes.back().uiBox, BoxName( gLocalBoxes.back() ) );
			gLocalBoxes.pop_back();
		}
	}

	static UINT8 ButtonTexts( UINT32 uiFlags )
	{
		return ( uiFlags & MSG_BOX_FLAG_GENERIC_FOUR_BUTTONS ) ? 4 : ( uiFlags & MSG_BOX_FLAG_GENERIC_EIGHT_BUTTONS ) ? 8 :
			( uiFlags & MSG_BOX_FLAG_GENERIC_SIXTEEN_BUTTONS ) ? 16 : 0;
	}

	// Box id 0: only OK, no answer comes back.
	BOOLEAN PlayerOKBox( SOLDIERTYPE *pSoldier, const CHAR16 *pText )
	{
		if ( !TrapMercIsClients( pSoldier ) )
			return FALSE;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_PLAYER_BOX, uiSeq );
		msg.U32( 0 );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.U8( MSG_BOX_BASIC_STYLE );
		msg.U32( MSG_BOX_FLAG_OK );
		msg.U8( 0 );
		msg.Str( WideToUtf8( pText ), COOP_MAX_TEXT_LENGTH );
		msg.U8( 0 );
		msg.Str( "", 127 );
		msg.Str( "", 127 );
		SendToPlayer( ControlOwnerOf( pSoldier ), msg );
		Log( "host: seq %u PLAYER_BOX (only OK) for soldier %u: %s", uiSeq, (UINT16)pSoldier->ubID, WideToUtf8( pText ).c_str() );
		return TRUE;
	}

	BOOLEAN TrapBoxOpening( UINT8 ubStyle, const CHAR16 *pText, UINT32 uiFlags, void (*&pCallback)( UINT8 ), UINT8 ubDefaultButton )
	{
		if ( !IsActive() )
			return FALSE;
		HOST_BOX box;
		box.iKind = -1;
		if ( TrapName( pCallback ) != NULL && gpBoobyTrapSoldier != NULL )
		{
			if ( !IsHost() )
				return FALSE;		// a trap box is the host's logic (it comes to a client as PLAYER_BOX)
			box.state = Capture( UsesItem( pCallback, NULL ) );
			box.ubPlayer = ControlOwnerOf( gpBoobyTrapSoldier );
		}
		else
		{
			box.iKind = BoxKindOf( pCallback );
			if ( box.iKind < 0 )
				return FALSE;
			BoxKindCapture( box.iKind, box.gen );
			// The owner: the merc the box is about, else the player whose command runs, else
			// the host. A client's boxes are its own.
			box.ubPlayer = LocalPlayerID();
			if ( IsHost() && !BoxKindLocalOnly( box.iKind ) )
			{
				SOLDIERTYPE *pMerc = BoxKindMerc( box.iKind, box.gen );
				if ( pMerc != NULL && pMerc->bTeam == OUR_TEAM )
					box.ubPlayer = ControlOwnerOf( pMerc );
				else if ( ControlHostRunningCommand() )
					box.ubPlayer = ControlHostRunningFor();
				else if ( MapCmdsHostRunning() )
					box.ubPlayer = MapCmdsHostRunningFor();
			}
			// a box of the sector the away host would answer (no merc of its own in it) goes to
			// the first player in tactical. A box about the host's own merc waits for its return (BoxMustWait).
			if ( IsHost() && box.ubPlayer == LocalPlayerID() && StrategicHostBackground() && box.gen.merc.usID == (UINT16)NOBODY &&
				!BoxKindLocalOnly( box.iKind ) && TimeFirstOtherInTactical() != 0 )
			{
				box.ubPlayer = TimeFirstOtherInTactical();
				Log( "host: away, the %s box goes to %s (first in tactical)", BoxKindName( box.iKind ), PlayerName( box.ubPlayer ).c_str() );
			}
		}
		box.uiBox = guiNextBox++;
		box.pCallback = pCallback;
		box.uiTac = PlaybackLocalTac();
		box.uiReal = GetTickCount();
		if ( box.ubPlayer == LocalPlayerID() )
		{
			gLocalBoxes.push_back( box );
			pCallback = LocalAnswer;
			Log( "%s: my box %u (%s) for soldier %u: the answer is checked first (%u of mine open or waiting)", Side(), box.uiBox,
				BoxName( box ), BoxSoldier( box ), (UINT32)gLocalBoxes.size() );
			return FALSE;
		}
		gHostBoxes[ box.uiBox ] = box;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_PLAYER_BOX, uiSeq );
		const BOOLEAN fTrap = box.iKind < 0;
		msg.U32( box.uiBox );
		msg.U16( fTrap ? box.state.usID : box.gen.merc.usID );
		msg.U32( fTrap ? box.state.uiUnique : box.gen.merc.uiUnique );
		msg.U32( (UINT32)( fTrap ? box.state.sGridNo : box.gen.merc.usID != (UINT16)NOBODY ? box.gen.merc.sGridNo : box.gen.sGridNo ) );
		msg.U8( ubStyle );
		msg.U32( uiFlags );
		msg.U8( ubDefaultButton );
		msg.Str( WideToUtf8( pText ), COOP_MAX_TEXT_LENGTH );
		UINT8 ubButtons = ButtonTexts( uiFlags );
		msg.U8( ubButtons );
		for ( UINT8 i = 0; i < ubButtons; i++ )
			msg.Str( WideToUtf8( gzUserDefinedButton[ i ] ), 127 );
		msg.Str( WideToUtf8( gzUserDefinedButton1 ), 127 );		// the two-button and contract boxes' texts
		msg.Str( WideToUtf8( gzUserDefinedButton2 ), 127 );
		SendToPlayer( box.ubPlayer, msg );
		if ( fTrap )
			Log( "host: seq %u PLAYER_BOX %u (%s) to %s for soldier %u (%s) at %d, trap at %d level %d item %d",
				uiSeq, box.uiBox, BoxName( box ), PlayerName( box.ubPlayer ).c_str(), box.state.usID,
				MercName( gpBoobyTrapSoldier ).c_str(), box.state.sSoldierGridNo, box.state.sGridNo, box.state.bLevel, box.state.iItemIndex );
		else
			Log( "host: seq %u PLAYER_BOX %u (%s) to %s for soldier %u", uiSeq, box.uiBox, BoxName( box ),
				PlayerName( box.ubPlayer ).c_str(), box.gen.merc.usID );
		return TRUE;
	}

	// CMD_BOX_ANSWER (a command for that merc).
	BOOLEAN TrapBoxHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT32	uiBox = msg.U32();
		UINT8	ubExit = msg.U8();
		if ( !msg.OK() )
		{
			sWhy = "The host could not read the answer.";
			return FALSE;
		}
		const BOOLEAN fMerc = usID != (UINT16)NOBODY;		// a box of the world has no merc
		SOLDIERTYPE *pSoldier = fMerc ? ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_BOX_ANSWER", sWhy ) : NULL;
		std::map<UINT32, HOST_BOX>::iterator it = gHostBoxes.find( uiBox );
		if ( it == gHostBoxes.end() || it->second.ubPlayer != ubPlayer || BoxSoldier( it->second ) != usID )
		{
			Log( "host: CMD_BOX_ANSWER seq %u from %s: box %u (exit %u) not open for that merc", msg.Seq(), PlayerName( ubPlayer ).c_str(),
				uiBox, ubExit );
			if ( sWhy.empty() )
				sWhy = "That question is gone.";
			return FALSE;
		}
		HOST_BOX box = it->second;
		gHostBoxes.erase( it );
		if ( fMerc && pSoldier == NULL )
			return FALSE;
		std::string sTurn = fMerc ? ControlTurnRefusal( pSoldier ) : std::string();
		if ( !sTurn.empty() )
		{
			sWhy = sTurn;
			return FALSE;
		}
		ActsAsSelected selected( pSoldier );		// the surrender box's callback and its check ask for the selected merc
		std::string sNot = BoxRestore( box );
		Log( "host: CMD_BOX_ANSWER seq %u from %s: box %u (%s) soldier %u answered %u (tactical time ran %u ms of %u ms): %s", msg.Seq(),
			PlayerName( ubPlayer ).c_str(), uiBox, BoxName( box ), usID, ubExit, PlaybackLocalTac() - box.uiTac,
			GetTickCount() - box.uiReal, sNot.empty() ? "runs" : ( "dropped, " + sNot ).c_str() );
		if ( !sNot.empty() )
		{
			sWhy = "The question is gone: " + sNot + ".";
			return FALSE;
		}
		box.pCallback( ubExit );
		return TRUE;
	}

	BOOLEAN TrapBoxIsCommand( UINT16 usCmd )
	{
		return usCmd == COOP_MSG_CMD_BOX_ANSWER;
	}

	void TrapBoxPlayerLeft( UINT8 ubPlayer )
	{
		for ( std::map<UINT32, HOST_BOX>::iterator it = gHostBoxes.begin(); it != gHostBoxes.end(); )
		{
			if ( it->second.ubPlayer == ubPlayer )
			{
				Log( "host: box %u (%s) of soldier %u closed: the player left", it->first, BoxName( it->second ), BoxSoldier( it->second ) );
				it = gHostBoxes.erase( it );
			}
			else
				++it;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientAnswer( UINT8 ubExit )
	{
		if ( !gfClientShown )
			return;
		gfClientShown = FALSE;
		if ( gfClientDrop )
		{
			gfClientDrop = FALSE;
			Log( "client: trap box %u closed unanswered", gClientShown.uiBox );
			return;
		}
		if ( gClientShown.uiBox == 0 )
			return;		// PlayerOKBox
		CoopWriter msg( COOP_MSG_CMD_BOX_ANSWER, NextSeq() );
		msg.U16( gClientShown.usID );
		msg.U32( gClientShown.uiUnique );
		msg.U32( gClientShown.uiBox );
		msg.U8( ubExit );
		SendToHost( msg );
		Log( "client: CMD_BOX_ANSWER box %u soldier %u: exit %u", gClientShown.uiBox, gClientShown.usID, ubExit );
	}

	BOOLEAN TrapBoxClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_PLAYER_BOX )
			return FALSE;
		CLIENT_BOX box;
		box.uiBox = msg.U32();
		box.usID = msg.U16();
		box.uiUnique = msg.U32();
		box.sGridNo = (INT32)msg.U32();
		box.ubStyle = msg.U8();
		box.uiFlags = msg.U32();
		box.ubDefault = msg.U8();
		box.sText = Utf8ToWide( msg.Str( COOP_MAX_TEXT_LENGTH ) );
		UINT8 ubButtons = msg.U8();
		for ( UINT8 i = 0; i < ubButtons && i < NUM_CUSTOM_BUTTONS && msg.OK(); i++ )
			box.buttons.push_back( Utf8ToWide( msg.Str( 127 ) ) );
		box.button1 = Utf8ToWide( msg.Str( 127 ) );
		box.button2 = Utf8ToWide( msg.Str( 127 ) );
		if ( !msg.OK() )
		{
			Log( "client: seq %u bad PLAYER_BOX", msg.Seq() );
			return TRUE;
		}
		gClientQueue.push_back( box );
		Log( "client: seq %u PLAYER_BOX %u for soldier %u at %d: queued (%u waiting)", msg.Seq(), box.uiBox, box.usID, box.sGridNo,
			(UINT32)gClientQueue.size() );
		return TRUE;
	}

	static std::string ClientCannotShow()
	{
		if ( SyncClientBusy() || SyncClientLoadPending() )
			return "a sync is under way";
		if ( gfInMsgBox || guiCurrentScreen == MSG_BOX_SCREEN )
			return "another box is open";
		if ( gfStartedFadingOut || guiCurrentScreen == FADE_SCREEN || guiPendingScreen != NO_PENDING_SCREEN )
			return "a screen change is under way";
		if ( guiCurrentScreen != GAME_SCREEN )
			return "not in tactical";
		if ( gfInItemPickupMenu )
			return "an item menu is open";
		return "";
	}

	void TrapBoxClientBeforeLoad()
	{
		if ( !IsClient() )
			return;
		if ( !gClientQueue.empty() )
			Log( "client: %u trap boxes dropped (the host's game loads)", (UINT32)gClientQueue.size() );
		gClientQueue.clear();
	}

	// Each frame: show the next box; a test aid's answer; a sync or the session's end closes a shown box.
	void TrapBoxUpdate()
	{
		if ( guiAidOverheadMs != 0 && guiCurrentScreen == GAME_SCREEN && guiPendingScreen == NO_PENDING_SCREEN )
		{
			if ( guiAidOverheadAt == 0 )
			{
				if ( !InOverheadMap() )
					GoIntoOverheadMap();
				guiAidOverheadAt = GetTickCount();
				guiAidOverheadTac = PlaybackLocalTac();
				Log( "%s: /overhead: the overhead map is open for %u ms", Side(), guiAidOverheadMs );
			}
			else if ( GetTickCount() - guiAidOverheadAt >= guiAidOverheadMs )
			{
				if ( InOverheadMap() )
					KillOverheadMap();
				Log( "%s: /overhead: the overhead map is closed (tactical time ran %u ms of %u ms)", Side(),
					PlaybackLocalTac() - guiAidOverheadTac, GetTickCount() - guiAidOverheadAt );
				guiAidOverheadMs = 0;
				guiAidOverheadAt = 0;
			}
		}
		if ( !IsClient() )
			return;
		if ( gfClientShown )
		{
			if ( !gfClientDrop && ( SessionEnded() || SyncClientLoadPending() ) && gMsgBox.ExitCallback == ClientAnswer &&
				gMsgBox.bHandled == 0 )
			{
				gfClientDrop = TRUE;
				gMsgBox.bHandled = MSG_BOX_RETURN_NO;
				Log( "client: trap box %u closes: %s", gClientShown.uiBox, SessionEnded() ? "the session ended" : "a sync loads" );
			}
			return;
		}
		if ( gClientQueue.empty() || !ClientCannotShow().empty() )
			return;
		gClientShown = gClientQueue.front();
		gClientQueue.pop_front();
		SOLDIERTYPE *pSoldier = WorldSoldier( gClientShown.usID, gClientShown.uiUnique );
		if ( pSoldier == NULL && gClientShown.usID != (UINT16)NOBODY )
		{
			Log( "client: trap box %u: soldier %u is not here, dropped", gClientShown.uiBox, gClientShown.usID );
			return;
		}
		wcsncpy( gzUserDefinedButton1, gClientShown.button1.c_str(), 127 );
		gzUserDefinedButton1[ 127 ] = 0;
		wcsncpy( gzUserDefinedButton2, gClientShown.button2.c_str(), 127 );
		gzUserDefinedButton2[ 127 ] = 0;
		for ( size_t i = 0; i < gClientShown.buttons.size(); i++ )
		{
			wcsncpy( gzUserDefinedButton[ i ], gClientShown.buttons[i].c_str(), 127 );
			gzUserDefinedButton[ i ][ 127 ] = 0;
			gzUserDefinedButtonColor[ i ] = 0;
		}
		wcsncpy( gzBoxText, gClientShown.sText.c_str(), 511 );
		gzBoxText[ 511 ] = 0;
		if ( !TileIsOutOfBounds( gClientShown.sGridNo ) )
			LocateGridNo( gClientShown.sGridNo );
		gfClientShown = TRUE;
		gfClientDrop = FALSE;
		guiAidShownAt = GetTickCount();
		DoMessageBox( gClientShown.ubStyle, gzBoxText, GAME_SCREEN, gClientShown.uiFlags, ClientAnswer, NULL, gClientShown.ubDefault );
		Log( "client: trap box %u for soldier %u (%s) shown: %s", gClientShown.uiBox, gClientShown.usID, MercName( pSoldier ).c_str(),
			WideToUtf8( gzBoxText ).c_str() );
	}

	// From MsgBoxFrame (the box screen's loop): the test aid's answer.
	void TrapBoxMsgBoxFrame()
	{
		if ( gubAidAnswer == 0 || gMsgBox.bHandled != 0 )
			return;
		if ( gMsgBox.ExitCallback != ClientAnswer && gMsgBox.ExitCallback != LocalAnswer )
			return;
		if ( gMsgBox.ExitCallback == LocalAnswer && guiAidShownAt == 0 )
			guiAidShownAt = GetTickCount();
		if ( GetTickCount() - guiAidShownAt < guiAidAfter )
			return;
		Log( "%s: trap box answered %u by the aid", Side(), gubAidAnswer );
		gMsgBox.bHandled = gubAidAnswer;
		gubAidAnswer = 0;
		guiAidShownAt = 0;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids

	static BOOLEAN AidTile( int iX, int iY, INT32 &sGridNo )
	{
		if ( iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS )
			return FALSE;
		sGridNo = iY * WORLD_COLS + iX;
		return TRUE;
	}

	static void AidPlace( BOOLEAN fMine, const std::string &sArgs )
	{
		const char *pName = fMine ? "/mine" : "/trap";
		int		iX = -1, iY = -1, iItem = 0, iLevel = 1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%d %d %d %d", &iX, &iY, &iItem, &iLevel ) != 4 || !AidTile( iX, iY, sGridNo ) || iItem <= 0 ||
			iItem >= MAXITEMS || iLevel < 1 || iLevel > 20 )
			return ShowStatus( "Usage: %s <x> <y> <item> <trap level 1-20>", pName );
		if ( !IsHost() )
			return ShowStatus( "Only the host can use %s.", pName );
		OBJECTTYPE obj;
		if ( !CreateItem( (UINT16)iItem, 100, &obj ) )
			return ShowStatus( "%s: item %d could not be made.", pName, iItem );
		INT32 iIndex = -1;
		if ( fMine )
		{
			ArmBomb( &obj, 0 );		// a pressure detonator (as the engine's map mines)
			obj[0]->data.bTrap = (INT8)iLevel;
			obj.fFlags |= OBJECT_ARMED_BOMB;
			InternalAddItemToPool( &sGridNo, &obj, BURIED, 0, WORLD_ITEM_ARMED_BOMB, 0, NOBODY, &iIndex );
		}
		else
		{
			obj[0]->data.bTrap = (INT8)iLevel;
			InternalAddItemToPool( &sGridNo, &obj, VISIBLE, 0, 0, 0, NOBODY, &iIndex );
		}
		Log( "host: %s item %d level %d at %d: world item %d", pName, iItem, iLevel, sGridNo, iIndex );
		ShowStatus( "%s: item %d (trap level %d) at %d,%d: world item %d.", pName, iItem, iLevel, iX, iY, iIndex );
	}

	static void AidAnswer( const std::string &sArgs )
	{
		char	zAnswer[16] = "", zAfter[16] = "";
		int		iAfter = 0;
		int		iArgs = sscanf( sArgs.c_str(), "%15s %15s %d", zAnswer, zAfter, &iAfter );
		UINT8	ubAnswer = !_stricmp( zAnswer, "yes" ) ? MSG_BOX_RETURN_YES : !_stricmp( zAnswer, "no" ) ? MSG_BOX_RETURN_NO :
			( atoi( zAnswer ) >= 1 && atoi( zAnswer ) <= 16 ) ? (UINT8)atoi( zAnswer ) : 0;
		if ( iArgs < 1 || ubAnswer == 0 || ( iArgs >= 2 && ( _stricmp( zAfter, "after" ) != 0 || iArgs < 3 || iAfter < 0 ) ) )
			return ShowStatus( "Usage: /trapbox <yes|no|1-16> [after <ms>]" );
		gubAidAnswer = ubAnswer;
		guiAidAfter = (UINT32)iAfter;
		guiAidShownAt = 0;
		Log( "%s: /trapbox: the next trap box is answered %u after %d ms", Side(), ubAnswer, iAfter );
		ShowStatus( "/trapbox: the next trap box gets answer %u after %d ms.", ubAnswer, iAfter );
	}

	BOOLEAN TrapBoxChatCommand( const std::string &sText )
	{
		static const char *aNames[] = { "/trapbox", "/trap", "/mine", "/overhead", "/autoflag" };
		for ( size_t i = 0; i < sizeof( aNames ) / sizeof( aNames[0] ); i++ )
		{
			size_t uiLength = strlen( aNames[i] );
			if ( sText.compare( 0, uiLength, aNames[i] ) != 0 || ( sText.size() > uiLength && sText[ uiLength ] != ' ' ) )
				continue;
			std::string sArgs = sText.size() > uiLength + 1 ? sText.substr( uiLength + 1 ) : "";
			if ( i == 0 )
				AidAnswer( sArgs );
			else if ( i == 4 )
			{
				if ( !IsHost() || ( sArgs != "0" && sArgs != "1" ) )
					ShowStatus( "Usage (host): /autoflag <0|1>" );
				else
				{
					gGameExternalOptions.automaticallyFlagMines = sArgs == "1" ? TRUE : FALSE;
					Log( "host: /autoflag: a spotted mine is %s", sArgs == "1" ? "flagged at once" : "asked about" );
					ShowStatus( "/autoflag: %s.", sArgs == "1" ? "spotted mines are flagged at once" : "a box asks to flag a spotted mine" );
				}
			}
			else if ( i == 3 )
			{
				int iMs = atoi( sArgs.c_str() );
				if ( iMs <= 0 )
					ShowStatus( "Usage: /overhead <ms>" );
				else
				{
					guiAidOverheadMs = (UINT32)iMs;
					guiAidOverheadAt = 0;
				}
			}
			else
				AidPlace( i == 2, sArgs );
			return TRUE;
		}
		return FALSE;
	}
}
