#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>
#include <algorithm>

#include "types.h"
#include "Button System.h"
#include "message.h"
#include "Game Clock.h"
#include "Game Event Hook.h"
#include "gameloop.h"
#include "jascreens.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Map.h"
#include "Merc Contract.h"
#include "MessageBoxScreen.h"
#include "Overhead.h"
#include "PreBattle Interface.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Text.h"
#include "Assignments.h"
#include "mapscreen.h"
#include "PopUpBox.h"
#include "gamescreen.h"
#include "Strategic Movement.h"

// World-event boxes and strategic map messages.
// The host answers every world-event box; the other players see it read-only.
//
// Host: a box of the world (not of a player's own click) is told to every client as WORLD_BOX (id, kind, the host box's
// flags, text) and its end as WORLD_BOX_CLOSE (id, exit code, the button's name). Kinds:
// - message boxes (one hook in DoMessageBox, two around ExitMsgBox's callback): opened in world scope, i.e. while the
//   event loop runs (gfProcessingGameEvents: group arrivals, NPC of note, groups together, contract over, ...), inside
//   a world box's callback, in the contract renewal sequence (gfInContractMenuFromRenewSequence: the insurance and gear
//   questions), or while the host runs a client's map or laptop command (boxes the engine still asks there);
// - the pre-battle panel (InitPreBattleInterface, the three buttons, KillPreBattleInterface);
// - the contract menu of the renewal sequence and the update box, read from the engine's flags each host frame (both
//   are map screen panels, not message boxes); the renewal's choice closes it at once (ContractRequest, DismissRequest).
// The engine's flow and callbacks on the host are unchanged.
//
// Client: the host's open boxes as a stack; the newest is shown as a message box with one OK button and a line "the
// host decides". Its clicks and keys are refused (MsgBoxFrame, in the box screen's loop); it closes when the host's
// closes (or for a newer box, a sync load, the session's end). Its callback only logs: a client's click never reaches
// any state. Shown only on the map screen or in tactical, with no other box, fade or sync under way (else it waits;
// on the laptop until the player leaves it).
// After a player's sync the host sends its open boxes again (a join while a panel is open).
//
// each box has a deciding player (WORLD_BOX's decider); the others see it read-only.
// - A message box the host opens while it runs a client's command (MapCmdsHostRunning: the insurance question after
//   an insured merc's extension) is that player's: the client shows the real box with its buttons, its button comes
//   back as WORLD_BOX_ANSWER and is pressed in the host's box (MsgBoxFrame: gMsgBox.bHandled, as the box's buttons do);
//   the host's own clicks and keys on it are refused. Boxes with numbered generic buttons (texts not sent) stay the host's.
// - The renewal's contract menu is the merc owner's: the owner's client opens the engine's contract menu for that merc
//   (as DIALOGUE_SPECIAL_EVENT_SHOW_CONTRACT_MENU does, Dialogue Control.cpp); a click on one of its lines goes as
//   CMD_RENEWAL and the host makes the same click on its own menu (ContractMenuBtnCallback), so every line does what
//   the engine does in a renewal. The host player's clicks on that menu are refused (ContractMenuClick).
// - The update box is shown on each client as the engine's own box (same mercs and reason); each player closes its
//   own copy (on a client only local UI changes: its pause lock, and the time calls do nothing there).
// A deciding player who leaves: its boxes fall to the host.
//
// Map messages: a host line made in world scope (the event loop or a world box's callback; not co-op's own MSG_CHAT
// lines) goes to every client as MAP_MESSAGE (color, priority, text) and is shown there with ScreenMsg (in order with
// the host's results, not kept for a sync: as QUOTE). Lines of a client's command go to that player (CMD_RESULT).
//
// Test aids (host, on its next map screen frame): "/pbi auto|go|retreat" (a click on that pre-battle button: its
// engine callback), "/renewal <merc>" (the merc's contract ends this hour; then what the
// about-to-leave event runs), "/renewal start" (what the renewal event runs), "/renewal day|week|twoweeks|dismiss" (a click on that line of the open contract menu).

// Engine state and functions without a header (Game Events.cpp, PreBattle Interface.cpp, Assignments.cpp,
// MessageBoxScreen.cpp, Map Screen Interface.cpp, Fade Screen.cpp).
extern BOOLEAN		gfProcessingGameEvents;
extern UINT32		iPBButton[3];
extern BOOLEAN		gfInMsgBox;
extern BOOLEAN		gfStartedFadingOut;
extern SOLDIERTYPE	*pUpdateSoldierBox[];
extern INT32		iReasonForSoldierUpDate;
extern UINT8		ubNumContractRenewals;
INT32	GetNumberOfMercsInUpdateList( void );
void	AutoResolveBattleCallback( GUI_BUTTON *btn, INT32 reason );
void	GoToSectorCallback( GUI_BUTTON *btn, INT32 reason );
void	RetreatMercsCallback( GUI_BUTTON *btn, INT32 reason );
void	ContractMenuBtnCallback( MOUSE_REGION *pRegion, INT32 iReason );
BOOLEAN	WillMercRenew( SOLDIERTYPE *pSoldier, BOOLEAN fSayQuote );
// (Strategic Merc Handler.cpp, MessageBoxScreen.cpp, Assignments.cpp, mapscreen.cpp, Map Screen Interface.cpp).
extern BOOLEAN		fProcessingAMerc;
extern SOLDIERTYPE	*pProcessingSoldier;
extern CHAR16		gzUserDefinedButton1[ 128 ];
extern CHAR16		gzUserDefinedButton2[ 128 ];
extern INT32		giContractHighLine;
extern BOOLEAN		fGlowContractRegion;
extern BOOLEAN		fTeamPanelDirty;
extern BOOLEAN		fCharacterInfoPanelDirty;
extern BOOLEAN		gfRenderPBInterface;
extern BOOLEAN		fMapScreenBottomDirty;

#define WORLD_BOX_TEXT_LENGTH	1200	// bytes (UTF-8)
#define UPDATE_BOX_SLOTS		20		// SIZE_OF_UPDATE_BOX (Map Screen Interface.cpp)

namespace coop
{
	enum WorldBoxKind
	{
		WB_MSGBOX = 1,
		WB_PREBATTLE,
		WB_CONTRACT,
		WB_UPDATE,
	};

	static const char *KindName( UINT8 ubKind )
	{
		switch ( ubKind )
		{
			case WB_MSGBOX:		return "message box";
			case WB_PREBATTLE:	return "pre-battle";
			case WB_CONTRACT:	return "contract renewal";
			case WB_UPDATE:		return "update box";
			default:			return "unknown";
		}
	}

	struct OPEN_BOX
	{
		UINT16				usID;
		UINT8				ubKind;
		UINT32				uiFlags;
		std::string			sText;
		UINT8				ubDecider;			// the player who answers it; the others see it read-only
		std::string			sButton1;			// a box's two user-defined button texts (generic and wide buttons)
		std::string			sButton2;
		std::vector<UINT16>	ids;				// contract renewal: the merc; update box: its mercs (soldier IDs)
		std::vector<UINT32>	uniques;
		INT32				iReason;			// update box: the engine's reason (iReasonForSoldierUpDate)
		// The pre-battle panel's inputs: the client shows the engine's panel with them.
		UINT8				ubPbiGroup;			// the battle group (0: none)
		UINT8				ubPbiX, ubPbiY, ubPbiZ;
		UINT8				ubPbiCode, ubPbiExplicit;	// the host's encounter codes
		UINT8				ubPbiPersistent;

		OPEN_BOX() : usID( 0 ), ubKind( 0 ), uiFlags( 0 ), ubDecider( 0 ), iReason( -1 ), ubPbiGroup( 0 ), ubPbiX( 0 ), ubPbiY( 0 ),
			ubPbiZ( 0 ), ubPbiCode( 0 ), ubPbiExplicit( 0 ), ubPbiPersistent( 0 ) {}
	};

	// Host.
	static std::vector<OPEN_BOX>	gHostOpen;
	static UINT16		gusNextID = 1;
	static UINT16		gusMsgBox = 0;			// the host's open message box, when it is a world one
	static UINT32		guiMsgBoxFlags = 0;
	static BOOLEAN		gfInWorldCallback = FALSE;	// ExitMsgBox runs a world box's callback now
	static UINT16		gusPbi = 0;
	static UINT16		gusContract = 0;
	static BOOLEAN		gfContractAnswered = FALSE;	// this renewal step's panel was closed (not opened again)
	static UINT16		gusUpdate = 0;
	static std::string	gsAidPending;
	static UINT16		gusAnswerID = 0;		// the deciding client's answer for this box, pressed in its next frame
	static UINT8		gubAnswer = 0;
	static UINT16		gusHostRefusedLine = 0;

	// Client.
	static std::vector<OPEN_BOX>	gStack;
	static UINT16		gusShown = 0;			// the host's box shown here now
	static BOOLEAN		gfRelease = FALSE;		// close the shown box
	static std::string	gsReleaseWhy;
	static UINT16		gusRefusedLine = 0;		// the box whose refusal line was shown
	static UINT16		gusWaitLogged = 0;
	static CHAR16		gzBoxText[ 1400 ];
	static BOOLEAN		gfShownIsMine = FALSE;	// the shown box is this player's to answer (real buttons)
	static std::vector<UINT16>	gAnswered;		// boxes this player answered (their close comes from the host)
	static UINT16		gusMenuOpened = 0;		// the renewal box whose contract menu co-op opened here
	static std::vector<OPEN_BOX>	gUpdates;		// update boxes to show here (each player closes its own)
	static UINT16		gusUpdateShown = 0;		// the host's update box shown here as mine (its close is logged)
	static UINT16		gusPbiShown = 0;		// the host's pre-battle panel shown here as the engine's panel
	static BOOLEAN		gfPbiDisplay = FALSE;	// InitPreBattleInterface runs as that copy now
	static OPEN_BOX		gPbiBox;
	static UINT16		gusPbiWaitLogged = 0;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected();
	}

	// The engine's exit codes (MessageBoxScreen.h) by the box's buttons.
	static std::string ButtonName( UINT32 uiFlags, UINT8 ubExit )
	{
		if ( uiFlags & MSG_BOX_FLAG_CONTINUESTOP )
			return ubExit == MSG_BOX_RETURN_YES ? "continue" : ubExit == MSG_BOX_RETURN_NO ? "stop" : "exit " + std::to_string( ubExit );
		switch ( ubExit )
		{
			case MSG_BOX_RETURN_OK:			return "OK";
			case MSG_BOX_RETURN_YES:		return "yes";
			case MSG_BOX_RETURN_NO:			return "no";
			case MSG_BOX_RETURN_CONTRACT:	return "contract";
			case MSG_BOX_RETURN_LIE:		return "lie";
			default:						return "button " + std::to_string( ubExit );
		}
	}

	static std::string ButtonsText( UINT8 ubKind, UINT32 uiFlags )
	{
		if ( ubKind != WB_MSGBOX )
			return "";
		if ( uiFlags & MSG_BOX_FLAG_CONTINUESTOP )
			return "continue or stop";
		if ( uiFlags & MSG_BOX_FLAG_YESNO )
			return "yes or no";
		if ( uiFlags & ( MSG_BOX_FLAG_YESNOCONTRACT | MSG_BOX_FLAG_OKCONTRACT | MSG_BOX_FLAG_GENERICCONTRACT ) )
			return "one of its buttons";
		if ( uiFlags & MSG_BOX_FLAG_OK )
			return "OK";
		return "one of its buttons";
	}

	static void WriteBox( CoopWriter &msg, const OPEN_BOX &box )
	{
		msg.U16( box.usID );
		msg.U8( box.ubKind );
		msg.U32( box.uiFlags );
		msg.Str( box.sText, WORLD_BOX_TEXT_LENGTH );
		msg.U8( box.ubDecider );
		msg.Str( box.sButton1, 128 );
		msg.Str( box.sButton2, 128 );
		msg.U8( (UINT8)box.ids.size() );
		for ( size_t i = 0; i < box.ids.size(); i++ )
		{
			msg.U16( box.ids[i] );
			msg.U32( box.uniques[i] );
		}
		msg.U32( (UINT32)box.iReason );
		msg.U8( box.ubPbiGroup );
		msg.U8( box.ubPbiX );
		msg.U8( box.ubPbiY );
		msg.U8( box.ubPbiZ );
		msg.U8( box.ubPbiCode );
		msg.U8( box.ubPbiExplicit );
		msg.U8( box.ubPbiPersistent );
	}

	static BOOLEAN ReadBox( CoopReader &msg, OPEN_BOX &box )
	{
		box.usID = msg.U16();
		box.ubKind = msg.U8();
		box.uiFlags = msg.U32();
		box.sText = msg.Str( WORLD_BOX_TEXT_LENGTH );
		box.ubDecider = msg.U8();
		box.sButton1 = msg.Str( 128 );
		box.sButton2 = msg.Str( 128 );
		UINT8 ubCount = msg.U8();
		for ( UINT8 i = 0; i < ubCount && msg.OK(); i++ )
		{
			box.ids.push_back( msg.U16() );
			box.uniques.push_back( msg.U32() );
		}
		box.iReason = (INT32)msg.U32();
		box.ubPbiGroup = msg.U8();
		box.ubPbiX = msg.U8();
		box.ubPbiY = msg.U8();
		box.ubPbiZ = msg.U8();
		box.ubPbiCode = msg.U8();
		box.ubPbiExplicit = msg.U8();
		box.ubPbiPersistent = msg.U8();
		return msg.OK();
	}

	static OPEN_BOX *FindHostBox( UINT16 usID )
	{
		for ( size_t i = 0; i < gHostOpen.size(); i++ )
			if ( gHostOpen[i].usID == usID )
				return &gHostOpen[i];
		return NULL;
	}

	static SOLDIERTYPE *BoxMerc( const OPEN_BOX &box, size_t i )
	{
		if ( i >= box.ids.size() || box.ids[i] >= TOTAL_SOLDIERS )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ box.ids[i] ];
		if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != box.uniques[i] )
			return NULL;
		return pSoldier;
	}

	static void AddMerc( OPEN_BOX &box, SOLDIERTYPE *pSoldier )
	{
		box.ids.push_back( (UINT16)pSoldier->ubID );
		box.uniques.push_back( pSoldier->uiUniqueSoldierIdValue );
	}

	static UINT16 HostOpen( OPEN_BOX box, const char *pWhy )
	{
		box.usID = gusNextID++;
		if ( gusNextID == 0 )
			gusNextID = 1;
		box.sText = box.sText.substr( 0, WORLD_BOX_TEXT_LENGTH );
		gHostOpen.push_back( box );

		UINT32 uiSeq = NextSeq();
		Log( "host: seq %u world box %u open (%s; %s; flags %08x; decider %u %s): %s", uiSeq, box.usID, KindName( box.ubKind ),
			pWhy, box.uiFlags, box.ubDecider, PlayerName( box.ubDecider ).c_str(), box.sText.c_str() );
		CoopWriter msg( COOP_MSG_WORLD_BOX, uiSeq );
		WriteBox( msg, box );
		SendToClients( msg );
		if ( box.ubDecider != LocalPlayerID() )
			ShowStatus( "%s decides this one (%s).", PlayerName( box.ubDecider ).c_str(), KindName( box.ubKind ) );
		return box.usID;
	}

	static void HostClose( UINT16 usID, UINT8 ubExit, const std::string &sChoice )
	{
		for ( size_t i = 0; i < gHostOpen.size(); i++ )
		{
			if ( gHostOpen[i].usID != usID )
				continue;
			UINT32 uiSeq = NextSeq();
			Log( "host: seq %u world box %u closed (%s): %s", uiSeq, usID, KindName( gHostOpen[i].ubKind ), sChoice.c_str() );
			gHostOpen.erase( gHostOpen.begin() + i );
			CoopWriter msg( COOP_MSG_WORLD_BOX_CLOSE, uiSeq );
			msg.U16( usID );
			msg.U8( ubExit );
			msg.Str( sChoice, COOP_MAX_TEXT_LENGTH );
			SendToClients( msg );
			return;
		}
	}

	// Why a box opened now is the world's ("" = it is not).
	static BOOLEAN	gfForcedScope = FALSE;	// a world box that waited opens now (WorldBoxForceScope)

	static const char *WorldScope()
	{
		if ( gfForcedScope )
			return "a world box that waited";
		if ( gfProcessingGameEvents )
			return "game events";
		if ( gfInWorldCallback )
			return "a world box's callback";
		if ( gfInContractMenuFromRenewSequence )
			return "the contract renewal sequence";
		if ( MapCmdsHostRunning() )
			return "a client's command";
		return "";
	}

	// a box of the world asked under the host's running laptop waits for the map screen.
	BOOLEAN WorldBoxScopeNow()
	{
		return gfProcessingGameEvents || gfInWorldCallback || gfInContractMenuFromRenewSequence;
	}

	void WorldBoxForceScope( BOOLEAN fOn )
	{
		gfForcedScope = fOn;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Hooks: message boxes (Ja2/MessageBoxScreen.cpp)

	void MsgBoxOpened( const CHAR16 *pText, UINT32 uiFlags )
	{
		if ( !HostSends() )
			return;
		const char *pWhy = WorldScope();
		if ( *pWhy == 0 )
			return;
		if ( gusMsgBox != 0 )		// one box at a time (DoMessageBox): a close we did not see
			HostClose( gusMsgBox, 0, "replaced (its close was not seen)" );
		OPEN_BOX box;
		box.ubKind = WB_MSGBOX;
		box.uiFlags = uiFlags;
		box.sText = WideToUtf8( pText );
		// a box of a client's command is that player's. Numbered generic buttons take
		// their texts from gzUserDefinedButton[] (not sent): those stay the host's.
		box.ubDecider = LocalPlayerID();
		if ( MapCmdsHostRunning() && !( uiFlags & ( MSG_BOX_FLAG_GENERIC_FOUR_BUTTONS | MSG_BOX_FLAG_GENERIC_EIGHT_BUTTONS |
			MSG_BOX_FLAG_GENERIC_SIXTEEN_BUTTONS ) ) )
			box.ubDecider = MapCmdsHostRunningFor();
		if ( uiFlags & ( MSG_BOX_FLAG_GENERICCONTRACT | MSG_BOX_FLAG_GENERIC_TWO_BUTTONS | MSG_BOX_FLAG_WIDE_BUTTONS ) )
		{
			box.sButton1 = WideToUtf8( gzUserDefinedButton1 );
			box.sButton2 = WideToUtf8( gzUserDefinedButton2 );
		}
		gusMsgBox = HostOpen( box, pWhy );
		guiMsgBoxFlags = uiFlags;
		gusAnswerID = 0;
	}

	// A text the host reads and clicks away that is no message box (UB: Jerry breaks the laptop's antenna): the others see it
	// until the host's click.
	static UINT16 gusTextBox = 0;

	void WorldTextOpened( const CHAR16 *pText )
	{
		if ( !HostSends() )
			return;
		WorldTextClosed();
		OPEN_BOX box;
		box.ubKind = WB_MSGBOX;
		box.uiFlags = MSG_BOX_FLAG_OK;
		box.sText = WideToUtf8( pText );
		box.ubDecider = LocalPlayerID();
		gusTextBox = HostOpen( box, "a text box" );
	}

	void WorldTextClosed()
	{
		if ( gusTextBox != 0 )
			HostClose( gusTextBox, MSG_BOX_RETURN_OK, "OK" );
		gusTextBox = 0;
	}

	// The deciding client's button (WORLD_BOX_ANSWER): pressed in the host box's next frame (MsgBoxFrame).
	void WorldBoxHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT8	ubExit = msg.U8();
		if ( !msg.OK() )
			return Log( "host: bad WORLD_BOX_ANSWER from %s", PlayerName( ubPlayer ).c_str() );
		OPEN_BOX *pBox = FindHostBox( usID );
		if ( pBox == NULL || usID != gusMsgBox || pBox->ubDecider != ubPlayer || ubExit == 0 )
			return Log( "host: seq %u WORLD_BOX_ANSWER for box %u (exit %u) from %s ignored: %s", msg.Seq(), usID, ubExit,
				PlayerName( ubPlayer ).c_str(), pBox == NULL ? "not open" : usID != gusMsgBox ? "not the open message box" :
				ubExit == 0 ? "no button" : "not its box" );
		Log( "host: seq %u WORLD_BOX_ANSWER for box %u from %s: %s (exit %u)", msg.Seq(), usID, PlayerName( ubPlayer ).c_str(),
			ButtonName( pBox->uiFlags, ubExit ).c_str(), ubExit );
		gusAnswerID = usID;
		gubAnswer = ubExit;
	}

	void WorldBoxPlayerLeft( UINT8 ubPlayer )
	{
		for ( size_t i = 0; i < gHostOpen.size(); i++ )
		{
			if ( gHostOpen[i].ubDecider != ubPlayer )
				continue;
			gHostOpen[i].ubDecider = LocalPlayerID();
			Log( "host: world box %u (%s): its player %u left, the host decides", gHostOpen[i].usID, KindName( gHostOpen[i].ubKind ), ubPlayer );
			ShowStatus( "%s left: you decide the open %s.", PlayerName( ubPlayer ).c_str(), KindName( gHostOpen[i].ubKind ) );
		}
	}

	void MsgBoxClosing( UINT8 ubExitCode )
	{
		if ( !IsHost() || gusMsgBox == 0 )
			return;
		std::string sChoice = ButtonName( guiMsgBoxFlags, ubExitCode );
		OPEN_BOX *pBox = FindHostBox( gusMsgBox );
		if ( pBox != NULL && ( guiMsgBoxFlags & MSG_BOX_FLAG_WIDE_BUTTONS ) && ( ubExitCode == MSG_BOX_RETURN_YES || ubExitCode == MSG_BOX_RETURN_NO ) )
			sChoice = "\"" + ( ubExitCode == MSG_BOX_RETURN_YES ? pBox->sButton1 : pBox->sButton2 ) + "\"";		// a mini event
		HostClose( gusMsgBox, ubExitCode, sChoice );
		gusMsgBox = 0;
		gusAnswerID = 0;
		gfInWorldCallback = TRUE;
	}

	void MsgBoxClosed()
	{
		gfInWorldCallback = FALSE;
	}

	static void ClientBoxCallback( UINT8 bExitValue )
	{
		Log( "client: world box %u closed here (%s; exit %u): nothing else happens", gusShown,
			gsReleaseWhy.empty() ? "not by co-op" : gsReleaseWhy.c_str(), bExitValue );
		gusShown = 0;
		gfRelease = FALSE;
		gsReleaseWhy.clear();
	}

	// The deciding player's own box: its button goes to the host; the host's close does the rest.
	static void ClientAnswerCallback( UINT8 bExitValue )
	{
		UINT16 usID = gusShown;
		if ( gfRelease )
			Log( "client: world box %u closed here (%s; exit %u): no answer sent", usID, gsReleaseWhy.c_str(), bExitValue );
		else
		{
			CoopWriter msg( COOP_MSG_WORLD_BOX_ANSWER, NextSeq() );
			msg.U16( usID );
			msg.U8( bExitValue );
			SendToHost( msg );
			gAnswered.push_back( usID );
			Log( "client: world box %u answered here: exit %u, sent to the host", usID, bExitValue );
		}
		gusShown = 0;
		gfShownIsMine = FALSE;
		gfRelease = FALSE;
		gsReleaseWhy.clear();
	}

	void MsgBoxFrame()
	{
		ItemCmdsMsgBoxFrame();		// a test aid's answer to a local box (the merge question)
		TrapBoxMsgBoxFrame();		// the same for a trap box
		BoxAidMsgBoxFrame();		// the /okbox aid closes its box
		if ( IsHost() && gusMsgBox != 0 && HostSends() )
		{
			// A box a client decides: its answer is pressed here; the host player's clicks and keys are refused.
			OPEN_BOX *pBox = FindHostBox( gusMsgBox );
			if ( pBox == NULL || pBox->ubDecider == LocalPlayerID() )
				return;
			if ( gusAnswerID == gusMsgBox )
			{
				Log( "host: world box %u: %s's answer pressed (exit %u)", gusMsgBox, PlayerName( pBox->ubDecider ).c_str(), gubAnswer );
				gMsgBox.bHandled = gubAnswer;
				gusAnswerID = 0;
				return;
			}
			if ( gMsgBox.bHandled == 0 )
				return;
			Log( "host: world box %u: my click or key refused (exit %d): %s decides", gusMsgBox, gMsgBox.bHandled,
				PlayerName( pBox->ubDecider ).c_str() );
			if ( gusHostRefusedLine != gusMsgBox )
			{
				gusHostRefusedLine = gusMsgBox;
				ShowStatus( "%s decides this one; the box closes with that answer.", PlayerName( pBox->ubDecider ).c_str() );
			}
			gMsgBox.bHandled = 0;
			return;
		}
		if ( gMsgBox.ExitCallback == ClientAnswerCallback )
		{
			if ( !IsClient() && gusShown != 0 && !gfRelease )
			{
				gfRelease = TRUE;
				gsReleaseWhy = "co-op is off";
			}
			if ( gfRelease )
				gMsgBox.bHandled = MSG_BOX_RETURN_OK;
			return;
		}
		if ( gMsgBox.ExitCallback != ClientBoxCallback )
			return;
		if ( !IsClient() && gusShown != 0 )
		{
			gfRelease = TRUE;
			gsReleaseWhy = "co-op is off";
		}
		if ( gfRelease )
		{
			gMsgBox.bHandled = MSG_BOX_RETURN_OK;
			return;
		}
		if ( gMsgBox.bHandled == 0 )
			return;
		UINT8 ubDecider = 0;
		for ( size_t i = 0; i < gStack.size(); i++ )
			if ( gStack[i].usID == gusShown )
				ubDecider = gStack[i].ubDecider;
		Log( "client: world box %u: click or key refused (exit %d): %s decides", gusShown, gMsgBox.bHandled,
			ubDecider == 0 ? "the host" : PlayerName( ubDecider ).c_str() );
		if ( gusRefusedLine != gusShown )
		{
			gusRefusedLine = gusShown;
			if ( ubDecider == 0 )
				ShowStatus( "The host decides this one; the box closes when the host's does." );
			else
				ShowStatus( "%s decides this one; the box closes with that answer.", PlayerName( ubDecider ).c_str() );
		}
		gMsgBox.bHandled = 0;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Hooks: the pre-battle panel (Strategic/PreBattle Interface.cpp)

	#define AUTORESOLVE_ITSELF	"autoresolve, by itself"		// WORLD_BOX_CLOSE's choice: only militia, nobody chose

	static std::string EncounterText()
	{
		if ( !gfPersistantPBI )
			return "the host looks at the battle";
		switch ( GetEnemyEncounterCode() )
		{
			case ENEMY_INVASION_CODE:			return "enemy invasion";
			case ENEMY_ENCOUNTER_CODE:
			case TRANSPORT_INTERCEPT_CODE:		return "enemy encounter";
			case ENEMY_AMBUSH_CODE:
			case ENEMY_AMBUSH_DEPLOYMENT_CODE:	return "ambush";
			case ENTERING_ENEMY_SECTOR_CODE:	return "entering an enemy sector";
			case CREATURE_ATTACK_CODE:			return "creature attack";
			case BLOODCAT_AMBUSH_CODE:
			case ENTERING_BLOODCAT_LAIR_CODE:
			case BLOODCAT_ATTACK_CODE:			return "bloodcats";
			default:							return "battle";
		}
	}

	static BOOLEAN PbiButtonOn( int i )
	{
		GUI_BUTTON *pButton = iPBButton[i] < ButtonList.size() ? ButtonList[ iPBButton[i] ] : NULL;
		return pButton != NULL && ( pButton->uiFlags & BUTTON_ENABLED );
	}

	void PbiOpened()
	{
		if ( !HostSends() )
			return;
		if ( gusPbi != 0 )
			HostClose( gusPbi, 0, "replaced (its close was not seen)" );
		std::string sMercs;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && PlayerMercInvolvedInThisCombat( pSoldier ) )
				sMercs += ( sMercs.empty() ? "" : ", " ) + WideToUtf8( pSoldier->GetName() );
		}
		std::string sChoices;
		const char *pNames[3] = { "autoresolve", "go to the sector", "retreat" };
		for ( int i = 0; i < 3; i++ )
			if ( PbiButtonOn( i ) )
				sChoices += ( sChoices.empty() ? "" : ", " ) + std::string( pNames[i] );
		std::string sText = "Battle in " + StrategicSectorText( gubPBSectorX, gubPBSectorY, gubPBSectorZ ) + " (" + EncounterText() +
			"). Mercs: " + ( sMercs.empty() ? std::string( "none" ) : sMercs ) + ". Choices: " +
			( sChoices.empty() ? std::string( "none" ) : sChoices ) + ".";
		OPEN_BOX box;
		box.ubKind = WB_PREBATTLE;
		box.sText = sText;
		box.ubDecider = LocalPlayerID();		// the host decides the pre-battle choice
		box.ubPbiGroup = gpBattleGroup != NULL ? gpBattleGroup->ubGroupID : 0;
		box.ubPbiX = gubPBSectorX;
		box.ubPbiY = gubPBSectorY;
		box.ubPbiZ = gubPBSectorZ;
		box.ubPbiCode = GetEnemyEncounterCode();
		box.ubPbiExplicit = GetExplicitEnemyEncounterCode();
		box.ubPbiPersistent = gfPersistantPBI ? 1 : 0;
		gusPbi = HostOpen( box, "pre-battle panel" );
	}

	static BOOLEAN	gfPbiItself = FALSE;

	void PbiStartsItself()
	{
		gfPbiItself = TRUE;
	}

	void PbiChoice( UINT8 ubChoice )
	{
		BOOLEAN fItself = gfPbiItself;
		gfPbiItself = FALSE;
		if ( !IsHost() || gusPbi == 0 )
			return;
		const char *pNames[3] = { "autoresolve", "go to the sector", "retreat" };
		HostClose( gusPbi, ubChoice, ubChoice == 0 && fItself ? AUTORESOLVE_ITSELF : ubChoice < 3 ? pNames[ ubChoice ] : "?" );
		gusPbi = 0;
	}

	void PbiClosed()
	{
		if ( !IsHost() || gusPbi == 0 )
			return;
		HostClose( gusPbi, 0xFF, "closed without a choice" );
		gusPbi = 0;
	}

	// Client: the host's panel shown as the engine's own: the host's
	// codes and sector, InitPreBattleInterface without its state changes, the three buttons greyed. It closes with the
	// host's choice (WORLD_BOX_CLOSE). A client in tactical goes to the map screen first, as single player does.
	BOOLEAN PbiDisplayOnly()
	{
		return gfPbiDisplay;
	}

	void PbiDisplaySector( UINT8 &ubX, UINT8 &ubY, UINT8 &ubZ )
	{
		if ( !gfPbiDisplay )
			return;
		ubX = gPbiBox.ubPbiX;
		ubY = gPbiBox.ubPbiY;
		ubZ = gPbiBox.ubPbiZ;
	}

	void PbiDisplayButtons()
	{
		if ( !gfPbiDisplay )
			return;
		for ( int i = 0; i < 3; i++ )
			DisableButton( iPBButton[i] );
	}

	static void ClientPbiWait( const OPEN_BOX &box, const std::string &sWhy )
	{
		if ( gusPbiWaitLogged == box.usID )
			return;
		gusPbiWaitLogged = box.usID;
		Log( "client: pre-battle panel %u waits: %s", box.usID, sWhy.c_str() );
	}

	static void ClientShowPbi( const OPEN_BOX &box )
	{
		if ( gusPbiShown == box.usID )
			return;
		StrategicPulledIn( "a pre-battle panel" );		// a battle start takes everyone in
		std::string sWhy = WorldBoxCannotShow();
		if ( !sWhy.empty() )
			return ClientPbiWait( box, sWhy );
		if ( guiCurrentScreen == GAME_SCREEN )
		{
			// As single player (InitPreBattleInterface in tactical: gfEnteringMapScreen): to the map screen.
			if ( !gfEnteringMapScreen )
			{
				gfEnteringMapScreen = TRUE;
				Log( "client: pre-battle panel %u: to the map screen", box.usID );
			}
			return;
		}
		if ( guiCurrentScreen != MAP_SCREEN )
			return ClientPbiWait( box, "not on the map screen" );
		if ( IsPreBattleInterfaceActive() )
			return ClientPbiWait( box, "a panel is open" );
		SetEnemyEncounterCode( box.ubPbiCode );
		SetExplicitEnemyEncounterCode( box.ubPbiExplicit );
		gPbiBox = box;
		gfPbiDisplay = TRUE;
		InitPreBattleInterface( box.ubPbiGroup != 0 ? GetGroup( box.ubPbiGroup ) : NULL, box.ubPbiPersistent != 0 );
		gfPbiDisplay = FALSE;
		if ( IsPreBattleInterfaceActive() )
		{
			gusPbiShown = box.usID;
			Log( "client: pre-battle panel %u shown (sector %u,%u,%u, group %u, codes %u/%u, %s), buttons greyed: the host decides",
				box.usID, box.ubPbiX, box.ubPbiY, box.ubPbiZ, box.ubPbiGroup, box.ubPbiCode, box.ubPbiExplicit,
				box.ubPbiPersistent ? "persistent" : "not persistent" );
		}
		else
			ClientPbiWait( box, "InitPreBattleInterface did not open it" );
	}

	static void ClientKillPbi( const char *pWhy )
	{
		if ( gusPbiShown == 0 )
			return;
		Log( "client: pre-battle panel %u closed here: %s", gusPbiShown, pWhy );
		gusPbiShown = 0;
		gusPbiWaitLogged = 0;
		if ( IsPreBattleInterfaceActive() )
			KillPreBattleInterface();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: the renewal's contract menu and the update box (map screen panels, read each frame)

	// From ContractRequest / DismissRequest (CoopMapCmds.cpp) on the host in the renewal sequence: its answer.
	void WorldBoxContractChoice( SOLDIERTYPE *pSoldier, const char *pChoice )
	{
		if ( !IsHost() || gusContract == 0 )
			return;
		HostClose( gusContract, 0, std::string( pChoice ) + " (" + WideToUtf8( pSoldier->GetName() ) + ")" );
		gusContract = 0;
		gfContractAnswered = TRUE;
	}

	static const char *RenewalLineName( INT32 iLine )
	{
		switch ( iLine )
		{
			case CONTRACT_MENU_DAY:			return "extend a day";
			case CONTRACT_MENU_WEEK:		return "extend a week";
			case CONTRACT_MENU_TWO_WEEKS:	return "extend two weeks";
			case CONTRACT_MENU_TERMINATE:	return "let go";
			case CONTRACT_MENU_CANCEL:		return "cancel (the merc leaves)";
			default:						return "?";
		}
	}

	// The client's renewal box this player decides, or NULL.
	static const OPEN_BOX *ClientRenewalBox()
	{
		for ( size_t i = 0; i < gStack.size(); i++ )
			if ( gStack[i].ubKind == WB_CONTRACT && gStack[i].ubDecider == LocalPlayerID() )
				return &gStack[i];
		return NULL;
	}

	static void CloseContractMenuHere()
	{
		// ContractMenuBtnCallback's close (fOkToClose), without its action.
		giContractHighLine = -1;
		bSelectedContractChar = -1;
		fGlowContractRegion = FALSE;
		fShowContractMenu = FALSE;
		pProcessingSoldier = NULL;
		fProcessingAMerc = FALSE;
		fTeamPanelDirty = TRUE;
		fMapScreenBottomDirty = TRUE;
		fCharacterInfoPanelDirty = TRUE;
		gfRenderPBInterface = TRUE;
	}

	BOOLEAN ContractMenuClick( MOUSE_REGION *pRegion, INT32 iReason )
	{
		INT32 iLine = MSYS_GetRegionUserData( pRegion, 0 );
		SOLDIERTYPE *pMenu = bSelectedInfoChar >= 0 ? (SOLDIERTYPE *)gCharactersList[ bSelectedInfoChar ].usSolID : NULL;
		if ( IsHost() )
		{
			// The host player's click on the renewal menu of a merc another player decides: refused (the owner's click
			// comes as CMD_RENEWAL and runs with MapCmdsHostRunning).
			if ( !HostSends() || gusContract == 0 || MapCmdsHostRunning() || !gfInContractMenuFromRenewSequence )
				return FALSE;
			OPEN_BOX *pBox = FindHostBox( gusContract );
			if ( pBox == NULL || pBox->ubDecider == LocalPlayerID() )
				return FALSE;
			if ( iReason & ( MSYS_CALLBACK_REASON_LBUTTON_UP | MSYS_CALLBACK_REASON_RBUTTON_UP ) )
			{
				Log( "host: renewal menu click refused (line %d, reason %d): %s decides", iLine, iReason, PlayerName( pBox->ubDecider ).c_str() );
				ShowStatus( "%s decides this contract renewal.", PlayerName( pBox->ubDecider ).c_str() );
			}
			return TRUE;
		}
		if ( !IsClient() || !SessionIsConnected() )
			return FALSE;
		const OPEN_BOX *pBox = ClientRenewalBox();
		SOLDIERTYPE *pRenewal = pBox != NULL ? BoxMerc( *pBox, 0 ) : NULL;
		if ( pRenewal == NULL || pMenu != pRenewal )
			return FALSE;		// another merc's menu: the contract commands, as before
		if ( !( iReason & MSYS_CALLBACK_REASON_LBUTTON_UP ) )
			return FALSE;		// a right click closes the menu here only (the renewal waits; the contract column opens it again)
		if ( GetBoxShadeFlag( ghContractBox, iLine ) == TRUE )
			return FALSE;		// the engine ignores a shaded line
		if ( std::find( gAnswered.begin(), gAnswered.end(), pBox->usID ) != gAnswered.end() )
		{
			ShowStatus( "Your choice for %s is on its way to the host.", WideToUtf8( pRenewal->GetName() ).c_str() );
			return TRUE;
		}
		CoopWriter msg( COOP_MSG_CMD_RENEWAL, NextSeq() );
		msg.U16( (UINT16)pRenewal->ubID );
		msg.U32( pRenewal->uiUniqueSoldierIdValue );
		msg.U16( pBox->usID );
		msg.U8( (UINT8)iLine );
		gAnswered.push_back( pBox->usID );
		Log( "client: renewal box %u: my click on line %d (%s) for %s", pBox->usID, iLine, RenewalLineName( iLine ),
			WideToUtf8( pRenewal->GetName() ).c_str() );
		MapCmdsSubmit( msg, COOP_MSG_CMD_RENEWAL, WideToUtf8( pRenewal->GetName() ) + ", renewal: " + RenewalLineName( iLine ) );
		CloseContractMenuHere();
		return TRUE;
	}

	// CMD_RENEWAL (host, map screen frame, MapCmdsHostRunning): the owner's click, made on the host's own renewal menu.
	BOOLEAN WorldBoxHostRenewal( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		UINT16	usBox = msg.U16();
		UINT8	ubLine = msg.U8();
		std::string sName = WideToUtf8( pSoldier->GetName() );
		if ( !msg.OK() || ( ubLine != CONTRACT_MENU_DAY && ubLine != CONTRACT_MENU_WEEK && ubLine != CONTRACT_MENU_TWO_WEEKS &&
			ubLine != CONTRACT_MENU_TERMINATE && ubLine != CONTRACT_MENU_CANCEL ) )
		{
			sText = "The host could not read the renewal choice.";
			return FALSE;
		}
		OPEN_BOX *pBox = FindHostBox( usBox );
		if ( pBox == NULL || usBox != gusContract || !gfInContractMenuFromRenewSequence )
		{
			sText = sName + "'s contract renewal is over.";
			return FALSE;
		}
		if ( pBox->ubDecider != ubPlayer || BoxMerc( *pBox, 0 ) != pSoldier )
		{
			sText = sName + "'s contract renewal is " + PlayerName( pBox->ubDecider ) + "'s.";
			return FALSE;
		}
		// The menu as DIALOGUE_SPECIAL_EVENT_SHOW_CONTRACT_MENU shows it (Dialogue Control.cpp), for this merc: the host's
		// own menu may have closed meanwhile, and RebuildContractBoxForMerc shades the lines this merc cannot take now.
		if ( !SetInfoChar( pSoldier->ubID ) )
		{
			sText = "The host cannot select " + sName + ".";
			return FALSE;
		}
		fShowContractMenu = TRUE;
		RebuildContractBoxForMerc( pSoldier );
		bSelectedContractChar = bSelectedInfoChar;
		pProcessingSoldier = pSoldier;
		fProcessingAMerc = TRUE;
		if ( GetBoxShadeFlag( ghContractBox, ubLine ) == TRUE )
		{
			sText = std::string( "\"" ) + RenewalLineName( ubLine ) + "\" is not possible for " + sName + " now.";
			return FALSE;
		}
		// The click (ContractMenuBtnCallback reads the line from the region's user data). The host player's own selection
		// (gSelectedSoldiers, the multi-select the menu also extends) is set aside: the owner chose for this merc only.
		std::vector<SOLDIERTYPE *> mine;
		mine.swap( gSelectedSoldiers );
		MOUSE_REGION region;
		memset( &region, 0, sizeof(region) );
		region.UserData[0] = ubLine;
		Log( "host: renewal box %u: %s's click on line %u (%s) for %s, made on my menu", usBox, PlayerName( ubPlayer ).c_str(),
			ubLine, RenewalLineName( ubLine ), sName.c_str() );
		ContractMenuBtnCallback( &region, MSYS_CALLBACK_REASON_LBUTTON_UP );
		gSelectedSoldiers.swap( mine );
		if ( gusContract == usBox )
		{
			HostClose( gusContract, ubLine, std::string( RenewalLineName( ubLine ) ) + " (" + sName + ")" );
			gusContract = 0;
			gfContractAnswered = TRUE;
		}
		sText = sName + ": " + RenewalLineName( ubLine ) + ".";
		return TRUE;
	}

	static void HostPanels()
	{
		// The renewal's contract menu: Dialogue Control.cpp's SHOW_CONTRACT_MENU event (SetInfoChar, fShowContractMenu).
		// the merc's owner decides. A box its owner decides stays open for the whole
		// renewal step (until EndCurrentContractRenewal clears gfInContractMenuFromRenewSequence): the host's menu may close
		// meanwhile (the engine closes it on other clicks), the owner's click opens it again (WorldBoxHostRenewal).
		BOOLEAN fContract = gfInContractMenuFromRenewSequence && fShowContractMenu;
		if ( fContract && gusContract == 0 && !gfContractAnswered && bSelectedInfoChar >= 0 )
		{
			SOLDIERTYPE *pSoldier = gCharactersList[ bSelectedInfoChar ].usSolID;
			std::string sName = pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : std::string( "?" );
			OPEN_BOX box;
			box.ubKind = WB_CONTRACT;
			box.ubDecider = pSoldier != NULL ? ControlOwnerOf( pSoldier ) : LocalPlayerID();
			if ( pSoldier != NULL )
				AddMerc( box, pSoldier );
			box.sText = sName + "'s contract ends today" + ( pSoldier != NULL && !WillMercRenew( pSoldier, FALSE ) ? " and " +
				sName + " does not want to stay" : std::string( "" ) ) + ". " + PlayerName( box.ubDecider ) +
				"'s contract menu: extend (a day, a week, two weeks) or let go.";
			gusContract = HostOpen( box, "contract renewal sequence" );
		}
		else if ( gusContract != 0 )
		{
			OPEN_BOX *pBox = FindHostBox( gusContract );
			BOOLEAN fOwners = pBox != NULL && pBox->ubDecider != LocalPlayerID();
			if ( fOwners ? !gfInContractMenuFromRenewSequence : !fContract )
			{
				HostClose( gusContract, 0xFF, fOwners ? "the renewal ended without a choice" : "the menu closed without a choice" );
				gusContract = 0;
				gfContractAnswered = TRUE;
			}
		}
		if ( !gfInContractMenuFromRenewSequence )
			gfContractAnswered = FALSE;

		// The update box (CreateDestroyTheUpdateBox shows it while fShowUpdateBox and it has mercs).
		BOOLEAN fUpdate = fShowUpdateBox && GetNumberOfMercsInUpdateList() > 0;
		if ( fUpdate && gusUpdate == 0 )
		{
			OPEN_BOX box;
			box.ubKind = WB_UPDATE;
			box.ubDecider = LocalPlayerID();		// info only: each player closes its own copy
			box.iReason = iReasonForSoldierUpDate;
			std::string sMercs;
			for ( int i = 0; i < UPDATE_BOX_SLOTS; i++ )
			{
				if ( pUpdateSoldierBox[i] == NULL )
					continue;
				sMercs += ( sMercs.empty() ? "" : ", " ) + WideToUtf8( pUpdateSoldierBox[i]->GetName() );
				AddMerc( box, pUpdateSoldierBox[i] );
			}
			std::string sReason = iReasonForSoldierUpDate >= 0 && iReasonForSoldierUpDate <= 5 ?
				WideToUtf8( pUpdateMercStrings[ iReasonForSoldierUpDate ] ) : std::string( "Update:" );
			box.sText = sReason + " " + sMercs;
			gusUpdate = HostOpen( box, "update box" );
		}
		else if ( gusUpdate != 0 && !fUpdate )
		{
			HostClose( gusUpdate, 0, "closed" );
			gusUpdate = 0;
		}
	}

	void WorldBoxPlayerSynced( UINT8 ubPlayer )
	{
		if ( !IsHost() )
			return;
		for ( size_t i = 0; i < gHostOpen.size(); i++ )
		{
			const OPEN_BOX &box = gHostOpen[i];
			UINT32 uiSeq = NextSeq();
			Log( "host: seq %u world box %u (%s) sent again to player %u after its sync", uiSeq, box.usID, KindName( box.ubKind ), ubPlayer );
			CoopWriter msg( COOP_MSG_WORLD_BOX, uiSeq );
			WriteBox( msg, box );
			SendToPlayer( ubPlayer, msg );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Map messages

	void WorldBoxScreenMsg( UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText )
	{
		if ( !HostSends() || pText == NULL || ubPriority == MSG_CHAT )
			return;
		if ( !gfProcessingGameEvents && !gfInWorldCallback )
			return;
		std::string sText = WideToUtf8( pText );
		UINT32 uiSeq = NextSeq();
		Log( "host: seq %u MAP_MESSAGE color %u priority %u (%s): %s", uiSeq, usColor, ubPriority,
			gfProcessingGameEvents ? "game events" : "a world box's callback", sText.c_str() );
		CoopWriter msg( COOP_MSG_MAP_MESSAGE, uiSeq );
		msg.U16( usColor );
		msg.U8( ubPriority );
		msg.Str( sText, WORLD_BOX_TEXT_LENGTH );
		SendToClients( msg );
	}

	// The same for one player: a line of its merc's action (MercLines, CoopHandUse.cpp).
	void WorldBoxLineTo( UINT8 ubPlayer, UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText )
	{
		std::string sText = WideToUtf8( pText );
		UINT32 uiSeq = NextSeq();
		Log( "host: seq %u MAP_MESSAGE to player %u (its merc's action): %s", uiSeq, ubPlayer, sText.c_str() );
		CoopWriter msg( COOP_MSG_MAP_MESSAGE, uiSeq );
		msg.U16( usColor );
		msg.U8( ubPriority );
		msg.Str( sText, WORLD_BOX_TEXT_LENGTH );
		SendToPlayer( ubPlayer, msg );
	}

	BOOLEAN WorldBoxClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_MAP_MESSAGE )
			return FALSE;
		UINT16		usColor = msg.U16();
		UINT8		ubPriority = msg.U8();
		std::string	sText = msg.Str( WORLD_BOX_TEXT_LENGTH );
		if ( !msg.OK() )
		{
			Log( "client: bad MAP_MESSAGE from the host" );
			return TRUE;
		}
		Log( "client: seq %u MAP_MESSAGE color %u priority %u: %s", msg.Seq(), usColor, ubPriority, sText.c_str() );
		std::wstring sWide = Utf8ToWide( sText );
		CHAR16 zFormat[] = L"%s";
		ScreenMsg( usColor, ubPriority, zFormat, sWide.c_str() );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the read-only boxes

	void WorldBoxClientReceived( CoopReader &msg )
	{
		if ( msg.Type() == COOP_MSG_WORLD_BOX )
		{
			OPEN_BOX box;
			if ( !ReadBox( msg, box ) )
				return Log( "client: bad WORLD_BOX from the host" );
			for ( size_t i = 0; i < gStack.size(); i++ )
			{
				if ( gStack[i].usID == box.usID )
					return Log( "client: seq %u world box %u again: known", msg.Seq(), box.usID );
			}
			BOOLEAN fMine = box.ubDecider == LocalPlayerID();
			Log( "client: seq %u world box %u from the host (%s, flags %08x, %s): %s", msg.Seq(), box.usID, KindName( box.ubKind ),
				box.uiFlags, box.ubKind == WB_UPDATE ? "shown as my own update box" : fMine ? "mine to answer" :
				( "read-only, " + PlayerName( box.ubDecider ) + " decides" ).c_str(), box.sText.c_str() );
			if ( box.ubKind == WB_UPDATE )
			{
				// the engine's update box here; each player closes its own copy.
				gUpdates.push_back( box );
				return;
			}
			gStack.push_back( box );
			if ( fMine && box.ubKind == WB_CONTRACT )
				ShowStatus( "%s", box.sText.c_str() );
			if ( gusShown != 0 && !gfRelease )
			{
				gfRelease = TRUE;
				gsReleaseWhy = "a newer box came";
			}
			return;
		}
		if ( msg.Type() != COOP_MSG_WORLD_BOX_CLOSE )
			return;
		UINT16		usID = msg.U16();
		UINT8		ubExit = msg.U8();
		std::string	sChoice = msg.Str( COOP_MAX_TEXT_LENGTH );
		if ( !msg.OK() )
			return Log( "client: bad WORLD_BOX_CLOSE from the host" );
		for ( size_t i = 0; i < gStack.size(); i++ )
		{
			if ( gStack[i].usID != usID )
				continue;
			UINT8 ubDecider = gStack[i].ubDecider;
			gStack.erase( gStack.begin() + i );
			gAnswered.erase( std::remove( gAnswered.begin(), gAnswered.end(), usID ), gAnswered.end() );
			if ( gusMenuOpened == usID )
			{
				gusMenuOpened = 0;
				if ( fShowContractMenu && bSelectedContractChar >= 0 )
					CloseContractMenuHere();		// the renewal is over on the host (a choice, or its end)
			}
			if ( usID == gusPbiShown )
				ClientKillPbi( ( "the host chose: " + sChoice ).c_str() );
			BOOLEAN fShown = ( usID == gusShown );
			Log( "client: seq %u world box %u closed by the host: %s (exit %u; %s)", msg.Seq(), usID, sChoice.c_str(), ubExit,
				fShown ? "shown here: closing it" : "not shown here" );
			if ( fShown )
			{
				gfRelease = TRUE;
				gsReleaseWhy = "the host closed it: " + sChoice;
			}
			if ( sChoice == AUTORESOLVE_ITSELF )
				ShowStatus( "Only militia fights: autoresolve." );
			else if ( ubExit != 0xFF )
				ShowStatus( "%s: %s.", ubDecider == LocalPlayerID() ? "Your answer" : ( PlayerName( ubDecider ) + " chose" ).c_str(),
					sChoice.c_str() );
			return;
		}
		for ( size_t i = 0; i < gUpdates.size(); i++ )
		{
			if ( gUpdates[i].usID == usID )
				return Log( "client: seq %u world box %u (update box) closed by the host: mine still waits to be shown", msg.Seq(), usID );
		}
		Log( "client: seq %u world box %u closed by the host: %s (exit %u; not open here)", msg.Seq(), usID, sChoice.c_str(), ubExit );
	}

	std::string WorldBoxCannotShow()
	{
		if ( SyncClientBusy() || SyncClientLoadPending() )
			return "a sync is under way";
		if ( gfInMsgBox || guiCurrentScreen == MSG_BOX_SCREEN )
			return "another box is open";
		if ( gfStartedFadingOut || guiCurrentScreen == FADE_SCREEN || guiPendingScreen != NO_PENDING_SCREEN )
			return "a screen change is under way";
		// Not on the laptop (it waits there): the laptop shows its boxes its own way (DoLapTopMessageBox and its redraw
		// flags), not checked for this use.
		if ( guiCurrentScreen != MAP_SCREEN && guiCurrentScreen != GAME_SCREEN )
			return "screen " + std::to_string( guiCurrentScreen ) + " is open";
		return "";
	}

	static void ClientUpdate()
	{
		if ( gusShown != 0 && !gfRelease && ( SessionEnded() || SyncClientLoadPending() ) )
		{
			gfRelease = TRUE;
			gsReleaseWhy = SessionEnded() ? "the session ended" : "a sync loads";
		}
		if ( gusPbiShown != 0 && ( SessionEnded() || SyncClientLoadPending() ) )
			ClientKillPbi( SessionEnded() ? "the session ended" : "a sync loads (shown again after it)" );
		if ( gusUpdateShown != 0 && !fShowUpdateBox )
		{
			Log( "client: my update box (world box %u) closed here: only my copy", gusUpdateShown );
			gusUpdateShown = 0;
		}
		if ( gusShown != 0 || SessionEnded() )
			return;

		// The update box: the engine's own, on the map screen, when none is up here.
		if ( !gUpdates.empty() && !fShowUpdateBox && guiCurrentScreen == MAP_SCREEN && WorldBoxCannotShow().empty() )
		{
			const OPEN_BOX &box = gUpdates.front();
			std::string sMercs;
			for ( size_t i = 0; i < box.ids.size(); i++ )
			{
				SOLDIERTYPE *pSoldier = BoxMerc( box, i );
				if ( pSoldier == NULL )
					continue;
				AddSoldierToUpdateBox( pSoldier );
				sMercs += ( sMercs.empty() ? "" : ", " ) + WideToUtf8( pSoldier->GetName() );
			}
			if ( !sMercs.empty() )
			{
				SetSoldierUpdateBoxReason( box.iReason );
				ShowUpdateBox();
				gusUpdateShown = box.usID;
			}
			Log( "client: world box %u shown as my update box (reason %d): %s", box.usID, box.iReason,
				sMercs.empty() ? "none of its mercs is here, not shown" : sMercs.c_str() );
			gUpdates.erase( gUpdates.begin() );
			return;
		}

		// The renewal of my merc: the engine's contract menu for it, as DIALOGUE_SPECIAL_EVENT_SHOW_CONTRACT_MENU
		// opens it (Dialogue Control.cpp). Once per box; after a right click the contract column opens it again.
		const OPEN_BOX *pRenewal = ClientRenewalBox();
		if ( pRenewal != NULL && gusMenuOpened != pRenewal->usID &&
			std::find( gAnswered.begin(), gAnswered.end(), pRenewal->usID ) == gAnswered.end() )
		{
			std::string sWhy = guiCurrentScreen != MAP_SCREEN ? "not on the map screen" : WorldBoxCannotShow();
			SOLDIERTYPE *pSoldier = BoxMerc( *pRenewal, 0 );
			if ( sWhy.empty() && pSoldier == NULL )
				sWhy = "its merc is not here";
			if ( sWhy.empty() && !SetInfoChar( pSoldier->ubID ) )
				sWhy = "SetInfoChar refused";
			if ( !sWhy.empty() )
			{
				if ( gusWaitLogged != pRenewal->usID )
				{
					gusWaitLogged = pRenewal->usID;
					Log( "client: renewal box %u waits: %s", pRenewal->usID, sWhy.c_str() );
				}
			}
			else
			{
				fShowContractMenu = TRUE;
				RebuildContractBoxForMerc( pSoldier );
				bSelectedContractChar = bSelectedInfoChar;
				pProcessingSoldier = pSoldier;
				fProcessingAMerc = TRUE;
				gusMenuOpened = pRenewal->usID;
				Log( "client: renewal box %u: my contract menu for %s opened, mine to answer", pRenewal->usID,
					WideToUtf8( pSoldier->GetName() ).c_str() );
				return;
			}
		}

		// The newest message box or panel to show: not one I answered, not my renewal (its menu above).
		const OPEN_BOX *pBox = NULL;
		for ( size_t i = gStack.size(); i-- > 0; )
		{
			const OPEN_BOX &b = gStack[i];
			if ( std::find( gAnswered.begin(), gAnswered.end(), b.usID ) != gAnswered.end() ||
				( b.ubKind == WB_CONTRACT && b.ubDecider == LocalPlayerID() ) )
				continue;
			pBox = &b;
			break;
		}
		if ( pBox == NULL )
			return;
		const OPEN_BOX &box = *pBox;
		if ( box.ubKind == WB_PREBATTLE )
		{
			ClientShowPbi( box );		// the engine's panel, not a text box
			return;
		}
		std::string sWhy = WorldBoxCannotShow();
		if ( !sWhy.empty() )
		{
			if ( gusWaitLogged != box.usID )
			{
				gusWaitLogged = box.usID;
				Log( "client: world box %u waits: %s", box.usID, sWhy.c_str() );
			}
			return;
		}
		BOOLEAN fMine = box.ubKind == WB_MSGBOX && box.ubDecider == LocalPlayerID();
		MSGBOX_CALLBACK pCallback = fMine ? ClientAnswerCallback : ClientBoxCallback;
		std::string sText = box.sText;
		if ( !fMine )
		{
			std::string sButtons = ButtonsText( box.ubKind, box.uiFlags );
			// A mini event's choice: what the host can answer.
			if ( ( box.uiFlags & MSG_BOX_FLAG_WIDE_BUTTONS ) && !box.sButton1.empty() && !box.sButton2.empty() )
				sButtons = "\"" + box.sButton1 + "\" or \"" + box.sButton2 + "\"";
			sText += "  --  " + ( box.ubDecider == 0 ? std::string( "The host" ) : PlayerName( box.ubDecider ) ) + " decides" +
				( sButtons.empty() ? "" : " (" + sButtons + ")" ) + "; this box closes with " +
				( box.ubDecider == 0 ? std::string( "the host's" ) : "that answer" ) + ".";
		}
		std::wstring sWide = Utf8ToWide( sText );
		wcsncpy( gzBoxText, sWide.c_str(), sizeof(gzBoxText) / sizeof(gzBoxText[0]) - 1 );
		gzBoxText[ sizeof(gzBoxText) / sizeof(gzBoxText[0]) - 1 ] = 0;
		gfRelease = FALSE;
		gsReleaseWhy.clear();
		if ( fMine && ( box.uiFlags & ( MSG_BOX_FLAG_GENERICCONTRACT | MSG_BOX_FLAG_GENERIC_TWO_BUTTONS | MSG_BOX_FLAG_WIDE_BUTTONS ) ) )
		{
			std::wstring s1 = Utf8ToWide( box.sButton1 ), s2 = Utf8ToWide( box.sButton2 );
			wcsncpy( gzUserDefinedButton1, s1.c_str(), 127 );
			gzUserDefinedButton1[127] = 0;
			wcsncpy( gzUserDefinedButton2, s2.c_str(), 127 );
			gzUserDefinedButton2[127] = 0;
		}
		// The host box's buttons for my own box (the centering flag needs its rect: this call brings its own).
		DoScreenIndependantMessageBox( gzBoxText, fMine ? ( box.uiFlags & ~MSG_BOX_FLAG_USE_CENTERING_RECT ) : MSG_BOX_FLAG_OK, pCallback );
		if ( gfInMsgBox && gMsgBox.ExitCallback == pCallback )
		{
			gusShown = box.usID;
			gfShownIsMine = fMine;
			Log( "client: world box %u shown on screen %u (%s), %s", box.usID, guiCurrentScreen, KindName( box.ubKind ),
				( fMine ? "mine to answer (flags " + std::to_string( box.uiFlags ) + ")" : std::string( "read-only" ) ).c_str() );
		}
		else if ( gusWaitLogged != box.usID )
		{
			gusWaitLogged = box.usID;
			Log( "client: world box %u could not be shown on screen %u", box.usID, guiCurrentScreen );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids

	static SOLDIERTYPE *TeamMercByNick( const char *zMerc )
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), zMerc ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	static void RunAid( const std::string &sText )
	{
		if ( sText.compare( 0, 5, "/pbi " ) == 0 )
		{
			std::string sWhich = sText.substr( 5 );
			int i = sWhich == "auto" ? 0 : sWhich == "go" ? 1 : sWhich == "retreat" ? 2 : -1;
			if ( i < 0 )
				return ShowStatus( "Usage: /pbi auto|go|retreat" );
			if ( !IsPreBattleInterfaceActive() )
				return Log( "host: %s: no pre-battle panel", sText.c_str() ), ShowStatus( "/pbi: no pre-battle panel is open." );
			if ( !PbiButtonOn( i ) )
				return Log( "host: %s: that button is off", sText.c_str() ), ShowStatus( "/pbi: that button is off." );
			GUI_BUTTON *pButton = ButtonList[ iPBButton[i] ];
			Log( "host: %s: the button's callback (a click)", sText.c_str() );
			if ( i == 0 )
				AutoResolveBattleCallback( pButton, MSYS_CALLBACK_REASON_LBUTTON_UP );
			else if ( i == 1 )
				GoToSectorCallback( pButton, MSYS_CALLBACK_REASON_LBUTTON_UP );
			else
				RetreatMercsCallback( pButton, MSYS_CALLBACK_REASON_LBUTTON_UP );
			return;
		}

		if ( sText.compare( 0, 9, "/insured " ) == 0 )
		{
			// Test aid (host): the merc counts as insured, as PurchaseOrExtendInsuranceForSoldier leaves it
			// (insurance Contract.cpp: usLifeInsurance = 1, the length in days). UB has no insurance site (LINK_INSURANCE
			// off), so MercContractHandling's insurance question (Merc Contract.cpp) needs this to come.
			SOLDIERTYPE *pSoldier = TeamMercByNick( sText.substr( 9 ).c_str() );
			if ( pSoldier == NULL )
				return ShowStatus( "Usage: /insured <merc>" );
			pSoldier->usLifeInsurance = 1;
			pSoldier->iStartOfInsuranceContract = (INT32)GetWorldDay();
			pSoldier->iTotalLengthOfInsuranceContract = 1;
			Log( "host: %s: insured from day %d for 1 day (test aid)", sText.c_str(), pSoldier->iStartOfInsuranceContract );
			ShowStatus( "/insured: %s is insured (test aid).", sText.substr( 9 ).c_str() );
			return;
		}

		std::string sArg = sText.substr( 9 );		// "/renewal "
		int iLine = sArg == "day" ? CONTRACT_MENU_DAY : sArg == "week" ? CONTRACT_MENU_WEEK : sArg == "twoweeks" ?
			CONTRACT_MENU_TWO_WEEKS : sArg == "dismiss" ? CONTRACT_MENU_TERMINATE : sArg == "cancel" ? CONTRACT_MENU_CANCEL : -1;
		if ( IsClient() )
		{
			// a click on my renewal menu's line (ContractMenuBtnCallback, so ContractMenuClick sends it), with
			// the menu opened again for that merc as co-op opens it (the chat box may have closed it).
			const OPEN_BOX *pBox = ClientRenewalBox();
			SOLDIERTYPE *pSoldier = pBox != NULL ? BoxMerc( *pBox, 0 ) : NULL;
			if ( iLine < 0 )
				return ShowStatus( "Usage (client): /renewal day|week|twoweeks|dismiss|cancel" );
			if ( pSoldier == NULL || !SetInfoChar( pSoldier->ubID ) )
				return Log( "client: %s: no renewal of mine", sText.c_str() ), ShowStatus( "/renewal: no renewal is yours now." );
			fShowContractMenu = TRUE;
			RebuildContractBoxForMerc( pSoldier );
			bSelectedContractChar = bSelectedInfoChar;
			pProcessingSoldier = pSoldier;
			fProcessingAMerc = TRUE;
			MOUSE_REGION region;
			memset( &region, 0, sizeof(region) );
			region.UserData[0] = iLine;
			Log( "client: %s: the contract menu's callback (a click on line %d)", sText.c_str(), iLine );
			ContractMenuBtnCallback( &region, MSYS_CALLBACK_REASON_LBUTTON_UP );
			return;
		}
		if ( sArg == "start" )
		{
			// What EVENT_BEGIN_CONTRACT_RENEWAL_SEQUENCE runs (after the about-to-leave step's update box is closed, as in the
			// game, where it comes 2 hours later: the update box's close unlocks the pause the sequence locks).
			Log( "host: %s: BeginContractRenewalSequence (%u on the renewal list)", sText.c_str(), (UINT32)ubNumContractRenewals );
			BeginContractRenewalSequence();
			return;
		}
		if ( iLine >= 0 )
		{
			// A click on that line of the contract menu (ContractMenuBtnCallback reads the line from the region's user data).
			if ( !fShowContractMenu || !gfInContractMenuFromRenewSequence )
				return Log( "host: %s: no renewal contract menu", sText.c_str() ), ShowStatus( "/renewal: no renewal contract menu is open." );
			MOUSE_REGION region;
			memset( &region, 0, sizeof(region) );
			region.UserData[0] = iLine;
			Log( "host: %s: the contract menu's callback (a click on line %d)", sText.c_str(), iLine );
			ContractMenuBtnCallback( &region, MSYS_CALLBACK_REASON_LBUTTON_UP );
			return;
		}

		// "/renewal <merc>": the contract ends this hour. The contract hour is the merc's arrival hour
		// (GetHourWhenContractDone); FindOutIfAnyMercAboutToLeaveIsGonnaRenew lists it when the end is today and the hour
		// is at most 2 hours away (ContractIsGoingToExpireSoon), BeginContractRenewalSequence needs that hour
		// (ContractIsExpiring). Then what EVENT_MERC_ABOUT_TO_LEAVE runs (Game Event Hook.cpp:
		// FindOutIfAnyMercAboutToLeaveIsGonnaRenew); "/renewal start" then runs EVENT_BEGIN_CONTRACT_RENEWAL_SEQUENCE's
		// BeginContractRenewalSequence. Called here, not as events: the map screen clock stands still without compression
		// (UpdateClock returns on "!guiGameSecondsPerRealSecond"). Their boxes are panels (polled), not event-scoped.
		SOLDIERTYPE *pSoldier = TeamMercByNick( sArg.c_str() );
		if ( pSoldier == NULL )
			return ShowStatus( "Usage: /renewal <merc> | /renewal start | /renewal day|week|twoweeks|dismiss" );
		if ( pSoldier->ubWhatKindOfMercAmI != MERC_TYPE__AIM_MERC )
			return Log( "host: %s: not an A.I.M. merc (kind %u)", sText.c_str(), pSoldier->ubWhatKindOfMercAmI ),
				ShowStatus( "/renewal: %s is not an A.I.M. merc.", sArg.c_str() );
		UINT32 uiNow = GetWorldTotalSeconds();
		UINT32 uiHour = ( uiNow / 3600 ) % 24;
		INT32 iEndBefore = pSoldier->iEndofContractTime;
		UINT32 uiArrivalBefore = pSoldier->uiTimeSoldierWillArrive;
		pSoldier->iEndofContractTime = (INT32)( uiNow / 60 );
		pSoldier->uiTimeSoldierWillArrive = ( pSoldier->uiTimeSoldierWillArrive / 1440 ) * 1440 + uiHour * 60;
		Log( "host: %s: contract end %d -> %d, arrival %u -> %u (contract hour %u), willing %d; the about-to-leave "
			"step runs now (clock %u)", sText.c_str(), iEndBefore, pSoldier->iEndofContractTime, uiArrivalBefore,
			pSoldier->uiTimeSoldierWillArrive, uiHour, WillMercRenew( pSoldier, FALSE ), uiNow );
		FindOutIfAnyMercAboutToLeaveIsGonnaRenew();
		ShowStatus( "/renewal: %s's contract ends this hour.", sArg.c_str() );
	}

	BOOLEAN WorldBoxChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 5, "/pbi " ) != 0 && sText.compare( 0, 9, "/renewal " ) != 0 && sText.compare( 0, 9, "/insured " ) != 0 )
			return FALSE;
		if ( !IsHost() && !( IsClient() && sText.compare( 0, 9, "/renewal " ) == 0 ) )
			return ShowStatus( "%s: host only (test aid).", sText.substr( 0, sText.find( ' ' ) ).c_str() ), TRUE;
		if ( !gsAidPending.empty() )
			return ShowStatus( "Waiting for the last aid (%s).", gsAidPending.c_str() ), TRUE;
		gsAidPending = sText;
		Log( "%s: %s: runs on the map screen", IsHost() ? "host" : "client", sText.c_str() );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void WorldBoxUpdate()
	{
		if ( IsClient() && !gsAidPending.empty() && guiCurrentScreen == MAP_SCREEN && gusShown == 0 )
		{
			std::string sAid = gsAidPending;
			gsAidPending.clear();
			RunAid( sAid );
		}
		if ( IsHost() )
		{
			if ( !gsAidPending.empty() && guiCurrentScreen == MAP_SCREEN )
			{
				std::string sAid = gsAidPending;
				gsAidPending.clear();
				RunAid( sAid );
			}
			if ( HostSends() )
				HostPanels();
		}
		else if ( IsClient() )
			ClientUpdate();
	}

	void WorldBoxStop()
	{
		gHostOpen.clear();
		gusMsgBox = 0;
		gusTextBox = 0;
		gfInWorldCallback = FALSE;
		gusPbi = 0;
		gusContract = 0;
		gfContractAnswered = FALSE;
		gusUpdate = 0;
		gsAidPending.clear();
		gStack.clear();
		gusWaitLogged = 0;
		gusAnswerID = 0;
		gusHostRefusedLine = 0;
		gAnswered.clear();
		gUpdates.clear();
		gusUpdateShown = 0;
		gusMenuOpened = 0;
		if ( gusShown != 0 )
		{
			gfRelease = TRUE;		// MsgBoxFrame closes it (co-op is off)
			gsReleaseWhy = "co-op stopped";
		}
	}
}
