#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <ctype.h>
#include <stdio.h>
#include <wchar.h>
#include <string>
#include <vector>

#include "types.h"
#include "Button System.h"
#include "Cursor Control.h"
#include "Cursors.h"
#include "Font Control.h"
#include "input.h"
#include "local.h"
#include "Options Screen.h"
#include "Render Dirty.h"
#include "screenids.h"
#include "Text Input.h"
#include "Utilities.h"
#include "vobject.h"
#include "WordWrap.h"
#include "english.h"
#include "sysutil.h"
#include "video.h"

// The co-op screen (COOP_SCREEN): the main menu's "Coop Campaign" item.
// Host New Game and Load Game save the fields and go back to the main menu, which runs its own new game or load path;
// the session opens as host once that game reaches the map screen or tactical (CoopUI.cpp, UiHostWanted). Join: Fields: name, relay, room
// code, host address (without a relay). Join starts the client (SessionOpen) with them and writes name, relay and
// address into Coop.ini for next time. The screen shows the session's state and the newest status lines. Once the
// host's game has arrived, it goes to the main menu, which loads it (MainMenuWantsLoad, as at start-up). Back (or
// Esc) cancels a join under way. A client sent back from a game (CoopUI.cpp) lands here and sees why.
// Built like the 1.13 multiplayer join screen (Ja2/MPJoinScreen.cpp), which co-op does not change.

#define SCREEN_TITLE_FONT		FONT14ARIAL
#define SCREEN_TEXT_FONT		FONT10ARIAL
#define SCREEN_LABEL_FONT		FONT12ARIAL
#define SCREEN_TEXT_COLOR		FONT_MCOLOR_WHITE
#define SCREEN_STATUS_COLOR		FONT_LTGREEN
#define SCREEN_NOTE_COLOR		FONT_ORANGE

#define FIELD_X					( iScreenWidthOffset + 250 )
#define FIELD_Y					( iScreenHeightOffset + 140 )
#define FIELD_WIDTH				250
#define FIELD_HEIGHT			17
#define FIELD_SPACE				30
#define LABEL_X					( iScreenWidthOffset + 90 )
#define LABEL_WIDTH				150
#define STATUS_X				( iScreenWidthOffset + 60 )
#define STATUS_Y				( iScreenHeightOffset + 275 )
#define STATUS_WIDTH			520
#define STATUS_LINE				13
#define BUTTON_Y				( iScreenHeightOffset + 435 )
#define BUTTON_GAP				12

namespace coop
{
	enum ScreenField
	{
		FIELD_NAME = 0,
		FIELD_RELAY,
		FIELD_ROOM,
		FIELD_ADDRESS,
		NUM_FIELDS,
	};

	static const char	*gpFieldLabels[ NUM_FIELDS ] = { "Your name", "Relay server", "Room code", "Host address" };
	static const UINT8	gubFieldChars[ NUM_FIELDS ] = { COOP_MAX_NAME_LENGTH - 1, 63, 6, 63 };

	static BOOLEAN		gfScreenEntered = FALSE;
	static BOOLEAN		gfScreenExit = FALSE;
	static UINT32		guiBackground = 0;
	static INT32		giButtonImage = -1;
	static INT32		giBackImage = -1;
	enum ScreenButton { BTN_HOST_NEW = 0, BTN_LOAD, BTN_JOIN, BTN_BACK, NUM_BUTTONS };
	static const wchar_t	*gpButtonText[ NUM_BUTTONS ] = { L"Host New Game", L"Load Game", L"Join", L"Back" };
	static INT32		giButtons[ NUM_BUTTONS ] = { -1, -1, -1, -1 };
	static INT32		giImages[ NUM_BUTTONS ] = { -1, -1, -1, -1 };
	static CHAR16		gzFields[ NUM_FIELDS ][ 72 ];
	static std::string	gsNote;				// a problem with the fields
	static std::string	gsShownState;		// what the screen shows now: redraw when it changes
	static UINT32		guiShownVersion = 0;
	static BOOLEAN		gfShownActive = FALSE;

	static std::string Trim( const std::string &sText )
	{
		size_t uiStart = sText.find_first_not_of( " \t" );
		size_t uiEnd = sText.find_last_not_of( " \t" );
		return uiStart == std::string::npos ? std::string() : sText.substr( uiStart, uiEnd - uiStart + 1 );
	}

	static std::string FieldText( ScreenField eField )
	{
		Get16BitStringFromField( (UINT8)eField, gzFields[ eField ], sizeof(gzFields[0]) / sizeof(gzFields[0][0]) );
		return Trim( WideToUtf8( gzFields[ eField ] ) );
	}

	static void SetField( ScreenField eField, const std::string &sText )
	{
		std::wstring sWide = Utf8ToWide( sText );
		wcsncpy( gzFields[ eField ], sWide.c_str(), gubFieldChars[ eField ] );
		gzFields[ eField ][ gubFieldChars[ eField ] ] = 0;
	}

	static void DrawText( const std::string &sText, INT16 sX, INT16 sY, INT16 sWidth, UINT32 uiFont, UINT8 ubColor, UINT32 uiJustify )
	{
		std::wstring sWide = Utf8ToWide( sText );
		DrawTextToScreen( &sWide[0], sX, sY, sWidth, uiFont, ubColor, FONT_MCOLOR_BLACK, FALSE, uiJustify );
	}

	static std::string StateLine()
	{
		if ( IsActive() )
			return SessionStateText();
		if ( !SessionEndReason().empty() )
			return SessionEndReason();
		return "Not connected.";
	}

	static void RenderScreen()
	{
		HVOBJECT hPixHandle;

		GetVideoObject( &hPixHandle, guiBackground );
		BltVideoObject( FRAME_BUFFER, hPixHandle, 0, ( SCREEN_WIDTH - xResSize ) / 2, ( SCREEN_HEIGHT - yResSize ) / 2, VO_BLT_SRCTRANSPARENCY, NULL );
		ShadowVideoSurfaceRect( FRAME_BUFFER, iScreenWidthOffset, iScreenHeightOffset, iScreenWidthOffset + 640, iScreenHeightOffset + 480 );

		INT16 sX = iScreenWidthOffset + 50, sWidth = 540;
		DrawText( "Coop Campaign", 0, iScreenHeightOffset + 15, SCREEN_WIDTH, SCREEN_TITLE_FONT, SCREEN_TEXT_COLOR, CENTER_JUSTIFIED );
		DrawText( "Host: start a new game or load one; co-op opens when the game reaches the map (a new game: after its first",
			sX, iScreenHeightOffset + 55, sWidth, SCREEN_TEXT_FONT, SCREEN_TEXT_COLOR, LEFT_JUSTIFIED );
		DrawText( "laptop visit). With a relay, the room code appears in the messages. Without one, others join your address.",
			sX, iScreenHeightOffset + 70, sWidth, SCREEN_TEXT_FONT, SCREEN_TEXT_COLOR, LEFT_JUSTIFIED );
		DrawText( "Join: the relay and the host's room code, or without a relay the host's address (with :port if not 60013).",
			sX, iScreenHeightOffset + 85, sWidth, SCREEN_TEXT_FONT, SCREEN_TEXT_COLOR, LEFT_JUSTIFIED );
		DrawText( "Everyone needs the same game build and data.",
			sX, iScreenHeightOffset + 100, sWidth, SCREEN_TEXT_FONT, SCREEN_TEXT_COLOR, LEFT_JUSTIFIED );

		for ( UINT32 i = 0; i < NUM_FIELDS; i++ )
			DrawText( gpFieldLabels[i], LABEL_X, (INT16)( FIELD_Y + i * FIELD_SPACE + 3 ), LABEL_WIDTH, SCREEN_LABEL_FONT, SCREEN_TEXT_COLOR,
				LEFT_JUSTIFIED );

		INT16 sY = STATUS_Y;
		DrawText( "Status: " + gsShownState, STATUS_X, sY, STATUS_WIDTH, SCREEN_LABEL_FONT, SCREEN_STATUS_COLOR, LEFT_JUSTIFIED );
		sY += STATUS_LINE + 6;
		if ( !gsNote.empty() )
		{
			DrawText( gsNote, STATUS_X, sY, STATUS_WIDTH, SCREEN_TEXT_FONT, SCREEN_NOTE_COLOR, LEFT_JUSTIFIED );
			sY += STATUS_LINE;
		}

		std::vector<std::string>	lines;
		UINT32						uiVersion = 0;
		RecentLines( lines, uiVersion );
		for ( size_t i = 0; i < lines.size(); i++, sY += STATUS_LINE )
			DrawText( lines[i], STATUS_X, sY, STATUS_WIDTH, SCREEN_TEXT_FONT, SCREEN_TEXT_COLOR, LEFT_JUSTIFIED );

		InvalidateRegion( 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT );
	}

	static void Join()
	{
		if ( IsActive() )
			return;

		std::string sName = FieldText( FIELD_NAME );
		std::string sRelay = FieldText( FIELD_RELAY );
		std::string sRoom = FieldText( FIELD_ROOM );
		std::string sAddress = FieldText( FIELD_ADDRESS );
		UINT32		uiPort = 60013;		// the default without ":port" (not the last saved port)

		for ( size_t i = 0; i < sRoom.size(); i++ )
			sRoom[i] = (char)toupper( (unsigned char)sRoom[i] );

		gsNote.clear();
		if ( sName.empty() )
			gsNote = "Enter your name.";
		else if ( !sRelay.empty() && sRoom.size() != 6 )
			gsNote = "Enter the host's room code (6 characters, in the host's messages).";
		else if ( sRelay.empty() && sAddress.empty() )
			gsNote = "Enter a relay and room code, or the host's address.";
		else if ( sRelay.empty() )
		{
			size_t uiColon = sAddress.rfind( ':' );
			if ( uiColon != std::string::npos && sAddress.find( ':' ) == uiColon )		// not an IPv6 address
			{
				uiPort = (UINT32)atoi( sAddress.c_str() + uiColon + 1 );
				sAddress = sAddress.substr( 0, uiColon );
				if ( uiPort < 1 || uiPort > 65535 || sAddress.empty() )
					gsNote = "The address should be name or IP, with :port if not the usual one.";
			}
		}
		if ( !gsNote.empty() )
		{
			gsShownState.clear();		// redraw
			return;
		}

		COOP_SETTINGS &settings = EditSettings();
		settings.sName = sName;
		settings.sRelay = sRelay;
		settings.sRoom = sRoom;
		if ( sRelay.empty() )
		{
			settings.sAddress = sAddress;
			settings.usPort = (UINT16)uiPort;
		}
		SaveUserSettings();
		ClearRecentLines();
		SessionOpen( MODE_CLIENT );
		gsShownState.clear();
	}

	// Host New Game / Load Game: the name (and the relay, if any) saved for the session the menu's game opens.
	static void Host( BOOLEAN fNewGame )
	{
		if ( IsActive() )
			return;
		std::string sName = FieldText( FIELD_NAME );
		std::string sRelay = FieldText( FIELD_RELAY );
		gsNote.clear();
		if ( sName.empty() )
			gsNote = "Enter your name.";
		if ( !gsNote.empty() )
		{
			gsShownState.clear();		// redraw
			return;
		}
		COOP_SETTINGS &settings = EditSettings();
		settings.sName = sName;
		settings.sRelay = sRelay;
		SaveUserSettings();
		ClearRecentLines();
		UiHostWanted( fNewGame );
		gfScreenExit = TRUE;
	}

	static void Back()
	{
		if ( IsClient() )
			SessionClose( "the player cancelled the join" );
		gfScreenExit = TRUE;
	}

	static void ButtonClicked( GUI_BUTTON *pButton, INT32 iReason )
	{
		if ( iReason & MSYS_CALLBACK_REASON_LBUTTON_DWN )
			pButton->uiFlags |= BUTTON_CLICKED_ON;
		if ( iReason & MSYS_CALLBACK_REASON_LBUTTON_UP )
		{
			pButton->uiFlags &= ~BUTTON_CLICKED_ON;
			switch ( pButton->UserData[0] )
			{
				case BTN_HOST_NEW:	Host( TRUE ); break;
				case BTN_LOAD:		Host( FALSE ); break;
				case BTN_JOIN:		Join(); break;
				case BTN_BACK:		Back(); break;
			}
		}
	}

	static BOOLEAN EnterScreen()
	{
		VOBJECT_DESC VObjectDesc;

		SetCurrentCursorFromDatabase( CURSOR_NORMAL );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, 0, 0, SCREEN_WIDTH, SCREEN_HEIGHT, Get16BPPColor( FROMRGB( 0, 0, 0 ) ) );

		VObjectDesc.fCreateFlags = VOBJECT_CREATE_FROMFILE;
		if ( iResolution >= _640x480 && iResolution < _800x600 )
			FilenameForBPP( "INTERFACE\\OptionsScreenBackGround.sti", VObjectDesc.ImageFile );
		else if ( iResolution < _1024x768 )
			FilenameForBPP( "INTERFACE\\OptionsScreenBackGround_800x600.sti", VObjectDesc.ImageFile );
		else
			FilenameForBPP( "INTERFACE\\OptionsScreenBackGround_1024x768.sti", VObjectDesc.ImageFile );
		if ( !AddVideoObject( &VObjectDesc, &guiBackground ) )
			return FALSE;

		// Host New Game, Load Game, Join in the options screen's button picture; Back in its second one (as before).
		giButtonImage = LoadButtonImage( "INTERFACE\\PreferencesButtons.sti", -1, 0, -1, 2, -1 );
		giBackImage = UseLoadedButtonImage( giButtonImage, -1, 1, -1, 3, -1 );
		INT16 sWidth = (INT16)GetWidthOfButtonPic( (UINT16)giButtonImage, 0 );
		INT16 sX = (INT16)( iScreenWidthOffset + ( 640 - NUM_BUTTONS * sWidth - ( NUM_BUTTONS - 1 ) * BUTTON_GAP ) / 2 );
		for ( UINT32 i = 0; i < NUM_BUTTONS; i++ )
		{
			giImages[i] = i == BTN_BACK ? giBackImage : giButtonImage;
			giButtons[i] = CreateIconAndTextButton( giImages[i], (STR16)gpButtonText[i], OPT_BUTTON_FONT, OPT_BUTTON_ON_COLOR, DEFAULT_SHADOW,
				OPT_BUTTON_OFF_COLOR, DEFAULT_SHADOW, TEXT_CJUSTIFIED, (INT16)( sX + i * ( sWidth + BUTTON_GAP ) ), BUTTON_Y, BUTTON_TOGGLE,
				MSYS_PRIORITY_HIGH, DEFAULT_MOVE_CALLBACK, (GUI_CALLBACK)ButtonClicked );
			ButtonList[ giButtons[i] ]->UserData[0] = i;
			if ( i != BTN_BACK )
				SpecifyDisabledButtonStyle( giButtons[i], DISABLED_STYLE_HATCHED );
		}
		// The fields start with the settings (Coop.ini, command line, the last join).
		const COOP_SETTINGS &settings = GetSettings();
		SetField( FIELD_NAME, settings.sName );
		SetField( FIELD_RELAY, settings.sRelay );
		SetField( FIELD_ROOM, settings.sRoom );
		SetField( FIELD_ADDRESS, settings.usPort == 60013 ? settings.sAddress : settings.sAddress + ":" + std::to_string( settings.usPort ) );

		InitTextInputMode();
		SetTextInputCursor( CUROSR_IBEAM_WHITE );
		SetTextInputFont( (UINT16)FONT12ARIALFIXEDWIDTH );
		Set16BPPTextFieldColor( Get16BPPColor( FROMRGB( 0, 0, 0 ) ) );
		SetBevelColors( Get16BPPColor( FROMRGB( 136, 138, 135 ) ), Get16BPPColor( FROMRGB( 24, 61, 81 ) ) );
		SetTextInputRegularColors( FONT_WHITE, 2 );
		SetTextInputHilitedColors( 2, FONT_WHITE, FONT_WHITE );
		SetCursorColor( Get16BPPColor( FROMRGB( 255, 255, 255 ) ) );
		for ( UINT32 i = 0; i < NUM_FIELDS; i++ )
			AddTextInputField( FIELD_X, (INT16)( FIELD_Y + i * FIELD_SPACE ), FIELD_WIDTH, FIELD_HEIGHT, MSYS_PRIORITY_HIGH + 2,
				gzFields[i], gubFieldChars[i], INPUTTYPE_ASCII );
		SetActiveField( settings.sRelay.empty() ? FIELD_ADDRESS : FIELD_ROOM );

		gsNote.clear();
		gsShownState.clear();
		guiShownVersion = (UINT32)-1;
		gfShownActive = !IsActive();
		gfScreenExit = FALSE;
		gfScreenEntered = TRUE;
		Log( "co-op screen open" );
		return TRUE;
	}

	static void ExitScreen()
	{
		if ( !gfScreenEntered )
			return;

		DeleteVideoObjectFromIndex( guiBackground );
		for ( UINT32 i = 0; i < NUM_BUTTONS; i++ )
			RemoveButton( giButtons[i] );
		UnloadButtonImage( giBackImage );
		UnloadButtonImage( giButtonImage );
		KillAllTextInputModes();
		SetTextInputCursor( CURSOR_IBEAM );
		gfScreenEntered = FALSE;
	}

	static void ScreenInput()
	{
		InputAtom Event;

		while ( DequeueSpecificEvent( &Event, KEY_DOWN | KEY_UP | KEY_REPEAT ) )
		{
			if ( HandleTextInput( &Event ) || Event.usEvent != KEY_DOWN )
				continue;
			if ( Event.usParam == ESC )
				Back();
			else if ( Event.usParam == ENTER )
				Join();
		}
	}

	UINT32 ScreenInit()
	{
		return 1;
	}

	UINT32 ScreenHandle()
	{
		StartFrameBufferRender();

		if ( !gfScreenEntered && !EnterScreen() )
		{
			EndFrameBufferRender();
			return MAINMENU_SCREEN;
		}

		ScreenInput();

		// The host's game has arrived: the main menu loads it, as at start-up.
		if ( UiClientLoadPending() )
		{
			Log( "co-op screen: the host's game is here, to the main menu to load it" );
			gfScreenExit = TRUE;
		}

		BOOLEAN fActive = IsActive() ? TRUE : FALSE;
		if ( fActive != gfShownActive )
		{
			gfShownActive = fActive;
			for ( UINT32 i = 0; i < BTN_BACK; i++ )
			{
				if ( fActive )
					DisableButton( giButtons[i] );
				else
					EnableButton( giButtons[i] );
			}
			SpecifyButtonText( giButtons[ BTN_BACK ], fActive ? (STR16)L"Cancel" : (STR16)L"Back" );
		}

		std::vector<std::string>	lines;
		UINT32						uiVersion = 0;
		std::string					sState = StateLine();
		RecentLines( lines, uiVersion );
		if ( sState != gsShownState || uiVersion != guiShownVersion )
		{
			gsShownState = sState;
			guiShownVersion = uiVersion;
			RenderScreen();
			for ( UINT32 i = 0; i < NUM_BUTTONS; i++ )
				MarkAButtonDirty( giButtons[i] );
		}

		MarkButtonsDirty();
		RenderButtons();
		RenderAllTextFields();
		ExecuteBaseDirtyRectQueue();
		EndFrameBufferRender();

		if ( gfScreenExit )
		{
			ExitScreen();
			return MAINMENU_SCREEN;
		}
		return COOP_SCREEN;
	}

	UINT32 ScreenShutdown()
	{
		return 1;
	}
}
