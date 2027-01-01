#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdarg.h>
#include <stdio.h>
#include <deque>
#include <utility>
#include <vector>

#include "Font Control.h"
#include "input.h"
#include "message.h"
#include "MPChatScreen.h"
#include "jascreens.h"
#include "screenids.h"
#include "Text.h"

// Chat uses the 1.13 chat box and chat log (Ja2/MPChatScreen.cpp) unchanged, with its own callback.
// A client's line goes to the host, which shows it and sends it to every client, the sender included: so a
// line the sender sees has reached the host. Texts to the player are English for now (no i18n tables yet).
// "/sync" is a command: the host sends the game to every client again; a client asks for it.

#define COOP_STATUS_COLOR		FONT_LTGREEN
#define COOP_ERROR_COLOR		FONT_ORANGE
#define RECENT_LINES			8		// status and error lines kept for the co-op screen

namespace coop
{
	// Lines raised before the first game frame (e.g. "cannot host" during InitializeGame, before the fonts are
	// loaded) wait here; ShowPendingLines shows them from the game loop.
	static BOOLEAN										gfUIReady = FALSE;
	static std::vector< std::pair<UINT16, std::string> >	gPendingLines;

	std::string WideToUtf8( const wchar_t *pText )
	{
		int iBytes = WideCharToMultiByte( CP_UTF8, 0, pText, -1, NULL, 0, NULL, NULL );
		std::string sText( iBytes > 0 ? iBytes : 1, '\0' );

		if ( iBytes > 0 )
			WideCharToMultiByte( CP_UTF8, 0, pText, -1, &sText[0], iBytes, NULL, NULL );
		sText.resize( strlen( sText.c_str() ) );
		return sText;
	}

	std::wstring Utf8ToWide( const std::string &sText )
	{
		int iChars = MultiByteToWideChar( CP_UTF8, 0, sText.c_str(), (int)sText.size(), NULL, 0 );
		std::wstring sWide( iChars, L'\0' );

		if ( iChars > 0 )
			MultiByteToWideChar( CP_UTF8, 0, sText.c_str(), (int)sText.size(), &sWide[0], iChars );

		// No control characters from the network on screen.
		for ( size_t i = 0; i < sWide.size(); i++ )
		{
			if ( sWide[i] < L' ' )
				sWide[i] = L' ';
		}
		return sWide;
	}

	static void ShowLine( UINT16 usColor, const std::string &sText )
	{
		CHAR16			zFormat[] = L"%s";
		std::wstring	sWide = Utf8ToWide( sText );

		if ( !gfUIReady )
		{
			gPendingLines.push_back( std::make_pair( usColor, sText ) );
			return;
		}
		ChatLogMessage( usColor, MSG_CHAT, zFormat, sWide.c_str() );
	}

	void ShowPendingLines()
	{
		if ( gfUIReady )
			return;

		gfUIReady = TRUE;
		for ( size_t i = 0; i < gPendingLines.size(); i++ )
			ShowLine( gPendingLines[i].first, gPendingLines[i].second );
		gPendingLines.clear();
	}

	static std::string				gsLastError;
	static std::deque<std::string>	gRecentLines;
	static UINT32					guiRecentVersion = 0;

	static void KeepLine( const char *pText )
	{
		gRecentLines.push_back( pText );
		while ( gRecentLines.size() > RECENT_LINES )
			gRecentLines.pop_front();
		guiRecentVersion++;
	}

	const std::string &LastError()
	{
		return gsLastError;
	}

	void RecentLines( std::vector<std::string> &lines, UINT32 &uiVersion )
	{
		lines.assign( gRecentLines.begin(), gRecentLines.end() );
		uiVersion = guiRecentVersion;
	}

	void ClearRecentLines()
	{
		gRecentLines.clear();
		guiRecentVersion++;
	}

	void ShowStatus( const char *pFormat, ... )
	{
		char	zText[512];
		va_list	argptr;

		va_start( argptr, pFormat );
		vsnprintf( zText, sizeof(zText), pFormat, argptr );
		va_end( argptr );

		Log( "status: %s", zText );
		KeepLine( zText );
		ShowLine( COOP_STATUS_COLOR, zText );
	}

	void ShowError( const char *pFormat, ... )
	{
		char	zText[512];
		va_list	argptr;

		va_start( argptr, pFormat );
		vsnprintf( zText, sizeof(zText), pFormat, argptr );
		va_end( argptr );

		Log( "error: %s", zText );
		gsLastError = zText;
		KeepLine( zText );
		ShowLine( COOP_ERROR_COLOR, zText );
	}

	static void ShowChat( UINT8 ubPlayer, const std::string &sText )
	{
		std::string sLine = PlayerName( ubPlayer ) + ": " + sText;

		Log( "chat: %s", sLine.c_str() );
		ShowLine( CHAT_FONT_COLOR, sLine );
	}

	static void HostBroadcastChat( UINT8 ubPlayer, const std::string &sText )
	{
		CoopWriter msg( COOP_MSG_CHAT, NextSeq() );

		msg.U8( ubPlayer );
		msg.Str( sText, COOP_MAX_CHAT_LENGTH );
		SendToClients( msg );
		ShowChat( ubPlayer, sText );
	}

	void ChatSend( const std::string &sText )
	{
		if ( sText.empty() || !SessionIsConnected() )
			return;

		// Test aids: every command is logged as typed, so a test waits for its line instead of a fixed time
		// (and knows a lost chat key at once); "/mark <text>" only logs (a block's begin and end in both logs).
		if ( sText[ 0 ] == '/' )
		{
			Log( "%s: aid: %s", IsHost() ? "host" : "client", sText.c_str() );
			if ( sText.compare( 0, 6, "/mark " ) == 0 )
				return;
		}

		// Commands, not sent as chat.
		if ( ControlChatCommand( sText ) || WorldChatCommand( sText ) || SoldiersChatCommand( sText ) || DesyncChatCommand( sText ) ||
			UiChatCommand( sText ) || CombatChatCommand( sText ) || AttackChatCommand( sText ) || ModesChatCommand( sText ) || SkillsChatCommand( sText ) || MilitiaChatCommand( sText ) || InvKeysChatCommand( sText ) ||
			InterruptChatCommand( sText ) || StrategicChatCommand( sText ) || MapCmdsChatCommand( sText ) || LaptopChatCommand( sText ) ||
			WorldBoxChatCommand( sText ) || WorldAidsChatCommand( sText ) || ItemCmdsChatCommand( sText ) || TrapBoxChatCommand( sText ) || BoxChatCommand( sText ) ||
			WorldCmdsChatCommand( sText ) || LobbyChatCommand( sText ) || TalkChatCommand( sText ) || ShopChatCommand( sText ) || LateMoveChatCommand( sText ) || PingChatCommand( sText ) ||
			PlacementChatCommand( sText ) || ExitChatCommand( sText ) || SyncChatCommand( sText ) )
			return;

		if ( sText == "/net" )
		{
			SessionShowNet();
			return;
		}

		if ( sText == "/nowait" )
		{
			if ( IsHost() )
				SyncHostStopWaiting();
			else
				ShowStatus( "/nowait: the host's command." );
			return;
		}

		if ( sText == "/sync" )

		{
			if ( IsHost() )
				SyncRequestAll();
			else
				SyncRequestFromHost();
			return;
		}

		if ( IsHost() )
		{
			HostBroadcastChat( LocalPlayerID(), sText );
		}
		else
		{
			CoopWriter msg( COOP_MSG_CHAT, NextSeq() );
			msg.Str( sText, COOP_MAX_CHAT_LENGTH );
			SendToHost( msg );
		}
	}

	void ChatReceived( UINT8 ubFromPlayer, CoopReader &msg )
	{
		std::string sText = msg.Str( COOP_MAX_CHAT_LENGTH );

		if ( msg.OK() && !sText.empty() )
			HostBroadcastChat( ubFromPlayer, sText );
	}

	void ChatReceivedFromHost( CoopReader &msg )
	{
		UINT8		ubPlayer = msg.U8();
		std::string	sText = msg.Str( COOP_MAX_CHAT_LENGTH );

		if ( msg.OK() )
			ShowChat( ubPlayer, sText );
	}

	static void ChatBoxCallback( UINT8 ubResult )
	{
		if ( ubResult == MSG_BOX_RETURN_OK && gszChatBoxInputString[0] != 0 )
			ChatSend( WideToUtf8( gszChatBoxInputString ) );

		memset( gszMsgBoxInputString, 0, sizeof(gszMsgBoxInputString) );
	}

	void OpenChat()
	{
		if ( !IsActive() || !SessionIsConnected() )
			return;

		DoChatBox( guiCurrentScreen == GAME_SCREEN, gzMPChatboxText[1], guiCurrentScreen, ChatBoxCallback, NULL );
		// Test aid: a test types only after this line, so a lost Y never turns the text into hotkeys
		// ("/desc" typed without the box crouched Vinny; the "y" of "Vinny" opened it).
		Log( "%s: chat box open", IsHost() ? "host" : "client" );
	}

	BOOLEAN HandleTacticalKey( UINT16 usEvent, UINT32 usParam, UINT16 usKeyState )
	{
		if ( !IsActive() )
			return FALSE;

		// Same key as the 1.13 multiplayer chat: Y, on release, without ALT or CTRL. Only a release whose press tactical
		// saw: a message box answers Y on the press, and the release then came to tactical and opened the chat box over
		// the box's action (the auto bandage stood under it).
		static BOOLEAN fYPressed = FALSE;
		if ( usParam == 'y' && usEvent == KEY_DOWN )
			fYPressed = TRUE;
		if ( usEvent == KEY_UP && usParam == 'y' && !( usKeyState & ( ALT_DOWN | CTRL_DOWN ) ) )
		{
			BOOLEAN fOwn = fYPressed;
			fYPressed = FALSE;
			if ( !fOwn )
				return TRUE;
			OpenChat();
			return SessionIsConnected();
		}
		return CombatTacticalKey( usEvent, usParam, usKeyState );
	}
}
