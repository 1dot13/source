#include "CoopInternal.h"
#include "CoopLog.h"

// Engine state without a header (Laptop/laptop.cpp; Strategic/Map Screen Interface Bottom.cpp).
extern BOOLEAN	gfEnterLapTop;
extern BOOLEAN	fExitingLaptopFlag;
extern BOOLEAN	fLoadPendingFlag;

#include <windows.h>
#include <stdio.h>
#include <wchar.h>
#include <string>
#include <vector>

#include "types.h"
#include "laptop.h"
#include "Button System.h"
#include "vobject.h"
#include "himage.h"
#include "Cursors.h"
#include "Font Control.h"
#include "WordWrap.h"
#include "vsurface.h"
#include "video.h"
#include "Text.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Assignments.h"
#include "strategicmap.h"
#include "screenids.h"
#include "jascreens.h"
#include "Map Screen Interface Bottom.h"

// the laptop's Co-op site, a bookmark (COOP_BOOKMARK) in every game of this
// build. Co-op off: the connection it would use and "Open co-op". On: the connection (room code or port), the players,
// the joins that wait for the host (COOP_LET_EVERYONE_IN off), the mercs and who controls each, the latest co-op
// lines, and "Close co-op" (host) or "Leave" (client).
//
// Clicks only set an action; LobbyHandle runs it in the next frame and draws the page again (a region is never removed
// in its own callback). The page is drawn again whenever what it shows changes (a text signature, LobbyHandle).
//
// Give to: a click on a merc's player opens a small list of players; the host may give any merc, a client its own
// (ControlRequestGive; the host checks, ControlGive). The bookmark never enters a save (LobbyBookmarksForSave).

namespace coop
{
	enum LobbyAction
	{
		ACT_NONE = 0,
		ACT_OPEN_CLOSE,			// open (off), close (host), leave (client): asks first
		ACT_LET_EVERYONE_IN,	// host: the switch
		ACT_LET_IN,				// host: arg = peer
		ACT_REFUSE,				// host: arg = peer
		ACT_KICK,				// host: arg = player
		ACT_GIVE_MENU,			// arg = profile: the list of players
		ACT_GIVE_TO,			// arg = player (the list's merc)
		ACT_POPUP_CLOSE,
		ACT_PAGE_PREV,
		ACT_PAGE_NEXT,
	};

	#define LOBBY_MAX_LINKS		64
	#define LOBBY_ROW_HEIGHT	14
	#define LOBBY_MARGIN		10

	static MOUSE_REGION	gLinks[ LOBBY_MAX_LINKS ];
	static INT32		giLinks = 0;
	static std::string	gsLinkList;		// test aid: the links drawn (label, game position), logged when it changes
	static std::string	gsLinksLogged;
	static BOOLEAN		gfSiteWanted = FALSE;	// "/site": open the laptop on this site
	static BOOLEAN		gfInSite = FALSE;
	static INT32		giAction = ACT_NONE;
	static INT32		giActionArg = 0;
	static UINT8		gubPopupProfile = NO_PROFILE;	// the merc whose "Give to" list is open
	static INT32		giPopupX = 0, giPopupY = 0;
	static INT32		giPage = 0;
	static std::string	gsShown;						// the signature of what the page shows now
	static CHAR16		gzTitle[] = L"Co-op";
	static CHAR16		gzBookmark[] = L"Co-op";
	static CHAR16		gzBookmarkHelp[] = L"Co-op: open this game to other players, who controls which merc";

	static INT32 X0() { return LAPTOP_SCREEN_UL_X; }
	static INT32 Y0() { return LAPTOP_SCREEN_WEB_UL_Y; }
	static INT32 X1() { return LAPTOP_SCREEN_LR_X; }
	static INT32 Y1() { return LAPTOP_SCREEN_WEB_LR_Y; }

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine glue (Laptop/laptop.cpp)

	CHAR16 *LobbyBookmarkText( INT32 iBookmark, CHAR16 **pStrings )
	{
		return iBookmark == COOP_BOOKMARK ? gzBookmark : pStrings[ iBookmark ];
	}

	CHAR16 *LobbyBookmarkHelp()
	{
		return gzBookmarkHelp;
	}

	CHAR16 *LobbyTitle()
	{
		return gzTitle;
	}

	void LobbyBookmarksForSave( INT32 *pList, INT32 iCount )
	{
		INT32		iOut = 0;
		BOOLEAN		fLeftOut = FALSE;
		std::string	sList;

		for ( INT32 i = 0; i < iCount; i++ )
		{
			if ( pList[i] == COOP_BOOKMARK )
				fLeftOut = TRUE;
			else
				pList[ iOut++ ] = pList[i];
		}
		while ( iOut < iCount )
			pList[ iOut++ ] = -1;
		for ( INT32 i = 0; i < iCount && pList[i] != -1; i++ )
			sList += ( i ? " " : "" ) + std::to_string( pList[i] );
		if ( IsActive() )
			Log( "save: bookmarks %s (%s)", sList.c_str(), fLeftOut ? "the co-op bookmark left out" : "no co-op bookmark" );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Links

	static void LinkClicked( MOUSE_REGION *pRegion, INT32 iReason )
	{
		if ( !( iReason & MSYS_CALLBACK_REASON_LBUTTON_UP ) )
			return;
		giAction = MSYS_GetRegionUserData( pRegion, 0 );
		giActionArg = MSYS_GetRegionUserData( pRegion, 1 );
	}

	static void RemoveLinks()
	{
		for ( INT32 i = 0; i < giLinks; i++ )
			MSYS_RemoveRegion( &gLinks[i] );
		giLinks = 0;
		gsLinkList.clear();
	}

	// Test aid: each link's label and centre ("co-op site: link 'Let in' at 380,141"); tests click there.
	static void NoteLink( const std::string &sLabel, INT32 iX1, INT32 iY1, INT32 iX2, INT32 iY2 )
	{
		gsLinkList += "co-op site: link '" + sLabel + "' at " + std::to_string( ( iX1 + iX2 ) / 2 ) + "," +
			std::to_string( ( iY1 + iY2 ) / 2 ) + "\n";
	}

	static void LogLinks()
	{
		if ( gsLinkList == gsLinksLogged )
			return;
		gsLinksLogged = gsLinkList;
		size_t uiStart = 0, uiEnd;
		Log( "co-op site: drawn" );
		while ( ( uiEnd = gsLinkList.find( '\n', uiStart ) ) != std::string::npos )
		{
			Log( "%s", gsLinkList.substr( uiStart, uiEnd - uiStart ).c_str() );
			uiStart = uiEnd + 1;
		}
	}

	static void AddRegion( INT32 iX1, INT32 iY1, INT32 iX2, INT32 iY2, INT8 bPriority, INT32 iAction, INT32 iArg )
	{
		if ( giLinks >= LOBBY_MAX_LINKS )
		{
			Log( "co-op site: more than %d links, one dropped", LOBBY_MAX_LINKS );
			return;
		}
		MOUSE_REGION *pRegion = &gLinks[ giLinks++ ];
		MSYS_DefineRegion( pRegion, (UINT16)iX1, (UINT16)iY1, (UINT16)iX2, (UINT16)iY2, bPriority, CURSOR_WWW,
			MSYS_NO_CALLBACK, LinkClicked );
		MSYS_SetRegionUserData( pRegion, 0, iAction );
		MSYS_SetRegionUserData( pRegion, 1, iArg );
	}

	static std::wstring Wide( const std::string &sText )
	{
		return Utf8ToWide( sText );
	}

	static void Text( const std::wstring &sText, INT32 iX, INT32 iY, INT32 iFont, UINT8 ubColor )
	{
		DrawTextToScreen( sText.c_str(), (UINT16)iX, (UINT16)iY, 0, iFont, ubColor, FONT_MCOLOR_BLACK, FALSE, LEFT_JUSTIFIED );
	}

	// Cut to the width, with "..." if cut.
	static std::wstring Fit( std::wstring sText, INT32 iWidth, INT32 iFont )
	{
		if ( StringPixLength( sText.c_str(), iFont ) <= iWidth )
			return sText;
		while ( !sText.empty() && StringPixLength( ( sText + L"..." ).c_str(), iFont ) > iWidth )
			sText.erase( sText.size() - 1 );
		return sText + L"...";
	}

	// A link: "[text]" in blue; returns its width.
	static INT32 Link( const std::string &sText, INT32 iX, INT32 iY, INT32 iAction, INT32 iArg, const std::string &sLogLabel = "" )
	{
		std::wstring sWide = Wide( "[" + sText + "]" );
		INT32 iWidth = StringPixLength( sWide.c_str(), FONT10ARIAL );

		Text( sWide, iX, iY, FONT10ARIAL, FONT_DKBLUE );
		AddRegion( iX, iY - 1, iX + iWidth, iY + 11, MSYS_PRIORITY_HIGH, iAction, iArg );
		NoteLink( sLogLabel.empty() ? sText : sLogLabel, iX, iY - 1, iX + iWidth, iY + 11 );
		return iWidth;
	}

	static void Heading( const std::string &sText, INT32 &iY )
	{
		iY += 6;
		Text( Wide( sText ), X0() + LOBBY_MARGIN, iY, FONT12ARIAL, FONT_BLACK );
		iY += 15;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// What the page shows

	struct LOBBY_MERC
	{
		UINT8			ubProfile;
		std::wstring	sName;
		std::wstring	sSector;
		std::wstring	sAssignment;
		UINT8			ubOwner;
	};

	static std::vector<LOBBY_MERC> Mercs()
	{
		std::vector<LOBBY_MERC> mercs;

		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[ i ];
			if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->ubProfile == NO_PROFILE )
				continue;
			LOBBY_MERC merc;
			CHAR16 zSector[ 64 ] = L"";
			merc.ubProfile = pSoldier->ubProfile;
			merc.sName = gMercProfiles[ pSoldier->ubProfile ].zNickname;
			if ( pSoldier->sSectorX >= 1 && pSoldier->sSectorX <= 16 && pSoldier->sSectorY >= 1 && pSoldier->sSectorY <= 16 )
			{
				GetShortSectorString( pSoldier->sSectorX, pSoldier->sSectorY, zSector );
				merc.sSector = zSector;
				if ( pSoldier->bSectorZ > 0 )
					merc.sSector += L"-" + std::to_wstring( pSoldier->bSectorZ );
			}
			if ( pSoldier->bAssignment >= 0 && pSoldier->bAssignment < NUM_ASSIGNMENTS )
				merc.sAssignment = pAssignmentStrings[ pSoldier->bAssignment ];
			merc.ubOwner = ControlOwnerOfProfile( pSoldier->ubProfile );
			mercs.push_back( merc );
		}
		return mercs;
	}

	static UINT32 MercCount( const std::vector<LOBBY_MERC> &mercs, UINT8 ubPlayer )
	{
		UINT32 uiCount = 0;
		for ( size_t i = 0; i < mercs.size(); i++ )
			uiCount += mercs[i].ubOwner == ubPlayer;
		return uiCount;
	}

	// May this player give that merc away? The host any merc, a client its own.
	static BOOLEAN MayGive( const LOBBY_MERC &merc )
	{
		if ( IsHost() )
			return TRUE;
		return IsClient() && SessionIsConnected() && merc.ubOwner == LocalPlayerID();
	}

	static BOOLEAN On()
	{
		return IsHost() || IsClient();
	}

	// Everything the page shows, as text: a change draws the page again.
	static std::string Signature()
	{
		std::string sSig = IsHost() ? "H" : IsClient() ? "C" : "O";

		sSig += "|" + UiRoomText();
		sSig += GetSettings().fLetEveryoneIn ? "|L1" : "|L0";
		if ( On() )
		{
			std::vector<UINT8> ids = PlayerIDs();
			for ( size_t i = 0; i < ids.size(); i++ )
				sSig += "|p" + std::to_string( ids[i] ) + PlayerName( ids[i] );
			std::vector<std::pair<UINT32, std::string> > waiting = SessionWaitingJoins();
			for ( size_t i = 0; i < waiting.size(); i++ )
				sSig += "|w" + std::to_string( waiting[i].first ) + waiting[i].second;
			std::vector<LOBBY_MERC> mercs = Mercs();
			for ( size_t i = 0; i < mercs.size(); i++ )
				sSig += "|m" + std::to_string( mercs[i].ubProfile ) + ":" + std::to_string( mercs[i].ubOwner ) + WideToUtf8( mercs[i].sSector.c_str() ) +
					WideToUtf8( mercs[i].sAssignment.c_str() );
		}
		std::vector<std::string> lines;
		UINT32 uiVersion = 0;
		RecentLines( lines, uiVersion );
		sSig += "|v" + std::to_string( uiVersion ) + "|g" + std::to_string( giPage ) + "|u" + std::to_string( gubPopupProfile );
		return sSig;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Drawing

	static void DrawPlayers( INT32 &iY, const std::vector<LOBBY_MERC> &mercs )
	{
		INT32 iX = X0() + LOBBY_MARGIN;
		std::vector<UINT8> ids = PlayerIDs();

		Heading( "Players", iY );
		for ( size_t i = 0; i < ids.size(); i++ )
		{
			UINT8 ubPlayer = ids[i];
			std::string sRole = ubPlayer == 0 ? "host" : "";
			if ( ubPlayer == LocalPlayerID() )
				sRole += sRole.empty() ? "you" : ", you";
			UINT32 uiCount = MercCount( mercs, ubPlayer );
			Text( Fit( Wide( PlayerName( ubPlayer ) ), 150, FONT10ARIAL ), iX, iY, FONT10ARIAL, FONT_BLACK );
			Text( Wide( sRole ), iX + 160, iY, FONT10ARIAL, FONT_GRAY7 );
			Text( Wide( std::to_string( uiCount ) + ( uiCount == 1 ? " merc" : " mercs" ) ), iX + 240, iY, FONT10ARIAL, FONT_BLACK );
			if ( IsHost() && ubPlayer != 0 )
				Link( "Remove", iX + 320, iY, ACT_KICK, ubPlayer );
			iY += LOBBY_ROW_HEIGHT;
		}

		if ( !IsHost() )
			return;
		std::vector<std::pair<UINT32, std::string> > waiting = SessionWaitingJoins();
		for ( size_t i = 0; i < waiting.size(); i++ )
		{
			std::string sName = waiting[i].second.empty() ? "A player" : waiting[i].second;
			Text( Fit( Wide( sName + " wants to join" ), 230, FONT10ARIAL ), iX, iY, FONT10ARIAL, FONT_DKRED );
			INT32 iLinkX = iX + 240;
			iLinkX += Link( "Let in", iLinkX, iY, ACT_LET_IN, (INT32)waiting[i].first ) + 8;
			Link( "Refuse", iLinkX, iY, ACT_REFUSE, (INT32)waiting[i].first );
			iY += LOBBY_ROW_HEIGHT;
		}
		iY += 2;
		std::string sSwitch = GetSettings().fLetEveryoneIn ? "Let everyone in: yes" : "Let everyone in: no, I let each player in";
		Link( sSwitch, iX, iY, ACT_LET_EVERYONE_IN, 0 );
		iY += LOBBY_ROW_HEIGHT;
	}

	static void DrawMercs( INT32 &iY, INT32 iBottom, const std::vector<LOBBY_MERC> &mercs )
	{
		INT32 iX = X0() + LOBBY_MARGIN;

		Heading( "Mercs", iY );
		if ( mercs.empty() )
		{
			Text( L"No mercs on the team yet.", iX, iY, FONT10ARIAL, FONT_GRAY7 );
			iY += LOBBY_ROW_HEIGHT;
			return;
		}
		Text( L"Name", iX, iY, FONT10ARIAL, FONT_GRAY7 );
		Text( L"Sector", iX + 100, iY, FONT10ARIAL, FONT_GRAY7 );
		Text( L"Assignment", iX + 160, iY, FONT10ARIAL, FONT_GRAY7 );
		Text( L"Player", iX + 320, iY, FONT10ARIAL, FONT_GRAY7 );
		iY += LOBBY_ROW_HEIGHT;

		INT32 iPerPage = max( 1, ( iBottom - iY - LOBBY_ROW_HEIGHT ) / LOBBY_ROW_HEIGHT );
		INT32 iPages = ( (INT32)mercs.size() + iPerPage - 1 ) / iPerPage;
		if ( giPage >= iPages )
			giPage = iPages - 1;
		if ( giPage < 0 )
			giPage = 0;

		for ( INT32 i = giPage * iPerPage; i < (INT32)mercs.size() && i < ( giPage + 1 ) * iPerPage; i++ )
		{
			const LOBBY_MERC &merc = mercs[i];
			Text( Fit( merc.sName, 95, FONT10ARIAL ), iX, iY, FONT10ARIAL, FONT_BLACK );
			Text( Fit( merc.sSector, 55, FONT10ARIAL ), iX + 100, iY, FONT10ARIAL, FONT_BLACK );
			Text( Fit( merc.sAssignment, 155, FONT10ARIAL ), iX + 160, iY, FONT10ARIAL, FONT_BLACK );
			std::string sOwner = PlayerName( merc.ubOwner );
			if ( MayGive( merc ) )
			{
				INT32 iWidth = Link( sOwner + " v", iX + 320, iY, ACT_GIVE_MENU, merc.ubProfile, "give " + WideToUtf8( merc.sName.c_str() ) );
				if ( gubPopupProfile == merc.ubProfile )
				{
					giPopupX = iX + 320 + iWidth + 4;
					giPopupY = iY;
				}
			}
			else
				Text( Fit( Wide( sOwner ), 150, FONT10ARIAL ), iX + 320, iY, FONT10ARIAL, FONT_BLACK );
			iY += LOBBY_ROW_HEIGHT;
		}
		if ( iPages > 1 )
		{
			INT32 iLinkX = iX;
			Text( Wide( "Page " + std::to_string( giPage + 1 ) + " of " + std::to_string( iPages ) ), iLinkX, iY, FONT10ARIAL, FONT_GRAY7 );
			iLinkX += 70;
			if ( giPage > 0 )
				iLinkX += Link( "Back", iLinkX, iY, ACT_PAGE_PREV, 0 ) + 8;
			if ( giPage < iPages - 1 )
				Link( "Next", iLinkX, iY, ACT_PAGE_NEXT, 0 );
			iY += LOBBY_ROW_HEIGHT;
		}
	}

	// The "Give to" list: the players but the merc's own, over the page.
	static void DrawPopup( const std::vector<LOBBY_MERC> &mercs )
	{
		const LOBBY_MERC *pMerc = NULL;

		for ( size_t i = 0; i < mercs.size(); i++ )
			if ( mercs[i].ubProfile == gubPopupProfile )
				pMerc = &mercs[i];
		if ( pMerc == NULL || !MayGive( *pMerc ) || giPopupX == 0 )
		{
			gubPopupProfile = NO_PROFILE;
			return;
		}

		std::vector<UINT8> ids = PlayerIDs();
		std::vector<UINT8> targets;
		for ( size_t i = 0; i < ids.size(); i++ )
			if ( ids[i] != pMerc->ubOwner )
				targets.push_back( ids[i] );

		INT32 iWidth = 130;
		INT32 iHeight = 16 + (INT32)max( (size_t)1, targets.size() ) * LOBBY_ROW_HEIGHT + 4;
		INT32 iX = min( giPopupX, X1() - iWidth - 2 );
		INT32 iY = min( giPopupY, Y1() - iHeight - 2 );

		// A click anywhere else closes the list.
		AddRegion( X0(), Y0(), X1(), Y1(), MSYS_PRIORITY_HIGHEST - 1, ACT_POPUP_CLOSE, 0 );

		ColorFillVideoSurfaceArea( FRAME_BUFFER, iX, iY, iX + iWidth, iY + iHeight, Get16BPPColor( FROMRGB( 80, 80, 80 ) ) );
		ColorFillVideoSurfaceArea( FRAME_BUFFER, iX + 1, iY + 1, iX + iWidth - 1, iY + iHeight - 1, Get16BPPColor( FROMRGB( 250, 250, 240 ) ) );
		Text( Fit( L"Give " + pMerc->sName + L" to:", iWidth - 8, FONT10ARIAL ), iX + 4, iY + 3, FONT10ARIAL, FONT_GRAY7 );
		INT32 iRowY = iY + 17;
		if ( targets.empty() )
			Text( L"No other player.", iX + 4, iRowY, FONT10ARIAL, FONT_GRAY7 );
		for ( size_t i = 0; i < targets.size(); i++ )
		{
			std::wstring sName = Fit( Wide( PlayerName( targets[i] ) + ( targets[i] == LocalPlayerID() ? " (you)" : "" ) ), iWidth - 8, FONT10ARIAL );
			Text( sName, iX + 4, iRowY, FONT10ARIAL, FONT_DKBLUE );
			AddRegion( iX + 1, iRowY - 1, iX + iWidth - 1, iRowY + LOBBY_ROW_HEIGHT - 2, MSYS_PRIORITY_HIGHEST, ACT_GIVE_TO, targets[i] );
			NoteLink( "give to " + PlayerName( targets[i] ), iX + 1, iRowY - 1, iX + iWidth - 1, iRowY + LOBBY_ROW_HEIGHT - 2 );
			iRowY += LOBBY_ROW_HEIGHT;
		}
	}

	void LobbyRender()
	{
		if ( !gfInSite )
			return;
		RemoveLinks();
		gsShown = Signature();
		giPopupX = giPopupY = 0;

		ColorFillVideoSurfaceArea( FRAME_BUFFER, X0(), Y0(), X1(), Y1(), Get16BPPColor( FROMRGB( 232, 232, 222 ) ) );
		INT32 iX = X0() + LOBBY_MARGIN;
		INT32 iY = Y0() + 8;
		Text( L"Co-op", iX, iY, FONT16ARIAL, FONT_BLACK );
		iY += 24;

		// The connection, and the button to open, close or leave.
		std::wstring sRoom = Wide( UiRoomText() );
		iY += DisplayWrappedString( (UINT16)iX, (UINT16)iY, (UINT16)( X1() - X0() - 2 * LOBBY_MARGIN ), 2, FONT10ARIAL, FONT_BLACK,
			&sRoom[0], FONT_MCOLOR_BLACK, FALSE, LEFT_JUSTIFIED );
		iY += 4;
		Link( IsHost() ? "Close co-op, go on alone" : IsClient() ? "Leave the game" : "Open co-op", iX, iY, ACT_OPEN_CLOSE, 0 );
		iY += LOBBY_ROW_HEIGHT;

		// The latest co-op lines, at the bottom.
		std::vector<std::string> lines;
		UINT32 uiVersion = 0;
		RecentLines( lines, uiVersion );
		const size_t uiShown = 3;
		INT32 iBottom = Y1() - 6 - (INT32)uiShown * 12;
		if ( !lines.empty() )
		{
			INT32 iLineY = iBottom + 2;
			for ( size_t i = lines.size() > uiShown ? lines.size() - uiShown : 0; i < lines.size(); i++ )
			{
				Text( Fit( Wide( lines[i] ), X1() - X0() - 2 * LOBBY_MARGIN, FONT10ARIAL ), iX, iLineY, FONT10ARIAL, FONT_GRAY7 );
				iLineY += 12;
			}
		}

		if ( On() )
		{
			std::vector<LOBBY_MERC> mercs = Mercs();
			DrawPlayers( iY, mercs );
			DrawMercs( iY, iBottom, mercs );
			if ( gubPopupProfile != NO_PROFILE )
				DrawPopup( mercs );
		}
		else
		{
			gubPopupProfile = NO_PROFILE;
			iY += 8;
			std::wstring sHelp = L"Open co-op lets other players join this game. On this site you then see who is in, let players in, "
				L"and give each player mercs to control.";
			DisplayWrappedString( (UINT16)iX, (UINT16)iY, (UINT16)( X1() - X0() - 2 * LOBBY_MARGIN ), 2, FONT10ARIAL, FONT_GRAY7,
				&sHelp[0], FONT_MCOLOR_BLACK, FALSE, LEFT_JUSTIFIED );
		}

		MarkButtonsDirty();
		RenderWWWProgramTitleBar();
		InvalidateRegion( X0(), Y0(), X1(), Y1() );
		LogLinks();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The site's life

	void LobbyEnter()
	{
		gfInSite = TRUE;
		gsLinksLogged.clear();
		giAction = ACT_NONE;
		gubPopupProfile = NO_PROFILE;
		giPage = 0;
		gsShown.clear();
		Log( "co-op site: entered (%s)", IsHost() ? "host" : IsClient() ? "client" : "co-op off" );
		// The site's small font is hard to read at 800x600: the room code also in the message lines.
		if ( IsHost() && RelayIsUsed() && RelayGetState() == RELAY_READY )
			ShowStatus( "Room code: %s (relay %s)", RelayRoomCode().c_str(), GetSettings().sRelay.c_str() );
		LobbyRender();
	}

	void LobbyExit()
	{
		RemoveLinks();
		gfInSite = FALSE;
		gubPopupProfile = NO_PROFILE;
		giAction = ACT_NONE;
	}

	static void RunAction( INT32 iAction, INT32 iArg )
	{
		switch ( iAction )
		{
			case ACT_OPEN_CLOSE:
				Log( "co-op site: open/close/leave clicked" );
				UiAskOpenOrClose();
				break;

			case ACT_LET_EVERYONE_IN:
				if ( IsHost() )
				{
					EditSettings().fLetEveryoneIn = !GetSettings().fLetEveryoneIn;
					SaveUserSettings();
					Log( "co-op site: let everyone in %s", GetSettings().fLetEveryoneIn ? "on" : "off" );
					ShowStatus( GetSettings().fLetEveryoneIn ? "Players with the room code join at once." :
						"You let each player in on this site." );
				}
				break;

			case ACT_LET_IN:
			case ACT_REFUSE:
				SessionLetIn( (UINT32)iArg, iAction == ACT_LET_IN );
				break;

			case ACT_KICK:
				SessionKick( (UINT8)iArg );
				break;

			case ACT_GIVE_MENU:
				gubPopupProfile = gubPopupProfile == (UINT8)iArg ? NO_PROFILE : (UINT8)iArg;
				break;

			case ACT_GIVE_TO:
				if ( gubPopupProfile != NO_PROFILE )
				{
					Log( "co-op site: give profile %u to player %d", gubPopupProfile, iArg );
					ControlRequestGive( gubPopupProfile, (UINT8)iArg );
				}
				gubPopupProfile = NO_PROFILE;
				break;

			case ACT_POPUP_CLOSE:
				gubPopupProfile = NO_PROFILE;
				break;

			case ACT_PAGE_PREV:
				giPage--;
				break;

			case ACT_PAGE_NEXT:
				giPage++;
				break;
		}
	}

	void LobbyHandle()
	{
		if ( !gfInSite )
			return;
		if ( giAction != ACT_NONE )
		{
			INT32 iAction = giAction;
			giAction = ACT_NONE;
			RunAction( iAction, giActionArg );
		}
		if ( Signature() != gsShown )
			LobbyRender();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids

	// Every frame (UiUpdate): "/site" opens the laptop from the map screen, then this site, once the laptop runs.
	void LobbyFrame()
	{
		if ( !gfSiteWanted )
			return;
		if ( guiCurrentScreen == GAME_SCREEN )
		{
			gfSiteWanted = FALSE;
			ShowStatus( "/site: only from the map screen or the laptop." );
			return;
		}
		if ( guiCurrentScreen == MAP_SCREEN )
		{
			if ( gbExitingMapScreenToWhere != MAP_EXIT_TO_LAPTOP )
				RequestTriggerExitFromMapscreen( MAP_EXIT_TO_LAPTOP );
			return;
		}
		if ( guiCurrentScreen != LAPTOP_SCREEN || gfEnterLapTop || fExitingLaptopFlag || fLoadPendingFlag )
			return;
		gfSiteWanted = FALSE;
		if ( guiCurrentLaptopMode != LAPTOP_MODE_COOP )
			GoToWebPage( COOP_BOOKMARK );
		Log( "/site: the laptop goes to the co-op site" );
	}

	// "/site" (both; from the map screen or the laptop). "/askgive <merc> <player id>" (client): the site's give, also
	// for a merc that is not its own (the host refuses it: the host's check).
	BOOLEAN LobbyChatCommand( const std::string &sText )
	{
		if ( sText == "/site" )
		{
			// Typed in the chat box (its own screen): the frame work waits for the map screen or the laptop.
			gfSiteWanted = TRUE;
			Log( "/site: wanted on screen %u", guiCurrentScreen );
			return TRUE;
		}
		if ( sText.compare( 0, 9, "/askgive " ) == 0 )
		{
			char	zMerc[ 64 ] = "";
			int		iPlayer = -1;
			if ( sscanf( sText.c_str() + 9, "%63s %d", zMerc, &iPlayer ) != 2 || iPlayer < 0 || iPlayer > 254 )
			{
				ShowStatus( "Usage: /askgive <merc> <player id>" );
				return TRUE;
			}
			std::vector<LOBBY_MERC> mercs = Mercs();
			for ( size_t i = 0; i < mercs.size(); i++ )
			{
				if ( _stricmp( WideToUtf8( mercs[i].sName.c_str() ).c_str(), zMerc ) == 0 )
				{
					Log( "/askgive: %s (profile %u) to player %d", zMerc, mercs[i].ubProfile, iPlayer );
					ControlRequestGive( mercs[i].ubProfile, (UINT8)iPlayer );
					return TRUE;
				}
			}
			ShowStatus( "/askgive: no merc %s on the team.", zMerc );
			return TRUE;
		}
		return FALSE;
	}
}
