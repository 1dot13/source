#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <iterator>
#include <list>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <vector>

// By path: sgp/ (an include folder for everything) has an old zlib 1.0.4 header of the same name; the library
// linked is ext/zlib (1.2.8).
#include "../ext/zlib/zlib.h"

#include "types.h"
#include "LaptopSave.h"
#include "Game Clock.h"
#include "Animation Control.h"
#include "BufferMan.h"
#include "Fade Screen.h"
#include "gameloop.h"
#include "GameVersion.h"
#include "FileMan.h"
#include "GameSettings.h"
#include "Interface Items.h"
#include "jascreens.h"
#include "Keys.h"
#include "Map Information.h"
#include "Map Screen Interface Bottom.h"
#include "Options Screen.h"
#include "Overhead.h"
#include "PreBattle Interface.h"
#include "SaveLoadGame.h"
#include "SaveLoadScreen.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Create.h"
#include "Soldier Profile.h"
#include "strategicmap.h"
#include "Tactical Placement GUI.h"
#include "Interface.h"
#include "Timer Control.h"
#include "worlddef.h"

#ifdef JA2UB
#include "ub_config.h"
extern BOOLEAN	gfProcessCustomMaps;	// Laptop/laptop.cpp
void	MakeBadSectorListFromMapsOnHardDrive( BOOLEAN fDisplayMessages );	// Strategic/Strategic Movement Costs.cpp
extern BOOLEAN	LetLuaMakeBadSectorListFromMapsOnHardDrive( UINT8 Init );	// Strategic/LuaInitNPCs.cpp
#endif

// Join by savegame, also the full resync. The host saves the game into the co-op slot, packs the
// file(s) with zlib and sends them in chunks; the client checks, writes and loads them the way a quick load does,
// then reports "loaded sync K at seq N" with a state summary (CoopState.cpp) the host compares with its own.
//
// Triggers: a client joins; "/sync" in the chat (host: every client, client: just itself); COOP_DEBUG_RESYNC; the
// desync checks' full resync; a sector change (below). Each sync a player gets is logged with its kind: join,
// planned (a sector change: the host sends the savegame and it is not a repair) or repair.
//
// Sector change: every load of a new sector goes through SetCurrentWorldSector, whose new-map
// branch calls SectorLoadStarts first. The host sends SECTOR_LOADING (target sector) and gives every client long link
// patience (its own load blocks its loop for seconds), marks a planned sync for every client, and from then until that
// sync's snapshot does not send the tactical world events (the old sector's unloading, the new sector's first frames:
// the snapshot carries the result). A client takes SECTOR_LOADING on arrival: it holds its playback queue (the load
// drops it; kept results newer than the save are queued again, as after any sync), sends no command, and closes its
// laptop when the sync is ready to load (a load starts only from tactical, the map screen or the menus). The host
// takes the snapshot once the game could be saved: also not during the tactical placement after a pre-battle "go to
// sector" (the host places every merc) and not while a screen switch is pending; the save ends on the host's screen.
// The host saves only when the game could be saved by the player too (in tactical or the map screen, no message
// box, not during the enemy's turn); until then the sync waits.
//
// The co-op slot is a normal slot number whose file is renamed while co-op is on (SaveFileName, hooked into
// CreateSavedGameFileNameFromNumber), so it never overwrites a player's save. Its number is past the load screen's last
// page (slots 0 to 246) and the engine's special saves (247 to 249), so no save made by hand can go to it.

// Engine state used here that has no header (Ja2/SaveLoadScreen.cpp, Ja2/MessageBoxScreen.cpp,
// Tactical/Turn Based Input.cpp).
extern INT32	gbSelectedSaveLocation;
extern UINT16	VAL_SLOT_START;
extern BOOLEAN	gfStartedFadingOut;
extern BOOLEAN	gfDoingQuickLoad;
extern BOOLEAN	gfSaveLoadScreenEntry;
extern BOOLEAN	gfExitAfterMessageBox;
extern BOOLEAN	gfInMeanwhile;			// Strategic/Meanwhile.cpp
extern BOOLEAN	gfGamePaused;			// Strategic/Game Clock.cpp
extern BOOLEAN	gfPauseDueToPlayerGamePause;
extern void		PauseGame();
extern void		UnPauseGame();
extern BOOLEAN	gfWasInMeanwhile;		// Tactical/Tactical Save.cpp
extern BOOLEAN	gfInMsgBox;
extern BOOLEAN	gfSaveLoadScreenButtonsCreated;
extern UINT32	guiSaveLoadExitScreen;
extern UINT32	guiPreviousScreen;
extern BOOLEAN	fExitingLaptopFlag;		// Laptop/laptop.cpp
extern BOOLEAN	gfLockPauseState;		// Strategic/Game Clock.cpp
void EscapeUILock();
extern bool		alreadySaving;			// Ja2/SaveLoadGame.cpp
void UnPauseAfterSaveGame( void );

#define COOP_SAVE_SLOT			250				// not in the load screen; below NUM_SAVE_GAMES (gbSaveGameArray)
#define COOP_SAVE_FILE			"CoopSync.sav"
#define COOP_FIX_SLOT			251				// test fixtures: fix-<name>.sav (host aids /fixsave, /fixload)
#define IPQ_SUFFIX				".IPQ"			// inventory pool side file (SaveInventoryPoolQ)
#define SOLDIER_SUFFIX			".soldier"		// one soldier, written to be sent (SyncSoldierToBytes)
#define OBJECT_SUFFIX			".object"		// one item, written to be sent (SyncObjectToBytes)
#define PROFILE_SUFFIX			".profile"		// one merc profile, written to be sent (SyncProfileToBytes)

#define SYNC_CHUNK_BYTES		( 16 * 1024 )
#define SYNC_WINDOW_BYTES		( 256 * 1024 )		// sent but not acknowledged, per client
#define SYNC_MAX_PACKED			( 128 * 1024 * 1024 )
#define SYNC_MAX_RAW			( 256 * 1024 * 1024 )	// per file
#define SYNC_MAX_INDEX			( 8 * 1024 * 1024 )	// the world index sent with SYNC_BEGIN (CoopItems.cpp)
#define SYNC_MAX_FILES			4
#define SYNC_PACK_LEVEL			1				// zlib: fastest; saves still shrink a lot
#define SYNC_SAVE_RETRY_MS		10000			// host: the save failed (disk full, file locked): the players still wait for it
#define SYNC_WRITE_RETRY_MS		2000			// client: the files could not be written
#define SYNC_WRITE_TRIES		4				// then the host is told, so it does not hold the game for this player

#define FNV_OFFSET				14695981039346656037ULL
#define FNV_PRIME				1099511628211ULL

namespace coop
{
	enum SyncFileKind
	{
		SYNC_FILE_SAVE = 0,
		SYNC_FILE_IPQ,
	};

	struct SYNC_FILE
	{
		UINT8	ubKind;
		UINT32	uiRawSize;
		UINT32	uiPackedSize;
		UINT64	uiHash;			// of the raw file
	};

	static UINT64 HashData( const UINT8 *pData, size_t uiSize )
	{
		UINT64 uiHash = FNV_OFFSET;

		for ( size_t i = 0; i < uiSize; i++ )
		{
			uiHash ^= pData[i];
			uiHash *= FNV_PRIME;
		}
		return uiHash;
	}

	static std::string SyncFileName( UINT8 ubKind )
	{
		CHAR8 zName[ MAX_PATH ];

		CreateSavedGameFileNameFromNumber( COOP_SAVE_SLOT, zName );
		return ubKind == SYNC_FILE_IPQ ? std::string( zName ) + IPQ_SUFFIX : std::string( zName );
	}

	static BOOLEAN ReadWholeFile( const std::string &sName, std::vector<UINT8> &data )
	{
		HWFILE hFile = FileOpen( (STR)sName.c_str(), FILE_ACCESS_READ | FILE_OPEN_EXISTING, FALSE );
		UINT32 uiRead = 0;

		if ( !hFile )
			return FALSE;
		data.resize( FileGetSize( hFile ) );
		BOOLEAN fOK = data.empty() || ( FileRead( hFile, data.data(), (UINT32)data.size(), &uiRead ) && uiRead == data.size() );
		FileClose( hFile );
		return fOK;
	}

	static BOOLEAN WriteWholeFileThrows( const std::string &sName, const std::vector<UINT8> &data )
	{
		UINT32 uiWritten = 0;

		if ( FileExists( (STR)sName.c_str() ) && !FileDelete( (STR)sName.c_str() ) )
			return FALSE;

		HWFILE hFile = FileOpen( (STR)sName.c_str(), FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE );
		if ( !hFile )
			return FALSE;
		BOOLEAN fOK = data.empty() || ( FileWrite( hFile, data.data(), (UINT32)data.size(), &uiWritten ) && uiWritten == data.size() );
		FileClose( hFile );
		return fOK;
	}

	// The file layer throws when a file can not be deleted or written (SaveGameNoThrow): here a failed write.
	static BOOLEAN WriteWholeFile( const std::string &sName, const std::vector<UINT8> &data )
	{
		try
		{
			return WriteWholeFileThrows( sName, data );
		}
		catch ( std::exception &ex )
		{
			Log( "writing %s threw: %s", sName.c_str(), ex.what() );
		}
		return FALSE;
	}

	static BOOLEAN DeleteWholeFile( const std::string &sName )
	{
		try
		{
			return FileDelete( (STR)sName.c_str() );
		}
		catch ( std::exception &ex )
		{
			Log( "deleting %s threw: %s", sName.c_str(), ex.what() );
		}
		return FALSE;
	}

	// Test fixtures: while co-op is on and a fixture name is set, slot COOP_FIX_SLOT is the file
	// fix-<name>.sav, as the sync slot is CoopSync.sav. Not the quick-save slot: SaveGame( 0, ... ) writes "QuickSave"
	// as the description whatever it is given (SaveLoadGame.cpp), and /fixload checks the description.
	static std::string	gsFixName;

	UINT8 FixtureSlot( const std::string &sName )
	{
		gsFixName = sName;
		return COOP_FIX_SLOT;
	}

	BOOLEAN SaveSlotIsCoop( UINT8 ubSlot )
	{
		return IsActive() && ( ubSlot == COOP_SAVE_SLOT || ubSlot == COOP_FIX_SLOT );
	}

	BOOLEAN SaveFileName( UINT8 ubSlot, const char *pSaveDir, char *pName )
	{
		if ( IsActive() && ubSlot == COOP_FIX_SLOT && !gsFixName.empty() )
		{
			_snprintf( pName, MAX_PATH, "%s\\fix-%s.sav", pSaveDir, gsFixName.c_str() );
			pName[ MAX_PATH - 1 ] = '\0';
			return TRUE;
		}
		if ( !IsActive() || ubSlot != COOP_SAVE_SLOT )
			return FALSE;

		// Callers' buffers are at least MAX_PATH.
		_snprintf( pName, MAX_PATH, "%s\\%s", pSaveDir, COOP_SAVE_FILE );
		pName[ MAX_PATH - 1 ] = '\0';
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	struct SYNC_SNAPSHOT
	{
		UINT32					uiSyncID;
		UINT32					uiSeq;			// host messages up to this one are older than the save
		UINT32					uiTac;			// the host's tactical time when it was saved
		BOOLEAN					fMeanwhile;		// saved in a meanwhile scene (ClientLoadMeanwhileFlag)
		BOOLEAN					fPlacement;		// saved while the merc placement runs
		std::vector<SYNC_FILE>	files;
		std::vector<UINT8>		data;			// the packed files, one after another
		std::string				sSummary;
		UINT64					uiStateHash;
		std::vector<UINT8>		index;			// world items and corpses in the host's index order (CoopItems.cpp)
	};

	struct SYNC_SEND
	{
		std::shared_ptr<SYNC_SNAPSHOT>	pSnapshot;
		UINT32							uiSent;
		UINT32							uiAcked;
		UINT32							uiStartTime;
	};

	static UINT32								guiNextSyncID = 1;
	static std::shared_ptr<SYNC_SNAPSHOT>		gpLastSnapshot;
	static std::map<UINT8, SYNC_SEND>			gSends;			// player -> running transfer
	static std::set<UINT8>						gWaiting;		// players who get the next snapshot
	static std::string							gsWaitReason;	// shown once per reason
	static UINT32								guiLastDebugResync = 0;
	static UINT32								guiSaveFailedAt = 0;	// 0: the last snapshot was made

	// Why each waiting player gets the next snapshot (planned loads and repairs are counted apart).
	enum SyncKind
	{
		SYNC_KIND_JOIN = 0,
		SYNC_KIND_PLANNED,			// a sector change (or the host loaded a saved game)
		SYNC_KIND_REPAIR,			// desync checks, a player's request, /sync, the debug resync
		SYNC_KINDS,
	};
	struct SYNC_WHY
	{
		UINT8		ubKind;
		std::string	sWhy;
	};
	static std::map<UINT8, SYNC_WHY>			gWaitWhy;		// player -> why (the players in gWaiting)
	static UINT32								guiSyncsSent[ SYNC_KINDS ];

	static const char *SyncKindText( UINT8 ubKind )
	{
		return ubKind == SYNC_KIND_JOIN ? "join" : ubKind == SYNC_KIND_PLANNED ? "planned load" : "repair";
	}

	// One snapshot serves every reason a player waits for: a join stays a join (the player has no game yet), a planned
	// load wins over a repair.
	static void HostWant( UINT8 ubPlayer, UINT8 ubKind, const std::string &sWhy )
	{
		gWaiting.insert( ubPlayer );
		std::map<UINT8, SYNC_WHY>::iterator it = gWaitWhy.find( ubPlayer );
		if ( it == gWaitWhy.end() || ( it->second.ubKind == SYNC_KIND_REPAIR && ubKind != SYNC_KIND_REPAIR ) )
		{
			SYNC_WHY why = { ubKind, sWhy };
			gWaitWhy[ ubPlayer ] = why;
		}
	}

	// The host's sector change: from SECTOR_LOADING until the next snapshot.
	static BOOLEAN								gfHostSectorLoading = FALSE;
	static BOOLEAN								gfHostSectorLoadLogged = FALSE;
	static UINT32								guiHostSectorSeq = 0;
	static UINT32								guiHostSectorStart = 0;
	static std::string							gsHostSectorTo;
	static std::map<std::string, UINT32>		gHeldEvents;	// type name -> count, not sent
	static BOOLEAN								gfAidHoldOrders = FALSE;	// "/holdorders"
	static std::set<UINT8>						gOldGame;		// players that have not loaded the saved game the host loaded
	static std::map<UINT8, UINT32>				gNewestSync;	// player -> the newest sync sent to it

	BOOLEAN SyncHostOldGame( UINT8 ubPlayer )
	{
		return gOldGame.count( ubPlayer ) != 0;
	}

	BOOLEAN SyncHostHoldsWorldEvent( const CoopWriter &msg )
	{
		if ( !gfHostSectorLoading || !IsHost() )
			return FALSE;
		CoopReader peek( msg.Data() );
		switch ( peek.Type() )
		{
			// The tactical world: the client's copy of the old sector is replaced by the snapshot, and everything of the
			// new sector before the snapshot is in it. Strategic state (STRAT, STRAT_CHECK), SCREEN, CLOCK, ENV, CONTROL,
			// chat and the sync itself still go: the client holds them like any result and the load sorts them out.
			case COOP_MSG_MOVE:
			case COOP_MSG_TILE:
			case COOP_MSG_STOP:
			case COOP_MSG_SIGHT:
			case COOP_MSG_SOLDIER_NEW:
			case COOP_MSG_SOLDIER_GONE:
			case COOP_MSG_MERC_PLACED:
			case COOP_MSG_VEHICLE_SEAT:
			case COOP_MSG_NOISE:
			case COOP_MSG_QUOTE:
			case COOP_MSG_BATTLE_SOUND:
			case COOP_MSG_STATE:
			case COOP_MSG_ANIM:
			case COOP_MSG_DIR:
			case COOP_MSG_COMBAT:
			case COOP_MSG_DESYNC_CHECK:
			case COOP_MSG_SLOT:
			case COOP_MSG_ITEM_ADD:
			case COOP_MSG_ITEM_REMOVE:
			case COOP_MSG_ITEM_DATA:
			case COOP_MSG_CORPSE:
			case COOP_MSG_CORPSE_GONE:
			case COOP_MSG_DEATH:
			case COOP_MSG_HIT:
			case COOP_MSG_MAP_MARK:
			case COOP_MSG_BULLET:
			case COOP_MSG_BULLET_END:
			case COOP_MSG_SHOT_SOUND:
			case COOP_MSG_WORLD_SOUND:
			case COOP_MSG_WINDOW_HIT:
			case COOP_MSG_BULLET_STEPS:
			case COOP_MSG_ITEM_VIS:
			case COOP_MSG_DOOR:
			case COOP_MSG_MAP_CHANGE:
			case COOP_MSG_THROW:
			case COOP_MSG_THROW_END:
			case COOP_MSG_EXPLOSION:
			case COOP_MSG_SMOKE:
			case COOP_MSG_LIGHTS:
			case COOP_MSG_STRUCT_STATE:
			case COOP_MSG_ITEMS_REPAIR:
			case COOP_MSG_MAP_FIX:
			case COOP_MSG_REVEAL:
			case COOP_MSG_MINE_FLAGS:
			case COOP_MSG_ITEM_LOCATOR:
			case COOP_MSG_CAMERA:
				gHeldEvents[ MsgTypeName( peek.Type() ) ]++;
				if ( peek.Type() != COOP_MSG_TILE && peek.Type() != COOP_MSG_ANIM && peek.Type() != COOP_MSG_DIR &&
					peek.Type() != COOP_MSG_SIGHT && peek.Type() != COOP_MSG_STATE && peek.Type() != COOP_MSG_BULLET_STEPS )
					Log( "host: seq %u %s not sent (sector change under way)", peek.Seq(), MsgTypeName( peek.Type() ) );
				return TRUE;
			default:
				return FALSE;
		}
	}

	static std::string HeldEventsText()
	{
		std::string sText;
		for ( std::map<std::string, UINT32>::iterator it = gHeldEvents.begin(); it != gHeldEvents.end(); ++it )
			sText += ( sText.empty() ? "" : ", " ) + it->first + " " + std::to_string( it->second );
		return sText.empty() ? std::string( "none" ) : sText;
	}

	void SectorLoadStarts( INT16 sMapX, INT16 sMapY, INT8 bMapZ )
	{
		if ( !IsHost() || !SessionIsConnected() )
			return;
		std::vector<UINT8> players = ClientPlayerIDs();
		if ( players.empty() )
			return;

		// A saved game's load comes here too (SaveLoadGame.cpp sets gbWorldSectorZ = -1 first): the same planned load.
		BOOLEAN		fSave = ( gTacticalStatus.uiFlags & LOADING_SAVED_GAME ) != 0;
		if ( fSave )
		{
			ItemCmdsHostGameLoads();
			GroupsHostGameLoads();
			ShopHostGameLoads();
			MilitiaMapHostGameLoads();
			ControlHostGameLoads();
			MapCmdsHostGameLoads();
			gfAidHoldOrders = FALSE;
			gOldGame.insert( players.begin(), players.end() );		// their orders are for the old game until they have this one
		}
		std::string	sTo = StrategicSectorText( sMapX, sMapY, bMapZ );
		std::string	sWhy = fSave ? "the host loads a saved game" : "sector change to " + sTo;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_SECTOR_LOADING, uiSeq );

		msg.U16( (UINT16)sMapX );
		msg.U16( (UINT16)sMapY );
		msg.U8( (UINT8)bMapZ );
		msg.U8( fSave ? 1 : 0 );
		SendToClients( msg );		// (not a held type)
		for ( size_t i = 0; i < players.size(); i++ )
		{
			SetLoadPatience( players[i], TRUE );		// this game's load blocks its loop; until the player's SYNC_LOADED
			HostWant( players[i], SYNC_KIND_PLANNED, sWhy );
		}
		if ( !gfHostSectorLoading )
			gHeldEvents.clear();
		gfHostSectorLoading = TRUE;
		gfHostSectorLoadLogged = FALSE;
		guiHostSectorSeq = uiSeq;
		guiHostSectorStart = GetTickCount();
		gsHostSectorTo = sTo;
		Log( "host: seq %u SECTOR_LOADING %s -> %s (%s; screen %u): planned sync for %u player(s), tactical world events held until it",
			uiSeq, gfWorldLoaded ? StrategicSectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() : "none", sTo.c_str(),
			sWhy.c_str(), guiCurrentScreen, (UINT32)players.size() );
		ShowStatus( "Loading %s: the other players get the game afterwards.", sTo.c_str() );
	}

	// Empty when the host could save now, else why not.
	// the holder is not in the savegame (only the host's own cursor is, and it never saves holding one):
	// before a real save the players' held items go back into their mercs, else to the ground; a sync's own save keeps
	// them (the HOLDER after its begin puts them back on the players' cursors).
	void HostBeforeSave( int iSlot )
	{
		if ( IsHost() && IsActive() && iSlot != COOP_SAVE_SLOT )
		{
			ShopHostBeforeSave();
			ItemCmdsHostPlaceHolders( "a save of the game" );
		}
	}

	static std::string HostCannotSaveReason()
	{
		// the laptop too (a join while the host hires; the new-game laptop). The save stores the screen
		// (guiPreviousOptionScreen below) and EnsureValidLoadScreen (SaveLoadGame.cpp) takes LAPTOP_SCREEN.
		if ( guiCurrentScreen != GAME_SCREEN && guiCurrentScreen != MAP_SCREEN && guiCurrentScreen != LAPTOP_SCREEN )
			return "the host is not in tactical, the map screen or the laptop";
		if ( guiCurrentScreen == LAPTOP_SCREEN && fExitingLaptopFlag )
			return "the host is leaving the laptop";
		if ( gfInMsgBox )
			return "a message box is open on the host";
		if ( gfStartedFadingOut || ( gTacticalStatus.uiFlags & LOADING_SAVED_GAME ) )
			return "the host is loading or saving";
		// A meanwhile scene is one conversation from its box's OK to its end (Meanwhile.cpp BeginMeanwhileCallBack,
		// EndMeanwhile): its sector's sync goes during it, else clients would see nothing of it.
		// A sector change during a conversation too (Fatima's talk takes the squad into the rebel
		// basement and goes on there, NPC_ACTION_GOTO_HIDEOUT; the sync waited for its end and the client never got the
		// basement). The client drops the flag after loading (ClientFadeOutDone).
		if ( ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) && !gfInMeanwhile && !gfHostSectorLoading )
			return "a conversation is running on the host";
		if ( !ShopBusyText().empty() && !gfHostSectorLoading )
			return "a shop is open";		// as the conversation
		if ( guiCurrentScreen == GAME_SCREEN && ( gTacticalStatus.uiFlags & INCOMBAT ) && gTacticalStatus.ubCurrentTeam != OUR_TEAM )
			return "it is not the player's turn";
		if ( guiCurrentScreen == GAME_SCREEN && gpItemPointer != NULL )
			return "the host is holding an item";
		if ( guiCurrentScreen == MAP_SCREEN && ( IsPreBattleInterfaceActive() || fDisableMapInterfaceDueToBattle ) )
			return "a battle is about to start on the host";
		// during the placement the sync goes (marked: the client opens its own placement screen); only
		// the moment before the screen opens waits.
		if ( gfEnterTacticalPlacementGUI && !gfTacticalPlacementGUIActive )
			return "the host is placing the mercs (tactical placement)";		// after a pre-battle "go to sector"
		if ( guiPendingScreen != NO_PENDING_SCREEN )
			return "the host is switching screens";		// the save remembers the screen the host is going to
		if ( guiCurrentScreen == MAP_SCREEN && !AllowedToExitFromMapscreenTo( MAP_EXIT_TO_SAVE ) )
			return "the map screen is busy";
		if ( !StrategicOpenProblem().empty() )
			return StrategicOpenProblem();
		return "";
	}

	static BOOLEAN HostPackFile( UINT8 ubKind, std::shared_ptr<SYNC_SNAPSHOT> &pSnapshot )
	{
		std::vector<UINT8>	raw;
		std::string			sName = SyncFileName( ubKind );

		if ( !ReadWholeFile( sName, raw ) || raw.size() > SYNC_MAX_RAW )
		{
			ShowError( "Sync: cannot read %s.", sName.c_str() );
			return FALSE;
		}

		uLongf	uiPacked = compressBound( (uLong)raw.size() );
		size_t	uiStart = pSnapshot->data.size();

		pSnapshot->data.resize( uiStart + uiPacked );
		if ( compress2( pSnapshot->data.data() + uiStart, &uiPacked, raw.data(), (uLong)raw.size(), SYNC_PACK_LEVEL ) != Z_OK )
		{
			ShowError( "Sync: cannot pack %s.", sName.c_str() );
			return FALSE;
		}
		pSnapshot->data.resize( uiStart + uiPacked );

		SYNC_FILE file = { ubKind, (UINT32)raw.size(), (UINT32)uiPacked, HashData( raw.data(), raw.size() ) };
		pSnapshot->files.push_back( file );
		return TRUE;
	}

	// The file layer throws when a file can not be deleted or written (locked, disk full: vfs_directory_tree.cpp, FileWrite in
	// FileMan.cpp); uncaught, that is the runtime error screen, the end of the host's game. Here it is a failed save: what
	// SaveGame does at its FAILED_TO_SAVE is done here.
	static BOOLEAN SaveGameNoThrow( UINT8 ubSlot, STR16 pDesc )
	{
		BOOLEAN fPaused = GamePaused();
		try
		{
			return SaveGame( ubSlot, pDesc );
		}
		catch ( std::exception &ex )
		{
			Log( "host: the save threw: %s", ex.what() );
		}
		if ( !fPaused && GamePaused() )
			UnPauseAfterSaveGame();
		alreadySaving = false;
		return FALSE;
	}

	static std::shared_ptr<SYNC_SNAPSHOT> HostMakeSnapshot()
	{
		std::shared_ptr<SYNC_SNAPSHOT>	pSnapshot = std::make_shared<SYNC_SNAPSHOT>();
		CHAR16							zDesc[ SIZE_OF_SAVE_GAME_DESC ] = L"Co-op sync";
		INT32							iLastSlot = gGameSettings.bLastSavedGameSlot;
		UINT32							uiPreviousOptionScreen = guiPreviousOptionScreen;
		UINT32							uiStart = GetTickCount();

		// The save remembers this screen as the one to go to after loading.
		guiPreviousOptionScreen = guiCurrentScreen;
#ifdef JA2UB
		// A new game's custom map scan comes after its laptop, in the first map screen frame (mapscreen.cpp). It adds underground
		// sectors, and a client scans right after its load: scanned before the save, both have the same list from the start.
		// Not with the option that adds enemies at every scan: they would come twice.
		if ( ( gfProcessCustomMaps || LaptopSaveInfo.gfNewGameLaptop ) && !gGameUBOptions.AddRandomEnemyToSector )
		{
			Log( "host: custom map scan before the sync's save" );
			MakeBadSectorListFromMapsOnHardDrive( TRUE );
			LetLuaMakeBadSectorListFromMapsOnHardDrive( 0 );
			gfProcessCustomMaps = FALSE;
		}
#endif
		// In a meanwhile scene the engine writes no temp file for the scene's map: the first save after its load skips it
		// and clears gfWasInMeanwhile (Tactical Save.cpp SaveCurrentSectorsInformationToTempItemFile). Kept, so the host's
		// own return from the scene still skips it.
		BOOLEAN fWasInMeanwhile = gfWasInMeanwhile;
		BOOLEAN fSaved = SaveGameNoThrow( COOP_SAVE_SLOT, zDesc );
		gfWasInMeanwhile = fWasInMeanwhile;
		guiPreviousOptionScreen = uiPreviousOptionScreen;

		// The load screen would otherwise open on the co-op slot's page.
		gGameSettings.bLastSavedGameSlot = iLastSlot;
		SaveGameSettings();

		if ( !fSaved )
		{
			gTacticalStatus.uiFlags &= ~LOADING_SAVED_GAME;		// as DoQuickSave does after a failure
			ShowError( "Sync: the host could not save the game." );
			return NULL;
		}
		// Before anything below counts this sync as taken: a failure here is tried again like a failed save.
		if ( !HostPackFile( SYNC_FILE_SAVE, pSnapshot ) )
			return NULL;
		std::string sIPQ = SyncFileName( SYNC_FILE_IPQ );
		if ( FileExists( (STR)sIPQ.c_str() ) && !HostPackFile( SYNC_FILE_IPQ, pSnapshot ) )
			return NULL;
		if ( gfHostSectorLoading )
		{
			// The save holds the new sector: world events from here on are sent again.
			gfHostSectorLoading = FALSE;
			Log( "host: sector change to %s: saved %u ms after SECTOR_LOADING (seq %u); world events not sent meanwhile: %s",
				gsHostSectorTo.c_str(), GetTickCount() - guiHostSectorStart, guiHostSectorSeq, HeldEventsText().c_str() );
		}

		ItemsHostIndex( pSnapshot->index );		// right after the save: the same tables
		CombatSyncTaken();
		StrategicSyncTaken();
		BOOLEAN fEveryClient = TRUE;
		std::vector<UINT8> clients = ClientPlayerIDs();
		for ( size_t i = 0; i < clients.size(); i++ )
			fEveryClient &= ( gWaiting.count( clients[i] ) != 0 );
		StratGroupsSyncTaken( fEveryClient );		// the clients that do not load this sync get what changed before it
		EnvResend( "sync taken: the save does not hold all of it" );
		pSnapshot->uiSyncID = guiNextSyncID++;
		pSnapshot->uiSeq = NextSeq();		// a number of its own: everything sent later is newer
		pSnapshot->uiTac = PlaybackLocalTac();
		pSnapshot->fMeanwhile = gfInMeanwhile;
		pSnapshot->fPlacement = gfTacticalPlacementGUIActive;
		pSnapshot->sSummary = StateSummary( pSnapshot->uiStateHash );

		UINT32 uiRaw = 0;
		for ( size_t i = 0; i < pSnapshot->files.size(); i++ )
			uiRaw += pSnapshot->files[i].uiRawSize;
		Log( "host: sync %u at seq %u: %u files, %u KB packed to %u KB in %u ms; state %s", pSnapshot->uiSyncID,
			pSnapshot->uiSeq, (UINT32)pSnapshot->files.size(), uiRaw / 1024, (UINT32)pSnapshot->data.size() / 1024,
			GetTickCount() - uiStart, pSnapshot->sSummary.c_str() );
		return pSnapshot;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The host holds the game while a client loads (the host and the other clients wait for a slow
	// loader, every sync). From the start of a send to that player's SYNC_LOADED (or its leaving): the host's tactical
	// stands still (PlaybackOverhead, its animation timers frozen; the other clients follow the host's tactical time)
	// and its clock is paused (paused again if engine code unpauses it meanwhile; unpaused at the end only if the hold
	// paused it). "/nowait" on the host ends the hold (no timeout: an absent player is kicked).

	static std::set<UINT8>	gLoadHold;
	static BOOLEAN			gfHoldPaused = FALSE;
	static UINT32			guiHoldStart = 0;
	static std::string		gsHoldShown;

	static std::string HoldNames()
	{
		std::string s;
		for ( std::set<UINT8>::iterator it = gLoadHold.begin(); it != gLoadHold.end(); ++it )
			s += ( s.empty() ? "" : ", " ) + PlayerName( *it );
		return s;
	}

	static void HoldTellAll( const std::string &sText )
	{
		ShowStatus( "%s", sText.c_str() );
		std::vector<UINT8> players = ClientPlayerIDs();
		for ( size_t i = 0; i < players.size(); i++ )
			if ( gLoadHold.find( players[i] ) == gLoadHold.end() )
				SendNotice( players[i], "%s", sText.c_str() );
	}

	static void HoldEnd( const char *pWhy )
	{
		if ( guiHoldStart == 0 )
			return;
		gLoadHold.clear();
		BOOLEAN fUnpaused = FALSE;
		if ( gfHoldPaused && gfGamePaused && !gfPauseDueToPlayerGamePause )
		{
			UnPauseGame();		// not while the pause is locked (a meanwhile, a box): the engine ignores it then
			fUnpaused = !gfGamePaused;
		}
		gfHoldPaused = FALSE;
		Log( "host: load hold ended (%s) after %u ms%s", pWhy, GetTickCount() - guiHoldStart, fUnpaused ? ", clock unpaused" : "" );
		guiHoldStart = 0;
		gsHoldShown.clear();
		HoldTellAll( "Everyone has the game: it goes on." );
	}

	static void HoldAdd( UINT8 ubPlayer )
	{
		if ( gLoadHold.empty() )
			guiHoldStart = GetTickCount() | 1;
		gLoadHold.insert( ubPlayer );
		Log( "host: load hold: waiting for %s", HoldNames().c_str() );
	}

	static void HoldRemove( UINT8 ubPlayer, const char *pWhy )
	{
		if ( gLoadHold.erase( ubPlayer ) == 0 )
			return;
		Log( "host: load hold: %s %s; %s", PlayerName( ubPlayer ).c_str(), pWhy,
			gLoadHold.empty() ? "nobody left" : ( "still " + HoldNames() ).c_str() );
		if ( gLoadHold.empty() )
			HoldEnd( pWhy );
	}

	static void HoldUpdate()
	{
		if ( gLoadHold.empty() )
			return;
		if ( !gfGamePaused )
		{
			PauseGame();
			if ( !gfHoldPaused )
				Log( "host: load hold: clock paused" );
			gfHoldPaused = TRUE;
		}
		std::string sText = "Waiting for " + HoldNames() + " to load the game (host: /nowait goes on without).";
		if ( sText != gsHoldShown )
		{
			gsHoldShown = sText;
			HoldTellAll( sText );
		}
	}

	BOOLEAN SyncHostHolding()
	{
		return IsHost() && !gLoadHold.empty();
	}

	void SyncHostStopWaiting()
	{
		if ( gLoadHold.empty() )
		{
			ShowStatus( "/nowait: nobody is loading." );
			return;
		}
		Log( "host: /nowait: going on without %s", HoldNames().c_str() );
		HoldEnd( "/nowait" );
	}

	static void HostStartSend( UINT8 ubPlayer, std::shared_ptr<SYNC_SNAPSHOT> &pSnapshot )
	{
		CoopWriter begin( COOP_MSG_SYNC_BEGIN, NextSeq() );

		begin.U32( pSnapshot->uiSyncID );
		begin.U32( pSnapshot->uiSeq );
		begin.U32( pSnapshot->uiTac );
		begin.U8( ( pSnapshot->fMeanwhile ? 1 : 0 ) | ( pSnapshot->fPlacement ? 2 : 0 ) );		// bit 2 the placement
		begin.U8( (UINT8)pSnapshot->files.size() );
		for ( size_t i = 0; i < pSnapshot->files.size(); i++ )
		{
			begin.U8( pSnapshot->files[i].ubKind );
			begin.U32( pSnapshot->files[i].uiRawSize );
			begin.U32( pSnapshot->files[i].uiPackedSize );
			begin.U64( pSnapshot->files[i].uiHash );
		}
		begin.Bytes( pSnapshot->index.data(), (UINT32)pSnapshot->index.size() );
		SendToPlayer( ubPlayer, begin );
		ItemCmdsHostSyncBegun( ubPlayer );		// its load ends its cursor; the holder goes again after the load

		SYNC_SEND &send = gSends[ ubPlayer ];
		send.pSnapshot = pSnapshot;
		send.uiSent = 0;
		send.uiAcked = 0;
		send.uiStartTime = GetTickCount();
		gNewestSync[ ubPlayer ] = pSnapshot->uiSyncID;
		SetLoadPatience( ubPlayer, TRUE );		// until SYNC_LOADED
		HoldAdd( ubPlayer );

		SYNC_WHY why = { SYNC_KIND_REPAIR, "?" };
		std::map<UINT8, SYNC_WHY>::iterator itWhy = gWaitWhy.find( ubPlayer );
		if ( itWhy != gWaitWhy.end() )
		{
			why = itWhy->second;
			gWaitWhy.erase( itWhy );
		}
		guiSyncsSent[ why.ubKind ]++;
		Log( "host: sync %u to player %u: %s (%s); so far %u join, %u planned, %u repair", pSnapshot->uiSyncID, ubPlayer,
			SyncKindText( why.ubKind ), why.sWhy.c_str(), guiSyncsSent[ SYNC_KIND_JOIN ], guiSyncsSent[ SYNC_KIND_PLANNED ],
			guiSyncsSent[ SYNC_KIND_REPAIR ] );
		ShowStatus( "Sending the game to %s (%u KB).", PlayerName( ubPlayer ).c_str(), (UINT32)pSnapshot->data.size() / 1024 );
	}

	static void HostPumpSends()
	{
		for ( std::map<UINT8, SYNC_SEND>::iterator it = gSends.begin(); it != gSends.end(); ++it )
		{
			SYNC_SEND			&send = it->second;
			const SYNC_SNAPSHOT	&snap = *send.pSnapshot;
			UINT32				uiTotal = (UINT32)snap.data.size();

			while ( send.uiSent < uiTotal && send.uiSent - send.uiAcked < SYNC_WINDOW_BYTES )
			{
				UINT32		uiLength = uiTotal - send.uiSent < SYNC_CHUNK_BYTES ? uiTotal - send.uiSent : SYNC_CHUNK_BYTES;
				CoopWriter	chunk( COOP_MSG_SYNC_CHUNK, NextSeq() );

				chunk.U32( snap.uiSyncID );
				chunk.U32( send.uiSent );
				chunk.Bytes( snap.data.data() + send.uiSent, uiLength );
				SendToPlayer( it->first, chunk );
				send.uiSent += uiLength;
			}
		}
	}

	void SyncRequestAll()
	{
		if ( !IsHost() )
			return;
		std::vector<UINT8> players = ClientPlayerIDs();
		for ( size_t i = 0; i < players.size(); i++ )
			HostWant( players[i], SYNC_KIND_REPAIR, "/sync on the host" );
		if ( players.empty() )
			ShowStatus( "Sync: nobody to send the game to." );
	}

	void SyncPlayerJoined( UINT8 ubPlayer )
	{
		HostWant( ubPlayer, SYNC_KIND_JOIN, "the player joined" );
	}

	void SyncRepair( UINT8 ubPlayer, const char *pWhy )
	{
		HostWant( ubPlayer, SYNC_KIND_REPAIR, pWhy );
	}

	void SyncPlayerLeft( UINT8 ubPlayer )
	{
		HoldRemove( ubPlayer, "left" );
		gOldGame.erase( ubPlayer );
		gNewestSync.erase( ubPlayer );
		gWaiting.erase( ubPlayer );
		gWaitWhy.erase( ubPlayer );
		gSends.erase( ubPlayer );
	}

	void SyncHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_SYNC_ACK:
			{
				UINT32 uiSyncID = msg.U32();
				UINT32 uiReceived = msg.U32();
				std::map<UINT8, SYNC_SEND>::iterator it = gSends.find( ubPlayer );

				if ( !msg.OK() || it == gSends.end() || it->second.pSnapshot->uiSyncID != uiSyncID )
					break;
				if ( uiReceived > it->second.uiAcked && uiReceived <= it->second.uiSent )
					it->second.uiAcked = uiReceived;
				if ( it->second.uiAcked == it->second.pSnapshot->data.size() )
				{
					Log( "host: sync %u sent to player %u in %u ms", uiSyncID, ubPlayer, GetTickCount() - it->second.uiStartTime );
					// The snapshot stays in gpLastSnapshot for the comparison when LOADED comes.
					gSends.erase( it );
				}
				break;
			}

			case COOP_MSG_SYNC_LOADED:
			{
				UINT32		uiSyncID = msg.U32();
				UINT32		uiSeq = msg.U32();
				UINT8		ubResult = msg.U8();
				UINT64		uiHash = msg.U64();
				std::string	sSummary = msg.Str( COOP_MAX_TEXT_LENGTH );

				if ( !msg.OK() )
					break;
				if ( gNewestSync[ ubPlayer ] != uiSyncID )
				{
					// A newer one is on its way to that player: the game waits for that.
					Log( "host: player %u loaded sync %u (result %u), older than sync %u sent since: still waiting", ubPlayer, uiSyncID,
						ubResult, gNewestSync[ ubPlayer ] );
					break;
				}
				if ( ubResult && gWaiting.count( ubPlayer ) == 0 )
					gOldGame.erase( ubPlayer );
				SetLoadPatience( ubPlayer, FALSE );
				HoldRemove( ubPlayer, ubResult ? "has loaded" : "could not load" );
				Log( "host: player %u loaded sync %u at seq %u: result %u, state %s", ubPlayer, uiSyncID, uiSeq,
					ubResult, sSummary.c_str() );
				if ( ubResult )
					WorldBoxPlayerSynced( ubPlayer );		// the world boxes open on the host
				if ( ubResult )
					PlacementPlayerSynced( ubPlayer );		// every piece again
				if ( ubResult )
					TalkHostPlayerSynced( ubPlayer );		// the talk's OPEN again
				if ( ubResult )
					ShopHostPlayerSynced( ubPlayer );		// its shop is gone
				if ( ubResult )
					FortPlanPlayerSynced( ubPlayer );		// the host's fortification plan
				if ( ubResult )
					MilitiaMapHostPlayerSynced( ubPlayer );	// its route drawing is gone
				if ( !ubResult )
					ShowError( "%s could not load the game.", PlayerName( ubPlayer ).c_str() );
				else if ( gpLastSnapshot && gpLastSnapshot->uiSyncID == uiSyncID && gpLastSnapshot->uiStateHash == uiHash )
					ShowStatus( "%s has loaded the game (state matches).", PlayerName( ubPlayer ).c_str() );
				else if ( gpLastSnapshot && gpLastSnapshot->uiSyncID == uiSyncID && gpLastSnapshot->fPlacement )
					ShowStatus( "%s has loaded the game for the merc placement.", PlayerName( ubPlayer ).c_str() );	// it skips PrepareLoadedSector: its state differs
				else if ( gpLastSnapshot && gpLastSnapshot->uiSyncID == uiSyncID )
				{
					ShowError( "%s has loaded the game, but the state differs.", PlayerName( ubPlayer ).c_str() );
					Log( "host: my state at sync %u: %s", uiSyncID, gpLastSnapshot->sSummary.c_str() );
				}
				else
					ShowStatus( "%s has loaded an older sync (%u).", PlayerName( ubPlayer ).c_str(), uiSyncID );
				break;
			}

			case COOP_MSG_SYNC_REQUEST:
				Log( "host: player %u asks for a sync", ubPlayer );
				HostWant( ubPlayer, SYNC_KIND_REPAIR, "the player asked" );
				break;

			default:
				break;
		}
	}

	static void HostUpdate()
	{
		UINT32 uiResync = GetSettings().uiDebugResync;

		if ( uiResync != 0 && GetTickCount() - guiLastDebugResync >= uiResync * 1000 && gSends.empty() && gWaiting.empty() )
		{
			guiLastDebugResync = GetTickCount();
			std::vector<UINT8> players = ClientPlayerIDs();
			for ( size_t i = 0; i < players.size(); i++ )
				HostWant( players[i], SYNC_KIND_REPAIR, "debug resync" );
		}

		if ( gfHostSectorLoading && !gfHostSectorLoadLogged )
		{
			// The first frame after SetCurrentWorldSector: the load blocked the loop until now.
			gfHostSectorLoadLogged = TRUE;
			Log( "host: sector change to %s: loaded %u ms after SECTOR_LOADING (screen %u, pending %u)", gsHostSectorTo.c_str(),
				GetTickCount() - guiHostSectorStart, guiCurrentScreen, guiPendingScreen );
		}

		if ( !gWaiting.empty() )
		{
			std::string sReason = HostCannotSaveReason();

			if ( !sReason.empty() )
			{
				if ( sReason != gsWaitReason )
				{
					gsWaitReason = sReason;
					ShowStatus( "Sync waits: %s.", sReason.c_str() );
				}
			}
			else if ( guiSaveFailedAt == 0 || GetTickCount() - guiSaveFailedAt >= SYNC_SAVE_RETRY_MS )
			{
				gsWaitReason.clear();
				std::shared_ptr<SYNC_SNAPSHOT> pSnapshot = HostMakeSnapshot();
				if ( pSnapshot )
				{
					guiSaveFailedAt = 0;
					gpLastSnapshot = pSnapshot;
					for ( std::set<UINT8>::iterator it = gWaiting.begin(); it != gWaiting.end(); ++it )
						HostStartSend( *it, pSnapshot );
					gWaiting.clear();
					gWaitWhy.clear();
				}
				else
				{
					// The players go on waiting: after a sector change they have no other way to the new sector.
					guiSaveFailedAt = GetTickCount() | 1;
					Log( "host: no snapshot: %u player(s) go on waiting, next try in %u ms", (UINT32)gWaiting.size(), SYNC_SAVE_RETRY_MS );
					ShowStatus( "Sync: trying again in %u seconds.", SYNC_SAVE_RETRY_MS / 1000 );
				}
			}
		}

		HostPumpSends();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	enum ClientLoadState
	{
		LOAD_IDLE = 0,
		LOAD_PENDING,		// files written, waiting for a screen to load from
		LOAD_MENU,			// the main menu was asked to open the load screen
		LOAD_FADING,		// fade-out started; ClientFadeOutDone loads
	};

	static UINT32					guiRecvSyncID = 0;		// 0: nothing being received
	static UINT32					guiRecvSeq = 0;
	static UINT32					guiRecvTac = 0;
	static BOOLEAN					gfRecvMeanwhile = FALSE;
	static BOOLEAN					gfRecvPlacement = FALSE;
	static std::vector<SYNC_FILE>	gRecvFiles;
	static std::vector<UINT8>		gRecvData;
	static UINT32					guiRecvTotal = 0;
	static UINT32					guiRecvStartTime = 0;

	static UINT32								guiReadySyncID = 0;		// received, checked, not written yet
	static UINT32								guiReadySeq = 0;
	static UINT32								guiReadyTac = 0;
	static BOOLEAN								gfReadyMeanwhile = FALSE;
	static BOOLEAN								gfReadyPlacement = FALSE;
	static UINT32								guiWriteTries = 0;		// failed writes of these files
	static UINT32								guiWriteFailedAt = 0;
	static std::vector< std::pair<UINT8, std::vector<UINT8> > >	gReadyFiles;

	static ClientLoadState			geLoadState = LOAD_IDLE;
	static UINT32					guiLoadSyncID = 0;
	static BOOLEAN					gfClientHasGame = FALSE;	// client: loaded a sync of this session
	static std::map<UINT32, std::vector<UINT8> >	gSyncIndex;	// client: sync id -> the host's world index sent with it
	static UINT32					guiLoadSeq = 0;
	static UINT32					guiLoadTac = 0;
	static BOOLEAN					gfLoadMeanwhile = FALSE;
	static BOOLEAN					gfLoadPlacement = FALSE;
	static BOOLEAN					gfPlacementLoading = FALSE;	// that load runs now (PlacementAfterLoad)

	BOOLEAN PlacementAfterLoad()
	{
		return IsClient() && gfPlacementLoading;
	}
	static std::string				gsLoadWaitShown;
	static UINT32					guiLoadStartTime = 0;

	// The host's sector change: from SECTOR_LOADING until a sync newer than it is loaded.
	static BOOLEAN					gfClientSectorLoading = FALSE;
	static UINT32					guiClientSectorSeq = 0;
	static UINT32					guiClientSectorTime = 0;
	static std::string				gsClientSectorTo;
	static UINT32					guiHoldShownTime = 0;

	static void ClientDropTransfer()
	{
		guiRecvSyncID = 0;
		gRecvFiles.clear();
		std::vector<UINT8>().swap( gRecvData );
	}

	// The host holds the game until this player's SYNC_LOADED: a sync that never gets to its load is answered too.
	static void ClientReportFailed( UINT32 uiSyncID, UINT32 uiSeq, const char *pWhy )
	{
		CoopWriter failed( COOP_MSG_SYNC_LOADED, NextSeq() );

		failed.U32( uiSyncID );
		failed.U32( uiSeq );
		failed.U8( 0 );
		failed.U64( 0 );
		failed.Str( pWhy, COOP_MAX_TEXT_LENGTH );
		SendToHost( failed );
		Log( "client: sync %u given up: %s", uiSyncID, pWhy );
	}

	static void ClientTransferDone()
	{
		std::vector< std::pair<UINT8, std::vector<UINT8> > > files;
		size_t uiOffset = 0;

		for ( size_t i = 0; i < gRecvFiles.size(); i++ )
		{
			const SYNC_FILE		&file = gRecvFiles[i];
			std::vector<UINT8>	raw( file.uiRawSize );
			uLongf				uiRaw = file.uiRawSize;

			if ( uncompress( raw.data(), &uiRaw, gRecvData.data() + uiOffset, file.uiPackedSize ) != Z_OK ||
				uiRaw != file.uiRawSize || HashData( raw.data(), raw.size() ) != file.uiHash )
			{
				ShowError( "Sync: the game from the host arrived damaged." );
				ClientReportFailed( guiRecvSyncID, guiRecvSeq, "arrived damaged" );
				ClientDropTransfer();
				return;
			}
			uiOffset += file.uiPackedSize;
			files.push_back( std::make_pair( file.ubKind, std::vector<UINT8>() ) );
			files.back().second.swap( raw );
		}

		Log( "client: sync %u received, %u KB in %u ms", guiRecvSyncID, guiRecvTotal / 1024, GetTickCount() - guiRecvStartTime );
		guiReadySyncID = guiRecvSyncID;
		guiReadySeq = guiRecvSeq;
		guiReadyTac = guiRecvTac;
		gfReadyMeanwhile = gfRecvMeanwhile;
		gfReadyPlacement = gfRecvPlacement;
		guiWriteTries = 0;
		gReadyFiles.swap( files );
		ClientDropTransfer();
	}

	static void ClientHandleBegin( CoopReader &msg )
	{
		UINT32					uiSyncID = msg.U32();
		UINT32					uiSeq = msg.U32();
		UINT32					uiTac = msg.U32();
		UINT8					ubFlags = msg.U8();
		BOOLEAN					fMeanwhile = ( ubFlags & 1 ) != 0;
		BOOLEAN					fPlacement = ( ubFlags & 2 ) != 0;
		UINT8					ubFiles = msg.U8();
		std::vector<SYNC_FILE>	files;
		UINT64					uiTotal = 0;
		BOOLEAN					fHaveSave = FALSE;

		for ( UINT32 i = 0; i < ubFiles && i < SYNC_MAX_FILES; i++ )
		{
			SYNC_FILE file;
			file.ubKind = msg.U8();
			file.uiRawSize = msg.U32();
			file.uiPackedSize = msg.U32();
			file.uiHash = msg.U64();
			files.push_back( file );
			uiTotal += file.uiPackedSize;
			if ( file.ubKind > SYNC_FILE_IPQ || file.uiRawSize > SYNC_MAX_RAW )
				uiTotal = SYNC_MAX_PACKED + 1ULL;
			fHaveSave |= ( file.ubKind == SYNC_FILE_SAVE );
		}
		UINT32		uiIndexLength = 0;
		const UINT8	*pIndex = msg.Bytes( uiIndexLength, SYNC_MAX_INDEX );

		if ( !msg.OK() || uiSyncID == 0 || ubFiles > SYNC_MAX_FILES || !fHaveSave || uiTotal > SYNC_MAX_PACKED )
		{
			ShowError( "Sync: bad message from the host." );
			ClientDropTransfer();
			return;
		}

		ClientDropTransfer();
		gSyncIndex[ uiSyncID ] = std::vector<UINT8>( pIndex, pIndex + uiIndexLength );
		while ( gSyncIndex.size() > 4 )
			gSyncIndex.erase( gSyncIndex.begin() );
		guiRecvSyncID = uiSyncID;
		guiRecvSeq = uiSeq;
		guiRecvTac = uiTac;
		gfRecvMeanwhile = fMeanwhile;
		gfRecvPlacement = fPlacement;
		gRecvFiles = files;
		guiRecvTotal = (UINT32)uiTotal;
		guiRecvStartTime = GetTickCount();
		gRecvData.reserve( guiRecvTotal );
		ShowStatus( "Receiving the host's game (%u KB)...", guiRecvTotal / 1024 );
		if ( guiRecvTotal == 0 )
			ClientTransferDone();
	}

	static void ClientHandleChunk( CoopReader &msg )
	{
		UINT32		uiSyncID = msg.U32();
		UINT32		uiOffset = msg.U32();
		UINT32		uiLength = 0;
		const UINT8	*pData = msg.Bytes( uiLength, SYNC_CHUNK_BYTES );

		if ( !msg.OK() || uiSyncID != guiRecvSyncID || guiRecvSyncID == 0 )
			return;		// an older transfer, replaced
		if ( uiOffset != gRecvData.size() || uiLength > guiRecvTotal - gRecvData.size() )
		{
			ShowError( "Sync: the game from the host arrived out of order." );
			ClientDropTransfer();
			return;
		}

		gRecvData.insert( gRecvData.end(), pData, pData + uiLength );

		CoopWriter ack( COOP_MSG_SYNC_ACK, NextSeq() );
		ack.U32( uiSyncID );
		ack.U32( (UINT32)gRecvData.size() );
		SendToHost( ack );

		if ( gRecvData.size() == guiRecvTotal )
			ClientTransferDone();
	}

	// On arrival, not at the host's time: from now on nothing of the old sector is applied and no command is sent.
	static void ClientHandleSectorLoading( CoopReader &msg )
	{
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT8	ubSave = msg.U8();

		if ( !msg.OK() )
		{
			Log( "client: bad SECTOR_LOADING from the host" );
			return;
		}
		gfClientSectorLoading = TRUE;
		guiClientSectorSeq = msg.Seq();
		guiClientSectorTime = GetTickCount();
		gsClientSectorTo = StrategicSectorText( sX, sY, bZ );
		SetLoadPatience( 0, TRUE );		// the host's load blocks its loop; short again after this game's load
		if ( ubSave )
			ShopClientHostGameLoads();
		Log( "client: seq %u SECTOR_LOADING %s (%s; here: screen %u, %s loaded, queued results: %s): held until the host's game is loaded",
			msg.Seq(), gsClientSectorTo.c_str(), ubSave ? "the host loads a saved game" : "sector change", guiCurrentScreen,
			gfWorldLoaded ? StrategicSectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() : "nothing",
			ControlQueuedText().c_str() );
		ShowStatus( "The host is loading %s: its game follows, please wait.", gsClientSectorTo.c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids: orders and receipts that cross a load. Client: "/late": at the host's next load this game sends an end turn, a stance and a sleep
	// order as if given just before it, and at the sync's begin the receipt of an older sync; "/late now": an end turn outside a fight.
	// Host: "/holdorders": the clients' orders are held as during an attack, until a load.
	static BOOLEAN	gfAidLate = FALSE;

	BOOLEAN SyncAidHoldsOrders()
	{
		return gfAidHoldOrders;
	}

	static void AidEndTurn()
	{
		CoopWriter msg( COOP_MSG_CMD_END_TURN, NextSeq() );
		msg.U8( 0 );
		SendToHost( msg );
	}

	static void AidLateOrders()
	{
		AidEndTurn();
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *p = MercPtrs[ i ];
			if ( p == NULL || !p->bActive || ControlOwnerOf( p ) != LocalPlayerID() )
				continue;
			UINT16 types[2] = { COOP_MSG_CMD_STANCE, COOP_MSG_CMD_SLEEP };
			for ( int n = 0; n < 2; n++ )
			{
				CoopWriter msg( types[n], NextSeq() );
				msg.U16( i );
				msg.U32( p->uiUniqueSoldierIdValue );
				msg.U8( n == 0 ? ANIM_CROUCH : 1 );
				SendToHost( msg );
			}
			break;
		}
		Log( "client: /late: old orders sent" );
	}

	BOOLEAN SyncChatCommand( const std::string &sText )
	{
		if ( sText == "/holdorders" && IsHost() )
		{
			gfAidHoldOrders = TRUE;
			Log( "host: /holdorders: the clients' orders wait" );
			return TRUE;
		}
		if ( ( sText != "/late" && sText != "/late now" ) || !IsClient() )
			return FALSE;
		if ( sText == "/late" )
			gfAidLate = TRUE;
		else
			AidEndTurn();
		Log( "client: %s: done", sText.c_str() );
		return TRUE;
	}

	void SyncClientReceived( CoopReader &msg )
	{
		if ( gfAidLate && msg.Type() == COOP_MSG_SECTOR_LOADING )
			AidLateOrders();
		if ( gfAidLate && msg.Type() == COOP_MSG_SYNC_BEGIN )
		{
			gfAidLate = FALSE;
			CoopWriter old( COOP_MSG_SYNC_LOADED, NextSeq() );
			old.U32( guiReadySyncID != 0 ? guiReadySyncID : 1 );		// one loaded before
			old.U32( 0 );
			old.U8( 1 );
			old.U64( 0 );
			old.Str( "/late", COOP_MAX_TEXT_LENGTH );
			SendToHost( old );
		}
		if ( msg.Type() == COOP_MSG_SYNC_BEGIN )
			ClientHandleBegin( msg );
		else if ( msg.Type() == COOP_MSG_SYNC_CHUNK )
			ClientHandleChunk( msg );
		else if ( msg.Type() == COOP_MSG_SECTOR_LOADING )
			ClientHandleSectorLoading( msg );
	}

	void SyncHostPlannedForAll( const std::string &sWhy )
	{
		if ( !IsHost() || !SessionIsConnected() )
			return;
		std::vector<UINT8> players = ClientPlayerIDs();
		for ( size_t i = 0; i < players.size(); i++ )
			HostWant( players[i], SYNC_KIND_PLANNED, sWhy );
	}

	BOOLEAN SyncHostSectorLoading()
	{
		return IsHost() && gfHostSectorLoading;
	}

	BOOLEAN SyncClientSectorLoading()
	{
		return IsClient() && gfClientSectorLoading;
	}

	BOOLEAN SyncHoldsCommand( const char *pWhat )
	{
		if ( !SyncClientSectorLoading() )
			return FALSE;
		Log( "client: %s not sent: the host is loading %s", pWhat, gsClientSectorTo.c_str() );
		if ( GetTickCount() - guiHoldShownTime >= 1000 )
		{
			guiHoldShownTime = GetTickCount();
			ShowStatus( "The host is loading %s: wait for its game.", gsClientSectorTo.c_str() );
		}
		return TRUE;
	}

	void SyncRequestFromHost()
	{
		if ( !IsClient() || !SessionIsConnected() )
			return;
		CoopWriter request( COOP_MSG_SYNC_REQUEST, NextSeq() );
		SendToHost( request );
		ShowStatus( "Asked the host to send the game again." );
	}

	// The engine's fade-in after a load (DoneFadeInForSaveLoadScreen) toggles the player pause twice when the game is
	// paused (Ja2/SaveLoadScreen.cpp:2603-2607): those toggles are this game's own, not a player's pause request.
	static BOOLEAN gfInLoadFadeIn = FALSE;

	BOOLEAN SyncInLoadFadeIn()
	{
		return gfInLoadFadeIn;
	}

	static void ClientFadeInDone()
	{
		gfInLoadFadeIn = TRUE;
		DoneFadeInForSaveLoadScreen();
		gfInLoadFadeIn = FALSE;
	}

	static void ClientFadeOutDone()
	{
		gFadeInDoneCallback = NULL;
		if ( GetSettings().uiDebugLoadDelay != 0 )
			Sleep( GetSettings().uiDebugLoadDelay );
		// The engine loads the save's world (LoadSavedGame, SaveLoadGame.cpp: SetCurrentWorldSector) before it reads the
		// save's gfInMeanwhile (LoadGeneralInfo, later in the same function): single player never saves in a scene. The map
		// file's name depends on it (strategicmap.cpp: the palace's scene map is P3_m.DAT, without the queen's roof), so a
		// client loading a scene's sync took P3.DAT (the roof on the client only), and one
		// still flagged from a scene would take the scene map for a later sync of that sector. The host's value first.
#ifndef JA2UB
		if ( gfInMeanwhile != gfLoadMeanwhile )
			Log( "client: sync %u: meanwhile flag %u -> %u before the load (the host's; it picks the map file)", guiLoadSyncID,
				(UINT32)gfInMeanwhile, (UINT32)gfLoadMeanwhile );
		gfInMeanwhile = gfLoadMeanwhile;
#endif
		// a sync taken during the host's merc placement opens this player's placement screen: the load's
		// EnterSector (strategicmap.cpp) calls InitTacticalPlacementGUI instead of PrepareLoadedSector when the flag is
		// set. An open placement screen closes first (its KillTacticalPlacementGUI skips PrepareLoadedSector here).
		gfEnterTacticalPlacementGUI = gfLoadPlacement;
		gfPlacementLoading = gfLoadPlacement;
		if ( gfLoadPlacement )
			Log( "client: sync %u: taken during the host's merc placement: the load opens mine", guiLoadSyncID );
		DoneFadeOutForSaveLoadScreen();
		SetLoadPatience( 0, FALSE );

		// The engine sets this fade-in callback only after a successful load.
		BOOLEAN	fLoaded = ( gFadeInDoneCallback == DoneFadeInForSaveLoadScreen );
		// The save holds the host's pause lock (SaveGameClock, Game Clock.cpp:925): a sync taken during the host's sector
		// exit (LockPauseState 21, Strategic Exit GUI.cpp:383) or a conversation carried "locked" here, and only the host's
		// engine unlocks it (the time kind does not apply the lock: it is each side's own). Nothing on this side can hold
		// it after a load, and a lock left on stops this game from following the host off the map screen 
		// (the client stayed on the map screen, "an event has locked the time"). The engine itself unlocks only
		// a load into the map screen (DoneFadeInForSaveLoadScreen).
		if ( fLoaded && gfLockPauseState )
		{
			Log( "client: sync %u came with the host's pause lock (it holds only for the host): unlocked here", guiLoadSyncID );
			UnLockPauseState();
		}
		// The same for the host's conversation (ENGAGED_IN_CONV, set and cleared by the host's NPC logic only): a sync
		// taken during it (the rebel basement's talk, a meanwhile) would lock this player's UI for good (the cursor a
		// watch). The host's conversation does not stop the other players (the client acted during
		// Fatima's talk; a mirrored flag locked it during Ira's). Meanwhile scenes keep theirs
		// (CoopMeanwhile.cpp leaves it when the host moves on).
		if ( fLoaded && ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) && !gfInMeanwhile )
		{
			Log( "client: sync %u came with the host's conversation flag: dropped here (the host's talk does not stop this player)",
				guiLoadSyncID );
			gTacticalStatus.uiFlags &= ~ENGAGED_IN_CONV;
		}
		gfPlacementLoading = FALSE;
		if ( !fLoaded )
			gfEnterTacticalPlacementGUI = FALSE;		// not left for a later sector entry
		else if ( gfLoadPlacement && gfEnterTacticalPlacementGUI && !gfTacticalPlacementGUIActive )
		{
			// The save's soldiers are in now: this player's placement screen (EnterSector left it for here).
			SetPendingNewScreen( GAME_SCREEN );
			ShutdownCurrentPanel();		// the load made tactical's panel; the host's placement opens before it exists (pl-3)
			InitTacticalPlacementGUI();
			Log( "client: sync %u: my placement screen opened after the load", guiLoadSyncID );
		}
		if ( fLoaded )
			TalkClientSyncLoaded();		// my panel closes; the host sends OPEN again
		if ( fLoaded )
		{
			MilitiaMapClientSyncLoaded();
			HeliMapSyncLoaded();
		}
		if ( fLoaded )
			ShopClientSyncLoaded();
		UINT64	uiHash = 0;
		std::string sSummary = fLoaded ? StateSummary( uiHash ) : std::string( "load failed" );

		Log( "client: sync %u at seq %u %s in %u ms; state %s", guiLoadSyncID, guiLoadSeq, fLoaded ? "loaded" : "NOT loaded",
			GetTickCount() - guiLoadStartTime, sSummary.c_str() );
		geLoadState = LOAD_IDLE;

		if ( fLoaded && gfClientSectorLoading )
		{
			if ( (INT32)( guiLoadSeq - guiClientSectorSeq ) > 0 )
			{
				gfClientSectorLoading = FALSE;
				Log( "client: sector change to %s done: sync %u (seq %u) loaded %u ms after SECTOR_LOADING (seq %u); this game has %s; "
					"held host results before the load (dropped; kept ones newer than the save are queued again): %s", gsClientSectorTo.c_str(), guiLoadSyncID, guiLoadSeq,
					GetTickCount() - guiClientSectorTime, guiClientSectorSeq,
					gfWorldLoaded ? StrategicSectorText( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ).c_str() : "no sector",
					ControlQueuedText().c_str() );
			}
			else
				Log( "client: sync %u (seq %u) is older than the sector change (seq %u): still held", guiLoadSyncID, guiLoadSeq,
					guiClientSectorSeq );
		}

		CoopWriter loaded( COOP_MSG_SYNC_LOADED, NextSeq() );
		loaded.U32( guiLoadSyncID );
		loaded.U32( guiLoadSeq );
		loaded.U8( fLoaded ? 1 : 0 );
		loaded.U64( uiHash );
		loaded.Str( sSummary, COOP_MAX_TEXT_LENGTH );
		SendToHost( loaded );

		if ( fLoaded )
			gfClientHasGame = TRUE;
		if ( fLoaded )
			gFadeInDoneCallback = ClientFadeInDone;		// the same, marked (SyncInLoadFadeIn)
		if ( fLoaded )
		{
			ShowStatus( "Loaded the host's game." );
			ControlSyncLoaded( guiLoadSeq, guiLoadTac );
			if ( !ItemsClientBuildMap( gSyncIndex[ guiLoadSyncID ] ) )
			{
				Log( "client: the world items of the sync do not pair with the host's, asking for the game again" );
				SyncRequestFromHost();
			}
		}
	}

	// The engine's quick load (DoQuickLoad, StartFadeOutForSaveLoadScreen) with the co-op slot and our callback.
	static void ClientStartFade()
	{
		gbSaveGameArray[ COOP_SAVE_SLOT ] = TRUE;		// LoadSavedGame checks it
		gbSelectedSaveLocation = COOP_SAVE_SLOT - VAL_SLOT_START;	// the load uses VAL_SLOT_START + this

		if ( guiCurrentScreen == GAME_SCREEN )
		{
			ItemCmdsClientBeforeLoad();		// my pickup menu and my drag end first
			WorldCmdsClientBeforeLoad();	// and my door menu
			gfSaveGame = FALSE;
			gfCameDirectlyFromGame = TRUE;
			SetOptionsPreviousScreen( GAME_SCREEN );
			EscapeUILock();
			PauseTime( FALSE );
		}
		else if ( guiCurrentScreen == MAP_SCREEN )
			ItemCmdsClientBeforeLoad();		// my map screen drag and my commands in flight end too
		if ( guiCurrentScreen == SAVE_LOAD_SCREEN )
			gfExitAfterMessageBox = TRUE;
		else
			gfDoingQuickLoad = TRUE;

		// an open placement screen closes first: while it is open the game screen runs only its handler
		// and the fade-out never ends (run pl-2). Its KillTacticalPlacementGUI skips PrepareLoadedSector on a client.
		if ( gfTacticalPlacementGUIActive )
		{
			Log( "client: sync %u: my placement screen closes before the load", guiLoadSyncID );
			KillTacticalPlacementGUI();
		}
		SetLoadPatience( 0, TRUE );		// the load blocks this game's loop: no ENet traffic meanwhile
		guiLoadStartTime = GetTickCount();
		gFadeOutDoneCallback = ClientFadeOutDone;
		FadeOutNextFrame();
		gfStartedFadingOut = TRUE;
		geLoadState = LOAD_FADING;
		Log( "client: loading sync %u from screen %u", guiLoadSyncID, guiCurrentScreen );
	}

	static void ClientLoadWait( const char *pReason )
	{
		if ( gsLoadWaitShown != pReason )
		{
			gsLoadWaitShown = pReason;
			ShowStatus( "The host's game will load %s.", pReason );
		}
	}

	BOOLEAN SyncClientHasGame()
	{
		return gfClientHasGame;
	}

	BOOLEAN SyncClientBusy()
	{
		return guiRecvSyncID != 0 || guiReadySyncID != 0 || geLoadState != LOAD_IDLE || gfClientSectorLoading;
	}

	BOOLEAN MainMenuWantsLoad()

	{
		if ( geLoadState != LOAD_PENDING || guiCurrentScreen != MAINMENU_SCREEN )
			return FALSE;
		// Not in the menu's entry frame: InitMainMenu sets MAINMENU_SCREEN as the pending screen, and the game loop
		// switches to it at the next frame, after we asked for the load screen (back on the menu, no load).
		if ( guiPendingScreen != NO_PENDING_SCREEN )
			return FALSE;
		geLoadState = LOAD_MENU;
		Log( "client: main menu -> load screen" );
		return TRUE;
	}

	// One line per change of screen or load state while a load is under way (the menu -> load screen path).
	static void ClientTraceLoad()
	{
		static UINT32 uiShownScreen = (UINT32)-1;
		static int iShownState = -1;
		if ( geLoadState == LOAD_IDLE )
		{
			iShownState = -1;
			return;
		}
		if ( guiCurrentScreen == uiShownScreen && (int)geLoadState == iShownState )
			return;
		uiShownScreen = guiCurrentScreen;
		iShownState = (int)geLoadState;
		Log( "client load: state %d on screen %u (previous %u; load screen entry %d, buttons %d, exit to %u)", iShownState,
			guiCurrentScreen, guiPreviousScreen, gfSaveLoadScreenEntry, gfSaveLoadScreenButtonsCreated, guiSaveLoadExitScreen );
	}

	static void ClientUpdate()
	{
		// A finished transfer is written only while no load is about to read the files.
		if ( guiReadySyncID != 0 && geLoadState != LOAD_FADING &&
			( guiWriteTries == 0 || GetTickCount() - guiWriteFailedAt >= SYNC_WRITE_RETRY_MS ) )
		{
			BOOLEAN fOK = TRUE;
			BOOLEAN fHaveIPQ = FALSE;

			for ( size_t i = 0; i < gReadyFiles.size() && fOK; i++ )
			{
				fOK = WriteWholeFile( SyncFileName( gReadyFiles[i].first ), gReadyFiles[i].second );
				fHaveIPQ |= ( gReadyFiles[i].first == SYNC_FILE_IPQ );
			}
			// No stale inventory pool file from an earlier sync.
			std::string sIPQ = SyncFileName( SYNC_FILE_IPQ );
			if ( fOK && !fHaveIPQ && FileExists( (STR)sIPQ.c_str() ) )
				fOK = DeleteWholeFile( sIPQ );

			if ( fOK )
			{
				guiLoadSyncID = guiReadySyncID;
				guiLoadSeq = guiReadySeq;
				guiLoadTac = guiReadyTac;
				gfLoadMeanwhile = gfReadyMeanwhile;
				gfLoadPlacement = gfReadyPlacement;
				gsLoadWaitShown.clear();
				if ( geLoadState == LOAD_IDLE )
					geLoadState = LOAD_PENDING;
			}
			else
			{
				// An older sync still waiting for its load would read half-written files.
				if ( geLoadState == LOAD_PENDING || geLoadState == LOAD_MENU )
					geLoadState = LOAD_IDLE;
				guiWriteTries++;
				guiWriteFailedAt = GetTickCount();
				Log( "client: sync %u not written to the save folder (try %u of %u)", guiReadySyncID, guiWriteTries, SYNC_WRITE_TRIES );
				if ( guiWriteTries == 1 )
					ShowError( "Sync: cannot write the game from the host to the save folder; trying again." );
				if ( guiWriteTries >= SYNC_WRITE_TRIES )
				{
					ShowError( "Sync: cannot write the game from the host. Free the save folder, then type /sync." );
					ClientReportFailed( guiReadySyncID, guiReadySeq, "cannot write the save folder" );
				}
			}

			if ( fOK || guiWriteTries >= SYNC_WRITE_TRIES )
			{
				guiReadySyncID = 0;
				gReadyFiles.clear();
			}
		}

		ClientTraceLoad();
		if ( geLoadState == LOAD_MENU && guiCurrentScreen != MAINMENU_SCREEN && guiCurrentScreen != SAVE_LOAD_SCREEN )
			geLoadState = LOAD_PENDING;		// the menu went elsewhere

		if ( geLoadState != LOAD_PENDING && geLoadState != LOAD_MENU )
			return;
		if ( gfInMsgBox || gfStartedFadingOut )
			return ClientLoadWait( "when the message box is closed" );

		switch ( guiCurrentScreen )
		{
			case MAINMENU_SCREEN:
				break;		// MainMenuWantsLoad, from the main menu's own loop

			case COOP_SCREEN:
				break;		// the co-op screen goes to the main menu (CoopScreen.cpp)

			case SAVE_LOAD_SCREEN:
				if ( !gfSaveLoadScreenEntry )
					ClientStartFade();
				break;

			case GAME_SCREEN:
				// lines the host skipped are heard to their end here first; the host's load hold waits. Not with my
				// placement screen open: nobody talks under it (CoopQuotes.cpp keeps the lines for after the load).
				if ( !gfTacticalPlacementGUIActive && TalkClientLinesLeft() )
					ClientLoadWait( "after the last lines" );
				else
					ClientStartFade();
				break;

			case MAP_SCREEN:
				// An item on my cursor keeps the map screen busy, and it could not be put down any more (SyncHoldsCommand): it
				// ends here, as the load ends it; what the host holds for me comes again after the load.
				if ( gpItemPointer != NULL )
					ItemCmdsClientBeforeLoad();
				if ( TalkClientLinesLeft() )
					ClientLoadWait( "after the last lines" );
				else if ( AllowedToExitFromMapscreenTo( MAP_EXIT_TO_LOAD ) )
					ClientStartFade();
				else
					ClientLoadWait( "when the map screen is free" );
				break;

			case LAPTOP_SCREEN:
				// The engine loads a game only from outside the laptop (LeaveLapTopScreen tidies it up): it closes as by
				// its exit button (Laptop/laptop.cpp:3073 sets fExitingLaptopFlag; :2511 LeaveLapTopScreen -> the map screen), and
				// the load starts from the map screen (closed the same way when the host goes to tactical).
				// the laptop is not closed; everyone waits until this player
				// leaves it (an alert on the laptop). The new-game laptop can not be left (ClientRefusesLaptopExit): closed.
				if ( !LaptopSaveInfo.gfNewGameLaptop )
				{
					static UINT32 uiAlertSync = 0;
					if ( uiAlertSync != guiLoadSyncID )
					{
						uiAlertSync = guiLoadSyncID;
						Log( "client: the host's game (sync %u) waits until I leave the laptop", guiLoadSyncID );
						StrategicAlert( "The host's game is ready to load: everyone waits until you leave the laptop." );
					}
					ClientLoadWait( "when you leave the laptop" );
					break;
				}
				if ( !fExitingLaptopFlag )
				{
					fExitingLaptopFlag = TRUE;
					Log( "client: closing my laptop to load the host's game (sync %u)", guiLoadSyncID );
				}
				ClientLoadWait( "when the laptop is closed" );
				break;

			default:
				ClientLoadWait( "after you leave this screen" );
				break;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// One soldier, as the savegame stores it (SaveSoldierStructure / LoadSoldierStructure, per soldier, without
	// the strategic path: only non-player soldiers are sent this way for now, and they have none).

	BOOLEAN SyncSoldierToBytes( SOLDIERTYPE *pSoldier, std::vector<UINT8> &data )
	{
		// The engine writes a soldier only to a file (OBJECTTYPE::Save and friends): write one, read it back.
		std::string	sName = SyncFileName( SYNC_FILE_SAVE ) + SOLDIER_SUFFIX;
		UINT32		uiWritten = 0;
		UINT8		ubKeys = pSoldier->pKeyRing != NULL ? 1 : 0;

		if ( FileExists( (STR)sName.c_str() ) && !FileDelete( (STR)sName.c_str() ) )
			return FALSE;
		HWFILE hFile = FileOpen( (STR)sName.c_str(), FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE );
		if ( !hFile )
			return FALSE;
		BOOLEAN fOK = pSoldier->Save( hFile ) && FileWrite( hFile, &ubKeys, 1, &uiWritten ) && uiWritten == 1;
		if ( fOK && ubKeys )
			fOK = FileWrite( hFile, pSoldier->pKeyRing, NUM_KEYS * sizeof( KEY_ON_RING ), &uiWritten ) && uiWritten == NUM_KEYS * sizeof( KEY_ON_RING );
		FileClose( hFile );
		return fOK && ReadWholeFile( sName, data );
	}

	// The soldier in the data, not in the game: the host's pointers cleared, nothing made or placed.
	static std::unique_ptr<SOLDIERTYPE> ReadSoldier( const UINT8 *pData, UINT32 uiLength, std::vector<KEY_ON_RING> &keys, UINT8 &ubKeys )
	{
		std::vector<CHAR8>				buffer( (const CHAR8 *)pData, (const CHAR8 *)pData + uiLength );
		std::unique_ptr<SOLDIERTYPE>	pSaved( new SOLDIERTYPE );
		CHAR8							*pBuffer = buffer.data();

		keys.assign( NUM_KEYS, KEY_ON_RING() );
		ubKeys = 0;

		// The savegame reader reads from the load buffer the globals describe.
		CHAR8	*pOldStart = gpLoadBufferStart;
		INT32	iOldSize = giLoadBufferSize;
		UINT32	uiOldVersion = guiCurrentSaveGameVersion;
		BOOLEAN	fOldFailed = gfBufferLoadFailed;

		gpLoadBufferStart = pBuffer;
		giLoadBufferSize = (INT32)buffer.size();
		guiCurrentSaveGameVersion = SAVE_GAME_VERSION;
		gfBufferLoadFailed = FALSE;

		BOOLEAN fOK = !buffer.empty() && pSaved->Load( &pBuffer ) && !gfBufferLoadFailed &&
			LoadDataFromBuffer( &ubKeys, pBuffer, 1, "coop soldier keys flag" ) &&
			( !ubKeys || LoadDataFromBuffer( keys.data(), pBuffer, NUM_KEYS * sizeof( KEY_ON_RING ), "coop soldier keys" ) );

		gpLoadBufferStart = pOldStart;
		giLoadBufferSize = iOldSize;
		guiCurrentSaveGameVersion = uiOldVersion;
		gfBufferLoadFailed = fOldFailed;

		if ( !fOK || (UINT16)pSaved->ubID >= TOTAL_SOLDIERS || pSaved->bTeam < 0 || pSaved->bTeam >= MAXTEAMS )
		{
			Log( "client: soldier data (%u bytes) could not be read", uiLength );
			return std::unique_ptr<SOLDIERTYPE>();
		}

		// As LoadSoldierStructure: the pointers in the data are the host's.
		SOLDIERTYPE &saved = *pSaved;
		saved.pTempObject = NULL;
		saved.pKeyRing = NULL;
		saved.p8BPPPalette = NULL;
		saved.p16BPPPalette = NULL;
		memset( saved.pShades, 0, sizeof(UINT16*) * NUM_SOLDIER_SHADES );
		memset( saved.pGlowShades, 0, sizeof(UINT16*) * 20 );
		saved.pCurrentShade = NULL;
		saved.pThrowParams = NULL;
		saved.pLevelNode = NULL;
		saved.pExternShadowLevelNode = NULL;
		saved.pRoofUILevelNode = NULL;
		saved.pBackGround = NULL;
		saved.pZBackground = NULL;
		saved.pForcedShade = NULL;
		saved.pMercPath = NULL;
		memset( saved.pEffectShades, 0, sizeof(UINT16*) * NUM_SOLDIER_EFFECTSHADES );
		return pSaved;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// One merc profile, as the savegame stores it (SaveMercProfiles: MERCPROFILESTRUCT::Save; LoadSavedMercProfiles:
	// Load( buffer, false, false, true )), with MERC_NEW. An IMP's profile exists only on the host
	// after its creation (name, stats, face, voice, traits); the clients' faces, personnel page and IMP email read it.

	BOOLEAN SyncProfileToBytes( UINT8 ubProfile, std::vector<UINT8> &data )
	{
		// As SyncSoldierToBytes: the engine writes a profile only to a file.
		std::string sName = SyncFileName( SYNC_FILE_SAVE ) + PROFILE_SUFFIX;

		if ( FileExists( (STR)sName.c_str() ) && !FileDelete( (STR)sName.c_str() ) )
			return FALSE;
		HWFILE hFile = FileOpen( (STR)sName.c_str(), FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE );
		if ( !hFile )
			return FALSE;
		BOOLEAN fOK = gMercProfiles[ ubProfile ].Save( hFile );
		FileClose( hFile );
		return fOK && ReadWholeFile( sName, data );
	}

	BOOLEAN SyncProfileFromBytes( UINT8 ubProfile, const UINT8 *pData, UINT32 uiLength )
	{
		std::vector<CHAR8>	buffer( (const CHAR8 *)pData, (const CHAR8 *)pData + uiLength );
		CHAR8				*pBuffer = buffer.data();
		MERCPROFILESTRUCT	profile;

		// The savegame reader reads from the load buffer the globals describe (bug 2).
		CHAR8	*pOldStart = gpLoadBufferStart;
		INT32	iOldSize = giLoadBufferSize;
		UINT32	uiOldVersion = guiCurrentSaveGameVersion;
		BOOLEAN	fOldFailed = gfBufferLoadFailed;

		gpLoadBufferStart = pBuffer;
		giLoadBufferSize = (INT32)buffer.size();
		guiCurrentSaveGameVersion = SAVE_GAME_VERSION;
		gfBufferLoadFailed = FALSE;

		BOOLEAN fOK = !buffer.empty() && profile.Load( &pBuffer, false, false, true ) && !gfBufferLoadFailed;

		gpLoadBufferStart = pOldStart;
		giLoadBufferSize = iOldSize;
		guiCurrentSaveGameVersion = uiOldVersion;
		gfBufferLoadFailed = fOldFailed;

		if ( !fOK )
			return FALSE;
		gMercProfiles[ ubProfile ] = profile;		// only a whole read replaces it
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// One item (an inventory slot), as the savegame stores it (OBJECTTYPE::Save / Load): replication step R3.

	BOOLEAN SyncObjectToBytes( OBJECTTYPE &obj, std::vector<UINT8> &data )
	{
		// As SyncSoldierToBytes: the engine writes an item only to a file.
		std::string sName = SyncFileName( SYNC_FILE_SAVE ) + OBJECT_SUFFIX;

		if ( FileExists( (STR)sName.c_str() ) && !FileDelete( (STR)sName.c_str() ) )
			return FALSE;
		HWFILE hFile = FileOpen( (STR)sName.c_str(), FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE );
		if ( !hFile )
			return FALSE;
		BOOLEAN fOK = obj.Save( hFile, false );
		FileClose( hFile );
		return fOK && ReadWholeFile( sName, data );
	}

	// Reading an item pushes a new LBENODE for each of its active LBE objects (OBJECTTYPE::Load), and the engine never
	// erases nodes (ObjectData::DeleteLBE returns at once); GetLBEPointer finds the first node with the id. So the
	// older nodes with the ids just read are erased here: the item then finds the node it came with.
	BOOLEAN SyncObjectFromBytes( const UINT8 *pData, UINT32 uiLength, OBJECTTYPE &obj )
	{
		std::vector<CHAR8>	buffer( (const CHAR8 *)pData, (const CHAR8 *)pData + uiLength );
		CHAR8				*pBuffer = buffer.data();
		size_t				uiNodesBefore = LBEArray.size();

		CHAR8	*pOldStart = gpLoadBufferStart;
		INT32	iOldSize = giLoadBufferSize;
		UINT32	uiOldVersion = guiCurrentSaveGameVersion;
		BOOLEAN	fOldFailed = gfBufferLoadFailed;

		gpLoadBufferStart = pBuffer;
		giLoadBufferSize = (INT32)buffer.size();
		guiCurrentSaveGameVersion = SAVE_GAME_VERSION;
		gfBufferLoadFailed = FALSE;

		BOOLEAN fOK = !buffer.empty() && obj.Load( &pBuffer ) && !gfBufferLoadFailed;

		gpLoadBufferStart = pOldStart;
		giLoadBufferSize = iOldSize;
		guiCurrentSaveGameVersion = uiOldVersion;
		gfBufferLoadFailed = fOldFailed;

		// The nodes just read are at the end of the list.
		std::list<LBENODE>::iterator itNew = LBEArray.begin();
		std::advance( itNew, (std::min)( uiNodesBefore, LBEArray.size() ) );
		for ( std::list<LBENODE>::iterator it = itNew; it != LBEArray.end(); ++it )
		{
			for ( std::list<LBENODE>::iterator old = LBEArray.begin(); old != itNew; )
			{
				if ( old->uniqueID == it->uniqueID )
					old = LBEArray.erase( old );
				else
					++old;
			}
		}
		return fOK;
	}

	SOLDIERTYPE *SyncSoldierFromBytes( const UINT8 *pData, UINT32 uiLength )
	{
		std::vector<KEY_ON_RING>		keys;
		UINT8							ubKeys = 0;
		std::unique_ptr<SOLDIERTYPE>	pSaved = ReadSoldier( pData, uiLength, keys, ubKeys );

		if ( !pSaved )
			return NULL;

		SOLDIERTYPE &saved = *pSaved;

		// Whoever has this slot here goes (the caller checked it is not the same soldier).
		if ( MercPtrs[ saved.ubID ]->bActive )
			TacticalRemoveSoldier( saved.ubID );

		SOLDIERCREATE_STRUCT	createStruct;
		SoldierID				usID;

		createStruct.bTeam = saved.bTeam;
		createStruct.ubProfile = saved.ubProfile;
		createStruct.fUseExistingSoldier = TRUE;
		createStruct.pExistingSoldier = &saved;
		SOLDIERTYPE *pSoldier = TacticalCreateSoldier( &createStruct, &usID );
		if ( pSoldier == NULL )
		{
			Log( "client: soldier %u could not be created", (UINT16)saved.ubID );
			return NULL;
		}
		if ( ubKeys && pSoldier->pKeyRing != NULL )
			memcpy( pSoldier->pKeyRing, keys.data(), NUM_KEYS * sizeof( KEY_ON_RING ) );
		return pSoldier;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void SyncUpdate()
	{
		if ( IsHost() )
		{
			HostUpdate();
			HoldUpdate();
		}
		else if ( IsClient() )
			ClientUpdate();
	}

	void SyncStop()
	{
		gLoadHold.clear();
		gfHoldPaused = FALSE;
		guiHoldStart = 0;
		gsHoldShown.clear();
		gOldGame.clear();
		gNewestSync.clear();
		gfAidLate = gfAidHoldOrders = FALSE;
		gSends.clear();
		gWaiting.clear();
		gWaitWhy.clear();
		gfHostSectorLoading = FALSE;
		gHeldEvents.clear();
		gsWaitReason.clear();
		guiSaveFailedAt = 0;
		gpLastSnapshot.reset();
		ClientDropTransfer();
		gReadyFiles.clear();
		guiReadySyncID = 0;
		gfClientSectorLoading = FALSE;
		gfClientHasGame = FALSE;
		if ( geLoadState != LOAD_FADING )		// a load already fading out finishes (its callback is set)
			geLoadState = LOAD_IDLE;
	}

	BOOLEAN SyncClientLoadPending()
	{
		return geLoadState == LOAD_PENDING;
	}
}
