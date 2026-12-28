#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdarg.h>
#include <ctype.h>
#include <stdio.h>
#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "Handle Items.h"
#include "Handle UI.h"
#include "Interface.h"
#include "Vehicles.h"
#include "input.h"
#include "english.h"
#include "Items.h"
#include "Structure Wrap.h"
#include "Text.h"
#include "Isometric Utils.h"
#include "jascreens.h"
#include "Map Information.h"
#include "Overhead.h"
#include "PATHAI.H"
#include "Points.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Functions.h"
#include "Soldier Profile.h"
#include "TeamTurns.h"
#include "opplist.h"
#include "ai.h"
#include "worlddef.h"
#include "worldman.h"
#include "Soldier macros.h"

// Who controls which merc, and the move, stance and turn commands (plan steps 4 and 5b).
//
// The host keeps the table: merc (by profile) -> player. A merc not in it belongs to the host, so a game opened to
// co-op starts with every merc on the host, and a leaving player's mercs go back to it. The table is not part of
// the savegame; the host sends it to every client when it changes and when a client joins.
// Only a merc's player may select it and give it orders (MaySelect, NewPath, UIStanceChange), on the host too.
//
// Orders: on a client, the UI's order for one of the player's mercs becomes a command to the host instead
// (CMD_MOVE, CMD_STANCE, CMD_TURN). The host runs it like its own UI would. Every path the host's engine plots for any
// soldier (player mercs, whoever ordered it, and the AI's soldiers) goes to the clients as MOVE (start tile, the
// call's arguments, the resulting path). A client replays the same engine call, from the host's start tile, and
// takes the host's path if its own differs. Paths the client's engine plots without an order (e.g. around a blocked
// tile) still happen locally; the host's tiles (CoopWorld.cpp) correct them. Stance and turn commands are not
// replayed (since netcode 3c): the clients see their result as ANIM and DIR (CoopAnim.cpp).
//
// Every command gets one CMD_RESULT back (done or refused, with the reason). In turn-based combat the host checks
// what the single-player UI ensures by locking itself: the players' turn, no attack under way,
// a merc an interrupt left out (bMoved) may not act, and for a move the action points for the first step
// (SelectedMercCanAffordMove). The engine's own lines while the host runs a client's command (not enough action
// points, cannot change stance, ...) are not shown on the host: they go into the result (ScreenMsgCaptured). A
// client's UI locks itself for a turn-based move (SetUIBusy); the host's STOP unlocks it, a refusal too.
//
// Attacks (CMD_ATTACK): a client's attack with a gun or in melee goes to the host with
// what the UI chose (UIHandleMercAttack, Handle UI.cpp): the soldier under the cursor, target tile and level, the
// clicked tile, the item in hand, aim, weapon mode, burst and autofire count, aimed body part, spread, and whether
// the client was in turn-based combat. The host sets these on its soldier, runs the UI's real-time part outside
// combat (NPCFirstDraw, no new shot during a fire animation, aim at the allowed maximum) and calls HandleItem as its
// own UI does; the clients see the result (MOVE for a walk to a melee target, ANIM, BULLET, HIT, COMBAT when combat
// starts, ...). An order from the other mode (combat started or ended on the way) is refused. AttackRefusal lists
// what stays refused. In turn-based combat the client's UI locks itself on sending (as HandleItem's SetUIBusy does
// in single player) and unlocks on a refusal or when the host's attack is over (attack busy back to 0 in COMBAT);
// in real time single player does not lock. Queue: while an attack resolves on the host (ubAttackBusyCount > 0, turn-based), every
// command is held and run in order once it is over (single player's UI is locked then); the player gets "queued".
//
// Order of things on a client: the host's results (MOVE, TILE, STOP, SIGHT, ANIM, DIR, VITALS, SOLDIER_NEW/GONE,
// CLOCK, NOISE, QUOTE) go into the playback queue and are applied in order once the client's tactical
// time reaches the host's tactical time of the message (CoopPlayback.cpp). Most are also kept for a while: after
// loading a sync taken at seq N, those newer than N are queued again (the save does not have them). While a sync
// arrives or loads, the queue waits.
//
// pick up, drop, give and throw (CMD_PICKUP, CMD_PICKUP_CHOICE, CMD_ITEM_DROP, CMD_ITEM_GIVE, CMD_THROW) run
// through HostRunCommand like the others (result, capture, hold) but live in CoopItemCmds.cpp.

//
// Chat commands: "/give <merc|all> <player>" (host), "/mercs" (anyone: each merc's player, tile and stance),
// "/move <merc> <x> <y>" (test aid: a move order without the UI).


// Engine state without a header (Tactical/Soldier Control.cpp): the UI's "move everyone" plots through people.
extern BOOLEAN gfGetNewPathThroughPeople;
// Engine functions without a header (Tactical/Handle UI.cpp): the look command for one merc; the UI's action point
// check for a stance change in turn-based combat (shows "not enough action points").
BOOLEAN MakeSoldierTurn( SOLDIERTYPE *pSoldier, INT16 sXPos, INT16 sYPos );
BOOLEAN SoldierCanAffordNewStance( SOLDIERTYPE *pSoldier, UINT8 ubDesiredStance );
void SetUIbasedOnStance( SOLDIERTYPE *pSoldier, INT8 bNewStance );

#define MAX_KEPT_WORLD_MSGS		4096
#define REFUSE_MSG_INTERVAL		2000		// ms between "not your merc" lines for the same soldier
#define MAX_HELD_CMDS			16			// host: commands held while an attack resolves, all players

UINT32 UIHandleLAEndLockOurTurn( UI_EVENT *pUIEvent );		// Handle UI.cpp
namespace coop
{
	enum CmdResult		// CMD_RESULT's state
	{
		CMD_REFUSED = 0,
		CMD_DONE,
		CMD_QUEUED,		// held while an attack resolves; the result follows
	};

	static std::map<UINT8, UINT8>	gOwners;				// profile -> player; missing: the host (0)
	static std::map<std::string, std::vector<UINT8> >	gLeftOwners;	// host: a left player's name (lower case) -> its mercs' profiles
	static UINT32					guiApplying = 0;		// > 0: running an approved command or a host result
	static std::set<UINT16>			gHostInPath;			// host: soldiers whose path call NewPath runs now
	static std::set<UINT16>			gHostAnimInPath;		// host: their animation changed during that call (ANIM after the MOVE)
	static std::set<UINT16>			gHostInStance;
	static std::set<UINT16>			gHostInTurn;
	static BOOLEAN					gfReselect = FALSE;		// select one of my mercs when I can
	static UINT32					guiLastRefuseTime = 0;
	static UINT16					gusLastRefuseSoldier = 0xFFFF;
	static BOOLEAN					gfCapturing = FALSE;	// host: running a client's command; the engine's lines go to it
	static std::string				gsResultBox;			// host: a box the engine opened for that command (HostResultBox)
	static UINT8						gubCapturingFor = 0;	// host: the player whose command runs (ControlHostRunningFor)
	static std::vector<std::string>	gCaptured;

	struct HELD_CMD
	{
		UINT8				ubPlayer;
		std::vector<UINT8>	data;
	};
	static std::deque<HELD_CMD>		gHeld;					// host: commands held while an attack resolves, in order
	static BOOLEAN					gfHostInAttack = FALSE;	// host: HandleItem runs a client's attack now
	static INT32					gsAttackMapPos = 0;		// host: that attack's clicked tile (HandleItem's mouse tile)
	enum { MOVE_PLAIN, MOVE_RESTART, MOVE_CONTINUE };			// CMD_MOVE's kind: the path call's restart flag, or a stopped walk that goes on
	static UINT16					gusOwnAttacker = 0xFFFF;	// client: my merc whose attack order is under way
	static BOOLEAN					gfOwnAttackRun = FALSE;	// client: the host has run it (its attack busy ends it)
	static UINT32					guiOwnAttackSeq = 0;	// client: the seq of the host's answer to it (a UI_FREE after it is its own)
	static std::map<UINT16, UINT32>	gWalkLock;				// client: my merc walking in turn-based combat -> the answer's seq (0: none yet)
	// the general turn-based UI lock (every turn-based order locks the issuing
	// player's UI as in single player, client side only). Moves and attacks keep their own lock (STOP, COMBAT).
	static UINT16					gusUILock = 0xFFFF;		// client: my merc whose order locked my UI
	// Client: the stance each of my CMD_STANCE orders asked for, until the host's answer.
	static std::map<UINT16, INT8>	gPendingStance;
	static UINT16					gusUILockCmd = 0;		// client: that order's type
	static std::map< std::pair<UINT16, UINT16>, UINT32 >	gNewestOrder;	// client: order type and soldier -> my newest one's number (CMD_RESULT names the one it answers)
	static BOOLEAN					gfUILockFreeing = FALSE;	// client: my own UnSetUIBusy for it runs
	static std::map<UINT16, UINT8>	gHostUIBusy;			// host: a client's merc the engine locked (SetUIBusy) -> its player

	struct WORLD_MSG
	{
		UINT32				uiSeq;
		std::vector<UINT8>	data;
	};
	static std::deque<WORLD_MSG>	gWorldMsgs;				// client: the host's kept results, newest last
	static std::deque<WORLD_MSG>	gPlayback;				// client: results to apply, in order; uiSeq = Th here
	static WORLD_MSG				gLastClock;				// client: the newest CLOCK (uiSeq = its seq; data empty: none)

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Table

	// A vehicle's driver (it alone moves the vehicle). NULL: nobody at the wheel.
	static SOLDIERTYPE *DriverOf( SOLDIERTYPE *pVehicle )
	{
		if ( pVehicleList == NULL || pVehicle->bVehicleID < 0 || pVehicle->bVehicleID >= ubNumberOfVehicles )
			return NULL;
		UINT16 usDriver = (UINT16)pVehicleList[ pVehicle->bVehicleID ].ubDriver;
		SOLDIERTYPE *pDriver = usDriver < TOTAL_SOLDIERS ? MercPtrs[ usDriver ] : NULL;
		return pDriver != NULL && pDriver->bActive && !( pDriver->flags.uiStatusFlags & SOLDIER_VEHICLE ) ? pDriver : NULL;
	}

	// A vehicle is its driver's player's; without a driver the host's, and nobody can move it.
	static UINT8 OwnerOf( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE )
		{
			SOLDIERTYPE *pDriver = DriverOf( pSoldier );
			if ( pDriver == NULL )
				return 0;
			pSoldier = pDriver;
		}
		if ( pSoldier->ubProfile == NO_PROFILE )
			return 0;
		std::map<UINT8, UINT8>::iterator it = gOwners.find( pSoldier->ubProfile );
		return it != gOwners.end() ? it->second : 0;
	}

	static std::string SoldierName( SOLDIERTYPE *pSoldier )
	{
		return WideToUtf8( pSoldier->GetName() );
	}

	// Why a merc or vehicle is not this player's.
	static std::string OwnedText( SOLDIERTYPE *pSoldier )
	{
		std::string sOwner = PlayerName( OwnerOf( pSoldier ) );
		if ( !( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) )
			return SoldierName( pSoldier ) + " is " + sOwner + "'s merc.";
		if ( DriverOf( pSoldier ) == NULL )
			return "Nobody is at the wheel of " + SoldierName( pSoldier ) + ".";
		return SoldierName( pSoldier ) + " is driven by " + sOwner + "'s " + SoldierName( DriverOf( pSoldier ) ) + ".";
	}

	// A merc of the players' team, in the game.
	static SOLDIERTYPE *PlayerMerc( UINT16 usSoldierID )
	{
		if ( usSoldierID >= TOTAL_SOLDIERS )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ usSoldierID ];
		if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM )
			return NULL;
		return pSoldier;
	}

	// Hooks do nothing with co-op off, and on a client that is not (or no longer) in a game: it plays alone.
	static BOOLEAN HooksOn()
	{
		return IsHost() || ( IsClient() && SessionIsConnected() );
	}

	static void ShowRefused( SOLDIERTYPE *pSoldier )
	{
		UINT32 uiNow = GetTickCount();

		if ( pSoldier->ubID == gusLastRefuseSoldier && uiNow - guiLastRefuseTime < REFUSE_MSG_INTERVAL )
			return;
		gusLastRefuseSoldier = pSoldier->ubID;
		guiLastRefuseTime = uiNow;
		ShowStatus( "%s", OwnedText( pSoldier ).c_str() );
	}

	static std::string LowerName( const std::string &sName )
	{
		std::string sLower = sName;
		for ( size_t i = 0; i < sLower.size(); i++ )
			sLower[i] = (char)tolower( (unsigned char)sLower[i] );
		return sLower;
	}

	static void HostSendTable()
	{
		CoopWriter msg( COOP_MSG_CONTROL, NextSeq() );

		msg.U8( (UINT8)gOwners.size() );
		for ( std::map<UINT8, UINT8>::iterator it = gOwners.begin(); it != gOwners.end(); ++it )
		{
			msg.U8( it->first );
			msg.U8( it->second );
		}
		SendToClients( msg );
	}

	static void SetOwner( UINT8 ubProfile, UINT8 ubPlayer )
	{
		if ( ubPlayer == 0 )
			gOwners.erase( ubProfile );
		else
			gOwners[ ubProfile ] = ubPlayer;
		gfReselect = TRUE;
	}

	// Host: the player who hired a merc controls it; the table goes to everyone, as after "/give".
	void ControlSetOwner( UINT8 ubProfile, UINT8 ubPlayer )
	{
		SetOwner( ubProfile, ubPlayer );
		HostSendTable();
		Log( "host: %s is now controlled by %s", WideToUtf8( gMercProfiles[ ubProfile ].zNickname ).c_str(), PlayerName( ubPlayer ).c_str() );
	}

	// the Co-op site's "Give to": the host gives any merc, a client only its own. The host's own
	// click runs this too; a client's comes as CMD_CONTROL. "": done (the table goes to everyone), else why not.
	std::string ControlGive( UINT8 ubAsker, UINT8 ubProfile, UINT8 ubTo )
	{
		SOLDIERTYPE *pSoldier = NULL;

		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pMerc = PlayerMerc( i );
			if ( pMerc != NULL && pMerc->ubProfile == ubProfile && ubProfile != NO_PROFILE )
				pSoldier = pMerc;
		}
		if ( pSoldier == NULL )
			return "That merc is not on the team.";
		std::vector<UINT8> players = ClientPlayerIDs();
		players.push_back( 0 );
		if ( std::find( players.begin(), players.end(), ubTo ) == players.end() )
			return "That player is not in the game.";
		UINT8 ubOwner = OwnerOf( pSoldier );
		if ( ubAsker != 0 && ubOwner != ubAsker )
			return SoldierName( pSoldier ) + " is " + PlayerName( ubOwner ) + "'s merc; only " + PlayerName( ubOwner ) +
				" or the host can give it away.";
		if ( ubOwner == ubTo )
			return "";
		SetOwner( ubProfile, ubTo );
		HostSendTable();
		Log( "host: %s given by player %u from player %u to player %u", SoldierName( pSoldier ).c_str(), ubAsker, ubOwner, ubTo );
		std::string sLine = SoldierName( pSoldier ) + " is now controlled by " + PlayerName( ubTo ) + ".";
		ShowStatus( "%s", sLine.c_str() );
		for ( size_t i = 0; i < players.size(); i++ )
		{
			UINT8 ubPlayer = players[i];
			if ( ubPlayer != 0 && ( ubPlayer == ubAsker || ubPlayer == ubOwner || ubPlayer == ubTo ) )
				SendNotice( ubPlayer, "%s", sLine.c_str() );
		}
		return "";
	}

	void ControlHostGiveReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		UINT8 ubProfile = msg.U8();
		UINT8 ubTo = msg.U8();

		if ( !msg.OK() )
			return;
		std::string sWhy = ControlGive( ubPlayer, ubProfile, ubTo );
		if ( !sWhy.empty() )
		{
			Log( "host: give from player %u refused: %s", ubPlayer, sWhy.c_str() );
			SendNotice( ubPlayer, "%s", sWhy.c_str() );
		}
	}

	void ControlRequestGive( UINT8 ubProfile, UINT8 ubTo )
	{
		if ( IsHost() )
		{
			std::string sWhy = ControlGive( 0, ubProfile, ubTo );
			if ( !sWhy.empty() )
				ShowStatus( "%s", sWhy.c_str() );
		}
		else if ( IsClient() && SessionIsConnected() )
		{
			CoopWriter msg( COOP_MSG_CMD_CONTROL, NextSeq() );
			msg.U8( ubProfile );
			msg.U8( ubTo );
			SendToHost( msg );
			Log( "client: asks to give profile %u to player %u", ubProfile, ubTo );
		}
	}

	// The control table as the Co-op site shows it: the player who controls that profile (0: the host).
	UINT8 ControlOwnerOfProfile( UINT8 ubProfile )
	{
		std::map<UINT8, UINT8>::iterator it = gOwners.find( ubProfile );
		return it != gOwners.end() ? it->second : 0;
	}

	void ControlPlayerJoined( UINT8 ubPlayer )
	{
		// a player who comes back under the same name gets its mercs back, those the host still
		// controls (not given to someone else in between), while the session lives.
		std::map<std::string, std::vector<UINT8> >::iterator itLeft = gLeftOwners.find( LowerName( PlayerName( ubPlayer ) ) );
		if ( itLeft != gLeftOwners.end() )
		{
			UINT32 uiBack = 0;
			for ( size_t i = 0; i < itLeft->second.size(); i++ )
			{
				if ( gOwners.count( itLeft->second[i] ) == 0 )
				{
					SetOwner( itLeft->second[i], ubPlayer );
					uiBack++;
				}
			}
			gLeftOwners.erase( itLeft );
			if ( uiBack )
			{
				Log( "host: %u merc(s) back to player %u (%s, rejoined)", uiBack, ubPlayer, PlayerName( ubPlayer ).c_str() );
				ShowStatus( "%s is back and controls %u merc(s) again.", PlayerName( ubPlayer ).c_str(), uiBack );
			}
		}
		// Everyone gets it; simpler than a message for one player, and the table is small.
		HostSendTable();
		Log( "host: control table (%u entries) sent after player %u joined", (UINT32)gOwners.size(), ubPlayer );
	}

	void ControlPlayerLeft( UINT8 ubPlayer, const std::string &sName )
	{
		BOOLEAN fChanged = FALSE;

		TalkPlayerLeft( ubPlayer );		// its talk ends
		ShopPlayerLeft( ubPlayer );		// its table back to its merc

		for ( std::map<UINT16, UINT8>::iterator it = gHostUIBusy.begin(); it != gHostUIBusy.end(); )
			it = it->second == ubPlayer ? gHostUIBusy.erase( it ) : ++it;

		for ( std::deque<HELD_CMD>::iterator it = gHeld.begin(); it != gHeld.end(); )
		{
			if ( it->ubPlayer == ubPlayer )
			{
				Log( "host: a held command of player %u dropped (the player left)", ubPlayer );
				it = gHeld.erase( it );
			}
			else
				++it;
		}
		ItemCmdsPlayerLeft( ubPlayer );		// its mercs' open pickup menus close (the mercs move again)
		WorldCmdsPlayerLeft( ubPlayer );	// its door menus the host waits for are dropped

		std::vector<UINT8> &left = gLeftOwners[ LowerName( sName ) ];
		left.clear();
		for ( std::map<UINT8, UINT8>::iterator it = gOwners.begin(); it != gOwners.end(); )
		{
			if ( it->second == ubPlayer )
			{
				Log( "host: profile %u goes back to the host (player %u left)", it->first, ubPlayer );
				left.push_back( it->first );
				it = gOwners.erase( it );
				fChanged = TRUE;
			}
			else
				++it;
		}
		if ( fChanged )
		{
			gfReselect = TRUE;
			HostSendTable();
			ShowStatus( "%s's mercs are yours again.", sName.c_str() );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat commands

	static BOOLEAN NameMatches( const CHAR16 *pName, const std::string &sName )
	{
		std::wstring sWide = Utf8ToWide( sName );
		return pName[0] != 0 && _wcsicmp( pName, sWide.c_str() ) == 0;
	}

	// A player by id ("1") or name; -1 if none.
	static INT32 FindPlayer( const std::string &sText )
	{
		std::vector<UINT8> players = ClientPlayerIDs();

		players.push_back( 0 );
		for ( size_t i = 0; i < players.size(); i++ )
		{
			if ( sText == std::to_string( players[i] ) || _stricmp( sText.c_str(), PlayerName( players[i] ).c_str() ) == 0 )
				return players[i];
		}
		return -1;
	}

	static void ListMercs()
	{
		UINT32 uiCount = 0;

		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = PlayerMerc( i );

			if ( pSoldier == NULL )
				continue;
			UINT8 ubHeight = gAnimControl[ pSoldier->usAnimState ].ubEndHeight;
			uiCount++;
			ShowStatus( "%s (soldier %u): %s, tile %d, %s%s", SoldierName( pSoldier ).c_str(), i, PlayerName( OwnerOf( pSoldier ) ).c_str(),
				pSoldier->sGridNo, ubHeight == ANIM_STAND ? "standing" : ubHeight == ANIM_CROUCH ? "crouched" : ubHeight == ANIM_PRONE ? "prone" : "other",
				pSoldier->bInSector ? "" : ", not in the sector" );
		}
		if ( uiCount == 0 )
			ShowStatus( "No mercs in the game yet." );
	}

	// "/give <merc|all> <player>". The merc may be named before it is hired (by profile nickname).
	static void HostGive( const std::string &sArgs )
	{
		size_t		uiSpace = sArgs.find_last_of( ' ' );
		std::string	sMerc = uiSpace == std::string::npos ? "" : sArgs.substr( 0, uiSpace );
		std::string	sPlayer = uiSpace == std::string::npos ? "" : sArgs.substr( uiSpace + 1 );
		INT32		iPlayer = FindPlayer( sPlayer );
		UINT32		uiGiven = 0;

		if ( sMerc.empty() || iPlayer < 0 )
		{
			ShowStatus( "Usage: /give <merc|all> <player id or name>" );
			return;
		}

		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = PlayerMerc( i );

			if ( pSoldier == NULL || pSoldier->ubProfile == NO_PROFILE )
				continue;
			if ( _stricmp( sMerc.c_str(), "all" ) != 0 && !NameMatches( gMercProfiles[ pSoldier->ubProfile ].zNickname, sMerc ) )
				continue;
			SetOwner( pSoldier->ubProfile, (UINT8)iPlayer );
			uiGiven++;
		}

		// Not hired yet: by profile.
		if ( uiGiven == 0 && _stricmp( sMerc.c_str(), "all" ) != 0 )
		{
			for ( UINT32 p = 0; p < NUM_PROFILES && p < NO_PROFILE; p++ )
			{
				if ( NameMatches( gMercProfiles[p].zNickname, sMerc ) )
				{
					SetOwner( (UINT8)p, (UINT8)iPlayer );
					uiGiven++;
					break;
				}
			}
		}

		if ( uiGiven == 0 )
		{
			ShowStatus( "No merc called '%s'.", sMerc.c_str() );
			return;
		}
		HostSendTable();
		ShowStatus( "%s: %u merc(s) now controlled by %s.", sMerc.c_str(), uiGiven, PlayerName( (UINT8)iPlayer ).c_str() );
	}

	// "/move <merc> <x> <y> [mode] [then <ms> <x> <y> [mode]]" (test aid): the order a confirmed click gives, also when
	// the UI would not take it (another team's turn: then the host must refuse it). Runs the engine's path call as the UI
	// does (NewPath sends it on). Mode: none = from the stance (the real-time default); "ui" = the merc's stored mode, as
	// a turn-based click (UIHandleCMoveMerc does not recompute it in combat); walk, run, swat, crawl = that one (a
	// double click's run). "then": a second order that many ms later, without the chat box in between (it stops a
	// client's tactical): two quick clicks, a new order during a walk (plan-movement-sync).
	struct MOVE_ORDER
	{
		BOOLEAN		fPending;
		UINT32		uiAt;
		std::string	sMerc;
		INT32		iX, iY;
		std::string	sMode;
	};
	static MOVE_ORDER	gNextMove = { FALSE, 0, "", 0, 0, "" };

	static BOOLEAN InTurnBasedCombat();

	static void MoveOrder( const std::string &sMerc, INT32 iX, INT32 iY, const std::string &sMode )
	{
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = PlayerMerc( i );

			if ( pSoldier == NULL || pSoldier->ubProfile == NO_PROFILE || !NameMatches( gMercProfiles[ pSoldier->ubProfile ].zNickname, sMerc.c_str() ) )
				continue;
			INT32	sDest = iY * WORLD_COLS + iX;
			UINT16	usMode = sMode == "ui" ? pSoldier->usUIMovementMode : sMode == "walk" ? (UINT16)WALKING : sMode == "run" ? (UINT16)RUNNING :
				sMode == "swat" ? (UINT16)SWATTING : sMode == "crawl" ? (UINT16)CRAWLING :
				pSoldier->GetMoveStateBasedOnStance( gAnimControl[ pSoldier->usAnimState ].ubEndHeight );

			pSoldier->usUIMovementMode = usMode;
			if ( sMode == "ui" && InTurnBasedCombat() )		// as the click (UIHandleCMoveMerc): the selected merc, the UI locked
			{
				SelectSoldier( pSoldier->ubID, FALSE, TRUE );
				SetUIBusy( pSoldier->ubID );
			}
			ShowStatus( "/move: %s to %d, mode %u (%s).", SoldierName( pSoldier ).c_str(), sDest, usMode,
				pSoldier->EVENT_InternalGetNewSoldierPath( sDest, usMode, TRUE, pSoldier->flags.fNoAPToFinishMove ) ? "ordered" : "refused here" );
			return;
		}
		ShowStatus( "No merc called '%s'.", sMerc.c_str() );
	}

	static void ChatMove( const std::string &sArgs )
	{
		char	zMerc[64], zMode[8] = "", zThen[8] = "", zMode2[8] = "";
		INT32	iX, iY, iMs = 0, iX2 = -1, iY2 = -1;

		// The mode is optional: "then" may come right after the tile.
		int n = sscanf( sArgs.c_str(), "%63s %d %d %7s %7s %d %d %d %7s", zMerc, &iX, &iY, zMode, zThen, &iMs, &iX2, &iY2, zMode2 );
		if ( n >= 4 && strcmp( zMode, "then" ) == 0 )
		{
			n = sscanf( sArgs.c_str(), "%63s %d %d %7s %d %d %d %7s", zMerc, &iX, &iY, zThen, &iMs, &iX2, &iY2, zMode2 );
			zMode[0] = '\0';
			n = n >= 7 ? 8 : 3;
		}
		BOOLEAN fThen = n >= 8 && strcmp( zThen, "then" ) == 0;
		if ( n < 3 || iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS ||
			( fThen && ( iMs < 0 || iX2 < 0 || iY2 < 0 || iX2 >= WORLD_COLS || iY2 >= WORLD_ROWS ) ) )
		{
			ShowStatus( "Usage: /move <merc> <x> <y> [ui|walk|run|swat|crawl] [then <ms> <x> <y> [mode]]" );
			return;
		}
		MoveOrder( zMerc, iX, iY, zMode );
		if ( fThen )
		{
			gNextMove.fPending = TRUE;
			gNextMove.uiAt = GetTickCount() + (UINT32)iMs;
			gNextMove.sMerc = zMerc;
			gNextMove.iX = iX2;
			gNextMove.iY = iY2;
			gNextMove.sMode = zMode2;
		}
	}

	static void ChatMoveUpdate()
	{
		if ( !gNextMove.fPending || (INT32)( GetTickCount() - gNextMove.uiAt ) < 0 )
			return;
		gNextMove.fPending = FALSE;
		MoveOrder( gNextMove.sMerc, gNextMove.iX, gNextMove.iY, gNextMove.sMode );
	}

	// "/stance <merc> <stand|crouch|prone>" (test aid): the UI's stance buttons (UIHandleSoldierStanceChange),
	// also during a walk (the engine then changes the walking animation and keeps the path). A client's goes to the host.
	static void ChatStance( const std::string &sArgs )
	{
		char	zMerc[64], zStance[16];

		if ( sscanf( sArgs.c_str(), "%63s %15s", zMerc, zStance ) != 2 )
		{
			ShowStatus( "Usage: /stance <merc> <stand|crouch|prone>" );
			return;
		}
		INT8 bStance = _stricmp( zStance, "stand" ) == 0 ? ANIM_STAND : _stricmp( zStance, "crouch" ) == 0 ? ANIM_CROUCH :
			_stricmp( zStance, "prone" ) == 0 ? ANIM_PRONE : 0;
		if ( bStance == 0 )
		{
			ShowStatus( "Usage: /stance <merc> <stand|crouch|prone>" );
			return;
		}
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = PlayerMerc( i );

			if ( pSoldier == NULL || pSoldier->ubProfile == NO_PROFILE || !NameMatches( gMercProfiles[ pSoldier->ubProfile ].zNickname, zMerc ) )
				continue;
			ShowStatus( "/stance: %s %s (path %u/%u).", SoldierName( pSoldier ).c_str(), zStance, pSoldier->pathing.usPathIndex,
				pSoldier->pathing.usPathDataSize );
			UIHandleSoldierStanceChange( pSoldier->ubID, bStance );
			return;
		}
		ShowStatus( "No merc called '%s'.", zMerc );
	}

	BOOLEAN ControlChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 8, "/stance " ) == 0 )
		{
			ChatStance( sText.substr( 8 ) );
			return TRUE;
		}
		if ( sText.compare( 0, 6, "/move " ) == 0 || sText == "/move" )
		{
			ChatMove( sText.size() > 6 ? sText.substr( 6 ) : "" );
			return TRUE;
		}
		if ( sText == "/mercs" )
		{
			ListMercs();
			return TRUE;
		}
		if ( sText.compare( 0, 6, "/give " ) == 0 || sText == "/give" )
		{
			if ( IsHost() )
				HostGive( sText.size() > 6 ? sText.substr( 6 ) : "" );
			else
				ShowStatus( "Only the host can give mercs to players." );
			return TRUE;
		}
		return FALSE;
	}

	UINT8 ControlOwnerOf( SOLDIERTYPE *pSoldier )
	{
		return OwnerOf( pSoldier );
	}

	BOOLEAN ControlHostInPath( UINT16 usID )
	{
		return gHostInPath.count( usID ) ? TRUE : FALSE;
	}

	// On the laptop the status lines are not seen: there it is an alert.
	static void ShowAlertable( const std::string &sText )
	{
		if ( guiCurrentScreen == LAPTOP_SCREEN )
			StrategicAlert( "%s", sText.c_str() );
		else
			ShowStatus( "%s", sText.c_str() );
	}

	void SendAlert( UINT8 ubPlayer, const std::string &sText )
	{
		if ( ubPlayer == LocalPlayerID() )
			return ShowAlertable( sText );
		CoopWriter msg( COOP_MSG_NOTICE, NextSeq() );
		msg.Str( sText, COOP_MAX_TEXT_LENGTH );
		msg.U8( 1 );
		SendToPlayer( ubPlayer, msg );
		Log( "host: alert to player %u: %s", ubPlayer, sText.c_str() );
	}

	void SendNotice( UINT8 ubPlayer, const char *pFormat, ... )
	{
		char	zText[512];
		va_list	argptr;

		va_start( argptr, pFormat );
		vsnprintf( zText, sizeof(zText), pFormat, argptr );
		va_end( argptr );

		if ( ubPlayer == LocalPlayerID() )
		{
			ShowStatus( "%s", zText );
			return;
		}
		CoopWriter msg( COOP_MSG_NOTICE, NextSeq() );
		msg.Str( zText, COOP_MAX_TEXT_LENGTH );
		SendToPlayer( ubPlayer, msg );
		Log( "host: notice to player %u: %s", ubPlayer, zText );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: running orders and sending the results

	// Host: an animation change inside a path call (CoopAnim's AnimChanged); sent after the MOVE.
	void ControlAnimInPath( UINT16 usID )
	{
		gHostAnimInPath.insert( usID );
	}

	// The engine's path call for a soldier; on success every client gets it as MOVE: the path only. What the call did to the animation (a ready animation before the walk, a stance change first, the
	// walk itself, a collapse out of breath, a new movement mode for a walking merc) goes as the host's own ANIM after
	// the MOVE: AnimChanged sends nothing during the call, it only notes the change (ControlAnimInPath). So a client
	// never replays the call: it would decide on its own state (a crouched merc's replay started its own
	// KNEEL UP with a pending walk, held at code 499 for an ANIM the host never sent, 3 s, then a TILE jump).
	static BOOLEAN HostRunPath( SOLDIERTYPE *pSoldier, INT32 sDestGridNo, UINT16 usMovementAnim, BOOLEAN fFromUI,
		BOOLEAN fForceRestart )
	{
		UINT16	usID = pSoldier->ubID;
		INT32	sFromGridNo = pSoldier->sGridNo;
		// The engine's "already moving" branch (EVENT_InternalGetNewSoldierPath, Soldier Control.cpp ~7013): the new
		// path is searched from the tile the soldier walks to (sDestination); its index 0 is the step being walked.
		BOOLEAN	fWasMoving = ( !( gTacticalStatus.uiFlags & INCOMBAT ) && ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) &&
			fFromUI == 1 ) || fFromUI == 2;

		WorldLogWalk( "before path", pSoldier );
		gHostAnimInPath.erase( usID );
		gHostInPath.insert( usID );
		BOOLEAN fResult = pSoldier->EVENT_InternalGetNewSoldierPath( sDestGridNo, usMovementAnim, fFromUI, fForceRestart );
		gHostInPath.erase( usID );
		BOOLEAN fAnimChanged = gHostAnimInPath.erase( usID ) > 0;
		WorldLogWalk( "after path", pSoldier );

		if ( !fResult )
		{
			if ( fAnimChanged )		// e.g. a move started out of breath collapses the merc inside the call (Scream)
			{
				Log( "host: %s (%u) path call refused, its animation changed: %s (%u)", SoldierName( pSoldier ).c_str(), usID,
					gAnimControl[ pSoldier->usAnimState ].zAnimStr, pSoldier->usAnimState );
				AnimChanged( pSoldier );
			}
			return FALSE;
		}

		SoldiersHostAnnounce( pSoldier );		// a soldier made this frame: the clients need it before its path

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_MOVE, uiSeq );
		UINT16		usSize = pSoldier->pathing.usPathDataSize > MAX_PATH_LIST_SIZE ? MAX_PATH_LIST_SIZE : pSoldier->pathing.usPathDataSize;

		msg.U16( usID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U32( (UINT32)sFromGridNo );
		msg.U32( (UINT32)sDestGridNo );
		msg.U16( usMovementAnim );
		msg.U8( fWasMoving ? 1 : 0 );
		msg.U32( (UINT32)pSoldier->pathing.sDestination );		// with fWasMoving: where the path's steps from index 1 start
		msg.U8( (UINT8)pSoldier->bReverse );
		msg.U16( (UINT16)pSoldier->usUIMovementMode );
		msg.U16( pSoldier->usAnimState );						// a client's check only (the animation comes as ANIM)
		msg.U32( (UINT32)pSoldier->pathing.sFinalDestination );
		msg.U16( pSoldier->pathing.usPathIndex );
		msg.U16( usSize );
		for ( UINT16 i = 0; i < usSize; i++ )
			msg.U16( pSoldier->pathing.usPathingData[i] );
		SendToClients( msg );

		Log( "host: seq %u MOVE %s (%u) %d -> %d, anim %u, ui %u, path %u steps%s, next tile %d, now %s (%u)%s", uiSeq,
			SoldierName( pSoldier ).c_str(), usID, sFromGridNo, sDestGridNo, usMovementAnim, fFromUI, usSize,
			fWasMoving ? " (walking: path swap)" : "", pSoldier->pathing.sDestination, gAnimControl[ pSoldier->usAnimState ].zAnimStr,
			pSoldier->usAnimState, fAnimChanged ? ", animation changed: ANIM follows" : "" );
		if ( fAnimChanged )
			AnimChanged( pSoldier );
		return TRUE;
	}

	// The UI's stance command. The clients see the result as ANIM.
	static void HostRunStance( SOLDIERTYPE *pSoldier, INT8 bNewStance )
	{
		UINT16 usID = pSoldier->ubID;

		gHostInStance.insert( usID );
		UIHandleSoldierStanceChange( usID, bNewStance );
		gHostInStance.erase( usID );
		Log( "host: STANCE %s (%u) -> %d run", SoldierName( pSoldier ).c_str(), usID, bNewStance );
	}

	// The UI's look command (turn towards the tile, or ready the weapon if already facing it). The clients see the
	// result as DIR and ANIM.
	static BOOLEAN HostRunTurn( SOLDIERTYPE *pSoldier, INT16 sXPos, INT16 sYPos )
	{
		UINT16 usID = pSoldier->ubID;

		gHostInTurn.insert( usID );
		BOOLEAN fResult = MakeSoldierTurn( pSoldier, sXPos, sYPos );
		gHostInTurn.erase( usID );
		if ( !fResult )
			return FALSE;
		Log( "host: TURN %s (%u) towards %d,%d run, direction %d", SoldierName( pSoldier ).c_str(), usID, sXPos, sYPos,
			pSoldier->pathing.bDesiredDirection );
		return TRUE;
	}

	// A merc that is not in the loaded sector: may the map screen change its items? As MapCharacterHasAccessibleInventory
	// (mapscreen.cpp), which asks by the list position of this player's map screen. Empty: it may.
	std::string ControlAwayMercRefusal( SOLDIERTYPE *p )
	{
		if ( p->bAssignment == IN_TRANSIT || p->bAssignment == ASSIGNMENT_POW || p->bAssignment == ASSIGNMENT_MINIEVENT ||
			p->bAssignment == ASSIGNMENT_REBELCOMMAND || ( !gGameExternalOptions.fVehicleInventory && ( p->flags.uiStatusFlags & SOLDIER_VEHICLE ) ) ||
			( AM_A_ROBOT( p ) && !gGameExternalOptions.fRobotUpgradeable ) || ( p->ubWhatKindOfMercAmI == MERC_TYPE__EPC && !AM_A_ROBOT( p ) ) ||
			p->stats.bLife < OKLIFE )
			return SoldierName( p ) + "'s items cannot be changed now.";
		return "";
	}

	// A command's soldier: a player merc of that player, in the loaded sector (fAnyOwner, the map screen: of any player,
	// in any sector). NULL: sWhy says why not.
	static SOLDIERTYPE *HostCommandSoldier( UINT8 ubPlayer, UINT16 usID, UINT32 uiUnique, const char *pWhat, std::string &sWhy,
		BOOLEAN fAnyOwner = FALSE )
	{
		SOLDIERTYPE *pSoldier = PlayerMerc( usID );

		if ( pSoldier == NULL || pSoldier->uiUniqueSoldierIdValue != uiUnique )
		{
			Log( "host: %s from player %u for soldier %u: no such merc", pWhat, ubPlayer, usID );
			sWhy = "That merc is not in the host's game.";
			return NULL;
		}
		if ( !fAnyOwner && OwnerOf( pSoldier ) != ubPlayer )
		{
			sWhy = OwnedText( pSoldier );
			return NULL;
		}
		if ( fAnyOwner && !MercInLoadedSector( pSoldier ) )		// the map screen: a merc in any sector
		{
			sWhy = ControlAwayMercRefusal( pSoldier );
			return sWhy.empty() ? pSoldier : NULL;
		}
		if ( !gfWorldLoaded || !pSoldier->bInSector )
		{
			sWhy = SoldierName( pSoldier ) + " is not in the sector the host has loaded.";
			return NULL;
		}
		if ( fAnyOwner )		// the map screen's commands (another player's merc is not always free there)
		{
			sWhy = ControlMapItemsRefusal( pSoldier, ubPlayer );
			if ( !sWhy.empty() )
				return NULL;
		}
		return pSoldier;
	}

	// Another player's merc's items from the map screen (free there, but not while the merc is
	// in the loaded sector and there is combat, or its player is in tactical and may be using it). Empty: free.
	std::string ControlMapItemsRefusal( SOLDIERTYPE *pSoldier, UINT8 ubPlayer )
	{
		if ( pSoldier == NULL || pSoldier->bTeam != OUR_TEAM || OwnerOf( pSoldier ) == ubPlayer || !gfWorldLoaded || !pSoldier->bInSector )
			return "";
		if ( ShopLends( pSoldier ) )		// its player changes these slots in the shop now
			return ShopLentText();
		if ( ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) && DriverOf( pSoldier ) == NULL )
			return "";		// nobody's
		UINT8 ubOwner = OwnerOf( pSoldier );
		if ( gTacticalStatus.uiFlags & INCOMBAT )
			return SoldierName( pSoldier ) + " is " + PlayerName( ubOwner ) + "'s merc: in combat its items stay with it.";
		if ( TimePlayerInTactical( ubOwner ) )
			return SoldierName( pSoldier ) + " is " + PlayerName( ubOwner ) + "'s merc and " + PlayerName( ubOwner ) +
				" is in tactical: its items stay with it.";
		return "";
	}

	static BOOLEAN InTurnBasedCombat()
	{
		return ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT );
	}

	// Turn-based combat: may this merc act now? What the single-player UI ensures by locking itself (BeginTeamTurn,
	// attacks, interrupts). Empty: it may.
	static std::string HostTurnRefusal( SOLDIERTYPE *pSoldier )
	{
		if ( !InTurnBasedCombat() )
			return "";
		if ( gTacticalStatus.ubCurrentTeam != OUR_TEAM )
			return "It is not the players' turn.";
		if ( pSoldier->aiData.bMoved )
			return SoldierName( pSoldier ) + " may not act in this interrupt.";
		if ( gTacticalStatus.ubAttackBusyCount > 0 )
			return "Wait until the attack is over.";		// not reached: commands are held then (ControlHostReceived)
		return "";
	}

	static BOOLEAN IsGrenadeLauncherMode( INT8 bWeaponMode )
	{
		return bWeaponMode == WM_ATTACHED_GL || bWeaponMode == WM_ATTACHED_GL_BURST || bWeaponMode == WM_ATTACHED_GL_AUTO;
	}

	// What a client's attack may use, on the client and again on the host. Empty: allowed,
	// else what is refused, for "... is not possible for clients yet". Allowed in turn-based combat and real time: a gun (target cursor;
	// not a rocket launcher, not the attached grenade launcher), a blade at a soldier (knife cursor) and a punch
	// (punch cursor, bare hands too), a throwing knife (target cursor). By cursor as well as class because HandleItem (Handle Items.cpp) takes other
	// branches for special items before its blade branch (toolkit, gas can, jar, building, handcuffs, camera,
	// first aid on others, blood bag, splint, can and string, remote, bomb), and a blade at a place may cut a fence.
	// a grenade or other thrown item in hand with the toss cursor (HandleItem's IC_GRENADE / IC_THROWN branch,
	// Handle Items.cpp:1850-1905: FireWeapon -> UseThrown, its rolls on the host). The same branch's launchers:
	// mortar and grenade launcher (trajectory cursor; UseLauncher: a physics object, THROW), rocket launchers (target
	// cursor; UseGun: a bullet, BULLET), and the attached launcher (its weapon modes; HostCmdAttack passes the launcher).
	// Refused: the item-less interactive actions (HandleItem's first branch: an action at the clicked tile).
	static std::string AttackRefusal( SOLDIERTYPE *pSoldier, UINT16 usItem, INT8 bWeaponMode, INT32 sMapPos, BOOLEAN fSoldierTarget )
	{
		if ( IsGrenadeLauncherMode( bWeaponMode ) )
			return "";		// is one attached: HostCmdAttack
		if ( usItem == NONE || Item[ usItem ].ubCursor == INVALIDCURS )
		{
			UINT16 usStruct = 0;
			if ( !TileIsOutOfBounds( sMapPos ) && InteractiveActionPossibleAtGridNo( sMapPos, (UINT8)pSoldier->pathing.bLevel, usStruct ) )
				return "An action at that spot";
		}
		UINT32 uiClass = Item[ usItem ].usItemClass;
		UINT8 ubCursor = Item[ usItem ].ubCursor;
		if ( uiClass == IC_GUN && ( ubCursor == TARGETCURS || ubCursor == TRAJECTORYCURS ) )
			return "";		// the trajectory cursor: the fire extinguisher
		if ( uiClass == IC_LAUNCHER && ( ubCursor == TRAJECTORYCURS || ubCursor == TARGETCURS ) )
			return "";
		if ( uiClass == IC_PUNCH && ubCursor == PUNCHCURS )
			return "";
		if ( uiClass == IC_BLADE && ubCursor == KNIFECURS )
			return fSoldierTarget ? "" : "Using a blade on a place";		// CMD_ITEM_USE (HandUseName)
		if ( uiClass == IC_THROWING_KNIFE && ubCursor == TARGETCURS )
			return "";		// HandleItem's gun branch (Handle Items.cpp:509); a knife in flight is a bullet (BULLET), its slot and landing the host's
		if ( ( uiClass == IC_GRENADE || uiClass == IC_THROWN ) && ubCursor == TOSSCURS )
			return "";
		return "Using the item in hand";
	}

	// HandleItem's results that single player's UI explains itself (UIHandleMercAttack) or not at all; the others
	// showed their line (captured): not enough action points, no ammo, the merc's refusal quote.
	static std::string HandleItemFailure( SOLDIERTYPE *pSoldier, INT32 iResult )
	{
		switch ( iResult )
		{
			case ITEM_HANDLE_RELOADING:				return SoldierName( pSoldier ) + " is reloading.";
			case ITEM_HANDLE_UNCONSCIOUS:			return SoldierName( pSoldier ) + " is unconscious.";
			case ITEM_HANDLE_NOAPS:					return SoldierName( pSoldier ) + ": not enough action points.";
			case ITEM_HANDLE_NOAMMO:				return SoldierName( pSoldier ) + ": out of ammo.";
			case ITEM_HANDLE_CANNOT_GETTO_LOCATION:	return SoldierName( pSoldier ) + " cannot get there.";
			case ITEM_HANDLE_BROKEN:				return SoldierName( pSoldier ) + ": the item in hand does not work.";
			case ITEM_HANDLE_NOROOM:				return WideToUtf8( pMessageStrings[ MSG_CANT_FIRE_HERE ] );
			case ITEM_HANDLE_REFUSAL:				return SoldierName( pSoldier ) + " refuses.";
			default:								return "The host refused the attack.";
		}
	}

	static BOOLEAN HostCmdAttack( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT16	usTargetID = msg.U16();
		UINT32	uiTargetUnique = msg.U32();
		INT32	sTarget = (INT32)msg.U32();
		INT8	bTargetLevel = (INT8)msg.U8();
		INT32	sMapPos = (INT32)msg.U32();
		INT8	bInterfaceLevel = (INT8)msg.U8();
		UINT16	usItem = msg.U16();
		INT8	bAim = (INT8)msg.U8();
		INT8	bWeaponMode = (INT8)msg.U8();
		INT8	bBurst = (INT8)msg.U8();
		UINT8	ubAuto = msg.U8();
		INT8	bAimLocation = (INT8)msg.U8();
		UINT8	ubCubeLevel2 = msg.U8();
		UINT8	ubSpread = msg.U8();
		INT32	spread[ MAX_BURST_SPREAD_TARGETS ];
		BOOLEAN	fSpreadOK = TRUE;
		for ( UINT32 i = 0; i < MAX_BURST_SPREAD_TARGETS; i++ )
		{
			spread[i] = (INT32)msg.U32();
			if ( spread[i] != 0 && TileIsOutOfBounds( spread[i] ) )
				fSpreadOK = FALSE;
		}

		if ( !msg.OK() || TileIsOutOfBounds( sTarget ) || TileIsOutOfBounds( sMapPos ) || bTargetLevel < 0 || bTargetLevel > 1 ||
			bInterfaceLevel < 0 || bInterfaceLevel > 1 || bAim < 0 || bWeaponMode < 0 || bWeaponMode >= NUM_WEAPON_MODES ||
			bAimLocation < AIM_SHOT_RANDOM || bAimLocation > AIM_SHOT_LEGS || !fSpreadOK )
		{
			Log( "host: bad CMD_ATTACK from player %u", ubPlayer );
			sWhy = "The host could not read the attack order.";
			return FALSE;
		}

		SOLDIERTYPE *pSoldier = HostCommandSoldier( ubPlayer, usID, uiUnique, "CMD_ATTACK", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_ATTACK seq %u from player %u: %s %s at %d level %d (target %d, clicked %d), item %u, aim %d, mode %d, "
			"burst %d, auto %u, body %d%s%s", msg.Seq(), ubPlayer, SoldierName( pSoldier ).c_str(), ubTurnBased ? "turn-based" : "real time",
			sTarget, bTargetLevel, usTargetID == 0xFFFF ? -1 : (INT32)usTargetID, sMapPos, usItem, bAim, bWeaponMode, bBurst, ubAuto,
			bAimLocation, ubCubeLevel2 ? ", cube level 2" : "", ubSpread ? ", spread" : "" );
		// The UI's choices depend on the mode (aim, the real-time part below): an order from the other one is stale.
		if ( ( ubTurnBased ? TRUE : FALSE ) != InTurnBasedCombat() )
		{
			sWhy = InTurnBasedCombat() ? "Combat started before the order reached the host. Order again."
				: "Combat ended before the order reached the host. Order again.";
			return FALSE;
		}
		sWhy = HostTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;

		// The soldier under the client's cursor: aim where it is now (UIHandleMercAttack takes the target soldier's
		// tile; in real time it may have walked on since the client saw it).
		SOLDIERTYPE *pTargetSoldier = NULL;
		if ( usTargetID != 0xFFFF )
		{
			pTargetSoldier = WorldSoldier( usTargetID, uiTargetUnique );
			if ( pTargetSoldier == NULL || !pTargetSoldier->bActive || !pTargetSoldier->bInSector || pTargetSoldier->stats.bLife <= 0 )
			{
				Log( "host: CMD_ATTACK %s: target soldier %u is gone", SoldierName( pSoldier ).c_str(), usTargetID );
				sWhy = "The target is gone.";
				return FALSE;
			}
			if ( pTargetSoldier->sGridNo != sTarget || pTargetSoldier->pathing.bLevel != bTargetLevel )
				Log( "host: CMD_ATTACK %s: target %u is at %d level %d now (client: %d level %d)", SoldierName( pSoldier ).c_str(),
					usTargetID, pTargetSoldier->sGridNo, pTargetSoldier->pathing.bLevel, sTarget, bTargetLevel );
			sTarget = pTargetSoldier->sGridNo;
			bTargetLevel = pTargetSoldier->pathing.bLevel;
		}

		// UIHandleMercAttack's real-time part (Handle UI.cpp), with the host's state: who draws first when a neutral
		// with a weapon is attacked (Random: host only); no new shot while a fire animation runs.
		if ( !( gTacticalStatus.uiFlags & INCOMBAT ) && pTargetSoldier != NULL &&
			( Item[ pSoldier->inv[ HANDPOS ].usItem ].usItemClass & IC_WEAPON ) && NPCFirstDraw( pSoldier, pTargetSoldier ) )
		{
			Log( "host: CMD_ATTACK %s: %s draws first", SoldierName( pSoldier ).c_str(), SoldierName( pTargetSoldier ).c_str() );
			CancelAIAction( pTargetSoldier, TRUE );
			AddToShouldBecomeHostileOrSayQuoteList( pTargetSoldier->ubID );
			return TRUE;
		}
		if ( !( gTacticalStatus.uiFlags & INCOMBAT ) && ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_FIRE ) )
		{
			Log( "host: CMD_ATTACK %s: in a fire animation, dropped (as single player's UI)", SoldierName( pSoldier ).c_str() );
			sWhy = SoldierName( pSoldier ) + " is still firing.";
			return FALSE;
		}

		SoldierID usTarget = WhoIsThere2( sTarget, bTargetLevel );
		sWhy = AttackRefusal( pSoldier, usItem, bWeaponMode, sMapPos, usTarget != NOBODY );
		if ( !sWhy.empty() )
		{
			sWhy += " is not possible for clients yet.";
			return FALSE;
		}

		// The UI's weapon choices (single player keeps them on the soldier; on a client they are that player's own).
		INT8	bOldMode = pSoldier->bWeaponMode;
		INT8	bOldBurst = pSoldier->bDoBurst;
		UINT8	ubOldAuto = pSoldier->bDoAutofire;
		pSoldier->bWeaponMode = bWeaponMode;
		pSoldier->bDoBurst = bBurst;
		pSoldier->bDoAutofire = ubAuto;
		UINT16 usHere = pSoldier->GetUsedWeaponNumber( &pSoldier->inv[ HANDPOS ] );
		if ( usHere != usItem )
		{
			pSoldier->bWeaponMode = bOldMode;
			pSoldier->bDoBurst = bOldBurst;
			pSoldier->bDoAutofire = ubOldAuto;
			Log( "host: CMD_ATTACK %s: item %u in hand here, %u on the client", SoldierName( pSoldier ).c_str(), usHere, usItem );
			sWhy = SoldierName( pSoldier ) + " has another item in hand on the host.";
			return FALSE;
		}
		// UIHandleMercAttack: in the attached launcher's modes HandleItem gets the launcher, not the gun.
		UINT16 usHandle = usItem;
		if ( IsGrenadeLauncherMode( bWeaponMode ) )
		{
			usHandle = GetAttachedGrenadeLauncher( pSoldier->GetUsedWeapon( &pSoldier->inv[ HANDPOS ] ) );
			if ( usHandle == NONE )
			{
				pSoldier->bWeaponMode = bOldMode;
				pSoldier->bDoBurst = bOldBurst;
				pSoldier->bDoAutofire = ubOldAuto;
				Log( "host: CMD_ATTACK %s: no grenade launcher on item %u here", SoldierName( pSoldier ).c_str(), usHere );
				sWhy = SoldierName( pSoldier ) + " has no grenade launcher on that gun on the host.";
				return FALSE;
			}
		}
		// UIHandleMercAttack: in real time (or out of combat) the maximum; in turn-based combat the shown aim, capped.
		if ( ( gTacticalStatus.uiFlags & REALTIME ) || !( gTacticalStatus.uiFlags & INCOMBAT ) )
			bAim = (INT8)AllowedAimingLevels( pSoldier, sTarget );
		else if ( bAim > (INT8)AllowedAimingLevels( pSoldier, sTarget ) )
		{
			Log( "host: CMD_ATTACK %s: aim %d above the allowed %u, lowered", SoldierName( pSoldier ).c_str(), bAim,
				AllowedAimingLevels( pSoldier, sTarget ) );
			bAim = (INT8)AllowedAimingLevels( pSoldier, sTarget );
		}

		// What UIHandleMercAttack sets before its HandleItem call (the shown aim is the client's own in turn-based combat).
		pSoldier->bAimShotLocation = bAimLocation;
		if ( ubTurnBased )
			pSoldier->aiData.bShownAimTime = bAim;
		pSoldier->aiData.bAimTime = bAim;
		if ( ubCubeLevel2 )
			pSoldier->bTargetCubeLevel = 2;
		pSoldier->flags.fDoSpread = ubSpread ? TRUE : FALSE;
		for ( UINT32 i = 0; i < MAX_BURST_SPREAD_TARGETS; i++ )
			pSoldier->sSpreadLocations[i] = ubSpread ? spread[i] : 0;
		if ( gTacticalStatus.uiFlags & INCOMBAT )
		{
			pSoldier->pathing.sFinalDestination = pSoldier->sGridNo;
			pSoldier->bGoodContPath = FALSE;
		}

		// HandleItem reads the host's UI: the interface level (the gun's target level) and, for an item-less hand, the
		// mouse tile (hooks: ControlAttackMapPos, ControlHostInAttack); it may set the UI's next event (A_CHANGE_TO_MOVE).
		// The "bad chance to get through" check refuses the first order at such a target (a quote; the same order again
		// fires): its state is per soldier and target in gTacticalStatus, so it works for a client as it does here.
		INT16	sOldInterfaceLevel = gsInterfaceLevel;
		UINT32	uiOldOverride = guiPendingOverrideEvent;
		BOOLEAN	fOldCantGetThrough = gTacticalStatus.fCantGetThrough;
		INT32	sOldCantGrid = gTacticalStatus.sCantGetThroughGridNo;
		UINT16	usOldCantID = (UINT16)gTacticalStatus.ubCantGetThroughID;
		UINT8	ubOldBusy = gTacticalStatus.ubAttackBusyCount;

		gsInterfaceLevel = bInterfaceLevel;
		gfHostInAttack = TRUE;
		gsAttackMapPos = sMapPos;
		guiApplying++;
		INT32 iResult = HandleItem( pSoldier, sTarget, bTargetLevel, usHandle, TRUE );
		guiApplying--;
		gfHostInAttack = FALSE;
		gsInterfaceLevel = sOldInterfaceLevel;
		guiPendingOverrideEvent = uiOldOverride;

		if ( iResult < 0 )
		{
			Log( "host: CMD_ATTACK %s: HandleItem %d", SoldierName( pSoldier ).c_str(), iResult );
			if ( gCaptured.empty() )
				sWhy = HandleItemFailure( pSoldier, iResult );
			return FALSE;
		}
		BOOLEAN fCantNow = gTacticalStatus.fCantGetThrough && (UINT16)gTacticalStatus.ubCantGetThroughID == (UINT16)pSoldier->ubID &&
			gTacticalStatus.sCantGetThroughGridNo == ( usTarget != NOBODY ? usTarget->sGridNo : sTarget );
		BOOLEAN fCantBefore = fOldCantGetThrough && usOldCantID == (UINT16)pSoldier->ubID && sOldCantGrid == gTacticalStatus.sCantGetThroughGridNo;
		if ( fCantNow && !fCantBefore )
		{
			Log( "host: CMD_ATTACK %s: bad chance to get through, the next order at it fires", SoldierName( pSoldier ).c_str() );
			sWhy = SoldierName( pSoldier ) + " has no clear line of fire. Order again to fire anyway.";
			return FALSE;
		}
		Log( "host: CMD_ATTACK %s run (%s, aim %d), attack busy %u -> %u, pending action %u", SoldierName( pSoldier ).c_str(),
			ubTurnBased ? "turn-based" : "real time", bAim, ubOldBusy, gTacticalStatus.ubAttackBusyCount, pSoldier->aiData.ubPendingAction );
		return TRUE;
	}

	// The UI's check before a turn-based move (SelectedMercCanAffordMove, Handle UI.cpp): action points for the first
	// step and the stance change for the movement mode. FALSE: the engine showed "not enough action points" (captured).
	static BOOLEAN HostCanAffordFirstStep( SOLDIERTYPE *pSoldier, INT32 sDest, UINT8 ubPathFlags )
	{
		if ( !InTurnBasedCombat() )
			return TRUE;

		// Without copying the route FindBestPath leaves it in guiPathingData. Outside the path code only its first
		// entry is read (the host's own UI: the first step of its path preview), so keep that.
		UINT32	uiKept = guiPathingData[0];
		INT32	iSteps = FindBestPath( pSoldier, sDest, pSoldier->pathing.bLevel, pSoldier->usUIMovementMode, NO_COPYROUTE, ubPathFlags );
		UINT8	ubFirst = (UINT8)guiPathingData[0];

		guiPathingData[0] = uiKept;
		if ( iSteps <= 0 )
			return TRUE;		// no path: the path call says so
		INT16 sAPCost = PtsToMoveDirection( pSoldier, ubFirst ) +
			GetAPsToChangeStance( pSoldier, gAnimControl[ pSoldier->usUIMovementMode ].ubHeight );
		return EnoughPoints( pSoldier, sAPCost, 0, TRUE );
	}

	static BOOLEAN HostCmdMove( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT32	sDest = (INT32)msg.U32();
		UINT16	usAnim = msg.U16();
		UINT16	usUIMode = msg.U16();
		UINT8	ubReverse = msg.U8();
		UINT8	ubThroughPeople = msg.U8();
		UINT8	ubKind = msg.U8();
		UINT8	ubRam = msg.U8();

		if ( !msg.OK() || TileIsOutOfBounds( sDest ) || usAnim >= NUMANIMATIONSTATES || usUIMode >= NUMANIMATIONSTATES ||
			!( gAnimControl[ usAnim ].uiFlags & ANIM_MOVING ) )
		{
			Log( "host: bad CMD_MOVE from player %u", ubPlayer );
			sWhy = "The host could not read the move order.";
			return FALSE;
		}

		SOLDIERTYPE *pSoldier = HostCommandSoldier( ubPlayer, usID, uiUnique, "CMD_MOVE", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_MOVE seq %u from player %u: %s to %d", msg.Seq(), ubPlayer, SoldierName( pSoldier ).c_str(), sDest );
		sWhy = HostTurnRefusal( pSoldier );
		if ( !sWhy.empty() || PackStopsMove( pSoldier, sWhy ) )
			return FALSE;

		// What the UI sets before its path call (Handle UI.cpp, UIHandleMOverMerc and friends). The movement mode
		// also sets the cost of the first step.
		UINT16	usOldUIMode = pSoldier->usUIMovementMode;
		INT8	bOldReverse = pSoldier->bReverse;
		UINT8	ubPathFlags = ubThroughPeople ? PATH_THROUGH_PEOPLE : 0;

		// A driver's Shift: through obstacles (Handle UI.cpp sets the flag at the click; VehicleRams gives it to the path search).
		if ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE )
		{
			if ( ubRam )
				pSoldier->usSoldierFlagMask2 |= SOLDIER_RAM_THROUGH_OBSTACLES;
			else
				pSoldier->usSoldierFlagMask2 &= ~SOLDIER_RAM_THROUGH_OBSTACLES;
		}

		pSoldier->usUIMovementMode = usUIMode;
		pSoldier->bReverse = ubReverse ? TRUE : FALSE;
		if ( !HostCanAffordFirstStep( pSoldier, sDest, ubPathFlags ) )
		{
			pSoldier->usUIMovementMode = usOldUIMode;
			pSoldier->bReverse = bOldReverse;
			return FALSE;
		}
		// A walk that goes on keeps what the merc is on its way to do (ContinueMercMovement).
		if ( ubKind != MOVE_CONTINUE )
			pSoldier->aiData.ubPendingAction = NO_PENDING_ACTION;
		else
		{
			if ( !pSoldier->bGoodContPath )
				pSoldier->aiData.ubPendingActionAnimCount = 0;
			pSoldier->AdjustNoAPToFinishMove( FALSE );
		}

		gfGetNewPathThroughPeople = ubThroughPeople ? TRUE : FALSE;
		BOOLEAN fMoved = HostRunPath( pSoldier, sDest, usAnim, ubKind != MOVE_CONTINUE, ubKind != MOVE_PLAIN );
		gfGetNewPathThroughPeople = FALSE;
		if ( !fMoved )
			sWhy = SoldierName( pSoldier ) + ": no path there.";
		return fMoved;
	}

	// A hand item change on a client (its UI took the gun onto the cursor, swapped
	// hands, put it back) runs ReLoadSoldierAnimationDueToHandItemChange there: out of the aim, LOWER_RIFLE or RAISE_RIFLE
	// standing (Soldier Control.cpp:14064-14134). The host still holds the item until the order that uses it, so it plays
	// only those animation steps, with the client's items: no item, weapon mode, scope or surface change here.
	static BOOLEAN IsRifle( UINT16 usItem )
	{
		return usItem != NOTHING && Item[ usItem ].usItemClass == IC_GUN && ItemIsTwoHanded( usItem ) && !ItemIsRocketLauncher( usItem );
	}

	static BOOLEAN HostCmdHandAnim( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT16	usOld = msg.U16();
		UINT16	usNew = msg.U16();

		if ( !msg.OK() || usOld >= MAXITEMS || usNew >= MAXITEMS )
		{
			Log( "host: bad CMD_HAND_ANIM from player %u", ubPlayer );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = HostCommandSoldier( ubPlayer, usID, uiUnique, "CMD_HAND_ANIM", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		UINT16 usBefore = pSoldier->usAnimState;
		if ( pSoldier->bInSector && usOld == usNew )		// UIWeaponLowered
		{
			if ( WeaponReady( pSoldier ) )
				pSoldier->InternalSoldierReadyWeapon( pSoldier->ubDirection, TRUE, FALSE );
		}
		else if ( pSoldier->bInSector )
		{
			if ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_FIREREADY )
				pSoldier->SoldierGotoStationaryStance();
			if ( gAnimControl[ pSoldier->usAnimState ].ubEndHeight == ANIM_STAND )
			{
				if ( IsRifle( usOld ) && !IsRifle( usNew ) )
					pSoldier->EVENT_InitNewSoldierAnim( LOWER_RIFLE, 0, FALSE );
				else if ( !IsRifle( usOld ) && IsRifle( usNew ) )
					pSoldier->EVENT_InitNewSoldierAnim( RAISE_RIFLE, 0, FALSE );
			}
		}
		Log( "host: CMD_HAND_ANIM seq %u from player %u: %s, item %u -> %u, anim %u -> %u", msg.Seq(), ubPlayer,
			SoldierName( pSoldier ).c_str(), usOld, usNew, usBefore, pSoldier->usAnimState );
		return TRUE;
	}

	// Client: my UI lowers this merc's raised weapon (Esc, leaving the target cursor): it was done here only, the host's
	// merc went on aiming ("Mouse: place" repairs after a shot). CMD_HAND_ANIM, the same item.
	void UIWeaponLowered( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier != NULL && WeaponReady( pSoldier ) )
			HandItemAnim( pSoldier, pSoldier->inv[ HANDPOS ].usItem, pSoldier->inv[ HANDPOS ].usItem );
	}

	void HandItemAnim( SOLDIERTYPE *pSoldier, UINT16 usOldItem, UINT16 usNewItem )
	{
		if ( !IsClient() || !HooksOn() || guiApplying || pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector ||
			pSoldier->bTeam != OUR_TEAM || OwnerOf( pSoldier ) != LocalPlayerID() || guiCurrentScreen != GAME_SCREEN )
			return;
		if ( SyncHoldsCommand( "CMD_HAND_ANIM" ) )
			return;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CMD_HAND_ANIM, uiSeq );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U16( usOldItem );
		msg.U16( usNewItem );
		SendToHost( msg );
		DesyncOwnCommandSent( (UINT16)pSoldier->ubID, uiSeq );	// its animation shows here at once
		Log( "client: seq %u CMD_HAND_ANIM %s (%u) item %u -> %u, anim here %u", uiSeq, SoldierName( pSoldier ).c_str(),
			(UINT16)pSoldier->ubID, usOldItem, usNewItem, pSoldier->usAnimState );
	}

	static BOOLEAN HostCmdStance( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT8	bStance = (INT8)msg.U8();

		if ( !msg.OK() || ( bStance != ANIM_STAND && bStance != ANIM_CROUCH && bStance != ANIM_PRONE ) )
		{
			Log( "host: bad CMD_STANCE from player %u", ubPlayer );
			sWhy = "The host could not read the stance order.";
			return FALSE;
		}

		SOLDIERTYPE *pSoldier = HostCommandSoldier( ubPlayer, usID, uiUnique, "CMD_STANCE", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_STANCE seq %u from player %u: %s to %d", msg.Seq(), ubPlayer, SoldierName( pSoldier ).c_str(), bStance );
		sWhy = HostTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;

		// UIHandleSoldierStanceChange's own checks, which show why (captured): a valid stance here, and in
		// turn-based combat the action points.
		if ( !IsValidStance( pSoldier, bStance ) )
		{
			HostRunStance( pSoldier, bStance );		// refuses with the engine's reason
			return FALSE;
		}
		if ( InTurnBasedCombat() && !SoldierCanAffordNewStance( pSoldier, (UINT8)bStance ) )
			return FALSE;
		HostRunStance( pSoldier, bStance );
		return TRUE;
	}

	static BOOLEAN HostCmdTurn( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();

		if ( !msg.OK() || sX < 0 || sY < 0 || sX >= WORLD_COLS || sY >= WORLD_ROWS )
		{
			Log( "host: bad CMD_TURN from player %u", ubPlayer );
			sWhy = "The host could not read the turn order.";
			return FALSE;
		}

		SOLDIERTYPE *pSoldier = HostCommandSoldier( ubPlayer, usID, uiUnique, "CMD_TURN", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_TURN seq %u from player %u: %s towards %d,%d", msg.Seq(), ubPlayer, SoldierName( pSoldier ).c_str(), sX, sY );
		sWhy = HostTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;
		return HostRunTurn( pSoldier, sX, sY );		// MakeSoldierTurn shows why it refuses (captured)
	}

	// ubBusy: the engine locked that merc's UI for the order (SetUIBusy) and has not unlocked it yet: the
	// player's UI stays locked until UI_FREE.
	// sBox: the text of an OK box the engine opened for the command (it opens on that player).
	static void HostSendResult( UINT8 ubPlayer, UINT16 usCmd, UINT32 uiSeq, UINT16 usID, UINT8 ubDone, const std::string &sText, UINT8 ubBusy = 0,
		const std::string &sBox = "" )
	{
		CoopWriter result( COOP_MSG_CMD_RESULT, NextSeq() );
		result.U16( usCmd );
		result.U32( uiSeq );
		result.U16( usID );
		result.U8( ubDone );
		result.Str( sText, COOP_MAX_TEXT_LENGTH );
		result.U8( ubBusy );
		result.Str( sBox, COOP_MAX_TEXT_LENGTH );
		SendToPlayer( ubPlayer, result );
		Log( "host: CMD_RESULT to player %u: %s seq %u soldier %u %s%s%s%s%s%s", ubPlayer, MsgTypeName( usCmd ), uiSeq, usID,
			ubDone == CMD_DONE ? "done" : ubDone == CMD_QUEUED ? "queued" : "refused", ubBusy ? " (UI locked until UI_FREE)" : "",
			sText.empty() ? "" : ": ", sText.c_str(), sBox.empty() ? "" : "; box: ", sBox.c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the general turn-based UI lock. Single player locks the UI for an order (SetUIBusy: the walk, a pickup,
	// a climb, a door, first aid, ...) and unlocks it where the engine says the action is over (UnSetUIBusy). A client
	// locks its UI when it sends such an order in turn-based combat; the host runs the order and its engine's own
	// SetUIBusy / UnSetUIBusy for that merc tell the player: CMD_RESULT says whether the lock is still on, UI_FREE (at
	// the host's time, after the results before it) when the host's engine unlocks. A refusal unlocks at once. Moves
	// and attacks keep their own lock (STOP, the attack busy in COMBAT); inventory moves and actions do not lock (as
	// single player).
	// UI_FREE ends the lock of a move and of an attack too: STOP and the attack busy are only two of the ways the engine
	// ends them. An attack that stops before it begins (the merc sees something) never makes the attack busy, and a walk
	// that ends right behind a fence sends no STOP: the player's UI stayed locked for the rest of the turn.

	static void HostSendUIFree( UINT8 ubPlayer, UINT16 usID, const char *pWhy )
	{
		SOLDIERTYPE *pSoldier = usID < TOTAL_SOLDIERS ? MercPtrs[ usID ] : NULL;
		UINT32 uiSeq = NextSeq();
		CoopWriter msg( COOP_MSG_UI_FREE, uiSeq );
		msg.U16( usID );
		msg.U32( pSoldier != NULL ? pSoldier->uiUniqueSoldierIdValue : 0 );
		SendToPlayer( ubPlayer, msg );
		Log( "host: seq %u UI_FREE to player %u: soldier %u (%s)", uiSeq, ubPlayer, usID, pWhy );
	}

	static BOOLEAN LocksUI( UINT16 usCmd )
	{
		switch ( usCmd )
		{
			case COOP_MSG_CMD_STANCE:		case COOP_MSG_CMD_TURN:			case COOP_MSG_CMD_PICKUP:
			case COOP_MSG_CMD_ITEM_DROP:	case COOP_MSG_CMD_ITEM_GIVE:	case COOP_MSG_CMD_THROW:
			case COOP_MSG_CMD_INTERACT:		case COOP_MSG_CMD_DOOR:			case COOP_MSG_CMD_CLIMB:
			case COOP_MSG_CMD_ITEM_USE:		case COOP_MSG_CMD_STEAL:		case COOP_MSG_CMD_SWAP:
				return TRUE;
			default:
				return FALSE;
		}
	}

	static void ClientOwnAttackEnds( const char *pWhy );

	void UILockLog( BOOLEAN fLocked )
	{
		if ( IsActive() && HooksOn() )
			Log( "%s: turn-based UI lock %s (selected soldier %d, attack busy %u)", IsHost() ? "host" : "client", fLocked ? "begins" : "ends",
				gusSelectedSoldier != NOBODY ? (INT32)(UINT16)gusSelectedSoldier : -1, gTacticalStatus.ubAttackBusyCount );
	}

	static void ClientUIUnlock( const char *pWhy )
	{
		if ( gusUILock == 0xFFFF )
			return;
		UINT16 usID = gusUILock;
		gusUILock = 0xFFFF;
		Log( "client: UI lock for soldier %u (%s) ends: %s", usID, MsgTypeName( gusUILockCmd ), pWhy );
		gfUILockFreeing = TRUE;
		UnSetUIBusy( usID );
		gfUILockFreeing = FALSE;
	}

	// Client: every command goes out here (SendToHost); the ones single player locks the UI for lock it.
	void ControlClientCommandSent( const std::vector<UINT8> &data )
	{
		if ( !IsClient() )
			return;
		CoopReader peek( data );
		UINT16 usCmd = peek.Type();
		UINT16 usID = peek.U16();		// every command starts with its soldier (or 0xFFFF, a profile)
		if ( usCmd == COOP_MSG_CMD_END_TURN )
			usID = 0xFFFF;
		gNewestOrder[ std::make_pair( usCmd, usID ) ] = peek.Seq();
		if ( !HooksOn() || !LocksUI( usCmd ) )
			return;
		SOLDIERTYPE *pSoldier = PlayerMerc( usID );
		if ( !peek.OK() || pSoldier == NULL || !InTurnBasedCombat() )
			return;
		if ( gusUILock != 0xFFFF && gusUILock != usID )
			ClientUIUnlock( "an order for another merc" );
		gusUILock = usID;
		gusUILockCmd = usCmd;
		Log( "client: %s soldier %u: the UI locks until the host's order ends (as single player)", MsgTypeName( usCmd ), usID );
		SetUIBusy( pSoldier->ubID );
	}

	void ControlClientUILockEnds( const char *pWhy )
	{
		ClientUIUnlock( pWhy );
	}

	BOOLEAN ControlClientApplyUIFree( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_UI_FREE )
			return FALSE;
		UINT16 usID = msg.U16();
		UINT32 uiUnique = msg.U32();
		if ( !msg.OK() )
			return TRUE;
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		std::map<UINT16, UINT32>::iterator walk = gWalkLock.find( usID );
		if ( pSoldier != NULL && gusUILock == usID )
			ClientUIUnlock( "UI_FREE: the host's order is over" );
		// Results come at once, UI_FREE at the host's time: one sent before the host's answer to my order is an older order's.
		else if ( pSoldier != NULL && gusOwnAttacker == usID && gfOwnAttackRun && msg.Seq() > guiOwnAttackSeq )
			ClientOwnAttackEnds( "UI_FREE: the host's engine unlocked it" );
		else if ( pSoldier != NULL && gusOwnAttacker != usID && walk != gWalkLock.end() && walk->second != 0 && msg.Seq() > walk->second )
		{
			gWalkLock.erase( walk );
			Log( "client: seq %u UI_FREE soldier %u: its walk is over on the host", msg.Seq(), usID );
			UnSetUIBusy( pSoldier->ubID );
		}
		else
			Log( "client: seq %u UI_FREE soldier %u: no lock of mine for it", msg.Seq(), usID );
		return TRUE;
	}

	// SetUIBusy (fBusy) and UnSetUIBusy, first. TRUE (client): this UnSetUIBusy is skipped (my lock waits for the host).
	BOOLEAN UIBusyHook( UINT16 usID, BOOLEAN fBusy )
	{
		if ( IsClient() )
		{
			if ( gusUILock == 0xFFFF )
				return FALSE;
			if ( !InTurnBasedCombat() )
			{
				gusUILock = 0xFFFF;		// combat ended: nothing to wait for
				return FALSE;
			}
			return !fBusy && usID == gusUILock && !gfUILockFreeing;
		}
		if ( !IsHost() || !HooksOn() || usID >= TOTAL_SOLDIERS )
			return FALSE;
		if ( !InTurnBasedCombat() )
		{
			gHostUIBusy.clear();
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		UINT8 ubOwner = pSoldier != NULL ? OwnerOf( pSoldier ) : 0;
		if ( fBusy )
		{
			if ( pSoldier != NULL && pSoldier->bTeam == OUR_TEAM && ubOwner != LocalPlayerID() && gHostUIBusy.count( usID ) == 0 )
			{
				gHostUIBusy[ usID ] = ubOwner;
				Log( "host: soldier %u (player %u): the engine locks the UI (SetUIBusy)", usID, ubOwner );
			}
			return FALSE;
		}
		std::map<UINT16, UINT8>::iterator it = gHostUIBusy.find( usID );
		if ( it == gHostUIBusy.end() )
			return FALSE;
		UINT8 ubPlayer = it->second;
		gHostUIBusy.erase( it );
		HostSendUIFree( ubPlayer, usID, "UnSetUIBusy" );
		return FALSE;
	}

	// From InternalReduceAttackBusyCount (Overhead.cpp), where the attack chain is over (attack busy 0) and the engine
	// unlocks the attacker's UI. Single player has one UI lock: that unlock frees it whatever locked it. The engine skips
	// the unlock at the end of a stance change, a turn and others while an attack is busy (Soldier Ani.cpp:2507-2512,
	// "if ( gTacticalStatus.ubAttackBusyCount == 0 ) UnSetUIBusy"): single player has no other attack then. In co-op
	// another player's attack can run meanwhile: a merc crouched during another's shot, the end of the crouch skipped the
	// unlock, and that merc's player stayed locked until a reload. Every other client
	// merc that is idle now gets its UI_FREE; one still acting keeps its lock (its own end unlocks it, the attack over).
	// Host: the player merc whose attack animation began the attack under way (attack busy 0 -> 1); 0xFFFF: none.
	// Before, a client's shot ended for the host's selected merc: suppression, combat after hitting a
	// neutral, the after-shot interrupt, the last target and the attached launcher's mode went to the wrong merc.
	static UINT16 gusAttackActor = 0xFFFF;

	void AttackStarts( SOLDIERTYPE *pSoldier )
	{
		if ( !IsHost() || gTacticalStatus.ubAttackBusyCount != 1 )
			return;
		// A hit or a fall can begin the count too: no attack of that merc.
		BOOLEAN fHit = ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ( ANIM_HITSTART | ANIM_HITFINISH | ANIM_HITWHENDOWN | ANIM_HITSTOP ) ) != 0;
		gusAttackActor = pSoldier->bTeam == OUR_TEAM && !fHit ? (UINT16)pSoldier->ubID : 0xFFFF;
	}

	SOLDIERTYPE *AttackEnds( SOLDIERTYPE *pEngine )
	{
		UINT16 usActor = gusAttackActor;
		gusAttackActor = 0xFFFF;
		if ( !IsHost() || !HooksOn() || usActor >= TOTAL_SOLDIERS || gTacticalStatus.ubCurrentTeam != OUR_TEAM )
			return pEngine;
		SOLDIERTYPE *pActor = MercPtrs[ usActor ];
		if ( pActor == NULL || pActor == pEngine || !pActor->bActive || !pActor->bInSector || pActor->bTeam != OUR_TEAM )
			return pEngine;
		Log( "host: the attack of soldier %u ends (selected here: %d)", usActor, pEngine != NULL ? (INT32)(UINT16)pEngine->ubID : -1 );
		return pActor;
	}

	void UIAttackOver( UINT16 usAttacker )
	{
		// The engine unlocks the attacker's UI only: with another player's merc attacking, this player's own lock ends too.
		if ( IsHost() && HooksOn() && gTacticalStatus.ubAttackBusyCount == 0 && gusSelectedSoldier != NOBODY && (UINT16)gusSelectedSoldier != usAttacker )
			UnSetUIBusy( gusSelectedSoldier );
		if ( !IsHost() || !HooksOn() || gHostUIBusy.empty() || gTacticalStatus.ubAttackBusyCount != 0 )
			return;
		std::vector<UINT16> free;
		for ( std::map<UINT16, UINT8>::iterator it = gHostUIBusy.begin(); it != gHostUIBusy.end(); ++it )
		{
			if ( it->first == usAttacker )
				continue;
			SOLDIERTYPE *pSoldier = MercPtrs[ it->first ];
			BOOLEAN fIdle = pSoldier == NULL || !pSoldier->bActive || pSoldier->stats.bLife <= 0 ||
				( ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_STATIONARY ) &&
				  !( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_STANCECHANGEANIM ) &&
				  pSoldier->usPendingAnimation == NO_PENDING_ANIMATION && pSoldier->aiData.ubPendingAction == NO_PENDING_ACTION &&
				  pSoldier->pathing.bDesiredDirection == pSoldier->ubDirection );
			if ( fIdle )
				free.push_back( it->first );
			else
				Log( "host: attack over: soldier %u still acts (anim %u), its lock stays", (UINT32)it->first,
					(UINT32)pSoldier->usAnimState );
		}
		for ( size_t i = 0; i < free.size(); i++ )
		{
			UINT8 ubPlayer = gHostUIBusy[ free[i] ];
			gHostUIBusy.erase( free[i] );
			HostSendUIFree( ubPlayer, free[i], "the attack is over and the merc is idle" );
		}
	}

	void ControlSendResult( UINT8 ubPlayer, UINT16 usCmd, UINT32 uiSeq, UINT16 usID, BOOLEAN fDone, const std::string &sText )
	{
		HostSendResult( ubPlayer, usCmd, uiSeq, usID, fDone ? CMD_DONE : CMD_REFUSED, sText );
	}

	// for the item commands (CoopItemCmds.cpp).
	SOLDIERTYPE *ControlCommandSoldier( UINT8 ubPlayer, UINT16 usID, UINT32 uiUnique, const char *pWhat, std::string &sWhy )
	{
		return HostCommandSoldier( ubPlayer, usID, uiUnique, pWhat, sWhy );
	}

	SOLDIERTYPE *ControlCommandSoldierAnyOwner( UINT8 ubPlayer, UINT16 usID, UINT32 uiUnique, const char *pWhat, std::string &sWhy )
	{
		return HostCommandSoldier( ubPlayer, usID, uiUnique, pWhat, sWhy, TRUE );
	}

	std::string ControlTurnRefusal( SOLDIERTYPE *pSoldier )
	{
		return HostTurnRefusal( pSoldier );
	}

	void ControlApplying( INT32 iDelta )
	{
		guiApplying = (UINT32)( (INT32)guiApplying + iDelta );
	}

	BOOLEAN ControlIsApplying()
	{
		return guiApplying > 0;
	}

	BOOLEAN ControlHostRunningCommand()
	{
		return gfCapturing && IsHost();
	}

	UINT8 ControlHostRunningFor()
	{
		return gubCapturingFor;
	}

	BOOLEAN HostResultBox( const CHAR16 *pText )
	{
		if ( !gfCapturing || !IsHost() || pText == NULL )
			return FALSE;
		gsResultBox = WideToUtf8( pText );
		return TRUE;
	}

	BOOLEAN ControlHooksOn()
	{
		return HooksOn();
	}

	void ControlShowRefused( SOLDIERTYPE *pSoldier )
	{
		ShowRefused( pSoldier );
	}

	BOOLEAN ControlInTurnBasedCombat()
	{
		return InTurnBasedCombat();
	}

	// HandleItem as UIHandleMercAttack calls it, for a client's item use that is not an attack (first aid, a wire
	// fence cut; CoopWorldCmds.cpp), with the same host state around it as HostCmdAttack: the client's interface level
	// and click tile (AttackMapPos), no interactive tile of the host's cursor; the UI's next event put back.
	INT32 ControlRunHandleItem( SOLDIERTYPE *pSoldier, INT32 sTarget, INT8 bTargetLevel, UINT16 usItem, INT32 sMapPos, INT8 bInterfaceLevel )
	{
		INT16	sOldInterfaceLevel = gsInterfaceLevel;
		UINT32	uiOldOverride = guiPendingOverrideEvent;

		gsInterfaceLevel = bInterfaceLevel;
		gfHostInAttack = TRUE;
		gsAttackMapPos = sMapPos;
		guiApplying++;
		INT32 iResult = HandleItem( pSoldier, sTarget, bTargetLevel, usItem, TRUE );
		guiApplying--;
		gfHostInAttack = FALSE;
		gsInterfaceLevel = sOldInterfaceLevel;
		guiPendingOverrideEvent = uiOldOverride;
		return iResult;
	}

	std::string ControlHandleItemFailure( SOLDIERTYPE *pSoldier, INT32 iResult )
	{
		return HandleItemFailure( pSoldier, iResult );
	}

	// While an attack resolves in turn-based combat the host holds every command (single player's UI is locked
	// then), in order; they run once it is over (HostRunHeld). The player gets "queued" (CMD_RESULT), then the result.
	static BOOLEAN HostMustHold()
	{
		return ( InTurnBasedCombat() && gTacticalStatus.ubAttackBusyCount > 0 ) || SyncAidHoldsOrders();
	}

	static void HostRunCommand( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		CoopReader	msg( data );
		UINT16		usCmd = msg.Type();
		UINT16		usID = 0xFFFF;
		std::string	sWhy;
		BOOLEAN		fDone = FALSE;

		gCaptured.clear();
		gsResultBox.clear();
		gfCapturing = TRUE;
		gubCapturingFor = ubPlayer;
		{
			CoopReader peek( data );		// every command starts with its soldier
			UINT16 usPeekID = peek.U16();
			ItemCmdsHostOtherCommand( usCmd, usPeekID );		// a new order for a merc whose pickup menu is open closes it
			WorldCmdsHostOtherCommand( usCmd, usPeekID );		// the same for its door menu
		}
		if ( ItemCmdsIsCommand( usCmd ) )
			fDone = ItemCmdsHostRun( ubPlayer, usCmd, msg, usID, sWhy );
		else if ( TrapBoxIsCommand( usCmd ) )
			fDone = TrapBoxHostRun( ubPlayer, msg, usID, sWhy );
		else if ( WorldCmdsIsCommand( usCmd ) )
			fDone = WorldCmdsHostRun( ubPlayer, usCmd, msg, usID, sWhy );
		else if ( TalkIsCommand( usCmd ) )
			fDone = TalkHostRun( ubPlayer, msg, usID, sWhy );
		else if ( ShopIsCommand( usCmd ) )
			fDone = ShopHostRun( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_MOVE )
			fDone = HostCmdMove( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_STANCE )
			fDone = HostCmdStance( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_HAND_ANIM )
			fDone = HostCmdHandAnim( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_TURN )
			fDone = HostCmdTurn( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_ATTACK )
			fDone = HostCmdAttack( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_MODES )
			fDone = ModesHostRun( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_SKILL )
			fDone = SkillsHostRun( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_MILITIA_ORDER )
			fDone = MilitiaHostRun( ubPlayer, msg, usID, sWhy );
		else if ( usCmd == COOP_MSG_CMD_INV_KEY )
			fDone = InvKeysHostRun( ubPlayer, msg, usID, sWhy );
		gfCapturing = FALSE;
		if ( fDone && usCmd != COOP_MSG_CMD_MODES )		// stealth or a scope alone does not take the end-turn vote back
			CombatOrderGiven( ubPlayer );

		// One text: our reason, then the engine's lines.
		std::string sText = sWhy;
		for ( size_t i = 0; i < gCaptured.size(); i++ )
			sText += ( sText.empty() ? "" : " " ) + gCaptured[i];
		gCaptured.clear();
		if ( !fDone && sText.empty() )
			sText = "The host refused the order.";
		if ( sText.size() > COOP_MAX_TEXT_LENGTH )
			sText.resize( COOP_MAX_TEXT_LENGTH );

		UINT8 ubBusy = fDone && gHostUIBusy.count( usID ) ? 1 : 0;
		std::string sBox;
		sBox.swap( gsResultBox );
		HostSendResult( ubPlayer, usCmd, msg.Seq(), usID, fDone ? CMD_DONE : CMD_REFUSED, sText, ubBusy, sBox );
	}

	// An order given for a game the host has left (it loaded a saved one): never run in the new one.
	static void HostRefuseOldGame( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		CoopReader	msg( data );
		UINT16		usID = msg.U16();
		ItemCmdsHostRefusedEarly( ubPlayer, msg.Type(), msg.Seq() );
		Log( "host: %s seq %u from player %u refused: it was given before the host loaded a saved game", MsgTypeName( msg.Type() ), msg.Seq(), ubPlayer );
		HostSendResult( ubPlayer, msg.Type(), msg.Seq(), usID, CMD_REFUSED, "The host loaded another game." );
	}

	void ControlHostGameLoads()
	{
		std::deque<HELD_CMD> old;
		old.swap( gHeld );
		for ( size_t i = 0; i < old.size(); i++ )
			HostRefuseOldGame( old[i].ubPlayer, old[i].data );
		gHostUIBusy.clear();
	}

	void ControlHostReceived( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		if ( SyncHostOldGame( ubPlayer ) )
			return HostRefuseOldGame( ubPlayer, data );
		if ( !HostMustHold() && gHeld.empty() )
		{
			HostRunCommand( ubPlayer, data );
			return;
		}

		CoopReader	msg( data );
		UINT16		usID = msg.U16();		// every command starts with its soldier
		if ( gHeld.size() >= MAX_HELD_CMDS )
		{
			ItemCmdsHostRefusedEarly( ubPlayer, msg.Type(), msg.Seq() );	// the HOLDER answer first, as its code
			HostSendResult( ubPlayer, msg.Type(), msg.Seq(), usID, CMD_REFUSED, "Too many orders wait on the host; order again." );
			return;
		}
		HELD_CMD held;
		held.ubPlayer = ubPlayer;
		held.data = data;
		gHeld.push_back( held );
		HostSendResult( ubPlayer, msg.Type(), msg.Seq(), usID, CMD_QUEUED, "" );
		Log( "host: %s seq %u from player %u held (attack busy %u, %u held)", MsgTypeName( msg.Type() ), msg.Seq(), ubPlayer,
			gTacticalStatus.ubAttackBusyCount, (UINT32)gHeld.size() );
	}

	// Host: the held commands, in order, until one starts an attack again.
	static void HostRunHeld()
	{
		while ( !gHeld.empty() && !HostMustHold() )
		{
			HELD_CMD held = gHeld.front();
			gHeld.pop_front();
			Log( "host: running a held command of player %u (%u left)", held.ubPlayer, (UINT32)gHeld.size() );
			HostRunCommand( held.ubPlayer, held.data );
		}
	}

	BOOLEAN ScreenMsgCaptured( UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText )
	{
		if ( !gfCapturing || !IsHost() || pText == NULL )
		{
			if ( IsHost() && pText != NULL && HandUseLine( usColor, ubPriority, pText ) )
				return TRUE;		// a client's merc acts after its walk
			WorldBoxScreenMsg( usColor, ubPriority, pText );		// a line of the game events goes to every client too
			return FALSE;
		}

		std::string sLine = WideToUtf8( pText );
		// A check the engine makes twice (ours first, then the UI function's own) shows its line twice: keep one.
		for ( size_t i = 0; i < gCaptured.size(); i++ )
		{
			if ( gCaptured[i] == sLine )
				return TRUE;
		}
		gCaptured.push_back( sLine );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Hooks

	static void ClientSendMove( SOLDIERTYPE *pSoldier, INT32 sDestGridNo, UINT16 usMovementAnim, UINT8 ubKind )
	{
		ModesClientScan( TRUE );		// stealth sets the cost and noise of the steps

		CoopWriter msg( COOP_MSG_CMD_MOVE, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U32( (UINT32)sDestGridNo );
		msg.U16( usMovementAnim );
		msg.U16( (UINT16)pSoldier->usUIMovementMode );
		msg.U8( pSoldier->bReverse ? 1 : 0 );
		msg.U8( gfGetNewPathThroughPeople ? 1 : 0 );
		msg.U8( ubKind );
		msg.U8( ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) && ( pSoldier->usSoldierFlagMask2 & SOLDIER_RAM_THROUGH_OBSTACLES ) ? 1 : 0 );
		SendToHost( msg );
		if ( InTurnBasedCombat() )
			gWalkLock[ (UINT16)pSoldier->ubID ] = 0;
		Log( "client: CMD_MOVE %s (%u) to %d, anim %u%s; here: %s (%u), end height %u, fast %u", SoldierName( pSoldier ).c_str(),
			(UINT16)pSoldier->ubID, sDestGridNo, usMovementAnim, ubKind == MOVE_CONTINUE ? ", going on" : "",
			gAnimControl[ pSoldier->usAnimState ].zAnimStr, pSoldier->usAnimState,
			gAnimControl[ pSoldier->usAnimState ].ubEndHeight, pSoldier->flags.fUIMovementFast ? 1 : 0 );
	}

	// The path search asks whether this vehicle rams through obstacles: the engine reads Shift on this computer, another
	// player's vehicle has its driver's (the flag of its last order).
	BOOLEAN VehicleRams( SOLDIERTYPE *pVehicle )
	{
		if ( HooksOn() && pVehicle != NULL && pVehicle->bTeam == OUR_TEAM && OwnerOf( pVehicle ) != LocalPlayerID() )
			return ( pVehicle->usSoldierFlagMask2 & SOLDIER_RAM_THROUGH_OBSTACLES ) ? TRUE : FALSE;
		return _KeyDown( SHIFT ) ? TRUE : FALSE;
	}

	// The engine moves the player's view along with a merc (its squad, the selection, the panel): not with another player's.
	BOOLEAN MyView( SOLDIERTYPE *pSoldier )
	{
		return !HooksOn() || pSoldier == NULL || OwnerOf( pSoldier ) == LocalPlayerID();
	}

	// The engine's own way (lock the UI, then its path call) ends at NewPath's "no path" on a client: nothing would come from
	// the host to take the wait cursor away.
	BOOLEAN UIContinueMove( SOLDIERTYPE *pSoldier, INT32 sDestGridNo )
	{
		if ( !HooksOn() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM || guiApplying )
			return FALSE;
		if ( OwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ShowRefused( pSoldier );
			return TRUE;
		}
		if ( !IsClient() )
			return FALSE;
		if ( !SyncHoldsCommand( "CMD_MOVE" ) )
			ClientSendMove( pSoldier, sDestGridNo, pSoldier->usUIMovementMode, MOVE_CONTINUE );
		return TRUE;
	}

	BOOLEAN NewPath( SOLDIERTYPE *pSoldier, INT32 sDestGridNo, UINT16 usMovementAnim, BOOLEAN fFromUI,
		BOOLEAN fForceRestart, BOOLEAN &fResult, void *pCaller )
	{
		if ( !HooksOn() || pSoldier == NULL )
			return FALSE;

		BOOLEAN fPlayerMerc = ( pSoldier->bTeam == OUR_TEAM );

		if ( IsClient() )
		{
			// A client never searches for a path. Only a player's click on a merc goes on
			// (to the host, below); every other call (the engine's walk: a blocked walker, a continued move, an item walk;
			// a co-op apply) gets "no path" and is logged. The host's own call for it comes as MOVE.
			fResult = FALSE;
			if ( guiApplying || !fPlayerMerc || ( fFromUI != 1 && fFromUI != 3 ) )
			{
				Log( "client: path call for %s (%u) to %d not run here (from UI %u, applying %u, caller +%08x): the host's MOVE decides",
					SoldierName( pSoldier ).c_str(), (UINT16)pSoldier->ubID, sDestGridNo, (UINT32)fFromUI, guiApplying,
					(UINT32)( (size_t)pCaller - (size_t)GetModuleHandle( NULL ) ) );
				return TRUE;
			}

			if ( OwnerOf( pSoldier ) != LocalPlayerID() )
			{
				ShowRefused( pSoldier );
				return TRUE;
			}
			if ( SyncHoldsCommand( "CMD_MOVE" ) )
			{
				UnSetUIBusy( pSoldier->ubID );		// as a refused move's CMD_RESULT: UIHandleCMoveMerc may have locked the UI
				return TRUE;
			}
			ClientSendMove( pSoldier, sDestGridNo, usMovementAnim, fForceRestart ? MOVE_RESTART : MOVE_PLAIN );

			// As if the path was found: the UI plays its "OK" and goes on; the merc moves when the host says so.
			fResult = TRUE;
			return TRUE;
		}

		// Host: every team's paths go to the clients (the AI runs only here).
		if ( gHostInPath.count( pSoldier->ubID ) )
			return FALSE;		// the call HostRunPath makes
		if ( fPlayerMerc && fFromUI && !guiApplying && OwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ShowRefused( pSoldier );
			fResult = FALSE;
			return TRUE;
		}
		fResult = HostRunPath( pSoldier, sDestGridNo, usMovementAnim, fFromUI, fForceRestart );
		return TRUE;
	}

	BOOLEAN UIStanceChange( UINT16 usSoldierID, INT8 bNewStance )
	{
		SOLDIERTYPE *pSoldier = PlayerMerc( usSoldierID );

		if ( !HooksOn() || pSoldier == NULL || guiApplying )
			return FALSE;

		if ( IsClient() )
		{
			if ( OwnerOf( pSoldier ) != LocalPlayerID() )
			{
				ShowRefused( pSoldier );
				return TRUE;
			}
			if ( SyncHoldsCommand( "CMD_STANCE" ) )
				return TRUE;
			CoopWriter msg( COOP_MSG_CMD_STANCE, NextSeq() );
			msg.U16( usSoldierID );
			msg.U32( pSoldier->uiUniqueSoldierIdValue );
			msg.U8( (UINT8)bNewStance );
			SendToHost( msg );
			gPendingStance[ usSoldierID ] = bNewStance;
			Log( "client: CMD_STANCE %s (%u) to %d", SoldierName( pSoldier ).c_str(), usSoldierID, bNewStance );
			return TRUE;
		}

		// Host.
		if ( gHostInStance.count( usSoldierID ) )
			return FALSE;		// the call HostRunStance makes
		if ( OwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ShowRefused( pSoldier );
			return TRUE;
		}
		HostRunStance( pSoldier, bNewStance );
		return TRUE;
	}

	BOOLEAN UITurn( SOLDIERTYPE *pSoldier, INT16 sXPos, INT16 sYPos, BOOLEAN &fResult )
	{
		if ( !HooksOn() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM || guiApplying )
			return FALSE;

		if ( IsClient() )
		{
			fResult = FALSE;
			if ( OwnerOf( pSoldier ) != LocalPlayerID() )
			{
				ShowRefused( pSoldier );
				return TRUE;
			}
			if ( SyncHoldsCommand( "CMD_TURN" ) )
				return TRUE;
			CoopWriter msg( COOP_MSG_CMD_TURN, NextSeq() );
			msg.U16( pSoldier->ubID );
			msg.U32( pSoldier->uiUniqueSoldierIdValue );
			msg.U16( (UINT16)sXPos );
			msg.U16( (UINT16)sYPos );
			SendToHost( msg );
			Log( "client: CMD_TURN %s (%u) towards %d,%d", SoldierName( pSoldier ).c_str(), (UINT16)pSoldier->ubID, sXPos, sYPos );
			fResult = TRUE;		// as if it turned; it does when the host says so
			return TRUE;
		}

		// Host.
		if ( gHostInTurn.count( pSoldier->ubID ) )
			return FALSE;		// the call HostRunTurn makes
		if ( OwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ShowRefused( pSoldier );
			fResult = FALSE;
			return TRUE;
		}
		fResult = HostRunTurn( pSoldier, sXPos, sYPos );
		return TRUE;
	}

	// The engine's own choice (not a click) was another player's merc: select this player's first merc in the sector
	// instead (its squad's first, else any), as single player always has a merc selected in tactical. Before,
	// when the squad's first merc was the client's, the host kept none selected, and the end of the
	// attack (InternalReduceAttackBusyCount) found nobody, so the battle never ended.
	static void SelectOwnInstead( SOLDIERTYPE *pRefused )
	{
		static BOOLEAN fBusy = FALSE;
		if ( fBusy || !gfWorldLoaded )
			return;
		SOLDIERTYPE *pCur = gusSelectedSoldier < TOTAL_SOLDIERS ? MercPtrs[ gusSelectedSoldier ] : NULL;
		if ( pCur != NULL && pCur->bActive && pCur->bInSector && pCur->bTeam == OUR_TEAM && OwnerOf( pCur ) == LocalPlayerID() &&
			pCur->stats.bLife >= OKLIFE )
			return;		// one of mine is selected already
		SOLDIERTYPE *pPick = NULL;
		for ( int iPass = 0; iPass < 2 && pPick == NULL; iPass++ )
		{
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			{
				SOLDIERTYPE *p = id;
				if ( !p->bActive || !p->bInSector || p->stats.bLife < OKLIFE || OwnerOf( p ) != LocalPlayerID() ||
					( iPass == 0 && p->bAssignment != pRefused->bAssignment ) )
					continue;
				pPick = p;
				break;
			}
		}
		static std::set<UINT32> loggedNone;		// refused mercs with nobody to pick: each logged once (the engine asks each frame)
		if ( pPick == NULL )
		{
			if ( loggedNone.insert( pRefused->uiUniqueSoldierIdValue ).second )
				Log( "%s: the engine selected %s (%s's merc); no merc of mine in the sector to select instead (logged once)",
					IsHost() ? "host" : "client", SoldierName( pRefused ).c_str(), PlayerName( OwnerOf( pRefused ) ).c_str() );
			// A loaded sync carries the host's selection: nobody instead, as the engine without a merc to select (the
			// a client without mercs had the host's Wolf selected).
			if ( IsClient() && pCur != NULL && OwnerOf( pCur ) != LocalPlayerID() )
			{
				Log( "client: %s (%s's merc) no longer selected: nobody", SoldierName( pCur ).c_str(), PlayerName( OwnerOf( pCur ) ).c_str() );
				gusSelectedSoldier = NOBODY;
				SetCurrentInterfacePanel( TEAM_PANEL );
			}
			return;
		}
		loggedNone.clear();
		Log( "%s: the engine selected %s (%s's merc): %s (mine) selected instead", IsHost() ? "host" : "client", SoldierName( pRefused ).c_str(),
			PlayerName( OwnerOf( pRefused ) ).c_str(), SoldierName( pPick ).c_str() );
		fBusy = TRUE;
		SelectSoldier( pPick->ubID, FALSE, FALSE );
		fBusy = FALSE;
	}

	BOOLEAN MaySelect( UINT16 usSoldierID, BOOLEAN fFromUI )
	{
		SOLDIERTYPE *pSoldier = PlayerMerc( usSoldierID );

		if ( !HooksOn() || pSoldier == NULL || guiApplying || OwnerOf( pSoldier ) == LocalPlayerID() )
			return TRUE;
		if ( fFromUI )
			ShowRefused( pSoldier );
		else
			SelectOwnInstead( pSoldier );
		return FALSE;
	}

	// A client's UI action the host does not run yet ("Actions"): refused with a message.
	static BOOLEAN ClientRefusesAction( SOLDIERTYPE *pSoldier, const char *pWhat )
	{
		if ( !IsClient() || !HooksOn() || guiApplying )
			return FALSE;

		UINT32 uiNow = GetTickCount();
		UINT16 usID = pSoldier != NULL ? (UINT16)pSoldier->ubID : 0xFFFF;

		Log( "client: %s by soldier %u refused (not in co-op yet)", pWhat, usID );
		if ( usID != gusLastRefuseSoldier || uiNow - guiLastRefuseTime >= REFUSE_MSG_INTERVAL )
		{
			gusLastRefuseSoldier = usID;
			guiLastRefuseTime = uiNow;
			ShowStatus( "Co-op: %s is not possible for clients yet.", pWhat );
		}
		return TRUE;
	}

	// Client: the attack of one of my mercs, at UIHandleMercAttack's HandleItem call, goes to the host (CMD_ATTACK).
	// pTargetSoldier: the soldier under the cursor (the host aims at where that soldier is when it runs the order: in
	// real time the target may have walked on meanwhile).
	BOOLEAN UIAttack( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTargetSoldier, INT32 sTargetGridNo, INT8 bTargetLevel, INT32 usMapPos, UINT16 usItem,
		BOOLEAN fCubeLevel2 )
	{
		if ( !IsClient() || !HooksOn() || guiApplying || pSoldier == NULL )
			return FALSE;
		if ( OwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ShowRefused( pSoldier );
			return TRUE;
		}
		// first aid with the med kit in hand and a wire fence cut are item uses, not attacks (CMD_ITEM_USE).
		if ( WorldCmdsUIItemUse( pSoldier, pTargetSoldier, sTargetGridNo, bTargetLevel, usMapPos, usItem ) )
			return TRUE;
		if ( SyncHoldsCommand( "CMD_ATTACK" ) )
			return TRUE;
		ModesClientScan( TRUE );		// the shot uses the scope and barrels chosen before it
		std::string sWhat = AttackRefusal( pSoldier, usItem, pSoldier->bWeaponMode, usMapPos,
			WhoIsThere2( sTargetGridNo, bTargetLevel ) != NOBODY );
		if ( !sWhat.empty() && !HandItemFights( usItem ) )
		{
			Log( "client: item %u of soldier %u does nothing at %d (as single player)", usItem, (UINT16)pSoldier->ubID, sTargetGridNo );
			return TRUE;
		}
		if ( !sWhat.empty() )
			return ClientRefusesAction( pSoldier, sWhat.c_str() );
		BOOLEAN fTurnBased = InTurnBasedCombat();
		if ( fTurnBased && gusOwnAttacker != 0xFFFF && !gfOwnAttackRun )
		{
			Log( "client: attack by soldier %u not sent: the order for soldier %u has no answer yet", (UINT16)pSoldier->ubID,
				gusOwnAttacker );
			ShowStatus( "Co-op: the last attack order has no answer from the host yet." );
			return TRUE;
		}

		CoopWriter msg( COOP_MSG_CMD_ATTACK, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( fTurnBased ? 1 : 0 );
		msg.U16( pTargetSoldier != NULL ? (UINT16)pTargetSoldier->ubID : 0xFFFF );
		msg.U32( pTargetSoldier != NULL ? pTargetSoldier->uiUniqueSoldierIdValue : 0 );
		msg.U32( (UINT32)sTargetGridNo );
		msg.U8( (UINT8)bTargetLevel );
		msg.U32( (UINT32)usMapPos );
		msg.U8( (UINT8)gsInterfaceLevel );
		msg.U16( usItem );
		msg.U8( (UINT8)pSoldier->aiData.bAimTime );		// UIHandleMercAttack: bShownAimTime in turn-based combat, else the maximum
		msg.U8( (UINT8)pSoldier->bWeaponMode );
		msg.U8( (UINT8)pSoldier->bDoBurst );
		msg.U8( pSoldier->bDoAutofire );
		msg.U8( (UINT8)pSoldier->bAimShotLocation );
		msg.U8( fCubeLevel2 ? 1 : 0 );
		msg.U8( pSoldier->flags.fDoSpread ? 1 : 0 );
		for ( UINT32 i = 0; i < MAX_BURST_SPREAD_TARGETS; i++ )
			msg.U32( (UINT32)( pSoldier->flags.fDoSpread ? pSoldier->sSpreadLocations[i] : 0 ) );
		SendToHost( msg );
		Log( "client: CMD_ATTACK %s (%u) %s at %d level %d (target %d, clicked %d), item %u, aim %d, mode %d, burst %d, auto %u, body %d%s%s",
			SoldierName( pSoldier ).c_str(), (UINT16)pSoldier->ubID, fTurnBased ? "turn-based" : "real time", sTargetGridNo,
			bTargetLevel, pTargetSoldier != NULL ? (INT32)(UINT16)pTargetSoldier->ubID : -1, usMapPos, usItem,
			pSoldier->aiData.bAimTime, pSoldier->bWeaponMode, pSoldier->bDoBurst, pSoldier->bDoAutofire,
			pSoldier->bAimShotLocation, fCubeLevel2 ? ", cube level 2" : "", pSoldier->flags.fDoSpread ? ", spread" : "" );

		// A spread is used up by the order (the host ends it with the attack). In turn-based combat: HandleItem's lock
		// in single player (SetUIBusy), until the host's attack is over (ControlClientAttackOver) or it refuses. In
		// real time single player neither locks nor waits (a click during the fire animation is dropped above).
		pSoldier->flags.fDoSpread = FALSE;
		if ( !fTurnBased )
			return TRUE;
		gusOwnAttacker = pSoldier->ubID;
		gfOwnAttackRun = FALSE;
		SetUIBusy( pSoldier->ubID );
		return TRUE;
	}

	// Client: my attack order ends; unlock the UI it locked.
	static void ClientOwnAttackEnds( const char *pWhy )
	{
		if ( gusOwnAttacker == 0xFFFF )
			return;
		Log( "client: attack order of soldier %u over (%s)", gusOwnAttacker, pWhy );
		UnSetUIBusy( gusOwnAttacker );
		gusOwnAttacker = 0xFFFF;
		gfOwnAttackRun = FALSE;
	}

	// Client, from COMBAT: the host's attack busy went back to 0, or the players' turn ended (the turn lock takes the UI).
	void ControlClientAttackOver( BOOLEAN fTurnEnded )
	{
		if ( fTurnEnded )
		{
			ClientUIUnlock( "the players' turn ended" );
			if ( gusOwnAttacker != 0xFFFF )
				Log( "client: attack order of soldier %u dropped, the players' turn ended", gusOwnAttacker );
			const BOOLEAN fMine = gusOwnAttacker != 0xFFFF;
			gusOwnAttacker = 0xFFFF;
			gfOwnAttackRun = FALSE;
			// The attack that ends combat (the last enemy killed): no other team's turn takes the UI over, and UnSetUIBusy does
			// nothing out of combat. The wait cursor stayed until a load (a bloodcat).
			if ( fMine && !( gTacticalStatus.uiFlags & INCOMBAT ) )
			{
				UIHandleLAEndLockOurTurn( NULL );
				Log( "client: the attack ended combat: the UI is free" );
			}
			return;
		}
		if ( gfOwnAttackRun )
			ClientOwnAttackEnds( "the host's attack is over" );
	}

	// HandleItem's hooks while the host runs a client's attack.
	BOOLEAN HostRunsClientAttack()
	{
		return gfHostInAttack;
	}

	void AttackMapPos( INT32 &sMapPos )
	{
		if ( gfHostInAttack )
			sMapPos = gsAttackMapPos;
	}

	// the click with an item on the cursor goes on to its own checks and to UIItemPointerClick (CoopItemCmds.cpp),
	// which sends it as a command; refused here only for another player's merc.
	BOOLEAN UIItemPointerRefused( SOLDIERTYPE *pSoldier )
	{
		if ( !IsClient() || !HooksOn() || guiApplying || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM )
			return FALSE;
		if ( OwnerOf( pSoldier ) == LocalPlayerID() )
			return FALSE;
		ShowRefused( pSoldier );
		return TRUE;
	}

	BOOLEAN ClientNotYet( const char *pWhat )
	{
		if ( !IsClient() || !SessionIsConnected() || guiApplying )
			return FALSE;
		static std::string	sLast;		// one hotkey may ask for each merc of a squad: one line
		static UINT32		uiLast = 0;
		if ( sLast != pWhat || GetTickCount() - uiLast > REFUSE_MSG_INTERVAL )
		{
			sLast = pWhat;
			uiLast = GetTickCount();
			Log( "client: not yet a command: %s", pWhat );
			ShowStatus( "Co-op: %s is not possible for clients yet.", pWhat );
		}
		return TRUE;
	}

	BOOLEAN ControlClientRefuses( SOLDIERTYPE *pSoldier, const char *pWhat )
	{
		return ClientRefusesAction( pSoldier, pWhat );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: replaying the host's results

	static SOLDIERTYPE *ClientWorldSoldier( UINT16 usID, UINT32 uiUnique, UINT32 uiSeq, const char *pWhat )
	{
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );

		if ( pSoldier == NULL )
		{
			Log( "client: seq %u %s for soldier %u: not here, skipped", uiSeq, pWhat, usID );
			return NULL;
		}
		return pSoldier;
	}

	// Client: the host's path of each soldier as tiles (from the last MOVE), so a TILE snap can go on along it without
	// a path search. tiles[i] is the tile reached after the step dirs[i].
	struct CLIENT_PATH
	{
		UINT32				uiUnique;
		INT32				sFinal;
		std::vector<INT32>	tiles;
		std::vector<UINT16>	dirs;
	};
	static std::map<UINT16, CLIENT_PATH>	gClientPath;

	void ControlClientPathGone( UINT16 usID )
	{
		gClientPath.erase( usID );
	}

	// The real steps of the host's path start at sStart: dirs from usFirst on.
	static void ClientNotePath( SOLDIERTYPE *pSoldier, INT32 sStart, const UINT16 *pDirs, UINT16 usFirst, UINT16 usSize, INT32 sFinal )
	{
		CLIENT_PATH &rec = gClientPath[ pSoldier->ubID ];
		rec.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		rec.sFinal = sFinal;
		rec.tiles.clear();
		rec.dirs.clear();
		INT32 sTile = sStart;
		for ( UINT16 i = usFirst; i < usSize; i++ )
		{
			sTile = NewGridNo( sTile, DirectionInc( (UINT8)pDirs[i] ) );
			rec.tiles.push_back( sTile );
			rec.dirs.push_back( pDirs[i] );
		}
	}

	// Sets the soldier's path: pDirs[0..usSize), index 0.
	static void ClientSetPath( SOLDIERTYPE *pSoldier, const UINT16 *pDirs, UINT16 usSize, INT32 sFinal )
	{
		memset( pSoldier->pathing.usPathingData, 0, sizeof(pSoldier->pathing.usPathingData) );
		memcpy( pSoldier->pathing.usPathingData, pDirs, usSize * sizeof(UINT16) );
		pSoldier->pathing.usPathDataSize = usSize;
		pSoldier->pathing.usPathIndex = 0;
		pSoldier->pathing.sFinalDestination = sFinal;
	}

	// Client, a TILE snap: put the soldier on sTile of the host's path and walk on from there (no path search). FALSE:
	// that tile is not on the host's path known here.
	BOOLEAN ControlClientPathFrom( SOLDIERTYPE *pSoldier, INT32 sTile )
	{
		std::map<UINT16, CLIENT_PATH>::iterator it = gClientPath.find( pSoldier->ubID );
		if ( it == gClientPath.end() || it->second.uiUnique != pSoldier->uiUniqueSoldierIdValue )
			return FALSE;
		CLIENT_PATH &rec = it->second;
		size_t i = 0;
		while ( i < rec.tiles.size() && rec.tiles[i] != sTile )
			i++;
		if ( i >= rec.tiles.size() || i + 1 >= rec.tiles.size() )
			return FALSE;
		WorldPutSoldier( pSoldier, sTile );
		ClientSetPath( pSoldier, &rec.dirs[ i + 1 ], (UINT16)( rec.dirs.size() - i - 1 ), rec.sFinal );
		pSoldier->pathing.sDestination = pSoldier->sGridNo;
		AnimClientStartStep( pSoldier, pSoldier->usAnimState );
		return TRUE;
	}

	// The step from a tile to one next to it (NOWHERE's 0xFF: not next to it). Not GetDirectionToGridNoFromGridNo: its
	// result is the direction from its first tile to its second, against its parameters' names. Read by the names here from
	// it sent a merc put on the host's tile one step the wrong way, two tiles off the host's path
	// until the next correction (17315 to 17476, walked to 17154).
	static UINT8 StepBetween( INT32 sFrom, INT32 sTo )
	{
		for ( UINT8 ubDir = 0; ubDir < NUM_WORLD_DIRECTIONS; ubDir++ )
			if ( sFrom != sTo && NewGridNo( sFrom, DirectionInc( ubDir ) ) == sTo )
				return ubDir;
		return 0xFF;
	}

	// The host's MOVE ): the path only; the animation comes as the host's ANIM. The client
	// never runs the engine's path call for it.
	// - The host's soldier stood (or turn-based): its steps start at its tile (sFrom) from the path index. This one is
	//   put there if it is elsewhere (logged); the walk starts with the host's moving ANIM (ClientApplyAnim).
	// - The host's soldier walked ("already moving" branch): its new steps start at the tile it walks to (sNext), from
	//   index 1 (index 0 is the step being walked). This one walks on: its own steps up to sNext, then the host's.
	//   If sNext is not ahead on its path (a frame or two ahead of the host, it has set off for its old path's next tile;
	//   blocked mercs re-plan often), but it stands on the host's way or one tile beside its start, it walks there from
	//   where it is (before, it was put on the host's tile each time). Else it is put on the host's tile,
	//   heading for sNext (logged safety net).
	// - A soldier walking here onto the host's start tile (one step behind) walks on the same way.
	static void ClientApplyMove( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT32	sFrom = (INT32)msg.U32();
		INT32	sDest = (INT32)msg.U32();
		UINT16	usAnim = msg.U16();
		UINT8	ubWasMoving = msg.U8();
		INT32	sNext = (INT32)msg.U32();
		UINT8	ubReverse = msg.U8();
		UINT16	usUIMode = msg.U16();
		UINT16	usHostAnim = msg.U16();
		INT32	sFinalDest = (INT32)msg.U32();
		UINT16	usPathIndex = msg.U16();
		UINT16	usSize = msg.U16();
		UINT16	usPath[ MAX_PATH_LIST_SIZE ] = { 0 };

		for ( UINT16 i = 0; i < usSize && i < MAX_PATH_LIST_SIZE; i++ )
			usPath[i] = msg.U16();
		if ( !msg.OK() || usSize > MAX_PATH_LIST_SIZE || usPathIndex > usSize || TileIsOutOfBounds( sFrom ) || TileIsOutOfBounds( sNext ) ||
			TileIsOutOfBounds( sDest ) || usAnim >= NUMANIMATIONSTATES || usUIMode >= NUMANIMATIONSTATES || usHostAnim >= NUMANIMATIONSTATES )
		{
			Log( "client: bad MOVE from the host" );
			return;
		}

		SOLDIERTYPE *pSoldier = ClientWorldSoldier( usID, uiUnique, msg.Seq(), "MOVE" );
		if ( pSoldier == NULL )
			return;

		// What the engine's path call sets besides the path and the animation (EVENT_InternalGetNewSoldierPath).
		pSoldier->usUIMovementMode = usUIMode;
		pSoldier->bReverse = ubReverse ? TRUE : FALSE;
		pSoldier->aiData.ubPendingAction = NO_PENDING_ACTION;
		pSoldier->bGoodContPath = FALSE;
		pSoldier->flags.fDelayedMovement = FALSE;

		BOOLEAN		fWalkingHere = ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING ) ? TRUE : FALSE;
		BOOLEAN		fHostWalks = ( gAnimControl[ usHostAnim ].uiFlags & ANIM_MOVING ) ? TRUE : FALSE;
		INT32		sStart = ubWasMoving ? sNext : sFrom;		// where the host's real steps start
		UINT16		usFirst = ubWasMoving ? (UINT16)( usPathIndex + 1 ) : usPathIndex;
		if ( usFirst > usSize )
			usFirst = usSize;
		UINT16		usSteps = (UINT16)( usSize - usFirst );
		const char	*pHow;

		WorldLogWalk( "before path", pSoldier );
		ClientNotePath( pSoldier, sStart, usPath, usFirst, usSize, sFinalDest );

		// The tile this soldier walks to, and the steps after it: is sStart ahead on its path?
		INT32	sHere = pSoldier->pathing.sDestination;
		INT32	iKeep = -1;		// steps of its own path to keep after the current one
		if ( fWalkingHere && pSoldier->pathing.usPathIndex < pSoldier->pathing.usPathDataSize )
		{
			INT32 sTile = sHere;
			for ( UINT16 i = pSoldier->pathing.usPathIndex; ; i++ )
			{
				if ( sTile == sStart )
				{
					iKeep = i - pSoldier->pathing.usPathIndex;
					break;
				}
				if ( i + 1 >= pSoldier->pathing.usPathDataSize )
					break;
				sTile = NewGridNo( sTile, DirectionInc( (UINT8)pSoldier->pathing.usPathingData[ i + 1 ] ) );
			}
		}

		// A host soldier that stood starts at its tile: only a soldier arriving there here walks on (further back, the
		// host's next non-moving ANIM puts it on the host's tile, and kept steps of its own would lead astray).
		if ( iKeep >= 0 && ( ubWasMoving || iKeep == 0 ) && 1 + iKeep + usSteps <= MAX_PATH_LIST_SIZE )
		{
			// Walks on: the step being walked, its own steps up to sStart, then the host's. No animation restart, no pace
			// reset; arriving at its tile counts the step being walked as done (Overhead.cpp: usPathIndex++).
			UINT16 usNew[ MAX_PATH_LIST_SIZE ];
			UINT16 n = 0;
			for ( INT32 i = 0; i <= iKeep; i++ )
				usNew[ n++ ] = pSoldier->pathing.usPathingData[ pSoldier->pathing.usPathIndex + i ];
			for ( UINT16 i = usFirst; i < usSize; i++ )
				usNew[ n++ ] = usPath[i];
			ClientSetPath( pSoldier, usNew, n, sFinalDest );
			pHow = iKeep == 0 ? "path swapped" : "path joined up";
		}
		else if ( fWalkingHere && fHostWalks && usSteps + 1 <= MAX_PATH_LIST_SIZE &&
			( pSoldier->sGridNo == sStart || StepBetween( pSoldier->sGridNo, sStart ) != 0xFF ) )
		{
			// From where it is: onto sStart if it is beside it (the tile it came from, or the host's next), then the host's
			// steps. The pace (WorldNoteTile) takes up the difference.
			UINT16	usNew[ MAX_PATH_LIST_SIZE ];
			UINT16	n = 0;
			UINT8	ubStep = StepBetween( pSoldier->sGridNo, sStart );
			if ( ubStep != 0xFF )
				usNew[ n++ ] = ubStep;
			for ( UINT16 i = usFirst; i < usSize; i++ )
				usNew[ n++ ] = usPath[i];
			Log( "client: seq %u %s walks to %d here, the host's path starts at %d: joins it from %d", msg.Seq(),
				SoldierName( pSoldier ).c_str(), sHere, sStart, pSoldier->sGridNo );
			ClientSetPath( pSoldier, usNew, n, sFinalDest );
			pSoldier->pathing.sDestination = pSoldier->sGridNo;
			AnimClientStartStep( pSoldier, pSoldier->usAnimState );
			pHow = "path joined from here";
		}
		else
		{
			// A new walk, or the host's tile is not ahead here: start on the host's start tile.
			if ( fWalkingHere )
				Log( "client: seq %u %s walks to %d here, the host's path starts at %d: put on the host's tile %d", msg.Seq(),
					SoldierName( pSoldier ).c_str(), sHere, sStart, sFrom );
			else if ( pSoldier->sGridNo != sFrom )
				Log( "client: seq %u %s at %d, host at %d: moved there", msg.Seq(), SoldierName( pSoldier ).c_str(), pSoldier->sGridNo, sFrom );
			if ( fWalkingHere || pSoldier->sGridNo != sFrom )
				WorldPutSoldier( pSoldier, sFrom );
			WorldResetPace( usID );
			if ( ubWasMoving )
			{
				// The host's soldier is on its way from sFrom to sNext: one step there first (sNext == sFrom: none).
				UINT16 usNew[ MAX_PATH_LIST_SIZE ];
				UINT16 n = 0;
				if ( sNext != sFrom && usSteps + 1 <= MAX_PATH_LIST_SIZE )
				{
					UINT8 ubStep = StepBetween( sFrom, sNext );
					if ( ubStep != 0xFF )
						usNew[ n++ ] = ubStep;
				}
				for ( UINT16 i = usFirst; i < usSize && n < MAX_PATH_LIST_SIZE; i++ )
					usNew[ n++ ] = usPath[i];
				ClientSetPath( pSoldier, usNew, n, sFinalDest );
			}
			else
				ClientSetPath( pSoldier, &usPath[ usFirst ], usSteps, sFinalDest );
			pSoldier->pathing.sDestination = pSoldier->sGridNo;
			pSoldier->flags.fPastXDest = 0;
			pSoldier->flags.fPastYDest = 0;
			if ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_MOVING )
			{
				AnimClientStartStep( pSoldier, pSoldier->usAnimState );
				pHow = "new path, walks on";
			}
			else if ( ubWasMoving && fHostWalks )
			{
				// The host's soldier walked before its call, so no ANIM comes if its animation stayed.
				Log( "client: seq %u %s stands here, the host's walks (%s): walk started", msg.Seq(), SoldierName( pSoldier ).c_str(),
					gAnimControl[ usHostAnim ].zAnimStr );
				AnimClientWalk( pSoldier, usHostAnim );
				pHow = "new path, walk started";
			}
			else
				pHow = "new path, the host's ANIM starts it";
		}
		Log( "client: seq %u MOVE %s (%u) %d -> %d, anim %u, host %s (%u)%s: %s (%u steps, next %d)", msg.Seq(), SoldierName( pSoldier ).c_str(),
			usID, sFrom, sDest, usAnim, gAnimControl[ usHostAnim ].zAnimStr, usHostAnim, ubWasMoving ? ", host walking" : "", pHow,
			pSoldier->pathing.usPathDataSize, pSoldier->pathing.sDestination );
		WorldLogWalk( "after path", pSoldier );
	}

	static void ClientApply( const std::vector<UINT8> &data )
	{
		CoopReader msg( data );

		if ( msg.Type() == COOP_MSG_MOVE )
			ClientApplyMove( msg );
		else if ( !WorldClientApply( msg ) && !AnimClientApply( msg ) && !DesyncClientApply( msg ) && !CombatClientApply( msg ) &&
			!GroupsClientApply( msg ) && !ItemsClientApply( msg ) && !AttackClientApply( msg ) &&
			!QuotesClientApply( msg ) && !EnvClientApply( msg ) && !StrategicClientApply( msg ) &&
			!StratGroupsClientApply( msg ) && !LaptopClientApply( msg ) && !WorldBoxClientApply( msg ) && !MapStateClientApply( msg ) &&
			!EffectsClientApply( msg ) && !ItemCmdsClientApply( msg ) && !WorldCmdsClientApply( msg ) && !TrapBoxClientApply( msg ) && !HeliClientApply( msg ) && !SoundsClientApply( msg ) &&
			!TalkClientApply( msg ) &&
			!ShopClientApply( msg ) &&
			!ControlClientApplyUIFree( msg ) )
			SoldiersClientApply( msg );
	}

	void ControlClientReceived( const std::vector<UINT8> &data )
	{
		CoopReader msg( data );

		switch ( msg.Type() )
		{
			case COOP_MSG_NOTICE:
			{
				std::string sText = msg.Str( COOP_MAX_TEXT_LENGTH );
				if ( !msg.OK() )
					break;
				if ( msg.U8() != 0 )		// SendAlert's mark; a plain notice ends before it (reads 0)
					ShowAlertable( sText );
				else
					ShowStatus( "%s", sText.c_str() );
				break;
			}

			case COOP_MSG_CMD_RESULT:		// at once, not at the host's time: it only answers this player
			{
				UINT16		usCmd = msg.U16();
				UINT32		uiOrder = msg.U32();
				UINT16		usID = msg.U16();
				UINT8		ubDone = msg.U8();
				std::string	sText = msg.Str( COOP_MAX_TEXT_LENGTH );
				UINT8		ubBusy = msg.U8();
				std::string	sBox = msg.Str( COOP_MAX_TEXT_LENGTH );

				if ( !msg.OK() )
				{
					Log( "client: seq %u bad CMD_RESULT", msg.Seq() );
					break;
				}
				// The answer to an older order of the same kind for that merc ends nothing: the newer one is still on its way.
				std::map< std::pair<UINT16, UINT16>, UINT32 >::iterator itNewest = gNewestOrder.find( std::make_pair( usCmd, usID ) );
				BOOLEAN fNewest = itNewest == gNewestOrder.end() || itNewest->second == uiOrder;
				if ( !fNewest )
					Log( "client: CMD_RESULT %s soldier %u answers order %u, my newest is %u", MsgTypeName( usCmd ), usID, uiOrder, itNewest->second );
				// the order that locked my UI: a refusal unlocks it, a done order without the host's lock too.
				if ( fNewest && ubDone != CMD_QUEUED && usID == gusUILock && usCmd == gusUILockCmd && ( ubDone != CMD_DONE || !ubBusy ) )
					ClientUIUnlock( ubDone == CMD_DONE ? "done, no lock on the host" : "refused" );
				Log( "client: CMD_RESULT %s soldier %u %s%s%s", MsgTypeName( usCmd ), usID,
					ubDone == CMD_DONE ? "done" : ubDone == CMD_QUEUED ? "queued" : "refused", sText.empty() ? "" : ": ", sText.c_str() );
				if ( ubDone != CMD_QUEUED && usCmd == COOP_MSG_CMD_HAND_ANIM )
					DesyncOwnCommandAnswered( usID, msg.Seq(), uiOrder );
				if ( usCmd == COOP_MSG_CMD_MODES )
				{
					if ( ubDone != CMD_QUEUED )
						ModesClientAnswered( usID, msg.Seq(), uiOrder );
					if ( ubDone != CMD_REFUSED )
						break;		// nothing to tell
				}
				if ( ubDone == CMD_QUEUED )
				{
					ShowStatus( "Co-op: waiting for the attack under way, then the host runs the order." );
					break;
				}
				// A refused turn-based move: the UI locked itself for the walk (SetUIBusy in UIHandleCMoveMerc), and no
				// walk comes whose STOP would unlock it.
				SOLDIERTYPE *pSoldier = PlayerMerc( usID );
				if ( fNewest && !ubDone && usCmd == COOP_MSG_CMD_MOVE && pSoldier != NULL )
				{
					gWalkLock.erase( usID );
					UnSetUIBusy( pSoldier->ubID );
				}
				else if ( fNewest && ubDone == CMD_DONE && usCmd == COOP_MSG_CMD_MOVE && gWalkLock.count( usID ) )
					gWalkLock[ usID ] = msg.Seq();
				// My stance order ran: single player's UIHandleSoldierStanceChange ends with SetUIbasedOnStance (the
				// movement mode follows the new stance; a turn-based click moves with it). The hook skipped it, so a
				// prone or standing merc moved crouched.
				if ( fNewest && usCmd == COOP_MSG_CMD_STANCE && gPendingStance.count( usID ) )
				{
					if ( ubDone == CMD_DONE && pSoldier != NULL )
					{
						SetUIbasedOnStance( pSoldier, gPendingStance[ usID ] );
						Log( "client: %s's movement mode now %u (stance %d)", SoldierName( pSoldier ).c_str(),
							pSoldier->usUIMovementMode, gPendingStance[ usID ] );
					}
					gPendingStance.erase( usID );
				}
				// My attack order: a refusal unlocks the UI; once run, the host's attack busy ending does (COMBAT). Single
				// player resets the shown aim after a shot (HandleItem).
				if ( fNewest && usCmd == COOP_MSG_CMD_ATTACK && usID == gusOwnAttacker )
				{
					if ( ubDone == CMD_DONE )
					{
						gfOwnAttackRun = TRUE;
						guiOwnAttackSeq = msg.Seq();
						if ( pSoldier != NULL && InTurnBasedCombat() )
							pSoldier->aiData.bShownAimTime = REFINE_AIM_1;
					}
					else
						ClientOwnAttackEnds( "refused" );
				}
				ItemCmdsClientResult( usCmd, usID, ubDone == CMD_DONE, uiOrder );		// a refused pickup unlocks the UI
				MilitiaMapClientResult( usCmd, ubDone == CMD_DONE, uiOrder );
				LaptopClientResult( usCmd, usID, ubDone == CMD_DONE );		// a refused hire puts the profile's gear back
				if ( !sText.empty() )
					ShowStatus( "%s", sText.c_str() );
				if ( !sBox.empty() )		// the engine's box for my command (e.g. "dropped to the sector inventory")
				{
					std::wstring wBox = Utf8ToWide( sBox );
					Log( "client: the host's box for my command: %s", sBox.c_str() );
					DoScreenIndependantMessageBox( (CHAR16 *)wBox.c_str(), MSG_BOX_FLAG_OK, NULL );
				}
				break;
			}

			case COOP_MSG_SKYRIDER_LINE:	// at once: speech
				SkyriderClientLine( msg );
				break;

			case COOP_MSG_AUTORESOLVE:		// at once: a screen of the moment, the host is on it
				AutoResolveClientReceived( msg );
				break;

			case COOP_MSG_MILITIA_PLOT:		// at once: the group is waited for
				MilitiaMapClientPlot( msg );
				break;

			case COOP_MSG_WORLD_BOX:		// at once, as NOTICE (a box of the moment; the host is paused by its own)
			case COOP_MSG_WORLD_BOX_CLOSE:
				WorldBoxClientReceived( msg );
				break;

			case COOP_MSG_CONTROL:
			{
				UINT8					ubCount = msg.U8();
				std::map<UINT8, UINT8>	owners;

				for ( UINT32 i = 0; i < ubCount; i++ )
				{
					UINT8 ubProfile = msg.U8();
					owners[ ubProfile ] = msg.U8();
				}
				if ( !msg.OK() )
					return;
				gOwners.swap( owners );
				gfReselect = TRUE;
				Log( "client: control table, %u entries", (UINT32)gOwners.size() );
				for ( std::map<UINT8, UINT8>::iterator it = gOwners.begin(); it != gOwners.end(); ++it )
					Log( "client:   profile %u -> player %u", it->first, it->second );
				break;
			}

			case COOP_MSG_CLOCK:		// not kept but the newest (ControlSyncLoaded); later ones replace it
				gLastClock.uiSeq = msg.Seq();
				gLastClock.data = data;
				// fall through
			case COOP_MSG_NOISE:		// not kept: feedback of the moment
			case COOP_MSG_HIT:
			case COOP_MSG_BULLET:
			case COOP_MSG_BULLET_END:
			case COOP_MSG_BULLET_STEPS:
			case COOP_MSG_THROW:			// display of the moment, as BULLET
			case COOP_MSG_THROW_END:
			case COOP_MSG_EXPLOSION:
			case COOP_MSG_SHOT_SOUND:
			case COOP_MSG_WORLD_SOUND:		// as SHOT_SOUND
			case COOP_MSG_QUOTE:
			case COOP_MSG_BATTLE_SOUND:
			case COOP_MSG_MAP_MESSAGE:		// in order with the host's results, as QUOTE
			case COOP_MSG_PICKUP_MENU:		// at the host's time (its merc reached the item), not kept: a sync loaded after it ends the menu
			case COOP_MSG_STEAL_MENU:		// the same
			case COOP_MSG_PLAYER_BOX:		// the same (after the quote; a sync drops the waiting ones)
			case COOP_MSG_TALK:				// the same (in order with the quotes; after a sync the host sends OPEN again)
			case COOP_MSG_SHOP:				// the same (OPEN after the talk's CLOSE)
			case COOP_MSG_DOOR_MENU:		// the same (its merc reached the door)
			case COOP_MSG_UI_FREE:			// at the host's time (after the results of the order), not kept: a sync load unlocks
			case COOP_MSG_ITEM_LOCATOR:		// display of the moment
			case COOP_MSG_CAMERA:			// the same
			case COOP_MSG_DESYNC_CHECK:		// not kept: a sync loaded after it has newer state
			case COOP_MSG_STRAT_CHECK:		// the same
			case COOP_MSG_ITEMS_REPAIR:		// a repair after a check, at the host's time (after the results before it); not kept: a sync
			case COOP_MSG_MAP_FIX:			// loaded after it has the host's state (and MAP_FIX's records are in its temp file)
			{
				WORLD_MSG queued;
				queued.uiSeq = msg.TacTime();
				queued.data = data;
				gPlayback.push_back( queued );
				break;
			}

			case COOP_MSG_MOVE:
			case COOP_MSG_TILE:
			case COOP_MSG_STOP:
			case COOP_MSG_SIGHT:
			case COOP_MSG_ANIM:
			case COOP_MSG_DIR:
			case COOP_MSG_STATE:
			case COOP_MSG_SLOT:
			case COOP_MSG_SOLDIER_NEW:
			case COOP_MSG_SOLDIER_GONE:
			case COOP_MSG_MERC_PLACED:
			case COOP_MSG_VEHICLE_SEAT:
			case COOP_MSG_HELI:				// kept: a heli started right after a sector sync reaches a client still loading it (dropped)
			case COOP_MSG_COMBAT:
			case COOP_MSG_ITEM_ADD:
			case COOP_MSG_ITEM_REMOVE:
			case COOP_MSG_ITEM_DATA:
			case COOP_MSG_CORPSE:
			case COOP_MSG_CORPSE_GONE:
			case COOP_MSG_DEATH:
			case COOP_MSG_MAP_MARK:
			case COOP_MSG_WINDOW_HIT:
			case COOP_MSG_ITEM_VIS:		// kept and replayed after a sync like ITEM_ADD
			case COOP_MSG_DOOR:
			case COOP_MSG_MAP_CHANGE:
			case COOP_MSG_REVEAL:		// roofs: kept and replayed after a sync like DOOR
			case COOP_MSG_MINE_FLAGS:
			case COOP_MSG_SMOKE:			// state groups, kept and replayed after a sync like DOOR
			case COOP_MSG_LIGHTS:
			case COOP_MSG_STRUCT_STATE:
			case COOP_MSG_HOLDER:		// kept: the one sent after a sync's begin is applied after the load
			case COOP_MSG_ENV:
			case COOP_MSG_SCREEN:		// at the host's time: the results before the switch are applied first
			case COOP_MSG_STRAT:		// strategic groups: in order with SCREEN; off tactical applied on arrival
			case COOP_MSG_MERC_NEW:		// before the STRAT entries of that merc
			{
				if ( msg.Type() == COOP_MSG_SCREEN )
					Log( "client: seq %u SCREEN arrived", msg.Seq() );
				WORLD_MSG world;
				world.uiSeq = msg.Seq();
				world.data = data;
				gWorldMsgs.push_back( world );
				// While a sync arrives or loads every one is kept: the load needs all that are newer than its save.
				while ( gWorldMsgs.size() > MAX_KEPT_WORLD_MSGS && !SyncClientBusy() )
					gWorldMsgs.pop_front();

				world.uiSeq = msg.TacTime();
				gPlayback.push_back( world );
				if ( SyncClientBusy() && msg.Type() != COOP_MSG_TILE && msg.Type() != COOP_MSG_SIGHT && msg.Type() != COOP_MSG_STATE &&
					msg.Type() != COOP_MSG_STRAT && msg.Type() != COOP_MSG_MERC_NEW &&
					msg.Type() != COOP_MSG_ANIM && msg.Type() != COOP_MSG_DIR )
					Log( "client: seq %u %s kept until the sync is loaded", msg.Seq(), MsgTypeName( msg.Type() ) );
				break;
			}

			default:
				break;
		}
	}

	static void AwayClear( const char *pWhy );

	void ControlSyncLoaded( UINT32 uiSeq, UINT32 uiTac )
	{
		while ( !gWorldMsgs.empty() && gWorldMsgs.front().uiSeq <= uiSeq )
			gWorldMsgs.pop_front();
		AwayClear( "a sync was loaded" );		// held menus end with a load, as other menus do
		AnimSyncLoaded();
		CombatSyncLoaded();
		ModesSyncLoaded();
		SkillsSyncLoaded();
		StrategicSyncLoaded();
		MeanwhileSyncLoaded();

		// The load reset what was applied before it: queue every kept result newer than the save again, in order.
		// Not kept ones (feedback, checks) newer than the save are dropped, except the newest clock: the host sends
		// the clock only when it changed, so the next one may come after a desync check that compares it (found
		// Before, the client's clock stayed at the save's until the next tick, and the
		// first check after the join differed).
		gPlayback.clear();
		for ( std::deque<WORLD_MSG>::iterator it = gWorldMsgs.begin(); it != gWorldMsgs.end(); ++it )
		{
			CoopReader msg( it->data );
			WORLD_MSG queued;
			queued.uiSeq = msg.TacTime();
			queued.data = it->data;
			gPlayback.push_back( queued );
		}
		if ( !gLastClock.data.empty() && (INT32)( gLastClock.uiSeq - uiSeq ) > 0 )
		{
			CoopReader	msg( gLastClock.data );
			WORLD_MSG	queued;
			queued.uiSeq = msg.TacTime();
			queued.data = gLastClock.data;
			std::deque<WORLD_MSG>::iterator it = gPlayback.begin();
			while ( it != gPlayback.end() && (INT32)( it->uiSeq - queued.uiSeq ) <= 0 )
				++it;
			gPlayback.insert( it, queued );
			Log( "client: clock of seq %u queued again", gLastClock.uiSeq );
		}
		PlaybackSetClientTac( uiTac );
		gfReselect = TRUE;
		Log( "client: sync at seq %u loaded, %u newer host results queued again", uiSeq, (UINT32)gPlayback.size() );
	}

	std::string ControlQueuedText()
	{
		std::map<std::string, UINT32> counts;
		for ( std::deque<WORLD_MSG>::iterator it = gPlayback.begin(); it != gPlayback.end(); ++it )
		{
			CoopReader msg( it->data );
			counts[ MsgTypeName( msg.Type() ) ]++;
		}
		std::string sText;
		for ( std::map<std::string, UINT32>::iterator it = counts.begin(); it != counts.end(); ++it )
			sText += ( sText.empty() ? "" : ", " ) + it->first + " " + std::to_string( it->second );
		return sText.empty() ? std::string( "none" ) : sText;
	}

	// Client: apply the queued results whose time has come. Off tactical (map screen, laptop) there is no playback:
	// they are applied on arrival (StrategicAppliesOnArrival: the host's SCREEN back to tactical carries the
	// time of its first tactical frame, which a client on the map screen, whose time stands still there, never reached).
	// Away from tactical while the host plays it: what is only shown at that
	// moment is dropped (sounds, shots, quotes, the camera; the tactical desync check, whose walks do not run here); the
	// player's own menus and boxes wait until it is back (the host waits for the answer); the rest is state, applied.
	enum AwayWhat { AWAY_APPLY, AWAY_DROP, AWAY_HOLD };
	static std::vector< std::vector<UINT8> >	gAwayHeld;
	static std::map<std::string, UINT32>		gAwayDropped;

	static UINT8 AwayWhatFor( UINT16 usType, const std::vector<UINT8> &data )
	{
		switch ( usType )
		{
			case COOP_MSG_NOISE:
			case COOP_MSG_HIT:
			case COOP_MSG_BULLET:
			case COOP_MSG_BULLET_END:
			case COOP_MSG_BULLET_STEPS:
			case COOP_MSG_THROW:
			case COOP_MSG_THROW_END:
			case COOP_MSG_EXPLOSION:
			case COOP_MSG_SHOT_SOUND:
			case COOP_MSG_WORLD_SOUND:
			case COOP_MSG_QUOTE:
			case COOP_MSG_BATTLE_SOUND:
			case COOP_MSG_ITEM_LOCATOR:
			case COOP_MSG_CAMERA:
			case COOP_MSG_DESYNC_CHECK:
				return AWAY_DROP;
			case COOP_MSG_TALK:				// listening in: the lines; who talks is state (a talk's OVER dropped here left "Ann is talking" for good)
				return TalkAwayDrops( data ) ? AWAY_DROP : AWAY_APPLY;
			case COOP_MSG_PICKUP_MENU:
			case COOP_MSG_STEAL_MENU:
			case COOP_MSG_DOOR_MENU:
			case COOP_MSG_PLAYER_BOX:
				return AWAY_HOLD;
			default:
				return AWAY_APPLY;
		}
	}

	static void AwayClear( const char *pWhy )
	{
		if ( !gAwayHeld.empty() )
			Log( "client: %u held messages dropped (%s)", (UINT32)gAwayHeld.size(), pWhy );
		gAwayHeld.clear();
		gAwayDropped.clear();
	}

	void ControlClientBackInTactical()
	{
		std::string sDropped;
		for ( std::map<std::string, UINT32>::iterator it = gAwayDropped.begin(); it != gAwayDropped.end(); ++it )
			sDropped += ( sDropped.empty() ? "" : ", " ) + it->first + " " + std::to_string( it->second );
		CombatClientMusic( "back in tactical" );
		Log( "client: back in tactical: dropped while away: %s; %u held messages now", sDropped.empty() ? "none" : sDropped.c_str(),
			(UINT32)gAwayHeld.size() );
		gAwayDropped.clear();
		PlaybackJumpToPoint();
		std::vector< std::vector<UINT8> > held;
		held.swap( gAwayHeld );
		for ( size_t i = 0; i < held.size(); i++ )
			ClientApply( held[i] );
	}

	// Test aid "/latemove <ms>" (client): a MOVE is applied that much later: this game's walkers are ahead of the host's by
	// then, as now and then over a real connection.
	static UINT32	guiAidLateMove = 0;

	BOOLEAN LateMoveChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 10, "/latemove " ) != 0 )
			return FALSE;
		guiAidLateMove = (UINT32)atoi( sText.c_str() + 10 );
		ShowStatus( "/latemove: %u ms.", guiAidLateMove );
		return TRUE;
	}

	static void ClientPumpPlayback()
	{
		UINT32 uiTac = PlaybackClientTac();

		while ( !gPlayback.empty() )
		{
			BOOLEAN fDue = (INT32)( gPlayback.front().uiSeq - uiTac ) <= 0;
			if ( fDue && guiAidLateMove != 0 && CoopReader( gPlayback.front().data ).Type() == COOP_MSG_MOVE )
				fDue = (INT32)( gPlayback.front().uiSeq + guiAidLateMove - uiTac ) <= 0;
			if ( !fDue && !StrategicAppliesOnArrival() )
				break;
			std::vector<UINT8> data;
			data.swap( gPlayback.front().data );
			CoopReader peek( data );
			if ( StrategicClientAway() )
			{
				UINT8 ubWhat = AwayWhatFor( peek.Type(), data );
				if ( ubWhat == AWAY_DROP )
				{
					gAwayDropped[ MsgTypeName( peek.Type() ) ]++;
					gPlayback.pop_front();
					continue;
				}
				if ( ubWhat == AWAY_HOLD )
				{
					Log( "client: seq %u %s held until this game is back in tactical", peek.Seq(), MsgTypeName( peek.Type() ) );
					StrategicAlert( "A choice for one of your mercs waits in tactical." );
					gAwayHeld.push_back( data );
					gPlayback.pop_front();
					continue;
				}
			}
			if ( !fDue && peek.Type() != COOP_MSG_STRAT && peek.Type() != COOP_MSG_STRAT_CHECK )		// those: many, logged by their apply
			{
				CoopReader msg( data );
				Log( "client: seq %u %s applied on arrival (off tactical; host's time %u, mine %u)", msg.Seq(),
					MsgTypeName( msg.Type() ), gPlayback.front().uiSeq, uiTac );
			}
			gPlayback.pop_front();
			ClientApply( data );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	// In tactical, keep one of my own mercs selected (after a load or a table change), if I have one there.
	static void ReselectOwnMerc()
	{
		if ( !gfReselect || guiCurrentScreen != GAME_SCREEN || !gfWorldLoaded || SyncClientBusy() )
			return;
		gfReselect = FALSE;

		SOLDIERTYPE *pSelected = PlayerMerc( gusSelectedSoldier );
		if ( pSelected != NULL && OwnerOf( pSelected ) == LocalPlayerID() )
			return;

		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = PlayerMerc( i );

			if ( pSoldier != NULL && pSoldier->bInSector && pSoldier->stats.bLife >= OKLIFE && OwnerOf( pSoldier ) == LocalPlayerID() )
			{
				SelectSoldier( i, FALSE, TRUE );
				Log( "%s: selected own merc %s (%u)", IsHost() ? "host" : "client", SoldierName( pSoldier ).c_str(), i );
				return;
			}
		}
	}

	void ControlUpdate()
	{
		ChatMoveUpdate();
		if ( IsHost() )
			HostRunHeld();
		if ( IsClient() && ClientSkipsHostLogic() && !SyncClientBusy() )
		{
			ModesClientScan( TRUE );
			ClientPumpPlayback();
			ModesClientScan( FALSE );
		}
		if ( HooksOn() )
			ReselectOwnMerc();
	}

	void ControlStop()
	{
		AwayClear( "co-op stops" );
		ModesStop();
		HandUseStop();
		gOwners.clear();
		gLeftOwners.clear();
		gWorldMsgs.clear();
		gPlayback.clear();
		gLastClock = WORLD_MSG();
		gHostInPath.clear();
		gHostInStance.clear();
		gHostInTurn.clear();
		guiApplying = 0;
		gHeld.clear();
		gNewestOrder.clear();
		gfHostInAttack = FALSE;
		gusOwnAttacker = 0xFFFF;
		gusUILock = 0xFFFF;
		gHostUIBusy.clear();
		gfOwnAttackRun = FALSE;
		gWalkLock.clear();
	}
}
