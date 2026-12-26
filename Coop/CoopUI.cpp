#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <string>
#include <vector>

#include "types.h"
#include "Button System.h"
#include "Font Control.h"
#include "Game Init.h"
#include "gameloop.h"
#include "jascreens.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Bottom.h"
#include "laptop.h"
#include "MessageBoxScreen.h"
#include "Options Screen.h"
#include "screenids.h"

// Opening and closing co-op during play (the map screen
// button moved into the laptop's Co-op site, CoopLobby.cpp).
//
// Co-op site: off, "Open co-op" asks, then opens the game as host with the settings of Coop.ini (name, relay; the
// co-op screen writes them). Host: the site shows the room code (with a relay) or the port; "Close co-op" asks, then
// closes co-op: the clients are told (SESSION_CLOSED) and go back to the main menu, the host's game goes on
// single-player in the same campaign. Client: "Leave" asks, then leaves.
//
// Main menu: the "Coop Campaign" item opens the co-op screen (CoopScreen.cpp): host a new or loaded game, or join.
//
// A client whose session ends (the host closed it, the connection broke, it left) goes back to the main menu (the
// game it showed was the host's) and from there to the co-op screen, which says why. Co-op is off from then on.
// While a message box is up or a fade runs, it waits.
//
// Saves: a client never writes a savegame (one campaign: the host's); CanGameBeSaved is FALSE there too.

// Engine state without a header (Ja2/MessageBoxScreen.cpp, Ja2/Fade Screen.cpp).
extern BOOLEAN	gfInMsgBox;
extern BOOLEAN	gfStartedFadingOut;
extern BOOLEAN	fExitingLaptopFlag;		// Laptop/laptop.cpp

namespace coop
{
	static BOOLEAN		gfWantCoopScreen = FALSE;
	static UINT8		gubMenuWants = MENU_WANTS_NOTHING;	// the co-op screen's Host New Game / Load Game, for the main menu
	static BOOLEAN		gfHostWanted = FALSE;				// host the game the menu starts or loads
	static BOOLEAN		gfHostWaitLogged = FALSE;
	static CHAR16		gzBoxText[ 600 ];

	static std::wstring Wide( const std::string &sText )
	{
		return Utf8ToWide( sText );
	}

	static std::string PlayerList()
	{
		std::vector<std::string>	names = PlayerNames();
		std::string					sList;

		for ( size_t i = 0; i < names.size(); i++ )
			sList += ( i ? ", " : "" ) + names[i];
		return sList;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Open, close, leave (the Co-op site's buttons)

	// The site's connection line: the room code (relay), the port (direct), or how co-op would open.
	std::string UiRoomText()
	{
		const COOP_SETTINGS &settings = GetSettings();

		if ( IsHost() )
		{
			if ( RelayIsUsed() && RelayGetState() == RELAY_READY )
				return "Room code " + RelayRoomCode() + " on the relay " + settings.sRelay + ". The others choose COOP CAMPAIGN, Join.";
			if ( RelayIsUsed() && RelayGetState() == RELAY_FAILED )
				return "The relay " + settings.sRelay + " could not open a room (see the messages below).";
			if ( RelayIsUsed() )
				return "Opening a room on the relay " + settings.sRelay + "...";
			return "Open on port " + std::to_string( settings.usPort ) + ": the others join with this computer's address.";
		}
		if ( IsClient() )
			return SessionStateText();
		return "Co-op is off: this game is single-player. Opens as " + settings.sName + ( settings.sRelay.empty() ?
			", direct on port " + std::to_string( settings.usPort ) : ", through the relay " + settings.sRelay ) +
			" (Coop.ini, or the co-op screen of the main menu).";
	}

	static void OpenAnswered( UINT8 bExitValue )
	{
		if ( bExitValue != MSG_BOX_RETURN_YES )
			return;
		std::string sWhy = InterruptOptionsProblem();
		if ( sWhy.empty() )
			sWhy = StrategicOpenProblem();
		if ( !sWhy.empty() )
		{
			ShowStatus( "Co-op cannot open: %s", sWhy.c_str() );
			return;
		}
		if ( SessionOpen( MODE_HOST ) )
			ShowStatus( "Co-op is open%s.", RelayIsUsed() ? ": the room code follows" : ( ", port " + std::to_string( GetSettings().usPort ) ).c_str() );
	}

	static void CloseAnswered( UINT8 bExitValue )
	{
		if ( bExitValue != MSG_BOX_RETURN_YES )
			return;
		if ( IsHost() )
		{
			SessionClose( "The host has closed the game." );
			ShowStatus( "Co-op is closed. The game goes on single-player." );
		}
		else if ( IsClient() )
			SessionSetEndReason( "You left the game." );
	}

	static void LaptopBox( const std::string &sText, MSGBOX_CALLBACK pfnAnswered )
	{
		std::wstring sWide = Wide( sText );
		wcsncpy( gzBoxText, sWide.c_str(), sizeof(gzBoxText) / sizeof(gzBoxText[0]) - 1 );
		gzBoxText[ sizeof(gzBoxText) / sizeof(gzBoxText[0]) - 1 ] = 0;
		DoLapTopMessageBox( MSG_BOX_LAPTOP_DEFAULT, gzBoxText, LAPTOP_SCREEN, MSG_BOX_FLAG_YESNO, pfnAnswered );
	}

	// The site's open / close / leave button: asks first, as the map screen button did.
	void UiAskOpenOrClose()
	{
		const COOP_SETTINGS &settings = GetSettings();

		if ( IsHost() )
			LaptopBox( "Close co-op? " + ( PlayerNames().size() > 1 ? "The other players (" + PlayerList() + ") go back to the main menu. " :
				std::string( "" ) ) + "The game goes on single-player.", CloseAnswered );
		else if ( IsClient() )
			LaptopBox( "Leave " + PlayerName( 0 ) + "'s game? You go back to the main menu.", CloseAnswered );
		else
			LaptopBox( "Open this game to co-op? Others can join while it is open, " + ( settings.sRelay.empty() ?
				"directly on port " + std::to_string( settings.usPort ) + "." : "with a room code from the relay " + settings.sRelay + "." ),
				OpenAnswered );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Main menu button

	// the main menu's "Coop Campaign" item opens the co-op screen (MainMenuScreen.cpp). Its Host New
	// Game and Load Game go back to the main menu, which runs its own new game or load path (MainMenuWants); the
	// session then opens as host once that game reaches the map screen or tactical (UiHostUpdate). Back at the main
	// menu before that, the wish is dropped (the co-op flag lives until the main menu).
	void UiHostWanted( BOOLEAN fNewGame )
	{
		gubMenuWants = fNewGame ? MENU_WANTS_NEW_GAME : MENU_WANTS_LOAD_GAME;
		gfWantCoopScreen = FALSE;
		Log( "co-op screen: host a %s", fNewGame ? "new game" : "loaded game" );
	}

	UINT8 MainMenuWants()
	{
		// Not in the menu's entry frame (the pending MAINMENU_SCREEN would switch back; see MainMenuWantsCoopScreen).
		if ( guiPendingScreen != NO_PENDING_SCREEN )
			return MENU_WANTS_NOTHING;
		if ( gubMenuWants != MENU_WANTS_NOTHING )
		{
			UINT8 ubWants = gubMenuWants;
			gubMenuWants = MENU_WANTS_NOTHING;
			gfHostWanted = TRUE;
			gfHostWaitLogged = FALSE;
			return ubWants;
		}
		if ( gfHostWanted )
		{
			gfHostWanted = FALSE;
			Log( "main menu: back before the game was hosted, co-op not opened" );
		}
		return MENU_WANTS_NOTHING;
	}

	static void UiHostUpdate()
	{
		if ( !gfHostWanted )
			return;
		if ( IsActive() )
		{
			gfHostWanted = FALSE;
			return;
		}
		if ( guiCurrentScreen != MAP_SCREEN && guiCurrentScreen != GAME_SCREEN && guiCurrentScreen != LAPTOP_SCREEN )
			return;		// the laptop too (Host New Game opens co-op in the first laptop visit)
		if ( gfInMsgBox || gfStartedFadingOut )
			return;
		std::string sWhy = InterruptOptionsProblem();
		if ( !sWhy.empty() )
		{
			gfHostWanted = FALSE;
			ShowStatus( "Co-op cannot open: %s", sWhy.c_str() );
			return;
		}
		sWhy = StrategicOpenProblem();
		if ( !sWhy.empty() )
		{
			if ( !gfHostWaitLogged )
				Log( "host wanted: waiting (%s)", sWhy.c_str() );
			gfHostWaitLogged = TRUE;
			return;
		}
		gfHostWanted = FALSE;
		if ( SessionOpen( MODE_HOST ) )
			ShowStatus( "Co-op is open%s.", RelayIsUsed() ? ": the room code follows" : ( ", port " + std::to_string( GetSettings().usPort ) ).c_str() );
	}

	BOOLEAN MainMenuWantsCoopScreen()
	{
		if ( !gfWantCoopScreen )
			return FALSE;
		// Not in the menu's entry frame: InitMainMenu sets MAINMENU_SCREEN as the pending screen, which would switch
		// back at the next frame before the co-op screen runs (same as MainMenuWantsLoad).
		if ( guiPendingScreen != NO_PENDING_SCREEN )
			return FALSE;
		gfWantCoopScreen = FALSE;
		return TRUE;
	}

	// The host confirmed a quit to the main menu (Options and Features screens' "yes", leaving tactical for the main
	// menu): co-op closes now, before ReStartingGame wipes the game. Before, it closed only when the main menu
	// opened, and a STRAT_CHECK sent in between carried the wiped state (no mercs, no paths).
	void HostQuitStarts()
	{
		if ( !IsHost() )
			return;
		Log( "host: quit to the main menu: closing co-op" );
		SessionClose( "The host went back to the main menu." );
	}

	void MainMenuEntered()
	{
		if ( IsHost() )
		{
			Log( "host: back to the main menu: closing co-op" );
			SessionClose( "The host went back to the main menu." );
		}
		else if ( IsClient() && SyncClientHasGame() && !SyncClientBusy() && !SessionEnded() )
		{
			Log( "client: back to the main menu: leaving the game" );
			SessionSetEndReason( "You left the game (back to the main menu)." );
		}
	}

	BOOLEAN ClientRefusesSave()
	{
		if ( !IsClient() )
			return FALSE;
		ShowStatus( "In co-op only the host saves the game." );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// A client's session ended: back to the main menu, then the co-op screen

	// As the 1.13 multiplayer client does on a disconnect (Multiplayer/client.cpp, disconnected_callback).
	static void ClientLeaveGame()
	{
		switch ( guiCurrentScreen )
		{
			case MAINMENU_SCREEN:
				break;

			case COOP_SCREEN:
				return;		// it shows the reason itself

			case MAP_SCREEN:
				RequestTriggerExitFromMapscreen( MAP_EXIT_TO_MAINMENU );	// restarts the game on the way
				break;

			case GAME_SCREEN:
				LeaveTacticalScreen( MAINMENU_SCREEN );		// restarts the game on the way
				break;

			case OPTIONS_SCREEN:
				ReStartingGame();
				SetOptionsExitScreen( MAINMENU_SCREEN );
				break;

			default:
				ReStartingGame();
				SetPendingNewScreen( MAINMENU_SCREEN );
				break;
		}
		gfWantCoopScreen = TRUE;
	}

	static BOOLEAN gfHostLeaveAid = FALSE;		// "/leave host": closes on the next update

	// "/leave" (client): leave the game, as the map screen's "Leave co-op" button does (also a test aid: a session end
	// from tactical).
	BOOLEAN UiChatCommand( const std::string &sText )
	{
		if ( sText == "/leave host" && IsHost() )		// test aid: as the Co-op site's button
		{
			gfHostLeaveAid = TRUE;
			return TRUE;
		}
		if ( sText != "/leave" )
			return FALSE;
		if ( IsClient() )
			SessionSetEndReason( "You left the game." );
		else
			ShowStatus( "/leave is for a client; the host closes co-op on the laptop's Co-op site." );
		return TRUE;
	}

	void UiUpdate()
	{
		if ( gfHostLeaveAid )
		{
			gfHostLeaveAid = FALSE;
			SessionClose( "The host closed the co-op game." );
			return;
		}
		UiHostUpdate();
		LobbyFrame();

		if ( !IsClient() || !SessionEnded() )
			return;
		if ( gfInMsgBox || gfStartedFadingOut || guiCurrentScreen == MSG_BOX_SCREEN || guiCurrentScreen == FADE_SCREEN ||
			guiCurrentScreen == MP_CHAT_SCREEN )
			return;		// later, from a plain screen
		if ( guiCurrentScreen == LAPTOP_SCREEN )
		{
			// the Co-op site's Leave (or a session end while in the laptop). The laptop closes as by its exit button
			// (LeaveLapTopScreen tidies it up, the site's regions too), then the map screen goes on to the main menu
			// below; the same way as a sync load from the laptop (CoopSync.cpp).
			if ( !fExitingLaptopFlag )
			{
				fExitingLaptopFlag = TRUE;
				Log( "client: session ended in the laptop: closing it first" );
			}
			return;
		}

		std::string sReason = SessionEndReason();
		Log( "client: session ended (%s) on screen %u: back to the main menu", sReason.c_str(), guiCurrentScreen );
		ClientLeaveGame();
		SessionClose( sReason.c_str() );
		SessionSetEndReason( sReason );		// kept for the co-op screen (co-op is off now)
	}

	BOOLEAN UiClientLoadPending()
	{
		return IsClient() && SyncClientLoadPending();
	}
}
