#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <deque>
#include <string>

#include "types.h"
#include "Fade Screen.h"
#include "gameloop.h"
#include "jascreens.h"
#include "Map Information.h"
#include "MessageBoxScreen.h"
#include "Overhead.h"
#include "Interface Items.h"
#include "Soldier Control.h"
#include "Items.h"
#include "worldman.h"
#include "Soldier Profile.h"
#include <stdio.h>
#include "ai.h"
#include "Campaign Types.h"
#include "strategicmap.h"
#include "screenids.h"
#include "Tactical Placement GUI.h"
#include "worlddef.h"

// Co-op does not pause: message boxes and the chat
// box over tactical.
//
// The engine: both boxes are screens of their own (gameloop.cpp forces MSG_BOX_SCREEN / MP_CHAT_SCREEN while they are
// open), so MainGameScreenHandle and its ExecuteOverhead do not run: on the host everyone waits, a client's view
// freezes. Their pause calls are #if 0 upstream.
//
// Co-op: each frame the box screen first runs MainGameScreenHandle with UnderBox() TRUE: the world, the dialogue and
// the picture as usual; local input (HandleTacticalUI), the help screen, boxes it would open itself, a meanwhile scene,
// fades, leaving tactical and the map screen entry are skipped (their flags stay set: they run after the close). Then
// the box draws on top. Not under a box: the map screen, tactical placement, fades, auto bandage, a modal tactical,
// the first frame of tactical.
//
// One box at a time per player: the engine drops a DoMessageBox while one is open
// (gMsgBox.BackRegion). In co-op a box asked for while a box or the chat box is open (or others wait) waits in order
// (BoxMustWait, its arguments and button texts copied) and opens once that screen is free (BoxUpdate).

extern BOOLEAN	fFirstTimeInGameScreen;		// Interface.cpp
extern BOOLEAN	gfStartedFadingOut;			// Fade Screen.cpp
extern BOOLEAN	fInMapMode;					// mapscreen.cpp
extern BOOLEAN	gfTacticalIsModal;			// gamescreen.cpp
extern BOOLEAN	gfInMsgBox;					// MessageBoxScreen.cpp
extern BOOLEAN	gfInChatBox;				// MPChatScreen.cpp
extern CHAR16	gzUserDefinedButton1[ 128 ];	// MessageBoxScreen.cpp
extern CHAR16	gzUserDefinedButton2[ 128 ];

// The audited callbacks and the globals they read.
void	AttackRequesterCallback( UINT8 );			// Handle UI.cpp
void	SurgeryRequesterCallback( UINT8 );
extern SOLDIERTYPE	*gpRequesterMerc;
extern SOLDIERTYPE	*gpRequesterTargetMerc;
extern INT32		gsRequesterGridNo;
void	MergeMessageBoxCallBack( UINT8 );			// Interface Panels.cpp
void	AbandonBoxingCallback( UINT8 );
extern SOLDIERTYPE	*gpSMCurrentMerc;
extern UINT8		gubHandPos;
extern UINT16		gusOldItemIndex;
extern UINT16		gusNewItemIndex;
extern BOOLEAN		gfDeductPoints;
void	AbandonBoxingDueToSurrenderCallback( UINT8 );	// Soldier Control.cpp
void	BeginAutoBandageCallBack( UINT8 );			// Auto Bandage.cpp
void	BombMessageBoxCallBack( UINT8 );			// Handle Items.cpp
void	CorpseMessageBoxCallBack( UINT8 );
void	TacticalFunctionSelectionMessageBoxCallBack( UINT8 );
void	SwitchMessageBoxCallBack( UINT8 );
void	RemoveBlueFlagDialogueCallBack( UINT8 );
extern SOLDIERTYPE	*gpTempSoldier;
extern INT32		gsTempGridNo;
extern INT8			bTempFrequency;
extern INT32		gsBoobyTrapGridNo;
extern INT8			gbBoobyTrapLevel;
void	BombInventoryMessageBoxCallBack( UINT8 );	// Interface Items.cpp
void	BombInventoryDisArmMessageBoxCallBack( UINT8 );
void	ConfirmTransformationMessageBoxCallBack( UINT8 );
void	PermanantAttachmentMessageBoxCallBack( UINT8 );
extern SOLDIERTYPE	*gpItemDescSoldier;
extern OBJECTTYPE	*gpItemDescObject;
void	EndBattleWithUnconsciousGuysCallback( UINT8 );	// Overhead.cpp
void	PrisonerMessageBoxCallBack( UINT8 );
void	PrisonerSurrenderMessageBoxCallBack( UINT8 );
void	TurnCoatAttemptMessageBoxCallBack( UINT8 );
extern SoldierID	prisonerdialoguetargetID;
extern INT16		gsNumPrisoner[ PRISONER_MAX ];
void	SurrenderMessageBoxCallBack( UINT8 );		// Civ Quotes.cpp
SOLDIERTYPE *&CoopCivQuoteCiv();
void	WarpToSurfaceCallback( UINT8 );				// Strategic Exit GUI.cpp

namespace coop
{
	static BOOLEAN	gfUnderBox = FALSE;
	static UINT32	guiUnderBoxFrames = 0;		// frames run under the open box (logged at the close)
	static UINT32	guiUnderBoxTac = 0;
	static UINT32	guiUnderBoxReal = 0;
	static UINT32	guiUnderBoxScreen = 0;		// the box screen that ran them

	struct WAITING_BOX
	{
		UINT8			ubStyle;
		std::wstring	sText;
		UINT32			uiExitScreen;
		UINT32			uiFlags;
		MSGBOX_CALLBACK	pCallback;
		BOOLEAN			fRect;
		SGPRect			rect;
		UINT8			ubDefault;
		std::wstring	button1, button2;
		std::wstring	buttons[ NUM_CUSTOM_BUTTONS ];
		UINT32			uiAsked;
		BOOLEAN			fWorld;			// a world box: it opens as one
	};

	static std::deque<WAITING_BOX>	gWaiting;
	static BOOLEAN					gfOpeningWaiting = FALSE;
	static CHAR16					gzWaitingText[ 1024 ];

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Box kinds: the audited callbacks. Capture at DoMessageBox; Restore at the answer: "" (the state still holds, the
	// engine's globals set back as they were) or why the answer is dropped.

	enum
	{
		BK_ATTACK, BK_SURGERY, BK_MERGE, BK_ABANDON_BOXING, BK_BOXING_SURRENDER, BK_AUTO_BANDAGE, BK_BOMB, BK_CORPSE,
		BK_SWITCH, BK_BLUE_FLAG, BK_BOMB_INV, BK_BOMB_INV_DISARM, BK_TRANSFORM, BK_ATTACHMENT, BK_END_BATTLE, BK_PRISONERS,
		BK_PRISONER_SURRENDER, BK_TURNCOAT, BK_CIV_SURRENDER, BK_WARP, BK_FUNCTIONS, BK_COUNT
	};

	struct KIND
	{
		MSGBOX_CALLBACK	pCallback;
		const char		*pName;
	};

	static const KIND gKinds[ BK_COUNT ] =
	{
		{ AttackRequesterCallback, "attack own merc" },
		{ SurgeryRequesterCallback, "surgery" },
		{ MergeMessageBoxCallBack, "merge" },
		{ AbandonBoxingCallback, "abandon the fight" },
		{ AbandonBoxingDueToSurrenderCallback, "boxer surrenders" },
		{ BeginAutoBandageCallBack, "auto bandage" },
		{ BombMessageBoxCallBack, "bomb" },
		{ CorpseMessageBoxCallBack, "corpse" },
		{ SwitchMessageBoxCallBack, "remote switch" },
		{ RemoveBlueFlagDialogueCallBack, "remove blue flag" },
		{ BombInventoryMessageBoxCallBack, "arm in inventory" },
		{ BombInventoryDisArmMessageBoxCallBack, "disarm in inventory" },
		{ ConfirmTransformationMessageBoxCallBack, "transformation" },
		{ PermanantAttachmentMessageBoxCallBack, "permanent attachment" },
		{ EndBattleWithUnconsciousGuysCallback, "battle lost" },
		{ PrisonerMessageBoxCallBack, "prisoners" },
		{ PrisonerSurrenderMessageBoxCallBack, "demand surrender" },
		{ TurnCoatAttemptMessageBoxCallBack, "turncoat" },
		{ SurrenderMessageBoxCallBack, "enemy offers surrender" },
		{ WarpToSurfaceCallback, "warp to surface" },
		{ TacticalFunctionSelectionMessageBoxCallBack, "functions" },
	};

	INT32 BoxKindOf( MSGBOX_CALLBACK pCallback )
	{
		if ( pCallback == NULL )
			return -1;
		for ( INT32 i = 0; i < BK_COUNT; i++ )
			if ( gKinds[ i ].pCallback == pCallback )
				return i;
		return -1;
	}

	const char *BoxKindName( INT32 iKind )
	{
		return iKind >= 0 && iKind < BK_COUNT ? gKinds[ iKind ].pName : "?";
	}

	MSGBOX_CALLBACK BoxKindCallback( INT32 iKind )
	{
		return iKind >= 0 && iKind < BK_COUNT ? gKinds[ iKind ].pCallback : NULL;
	}

	BOOLEAN BoxKindLocalOnly( INT32 iKind )
	{
		return iKind == BK_PRISONERS || iKind == BK_TURNCOAT;		// their dropdowns are filled before the box opens
	}

	static BOX_REF Ref( SOLDIERTYPE *p )
	{
		BOX_REF r;
		r.usID = p != NULL ? (UINT16)p->ubID : (UINT16)NOBODY;
		r.uiUnique = p != NULL ? p->uiUniqueSoldierIdValue : 0;
		r.sGridNo = p != NULL ? p->sGridNo : NOWHERE;
		r.bLevel = p != NULL ? p->pathing.bLevel : 0;
		r.ubDirection = p != NULL ? p->ubDirection : 0;
		return r;
	}

	static SOLDIERTYPE *Find( const BOX_REF &r )
	{
		if ( r.usID == (UINT16)NOBODY )
			return NULL;
		SOLDIERTYPE *p = WorldSoldier( r.usID, r.uiUnique );
		return p != NULL && p->bActive && p->bInSector ? p : NULL;
	}

	static std::string Name( SOLDIERTYPE *p )
	{
		return p != NULL ? WideToUtf8( p->GetName() ) : std::string( "?" );
	}

	// The merc is here and up; fSameTile: on the tile it stood on at the open.
	static std::string MercOK( const BOX_REF &r, SOLDIERTYPE *&p, BOOLEAN fSameTile )
	{
		p = Find( r );
		if ( p == NULL )
			return "the merc is not here";
		if ( p->stats.bLife < OKLIFE )
			return Name( p ) + " is down";
		if ( fSameTile && ( p->sGridNo != r.sGridNo || p->pathing.bLevel != r.bLevel ) )
			return Name( p ) + " moved";
		return "";
	}

	static std::string TurnOK()
	{
		if ( ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT ) &&
			gTacticalStatus.ubCurrentTeam != OUR_TEAM )
			return "it is not our turn";
		return "";
	}

	static BOOLEAN SameSector( const BOX_STATE &s )
	{
		return s.sX == gWorldSectorX && s.sY == gWorldSectorY && s.bZ == gbWorldSectorZ;
	}

	static BOOLEAN AnyMercUp()
	{
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *p = MercPtrs[ i ];
			if ( p != NULL && p->bActive && p->bInSector && !( p->flags.uiStatusFlags & SOLDIER_VEHICLE ) && p->stats.bLife >= OKLIFE )
				return TRUE;
		}
		return FALSE;
	}

	static BOOLEAN ItemDescIsOpenOn( const BOX_STATE &s )
	{
		SOLDIERTYPE *p = Find( s.merc );
		return p != NULL && gpItemDescSoldier == p && gpItemDescObject != NULL && (const void *)gpItemDescObject == s.pA &&
			gpItemDescObject->exists() && gpItemDescObject->usItem == s.usItem;
	}

	void BoxKindCapture( INT32 iKind, BOX_STATE &s )
	{
		s.merc = Ref( NULL );
		s.other = Ref( NULL );
		s.sGridNo = NOWHERE;
		s.bLevel = 0;
		s.iA = s.iB = s.iC = s.iD = 0;
		s.usItem = s.usItem2 = NOTHING;
		s.pA = s.pB = NULL;
		s.sX = gWorldSectorX;
		s.sY = gWorldSectorY;
		s.bZ = gbWorldSectorZ;
		s.bBoxing = gTacticalStatus.bBoxingState;
		s.nums.clear();
		switch ( iKind )
		{
			case BK_ATTACK:
			case BK_SURGERY:
				s.merc = Ref( gpRequesterMerc );
				s.other = Ref( gpRequesterTargetMerc );
				s.sGridNo = gsRequesterGridNo;
				break;
			case BK_MERGE:
				s.merc = Ref( gpSMCurrentMerc );
				s.iA = gubHandPos;
				s.iB = gusOldItemIndex;
				s.iC = gusNewItemIndex;
				s.iD = gfDeductPoints;
				s.usItem = gpSMCurrentMerc != NULL && gubHandPos < gpSMCurrentMerc->inv.size() ? gpSMCurrentMerc->inv[ gubHandPos ].usItem : NOTHING;
				s.pB = gpItemPointer;
				s.usItem2 = gpItemPointer != NULL ? gpItemPointer->usItem : NOTHING;
				break;
			case BK_BOMB:
			case BK_CORPSE:
			case BK_SWITCH:
				s.merc = Ref( gpTempSoldier );
				s.sGridNo = gsTempGridNo;
				s.iA = bTempFrequency;
				s.usItem = gpTempSoldier != NULL ? gpTempSoldier->inv[ HANDPOS ].usItem : NOTHING;
				break;
			case BK_FUNCTIONS:
				s.merc = Ref( gpTempSoldier );
				break;
			case BK_BLUE_FLAG:
				s.sGridNo = gsBoobyTrapGridNo;
				s.bLevel = gbBoobyTrapLevel;
				break;
			case BK_BOMB_INV:
			case BK_BOMB_INV_DISARM:
			case BK_TRANSFORM:
			case BK_ATTACHMENT:
				s.merc = Ref( gpItemDescSoldier );
				s.pA = gpItemDescObject;
				s.usItem = gpItemDescObject != NULL ? gpItemDescObject->usItem : NOTHING;
				s.pB = gpItemPointer;
				break;
			case BK_PRISONERS:
				s.nums.assign( gsNumPrisoner, gsNumPrisoner + PRISONER_MAX );
				break;
			case BK_PRISONER_SURRENDER:
			case BK_TURNCOAT:
				s.merc = Ref( gusSelectedSoldier != NOBODY ? (SOLDIERTYPE *)gusSelectedSoldier : NULL );
				s.other = Ref( prisonerdialoguetargetID != NOBODY ? (SOLDIERTYPE *)prisonerdialoguetargetID : NULL );
				break;
			case BK_CIV_SURRENDER:
				s.other = Ref( CoopCivQuoteCiv() );
				break;
			default:
				break;
		}
	}

	SOLDIERTYPE *BoxKindMerc( INT32 iKind, const BOX_STATE &s )
	{
		return Find( s.merc );
	}

	std::string BoxKindRestore( INT32 iKind, const BOX_STATE &s )
	{
		SOLDIERTYPE *pMerc = NULL;
		SOLDIERTYPE *pOther = NULL;
		std::string sWhy;
		switch ( iKind )
		{
			case BK_ATTACK:
			case BK_SURGERY:
				if ( !( sWhy = MercOK( s.merc, pMerc, FALSE ) ).empty() )
					return sWhy;
				pOther = Find( s.other );
				if ( pOther == NULL || pOther->stats.bLife <= 0 )
					return "the target is gone";
				if ( pOther->sGridNo != s.sGridNo )
					return Name( pOther ) + " moved";
				if ( !( sWhy = TurnOK() ).empty() )
					return sWhy;
				gpRequesterMerc = pMerc;
				gpRequesterTargetMerc = pOther;
				gsRequesterGridNo = s.sGridNo;
				return "";
			case BK_MERGE:
				if ( !( sWhy = MercOK( s.merc, pMerc, FALSE ) ).empty() )
					return sWhy;
				if ( gpSMCurrentMerc != pMerc )
					return "another merc is selected";
				if ( gpItemPointer == NULL || (const void *)gpItemPointer != s.pB || !gpItemPointer->exists() ||
					gpItemPointer->usItem != s.usItem2 )
					return "the item on the cursor changed";
				if ( (UINT32)s.iA >= pMerc->inv.size() || pMerc->inv[ s.iA ].usItem != s.usItem )
					return "the item in that slot changed";
				gubHandPos = (UINT8)s.iA;
				gusOldItemIndex = (UINT16)s.iB;
				gusNewItemIndex = (UINT16)s.iC;
				gfDeductPoints = (BOOLEAN)s.iD;
				return "";
			case BK_ABANDON_BOXING:
			case BK_BOXING_SURRENDER:
				return gTacticalStatus.bBoxingState == s.bBoxing ? "" : "the fight changed";
			case BK_AUTO_BANDAGE:
				if ( gTacticalStatus.uiFlags & INCOMBAT )
					return "combat started";
				return CanAutoBandage( FALSE ) ? "" : "no one can bandage now";
			case BK_BOMB:
			case BK_CORPSE:
			case BK_SWITCH:
				if ( !SameSector( s ) )
					return "another sector";
				if ( !( sWhy = MercOK( s.merc, pMerc, iKind != BK_SWITCH ) ).empty() )
					return sWhy;
				if ( iKind == BK_CORPSE && pMerc->ubDirection != s.merc.ubDirection )
					return Name( pMerc ) + " turned";
				if ( iKind != BK_SWITCH && pMerc->inv[ HANDPOS ].usItem != s.usItem )
					return "the item in hand changed";
				if ( !( sWhy = TurnOK() ).empty() )
					return sWhy;
				gpTempSoldier = pMerc;
				gsTempGridNo = s.sGridNo;
				bTempFrequency = (INT8)s.iA;
				return "";
			case BK_FUNCTIONS:
				if ( !( sWhy = MercOK( s.merc, pMerc, FALSE ) ).empty() )
					return sWhy;
				gpTempSoldier = pMerc;
				return "";
			case BK_BLUE_FLAG:
				if ( !SameSector( s ) )
					return "another sector";
				if ( TileIsOutOfBounds( s.sGridNo ) || !( gpWorldLevelData[ s.sGridNo ].uiFlags & MAPELEMENT_PLAYER_MINE_PRESENT ) )
					return "the flag is gone";
				gsBoobyTrapGridNo = s.sGridNo;
				gbBoobyTrapLevel = s.bLevel;
				return "";
			case BK_BOMB_INV:
			case BK_BOMB_INV_DISARM:
			case BK_TRANSFORM:
			case BK_ATTACHMENT:
				if ( !( sWhy = MercOK( s.merc, pMerc, FALSE ) ).empty() )
					return sWhy;
				if ( !ItemDescIsOpenOn( s ) )
					return "the item's description closed or changed";
				if ( iKind == BK_ATTACHMENT && ( gpItemPointer == NULL || (const void *)gpItemPointer != s.pB || !gpItemPointer->exists() ) )
					return "the item on the cursor changed";
				return TurnOK();
			case BK_END_BATTLE:
				return AnyMercUp() ? "a merc can fight again" : "";
			case BK_PRISONERS:
				if ( !SameSector( s ) )
					return "another sector";
				for ( size_t i = 0; i < s.nums.size() && i < PRISONER_MAX; i++ )
					gsNumPrisoner[ i ] = s.nums[ i ];
				return "";
			case BK_PRISONER_SURRENDER:
			case BK_TURNCOAT:
				if ( !( sWhy = MercOK( s.merc, pMerc, FALSE ) ).empty() )
					return sWhy;
				if ( gusSelectedSoldier == NOBODY || (SOLDIERTYPE *)gusSelectedSoldier != pMerc )
					return "another merc is selected";
				pOther = Find( s.other );
				if ( pOther == NULL || pOther->stats.bLife < OKLIFE )
					return "the enemy is gone";
				if ( !( sWhy = TurnOK() ).empty() )
					return sWhy;
				prisonerdialoguetargetID = pOther->ubID;
				return "";
			case BK_CIV_SURRENDER:
				pOther = Find( s.other );
				if ( pOther == NULL || pOther->stats.bLife < OKLIFE )
					return "the soldier who offered is gone";
				CoopCivQuoteCiv() = pOther;
				return "";
			case BK_WARP:
				if ( gTacticalStatus.uiFlags & INCOMBAT )
					return "combat started";
				return SameSector( s ) ? "" : "another sector";
			default:
				return "";
		}
	}

	BOOLEAN UnderBox()
	{
		return gfUnderBox;
	}

	static const char *WhyNotUnderBox( UINT32 uiExitScreen )
	{
		if ( uiExitScreen != GAME_SCREEN || fInMapMode )
			return "not over tactical";
		if ( !gfWorldLoaded || fFirstTimeInGameScreen )
			return "tactical not set up";
		if ( gfTacticalPlacementGUIActive )
			return "merc placement";
		if ( gfFadeIn || gfFadeInitialized || gfStartedFadingOut )
			return "a fade";
		if ( gTacticalStatus.fAutoBandageMode )
			return "auto bandage";
		if ( gfTacticalIsModal )
			return "modal tactical";
		return NULL;
	}

	// Log the run's totals once the box screen is left (the test's proof that the game ran).
	static void UnderBoxEnded()
	{
		if ( guiUnderBoxFrames == 0 )
			return;
		Log( "%s: under the %s: tactical time ran %u ms of %u ms (%u frames)", IsHost() ? "host" : "client",
			guiUnderBoxScreen == MP_CHAT_SCREEN ? "chat box" : "message box", PlaybackLocalTac() - guiUnderBoxTac,
			GetTickCount() - guiUnderBoxReal, guiUnderBoxFrames );
		guiUnderBoxFrames = 0;
	}

	void GameFrameUnderBox( UINT32 uiExitScreen )
	{
		if ( !IsActive() || gfUnderBox )
			return;
		if ( guiUnderBoxFrames != 0 && guiUnderBoxScreen != guiCurrentScreen )
			UnderBoxEnded();
		if ( WhyNotUnderBox( uiExitScreen ) != NULL )
			return;
		if ( guiUnderBoxFrames == 0 )
		{
			guiUnderBoxTac = PlaybackLocalTac();
			guiUnderBoxReal = GetTickCount();
			guiUnderBoxScreen = guiCurrentScreen;
		}
		guiUnderBoxFrames++;
		gfUnderBox = TRUE;
		MainGameScreenHandle();
		gfUnderBox = FALSE;
	}

	static std::string Short( const CHAR16 *pText )
	{
		std::string s = WideToUtf8( pText != NULL ? pText : L"" );
		if ( s.size() > 60 )
			s = s.substr( 0, 57 ) + "...";
		return s;
	}

	BOOLEAN BoxMustWait( UINT8 ubStyle, const CHAR16 *pText, UINT32 uiExitScreen, UINT32 uiFlags, MSGBOX_CALLBACK pCallback,
		const SGPRect *pRect, UINT8 ubDefault )
	{
		if ( !IsActive() || gfOpeningWaiting )
			return FALSE;
		BOOLEAN fBoxOpen = ( gMsgBox.BackRegion.uiFlags & MSYS_REGION_EXISTS ) ? TRUE : FALSE;
		// a tactical box the away host's sector opens waits for its return to tactical (it
		// opens when the current screen is its exit screen, OpenWaiting); over the map screen its close would pull the host in.
		BOOLEAN fAway = IsHost() && uiExitScreen == GAME_SCREEN && guiCurrentScreen != GAME_SCREEN && StrategicHostBackground();
		// Item 6: a world box under the host's running laptop opens on the map screen; the laptop closes for it.
		BOOLEAN fLaptop = IsHost() && LaptopClockRuns() && WorldBoxScopeNow();
		// the world runs under a shop screen; its boxes wait for tactical, the shop's own open.
		BOOLEAN fShop = guiCurrentScreen == SHOPKEEPER_SCREEN && uiExitScreen != SHOPKEEPER_SCREEN;
		if ( guiCurrentScreen == SHOPKEEPER_SCREEN && uiExitScreen == SHOPKEEPER_SCREEN && !fBoxOpen && !gfInChatBox )
			return FALSE;
		if ( !fBoxOpen && !gfInChatBox && gWaiting.empty() && !fAway && !fLaptop && !fShop )
			return FALSE;
		WAITING_BOX box;
		box.ubStyle = ubStyle;
		box.sText = pText != NULL ? pText : L"";
		box.uiExitScreen = uiExitScreen;
		box.uiFlags = uiFlags;
		box.pCallback = pCallback;
		box.fRect = pRect != NULL;
		if ( pRect != NULL )
			box.rect = *pRect;
		box.ubDefault = ubDefault;
		box.button1 = gzUserDefinedButton1;
		box.button2 = gzUserDefinedButton2;
		for ( int i = 0; i < NUM_CUSTOM_BUTTONS; i++ )
			box.buttons[ i ] = gzUserDefinedButton[ i ];
		box.uiAsked = GetTickCount();
		box.fWorld = WorldBoxScopeNow();
		if ( fLaptop )
		{
			if ( box.uiExitScreen == LAPTOP_SCREEN )
			{
				box.uiExitScreen = MAP_SCREEN;		// the laptop's box style is the map screen's there
				box.ubStyle = MSG_BOX_BASIC_STYLE;
			}
			LaptopMustLeave( "a box of the world" );
		}
		if ( fShop )
			box.uiExitScreen = GAME_SCREEN;
		gWaiting.push_back( box );
		Log( "%s: a box waits (%s; %u waiting): \"%s\"", IsHost() ? "host" : "client",
			fLaptop ? "the host's laptop: it opens on the map screen" : fAway ? "the host is away from tactical" : fBoxOpen ? "a box is open" : gfInChatBox ? "the chat box is open" : "others wait", (UINT32)gWaiting.size(),
			Short( pText ).c_str() );
		return TRUE;
	}

	static void OpenWaiting()
	{
		if ( gWaiting.empty() || gfInMsgBox || gfInChatBox || ( gMsgBox.BackRegion.uiFlags & MSYS_REGION_EXISTS ) )
			return;
		if ( guiPendingScreen != NO_PENDING_SCREEN || gfStartedFadingOut || guiCurrentScreen != gWaiting.front().uiExitScreen )
			return;
		WAITING_BOX box = gWaiting.front();
		gWaiting.pop_front();
		wcsncpy( gzWaitingText, box.sText.c_str(), 1023 );
		gzWaitingText[ 1023 ] = 0;
		wcsncpy( gzUserDefinedButton1, box.button1.c_str(), 127 );
		gzUserDefinedButton1[ 127 ] = 0;
		wcsncpy( gzUserDefinedButton2, box.button2.c_str(), 127 );
		gzUserDefinedButton2[ 127 ] = 0;
		for ( int i = 0; i < NUM_CUSTOM_BUTTONS; i++ )
		{
			wcsncpy( gzUserDefinedButton[ i ], box.buttons[ i ].c_str(), 127 );
			gzUserDefinedButton[ i ][ 127 ] = 0;
		}
		Log( "%s: a waiting box opens after %u ms (%u still waiting): \"%s\"", IsHost() ? "host" : "client",
			GetTickCount() - box.uiAsked, (UINT32)gWaiting.size(), Short( gzWaitingText ).c_str() );
		gfOpeningWaiting = TRUE;
		WorldBoxForceScope( box.fWorld );		// a world box stays one (the clients see it)
		DoMessageBox( box.ubStyle, gzWaitingText, box.uiExitScreen, box.uiFlags, box.pCallback, box.fRect ? &box.rect : NULL,
			box.ubDefault );
		WorldBoxForceScope( FALSE );
		gfOpeningWaiting = FALSE;
	}

	void BoxesBeforeLoad()
	{
		if ( !gWaiting.empty() )
			Log( "%s: %u waiting boxes dropped (a game loads)", IsHost() ? "host" : "client", (UINT32)gWaiting.size() );
		for ( size_t i = 0; i < gWaiting.size(); i++ )
			if ( TrapBoxIsLocalAnswer( gWaiting[ i ].pCallback ) )
				TrapBoxLocalDropped();
		gWaiting.clear();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids: "/okbox <open after ms> <close after ms>" opens a yes/no box on this side that closes itself
	// (a box of no kind; it waits if a box or the chat box is open then). "/askattack <merc> <target> [after <ms>]"
	// opens the attack-own-merc box (AttackRequesterCallback) for that merc, as the UI does (the host: a client's merc's
	// box goes to that player). Answer it with "/trapbox <yes|no> after <ms>" (no: the callback does nothing).
	// "/asksurgery <doctor> <patient> [after <ms>]": the surgery box with the blood bag buttons (SurgeryRequesterCallback;
	// "/trapbox 1": yes with the bag, 2: yes, 3: no).

	static UINT32		guiAidOkAt = 0;			// when to open the /okbox box (0: none)
	static UINT32		guiAidOkClose = 0;
	static UINT32		guiAidOkShown = 0;
	static UINT32		guiAidAskAt = 0;
	static BOOLEAN		gfAidAskSurgery = FALSE;		// /asksurgery: the surgery box with the blood bag buttons
	static std::string	gsAidAskMerc, gsAidAskTarget;
	static CHAR16		gzAidText[ 128 ];

	static void AidOkAnswered( UINT8 ubExit )
	{
		Log( "%s: /okbox: closed (exit %u) after %u ms", IsHost() ? "host" : "client", ubExit, GetTickCount() - guiAidOkShown );
		guiAidOkShown = 0;
	}

	static SOLDIERTYPE *AidMerc( const std::string &sName )
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *p = id;
			if ( p->bActive && p->bInSector && p->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ p->ubProfile ].zNickname ).c_str(), sName.c_str() ) == 0 )
				return p;
		}
		return NULL;
	}

	static void AidAsk()
	{
		guiAidAskAt = 0;
		SOLDIERTYPE *pMerc = AidMerc( gsAidAskMerc );
		SOLDIERTYPE *pTarget = AidMerc( gsAidAskTarget );
		if ( pMerc == NULL || pTarget == NULL )
			return ShowStatus( "/askattack: no merc %s or %s here.", gsAidAskMerc.c_str(), gsAidAskTarget.c_str() );
		gpRequesterMerc = pMerc;
		gpRequesterTargetMerc = pTarget;
		gsRequesterGridNo = pTarget->sGridNo;
		if ( gfAidAskSurgery )
		{
			// As UIHandleCAMercShoot's blood bag box (Handle UI.cpp): buttons 1 yes with the bag, 2 yes, 3 and 4 no.
			swprintf( gzAidText, 127, L"Test: %s operates on %s (healable %d)?", pMerc->GetName(), pTarget->GetName(),
				pTarget->iHealableInjury );
			Log( "%s: /asksurgery: %s asks to operate on %s at %d (healable %d, blood bag %s)", IsHost() ? "host" : "client",
				Name( pMerc ).c_str(), Name( pTarget ).c_str(), pTarget->sGridNo, pTarget->iHealableInjury,
				pMerc->GetObjectWithItemFlag( BLOOD_BAG ) != NULL ? "yes" : "no" );
			wcscpy( gzUserDefinedButton[0], L"Yes*" );
			wcscpy( gzUserDefinedButton[1], L"Yes" );
			wcscpy( gzUserDefinedButton[2], L"No" );
			wcscpy( gzUserDefinedButton[3], L"No" );
			DoMessageBox( MSG_BOX_BASIC_SMALL_BUTTONS, gzAidText, GAME_SCREEN,
				( MSG_BOX_FLAG_GENERIC_FOUR_BUTTONS | MSG_BOX_BUTTONS_HORIZONTAL_ORIENTATION ), SurgeryRequesterCallback, NULL );
			return;
		}
		swprintf( gzAidText, 127, L"Test: %s attacks %s?", pMerc->GetName(), pTarget->GetName() );
		Log( "%s: /askattack: %s asks to attack %s at %d", IsHost() ? "host" : "client", Name( pMerc ).c_str(), Name( pTarget ).c_str(),
			pTarget->sGridNo );
		DoMessageBox( MSG_BOX_BASIC_STYLE, gzAidText, GAME_SCREEN, (UINT8)MSG_BOX_FLAG_YESNO, AttackRequesterCallback, NULL );
	}

	static void AidFrame()
	{
		if ( guiAidOkAt != 0 && GetTickCount() >= guiAidOkAt )
		{
			guiAidOkAt = 0;
			guiAidOkShown = GetTickCount();
			wcscpy( gzAidText, L"Test box (closes itself)." );
			Log( "%s: /okbox: asked", IsHost() ? "host" : "client" );
			DoMessageBox( MSG_BOX_BASIC_STYLE, gzAidText, GAME_SCREEN, (UINT8)MSG_BOX_FLAG_YESNO, AidOkAnswered, NULL );
		}
		if ( guiAidAskAt != 0 && GetTickCount() >= guiAidAskAt )
			AidAsk();
	}

	// From MsgBoxFrame: the /okbox box closes itself (counted from when it opened).
	void BoxAidMsgBoxFrame()
	{
		if ( gMsgBox.ExitCallback != AidOkAnswered || gMsgBox.bHandled != 0 )
			return;
		static UINT32 uiOpenedAt = 0;
		static UINT32 uiFor = 0;
		if ( uiFor != guiAidOkShown )
		{
			uiFor = guiAidOkShown;
			uiOpenedAt = GetTickCount();
			Log( "%s: /okbox: open", IsHost() ? "host" : "client" );
		}
		if ( GetTickCount() - uiOpenedAt >= guiAidOkClose )
			gMsgBox.bHandled = MSG_BOX_RETURN_NO;
	}

	BOOLEAN BoxChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 7, "/okbox " ) == 0 )
		{
			unsigned uOpen = 0, uClose = 0;
			if ( sscanf( sText.c_str() + 7, "%u %u", &uOpen, &uClose ) != 2 )
				ShowStatus( "Usage: /okbox <open after ms> <close after ms>" );
			else
			{
				guiAidOkAt = GetTickCount() + uOpen + 1;
				guiAidOkClose = uClose;
				ShowStatus( "/okbox: in %u ms, for %u ms.", uOpen, uClose );
			}
			return TRUE;
		}
		const BOOLEAN fSurgery = sText.compare( 0, 12, "/asksurgery " ) == 0;
		if ( sText.compare( 0, 11, "/askattack " ) == 0 || fSurgery )
		{
			const char *pName = fSurgery ? "/asksurgery" : "/askattack";
			char zMerc[ 64 ] = "", zTarget[ 64 ] = "";
			unsigned uAfter = 0;
			int n = sscanf( sText.c_str() + strlen( pName ) + 1, "%63s %63s after %u", zMerc, zTarget, &uAfter );
			if ( n < 2 )
				ShowStatus( "Usage: %s <merc> <target> [after <ms>]", pName );
			else
			{
				gsAidAskMerc = zMerc;
				gsAidAskTarget = zTarget;
				gfAidAskSurgery = fSurgery;
				guiAidAskAt = GetTickCount() + uAfter + 1;
				ShowStatus( "%s: %s, %s in %u ms.", pName, zMerc, zTarget, uAfter );
			}
			return TRUE;
		}
		return FALSE;
	}

	// Each frame (coop::Update): a box screen that was left ends its count; the next waiting box opens; the test aids.
	void UnderBoxUpdate()
	{
		if ( guiUnderBoxFrames != 0 && guiCurrentScreen != guiUnderBoxScreen )
			UnderBoxEnded();
		OpenWaiting();
		AidFrame();
	}
}
