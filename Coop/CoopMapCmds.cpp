#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <algorithm>
#include <deque>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Assignments.h"
#include "Campaign Types.h"
#include "Game Clock.h"
#include "Interface Control.h"
#include "LaptopSave.h"
#include "Map Screen Helicopter.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Map.h"
#include "mapscreen.h"
#include "Merc Contract.h"
#include "GameSettings.h"
#include "MessageBoxScreen.h"
#include "Overhead.h"
#include "Queen Command.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Squads.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Strategic Movement.h"
#include "Strategic Pathing.h"
#include "Text.h"
#include "Town Militia.h"
#include "Vehicles.h"
#include "worlddef.h"
#include "Map Information.h"

// Map screen commands.
//
// A client never changes strategic state itself: where its map screen UI would call the engine (a route confirmed, a
// route cancelled, a leaf of an assignment menu, a squad, a contract extension, a dismissal, militia training) the
// hook sends a command to the host and returns. The host runs each command on its next map screen (or laptop) frame
// with explicit arguments, repeating the checks the engine does only in its UI, and never reads or writes its own
// player's UI globals (selection lists, bSelectedInfoChar, gpDismissSoldier, sSelMapX/Y, the cost box's globals). One
// CMD_RESULT each, with the reason when refused. The result reaches the client as the strategic groups (STRAT).
//
// Control: route and cancel are group commands, accepted when the sender controls at least one
// (non-vehicle) member of the moving group; the other players' mercs in it move too, and those players get a line
// naming who changed it. Assignment, squad, contract and dismissal: the sender must control that merc. Militia
// training: no merc check. The same rules hold for the host's own UI (its hooks refuse another player's merc).
//
// Routes: the client plots locally (the engine edits the live merc paths while plotting; group waypoints are never
// touched on a client: RebuildWayPointsForGroupPath and ClearStrategicPathList's waypoint removal are gated). At the
// confirm it sends, per moving group, the route the group had when the plotting began (the engine's remembered
// previous path) and the plotted one, then puts its live paths back (RestorePreviousPaths): the host's path group
// brings the result. First command wins: the host refuses a route whose "had" part differs from the group's route now
// (changed meanwhile). While a client plots, its STRAT_CHECK does not compare the path kind (the plot is local).
//
// Chat aids (both sides; on the host they go through the same queue and checks as a client's command, as player 0):
// "/cmd route <merc> <x> <y>" (the merc's route plus the engine's path to x,y), "/cmd cancel <merc>", "/cmd assign
// <merc> <assignment> [p1 [p2 [p3]]]", "/cmd squad <merc> <n>" (1-based), "/cmd contract <merc> day|week|2weeks",
// "/cmd dismiss <merc>", "/cmd train <merc>" (client: the cost box), "/cmd trainhere <merc>" (test aid, see TrainHereAid).

// Engine state without a header (Strategic/mapscreen.cpp, Map Screen Interface.cpp, Assignments.cpp).
extern PathStPtr	gpCharacterPreviousMercPath[ CODE_MAXIMUM_NUMBER_OF_PLAYER_SLOTS ];
extern CHAR16		gsCustomErrorString[ 128 ];
extern UINT32		guiCurrentScreen;
void	RestorePreviousPaths( void );
BOOLEAN	BasicCanCharacterTrainMilitia( SOLDIERTYPE *pCharacter );
#ifdef JA2UB
BOOLEAN	CanMercBeAllowedToLeaveTeam( SOLDIERTYPE *pSoldier );
#endif

#define MAX_ROUTE_NODES		512

namespace coop
{
	typedef std::vector<UINT16> NODES;

	struct PENDING
	{
		UINT8				ubPlayer;
		std::vector<UINT8>	data;
	};
	static std::deque<PENDING>	gPending;				// host: commands waiting for its map screen frame
	static BOOLEAN				gfHostRunning = FALSE;	// host: running a command now (the engine hooks let it through)
	static UINT8				gubHostRunningFor = 0;	// host: the player whose command runs (its boxes go to it)
	static BOOLEAN				gfWaitLogged = FALSE;
	// Client: per character list slot, its route when the plotting began, kept when the host's path replaced the
	// remembered one during the plot (the "had" of CMD_ROUTE stays the plot's start: first command wins).
	static std::map<INT32, NODES>	gPlotHad;

	static BOOLEAN On()
	{
		return ( IsHost() || IsClient() ) && SessionIsConnected();
	}

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return WideToUtf8( pSoldier->GetName() );
	}

	static BOOLEAN IsVehicleSoldier( SOLDIERTYPE *pSoldier )
	{
		return ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) ? TRUE : FALSE;
	}

	static std::string NotYours( SOLDIERTYPE *pSoldier )
	{
		return Name( pSoldier ) + " is " + PlayerName( ControlOwnerOf( pSoldier ) ) + "'s merc.";
	}

	static std::string SectorOf( UINT16 usNode )
	{
		return StrategicSectorText( (INT16)( usNode % MAP_WORLD_X ), (INT16)( usNode / MAP_WORLD_X ), 0 );
	}

	static NODES PathNodes( PathStPtr pPath )
	{
		NODES nodes;
		for ( PathStPtr pNode = MoveToBeginningOfPathList( pPath ); pNode != NULL && nodes.size() < MAX_ROUTE_NODES; pNode = pNode->pNext )
			nodes.push_back( (UINT16)pNode->uiSectorId );
		return nodes;
	}

	static std::string NodesText( const NODES &nodes )
	{
		if ( nodes.empty() )
			return "none";
		std::string sText;
		for ( size_t i = 0; i < nodes.size(); i++ )
			sText += ( i ? " " : "" ) + SectorOf( nodes[i] );
		return sText;
	}

	static void WriteNodes( CoopWriter &msg, const NODES &nodes )
	{
		msg.U16( (UINT16)nodes.size() );
		for ( size_t i = 0; i < nodes.size(); i++ )
			msg.U16( nodes[i] );
	}

	static BOOLEAN ReadNodes( CoopReader &msg, NODES &nodes )
	{
		UINT16 usCount = msg.U16();
		if ( usCount > MAX_ROUTE_NODES )
			return FALSE;
		nodes.clear();
		for ( UINT16 i = 0; i < usCount; i++ )
		{
			UINT16 usNode = msg.U16();
			if ( usNode >= MAP_WORLD_X * MAP_WORLD_X )
				return FALSE;
			nodes.push_back( usNode );
		}
		return msg.OK();
	}

	// A merc of the players' team (in the sector or not).
	static SOLDIERTYPE *TeamMerc( UINT16 usID, UINT32 uiUnique )
	{
		if ( usID >= TOTAL_SOLDIERS )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ usID ];
		if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != uiUnique )
			return NULL;
		return pSoldier;
	}

	static SOLDIERTYPE *TeamMercByName( const char *pName )
	{
		for ( UINT32 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= (UINT32)gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[ i ];
			if ( pSoldier != NULL && pSoldier->bActive && _stricmp( Name( pSoldier ).c_str(), pName ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	// The members of the merc's movement group (the merc itself if it has none).
	static void GroupMembers( SOLDIERTYPE *pSoldier, std::vector<SOLDIERTYPE *> &members )
	{
		members.clear();
		UINT8 ubGroup = GetSoldierGroupId( pSoldier );
		GROUP *pGroup = ubGroup != 0 ? GetGroup( ubGroup ) : NULL;
		if ( pGroup != NULL && pGroup->usGroupTeam == OUR_TEAM )
			for ( PLAYERGROUP *pPlayer = pGroup->pPlayerList; pPlayer != NULL; pPlayer = pPlayer->next )
				if ( pPlayer->pSoldier != NULL )
					members.push_back( pPlayer->pSoldier );
		if ( std::find( members.begin(), members.end(), pSoldier ) == members.end() )
			members.push_back( pSoldier );
	}

	static std::string NamesOf( const std::vector<SOLDIERTYPE *> &members )
	{
		std::string sText;
		for ( size_t i = 0; i < members.size(); i++ )
			sText += ( i ? ", " : "" ) + Name( members[i] );
		return sText;
	}

	// Group commands: the player controls at least one member that is not a vehicle (a group of vehicles only: any).
	static BOOLEAN ControlsAMember( UINT8 ubPlayer, const std::vector<SOLDIERTYPE *> &members )
	{
		BOOLEAN fPeople = FALSE;
		for ( size_t i = 0; i < members.size(); i++ )
		{
			if ( IsVehicleSoldier( members[i] ) )
				continue;
			fPeople = TRUE;
			if ( ControlOwnerOf( members[i] ) == ubPlayer )
				return TRUE;
		}
		return !fPeople;
	}

	// A line to every other player with a merc in the group: who sent it where (sTo empty: the route is cancelled). On
	// the laptop as an alert. No question: routes are common, the players talk about them.
	static void NotifyRoute( UINT8 ubPlayer, const std::vector<SOLDIERTYPE *> &members, const std::string &sTo )
	{
		std::set<UINT8> others;
		for ( size_t i = 0; i < members.size(); i++ )
			if ( !IsVehicleSoldier( members[i] ) && ControlOwnerOf( members[i] ) != ubPlayer )
				others.insert( ControlOwnerOf( members[i] ) );
		std::string sLine = PlayerName( ubPlayer ) + ( sTo.empty() ? " cancelled the route of " + NamesOf( members ) + "." :
			" sent " + NamesOf( members ) + " to " + sTo + "." );
		for ( std::set<UINT8>::iterator it = others.begin(); it != others.end(); ++it )
		{
			Log( "host: route notice to %s: %s", PlayerName( *it ).c_str(), sLine.c_str() );
			SendAlert( *it, sLine );
		}
	}

	// A new route takes the group out of its sector at once: refused while another player's merc of it is in the loaded
	// sector and that player is in tactical (as its items, ControlMapItemsRefusal). Empty: free.
	static std::string RouteInUse( UINT8 ubPlayer, const std::vector<SOLDIERTYPE *> &members )
	{
		for ( size_t i = 0; i < members.size(); i++ )
		{
			UINT8 ubOwner = ControlOwnerOf( members[i] );
			if ( !IsVehicleSoldier( members[i] ) && ubOwner != ubPlayer && gfWorldLoaded && members[i]->bInSector && TimePlayerInTactical( ubOwner ) )
				return Name( members[i] ) + " is with " + PlayerName( ubOwner ) + " in tactical: the route was not set.";
		}
		return "";
	}

	static std::string MoveErrorText( INT8 bError, SOLDIERTYPE *pSoldier )
	{
		CHAR16 sText[ 1024 ];
		if ( bError == -99 )
			return WideToUtf8( gsCustomErrorString );
		if ( bError == 8 )
		{
			swprintf( sText, pMapErrorString[ 8 ], pCountryNames[ COUNTRY_NAME ] );
			return WideToUtf8( sText );
		}
		if ( bError >= 0 )
			return WideToUtf8( pMapErrorString[ bError ] );
		return Name( pSoldier ) + "'s group cannot move now.";
	}

	static std::string AssignmentText( INT8 bAssignment )
	{
		if ( bAssignment >= 0 && bAssignment < NUM_ASSIGNMENTS && pAssignmentStrings[ bAssignment ] != NULL )
			return WideToUtf8( pAssignmentStrings[ bAssignment ] );
		return "assignment " + std::to_string( (int)bAssignment );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Sending (client) or queueing (the host's own aids)

	static void Submit( CoopWriter &msg, UINT16 usType, const std::string &sWhat )
	{
		if ( IsHost() )
		{
			PENDING pending;
			pending.ubPlayer = LocalPlayerID();
			pending.data = msg.Data();
			gPending.push_back( pending );
			Log( "host: %s (my aid) queued: %s", MsgTypeName( usType ), sWhat.c_str() );
			return;
		}
		if ( SyncHoldsCommand( MsgTypeName( usType ) ) )
			return;
		SendToHost( msg );
		Log( "client: %s sent: %s", MsgTypeName( usType ), sWhat.c_str() );
	}

	void MapCmdsSubmit( CoopWriter &msg, UINT16 usType, const std::string &sWhat )
	{
		Submit( msg, usType, sWhat );
	}

	static void SendRoute( SOLDIERTYPE *pSoldier, const NODES &had, const NODES &plotted )
	{
		CoopWriter msg( COOP_MSG_CMD_ROUTE, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		WriteNodes( msg, had );
		WriteNodes( msg, plotted );
		Submit( msg, COOP_MSG_CMD_ROUTE, Name( pSoldier ) + "'s group, had " + NodesText( had ) + ", plotted " + NodesText( plotted ) );
	}

	static void SendCancel( SOLDIERTYPE *pSoldier, const NODES &had )
	{
		CoopWriter msg( COOP_MSG_CMD_ROUTE_CANCEL, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		WriteNodes( msg, had );
		Submit( msg, COOP_MSG_CMD_ROUTE_CANCEL, Name( pSoldier ) + "'s group, had " + NodesText( had ) );
	}

	static void SendAssign( SOLDIERTYPE *pSoldier, INT8 bAssignment, INT32 iParam1, INT32 iParam2, INT32 iParam3 )
	{
		CoopWriter msg( COOP_MSG_CMD_ASSIGN, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( (UINT8)bAssignment );
		msg.U32( (UINT32)iParam1 );
		msg.U32( (UINT32)iParam2 );
		msg.U32( (UINT32)iParam3 );
		char zText[128];
		_snprintf( zText, sizeof(zText), "%s, assignment %d (%s; %d %d %d)", Name( pSoldier ).c_str(), (int)bAssignment,
			AssignmentText( bAssignment ).c_str(), iParam1, iParam2, iParam3 );
		zText[ sizeof(zText) - 1 ] = '\0';
		Submit( msg, COOP_MSG_CMD_ASSIGN, zText );
	}

	static void SendSquad( SOLDIERTYPE *pSoldier, INT8 bSquad )
	{
		CoopWriter msg( COOP_MSG_CMD_SQUAD, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( (UINT8)bSquad );
		Submit( msg, COOP_MSG_CMD_SQUAD, Name( pSoldier ) + " to squad " + std::to_string( bSquad + 1 ) );
	}

	static void SendContract( SOLDIERTYPE *pSoldier, UINT8 ubAction )
	{
		CoopWriter msg( COOP_MSG_CMD_CONTRACT, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ubAction );
		Submit( msg, COOP_MSG_CMD_CONTRACT, Name( pSoldier ) + ", action " + std::to_string( ubAction ) );
	}

	static void SendPlain( SOLDIERTYPE *pSoldier, UINT16 usType )
	{
		CoopWriter msg( usType, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		Submit( msg, usType, Name( pSoldier ) );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine hooks (Coop.h)

	static BOOLEAN Plotting()
	{
		return GetSelectedDestChar() != -1 || fPlotForHelicopter || fPlotForMilitia;
	}

	BOOLEAN MapCmdsClientPlotting()
	{
		return IsClient() && On() && Plotting();
	}

	// The host's path of a merc arrived while this player plots: the engine's remembered path (what an abort or the
	// confirm puts back) becomes the host's, so this side ends with the host's path either way.
	void MapCmdsClientPathApplied( UINT16 usSoldier )
	{
		if ( !MapCmdsClientPlotting() || usSoldier >= TOTAL_SOLDIERS )
			return;
		for ( INT32 i = 0; i < giMAXIMUM_NUMBER_OF_PLAYER_SLOTS; i++ )
		{
			if ( !gCharactersList[ i ].fValid || !IsEntryInSelectedListSet( (INT16)i ) )
				continue;
			SOLDIERTYPE *pSoldier = gCharactersList[ i ].usSolID;
			if ( pSoldier != MercPtrs[ usSoldier ] )
				continue;
			if ( !gPlotHad.count( i ) )
				gPlotHad[ i ] = PathNodes( gpCharacterPreviousMercPath[ i ] );
			gpCharacterPreviousMercPath[ i ] = CopyPaths( GetSoldierMercPathPtr( pSoldier ), gpCharacterPreviousMercPath[ i ] );
			Log( "client: the host's path of %s arrived while plotting (%s; had %s when the plot began)", Name( pSoldier ).c_str(),
				NodesText( PathNodes( gpCharacterPreviousMercPath[ i ] ) ).c_str(), NodesText( gPlotHad[ i ] ).c_str() );
		}
	}

	struct ROUTE_REQ
	{
		SOLDIERTYPE	*pSoldier;
		NODES		had;
		NODES		plotted;
	};

	// The selected mercs' moving groups, one entry per group: what it had when the plotting began, what is plotted now.
	static void SelectedRoutes( std::vector<ROUTE_REQ> &reqs, BOOLEAN fPlotted )
	{
		std::set<UINT8> groups;
		reqs.clear();
		for ( INT32 i = 0; i < giMAXIMUM_NUMBER_OF_PLAYER_SLOTS; i++ )
		{
			if ( !gCharactersList[ i ].fValid || !IsEntryInSelectedListSet( (INT16)i ) )
				continue;
			SOLDIERTYPE *pSoldier = gCharactersList[ i ].usSolID;
			if ( pSoldier == NULL || !pSoldier->bActive )
				continue;
			UINT8 ubGroup = GetSoldierGroupId( pSoldier );
			if ( ubGroup != 0 && !groups.insert( ubGroup ).second )
				continue;
			ROUTE_REQ req;
			req.pSoldier = pSoldier;
			if ( fPlotted )
			{
				req.had = gPlotHad.count( i ) ? gPlotHad[ i ] : PathNodes( gpCharacterPreviousMercPath[ i ] );
				req.plotted = PathNodes( GetSoldierMercPathPtr( pSoldier ) );
			}
			else
				req.had = PathNodes( GetSoldierMercPathPtr( pSoldier ) );
			reqs.push_back( req );
		}
	}

	BOOLEAN RouteConfirm()
	{
		if ( !On() || gfHostRunning )
			return FALSE;
		std::vector<ROUTE_REQ> reqs;
		SelectedRoutes( reqs, TRUE );

		if ( IsHost() )
		{
			for ( size_t r = 0; r < reqs.size(); r++ )
			{
				std::vector<SOLDIERTYPE *> members;
				GroupMembers( reqs[r].pSoldier, members );
				if ( !ControlsAMember( LocalPlayerID(), members ) )
				{
					Log( "host: my route for %s's group refused: none of my mercs in it", Name( reqs[r].pSoldier ).c_str() );
					RestorePreviousPaths();
					ShowStatus( "%s's group has none of your mercs: route not changed.", Name( reqs[r].pSoldier ).c_str() );
					return TRUE;
				}
				std::string sWhy = reqs[r].had != reqs[r].plotted && reqs[r].plotted.size() >= 2 ? RouteInUse( LocalPlayerID(), members ) : "";
				if ( !sWhy.empty() )
				{
					Log( "host: my route for %s's group refused: %s", Name( reqs[r].pSoldier ).c_str(), sWhy.c_str() );
					RestorePreviousPaths();
					ShowStatus( "%s", sWhy.c_str() );
					return TRUE;
				}
			}
			for ( size_t r = 0; r < reqs.size(); r++ )
			{
				if ( reqs[r].had == reqs[r].plotted )
					continue;
				std::vector<SOLDIERTYPE *> members;
				GroupMembers( reqs[r].pSoldier, members );
				Log( "host: my route for %s's group: %s", Name( reqs[r].pSoldier ).c_str(), NodesText( reqs[r].plotted ).c_str() );
				NotifyRoute( LocalPlayerID(), members, reqs[r].plotted.size() < 2 ? std::string() :
					SectorOf( reqs[r].plotted.back() ) );
			}
			return FALSE;		// the engine rebuilds the waypoints
		}

		UINT32 uiSent = 0;
		for ( size_t r = 0; r < reqs.size(); r++ )
		{
			if ( reqs[r].had == reqs[r].plotted )
			{
				Log( "client: route of %s's group unchanged (%s): not sent", Name( reqs[r].pSoldier ).c_str(), NodesText( reqs[r].had ).c_str() );
				continue;
			}
			SendRoute( reqs[r].pSoldier, reqs[r].had, reqs[r].plotted );
			uiSent++;
		}
		// Back to the host's paths; its path group brings the result (RebuildWayPointsForGroupPath and the waypoint
		// removal are gated here, so only the live paths change).
		RestorePreviousPaths();
		gPlotHad.clear();
		if ( uiSent > 0 )
			ShowStatus( "Co-op: route sent to the host." );
		return TRUE;
	}

	BOOLEAN RouteCancel()
	{
		if ( !On() || gfHostRunning || Plotting() )		// inside a plot: a local edit, sent at the confirm
			return FALSE;
		std::vector<ROUTE_REQ> reqs;
		SelectedRoutes( reqs, FALSE );

		if ( IsHost() )
		{
			for ( size_t r = 0; r < reqs.size(); r++ )
			{
				if ( reqs[r].had.empty() )
					continue;
				std::vector<SOLDIERTYPE *> members;
				GroupMembers( reqs[r].pSoldier, members );
				if ( !ControlsAMember( LocalPlayerID(), members ) )
				{
					Log( "host: my cancel for %s's group refused: none of my mercs in it", Name( reqs[r].pSoldier ).c_str() );
					ShowStatus( "%s's group has none of your mercs: route not cancelled.", Name( reqs[r].pSoldier ).c_str() );
					return TRUE;
				}
			}
			for ( size_t r = 0; r < reqs.size(); r++ )
			{
				if ( reqs[r].had.empty() )
					continue;
				std::vector<SOLDIERTYPE *> members;
				GroupMembers( reqs[r].pSoldier, members );
				NotifyRoute( LocalPlayerID(), members, "" );
			}
			return FALSE;
		}

		UINT32 uiSent = 0;
		for ( size_t r = 0; r < reqs.size(); r++ )
		{
			if ( reqs[r].had.empty() )
				continue;
			SendCancel( reqs[r].pSoldier, reqs[r].had );
			uiSent++;
		}
		if ( uiSent > 0 )
			ShowStatus( "Co-op: route cancel sent to the host." );
		return TRUE;
	}

	// The mercs an assignment choice applies to: the menu's merc, then (on the map screen) the other selected mercs as
	// SetAssignmentForList takes them (Strategic/Assignments.cpp: valid, selected, not the menu's merc, not a vehicle).
	static void AssignTargets( SOLDIERTYPE *pSoldier, std::vector<SOLDIERTYPE *> &targets )
	{
		targets.clear();
		targets.push_back( pSoldier );
		if ( !( guiTacticalInterfaceFlags & INTERFACE_MAPSCREEN ) || bSelectedAssignChar == -1 )
			return;
		for ( INT32 i = 0; i < giMAXIMUM_NUMBER_OF_PLAYER_SLOTS; i++ )
		{
			if ( !gCharactersList[ i ].fValid || !IsEntryInSelectedListSet( (INT16)i ) || i == bSelectedAssignChar )
				continue;
			SOLDIERTYPE *pOther = gCharactersList[ i ].usSolID;
			if ( pOther != NULL && pOther->bActive && pOther != pSoldier && !IsVehicleSoldier( pOther ) )
				targets.push_back( pOther );
		}
	}

	// Host: refuse its own UI choice for another player's merc (TRUE: refused, shown).
	static BOOLEAN HostRefusesTargets( const std::vector<SOLDIERTYPE *> &targets, const char *pWhat )
	{
		for ( size_t i = 0; i < targets.size(); i++ )
		{
			if ( ControlOwnerOf( targets[i] ) != LocalPlayerID() )
			{
				Log( "host: my %s refused: %s", pWhat, NotYours( targets[i] ).c_str() );
				ShowStatus( "%s", NotYours( targets[i] ).c_str() );
				return TRUE;
			}
		}
		return FALSE;
	}

	BOOLEAN MapActionRefused( const char *pWhat )
	{
		if ( !IsClient() || !On() )
			return FALSE;
		static std::set<std::string> logged;
		if ( logged.insert( pWhat ).second )
			Log( "client: %s refused (not in co-op yet; first time)", pWhat );
		ShowStatus( "Co-op: %s is not possible for a client yet.", pWhat );
		return TRUE;
	}

	BOOLEAN AssignmentChoice( SOLDIERTYPE *pSoldier, INT8 bAssignment, INT32 iParam1, INT32 iParam2, INT32 iParam3 )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		std::vector<SOLDIERTYPE *> targets;
		AssignTargets( pSoldier, targets );
		if ( IsHost() )
			return HostRefusesTargets( targets, "assignment" );
		for ( size_t i = 0; i < targets.size(); i++ )
			SendAssign( targets[i], bAssignment, iParam1, iParam2, iParam3 );
		ShowStatus( "Co-op: assignment sent to the host." );
		return TRUE;
	}

	BOOLEAN AssignmentMenuClick( SOLDIERTYPE *pSoldier, INT32 iValue, BOOLEAN fEpc )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		BOOLEAN	fCancel = fEpc ? iValue == EPC_MENU_CANCEL : iValue == ASSIGN_MENU_CANCEL;
		if ( fCancel )
			return FALSE;

		if ( IsHost() )
		{
			std::vector<SOLDIERTYPE *> targets;
			AssignTargets( pSoldier, targets );
			return HostRefusesTargets( targets, "assignment menu" );
		}

		// Client: a leaf goes to the host when this side's own check passes (else the engine shows why, changing
		// nothing); a submenu the first version handles opens (its leaf is hooked); the others are refused.
		INT8 bLeaf = -1;
		BOOLEAN fCan = FALSE;
		if ( fEpc )
		{
			switch ( iValue )
			{
				case EPC_MENU_ON_DUTY:	return FALSE;
				case EPC_MENU_PATIENT:	bLeaf = PATIENT; fCan = CanCharacterPatient( pSoldier ); break;
				default:				return MapActionRefused( "this assignment" );
			}
		}
		else
		{
			switch ( iValue )
			{
				case ASSIGN_MENU_ON_DUTY:
				case ASSIGN_MENU_VEHICLE:			// its submenu's leaf is hooked (VehicleMenuBtnCallback)
				case ASSIGN_MENU_REPAIR:
				case ASSIGN_MENU_TRAIN:
				case ASSIGN_MENU_MILITIA:
					return FALSE;
				case ASSIGN_MENU_DOCTOR:			bLeaf = DOCTOR;			fCan = CanCharacterDoctor( pSoldier ); break;
				case ASSIGN_MENU_PATIENT:			bLeaf = PATIENT;		fCan = CanCharacterPatient( pSoldier ); break;
				case ASSIGN_MENU_RADIO_SCAN:		bLeaf = RADIO_SCAN;		fCan = pSoldier->CanUseRadio(); break;
				case ASSIGN_MENU_FORTIFY:			bLeaf = FORTIFICATION;	fCan = CanCharacterFortify( pSoldier ); break;
				case ASSIGN_MENU_ADMINISTRATION:	bLeaf = ADMINISTRATION;	fCan = CanCharacterAdministration( pSoldier ); break;
				case ASSIGN_MENU_EXPLORATION:		bLeaf = EXPLORATION;	fCan = CanCharacterExplore( pSoldier ); break;
				default:							return MapActionRefused( "this assignment" );
			}
		}
		if ( !fCan )
			return FALSE;
		return AssignmentChoice( pSoldier, bLeaf, 0, 0, 0 );
	}

	BOOLEAN SquadChoice( SOLDIERTYPE *pSoldier, INT8 bSquad )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		std::vector<SOLDIERTYPE *> targets;
		AssignTargets( pSoldier, targets );
		if ( IsHost() )
			return HostRefusesTargets( targets, "squad choice" );
		for ( size_t i = 0; i < targets.size(); i++ )
			SendSquad( targets[i], bSquad );
		ShowStatus( "Co-op: squad change sent to the host." );
		return TRUE;
	}

	// Town militia training (cost box on the client). The engine's menu sets the menu merc's
	// assignment to TRAIN_TOWN first, then (sector unpaid) HandleInterfaceMessageForCostOfTrainingMilitia opens a yes/no
	// box with the price of every unpaid sector of the selected trainers (BuildListOfUnpaidTrainableSectors); "yes"
	// (PayMilitiaTrainingYesNoBoxCallback -> StartTrainingInAllUnpaidTrainableSectors) sets the selection's assignment
	// and pays each sector, "no" (MilitiaTrainingRejected) puts every selected trainer of an unpaid sector into a squad
	// (ResumeOldAssignment -> AddCharacterToAnySquad, not its old assignment). A client changes nothing locally: it
	// shows the same box with the price from its mirrored state (MilitiaTrainingCost, the engine's lines), "yes" sends
	// the trainers and the price shown, "no" sends nothing. The host recomputes and refuses a different price.
	struct MILITIA_PLAN
	{
		std::vector<SOLDIERTYPE *>	trainers;	// the menu's merc first
		std::vector<UINT8>			unpaid;		// sectors (SECTOR index), each once
		INT32						iCost;
	};

	// As BuildListOfUnpaidTrainableSectors and GetNumberOfUnpaidTrainableSectors, for these mercs (the menu's merc is
	// in even if CanCharacterTrainMilitia fails for it: the menu checked it before the assignment, the engine after).
	static void PlanMilitia( const std::vector<SOLDIERTYPE *> &targets, MILITIA_PLAN &plan )
	{
		plan.trainers.clear();
		plan.unpaid.clear();
		plan.iCost = 0;
		for ( size_t i = 0; i < targets.size(); i++ )
		{
			if ( i > 0 && !CanCharacterTrainMilitia( targets[i] ) )
				continue;
			plan.trainers.push_back( targets[i] );
			UINT8 ubSector = (UINT8)SECTOR( targets[i]->sSectorX, targets[i]->sSectorY );
			if ( !SectorInfo[ ubSector ].fMilitiaTrainingPaid && std::find( plan.unpaid.begin(), plan.unpaid.end(), ubSector ) == plan.unpaid.end() )
				plan.unpaid.push_back( ubSector );
		}
		if ( !plan.unpaid.empty() && !plan.trainers.empty() )
		{
			BOOLEAN fGreen = FALSE, fRegular = FALSE;
			plan.iCost = MilitiaTrainingCost( plan.trainers[0], (INT32)plan.unpaid.size(), &fGreen, &fRegular );
		}
	}

	static void SendMilitiaTrain( const MILITIA_PLAN &plan )
	{
		CoopWriter msg( COOP_MSG_CMD_MILITIA_TRAIN, NextSeq() );
		msg.U16( (UINT16)plan.trainers[0]->ubID );
		msg.U32( plan.trainers[0]->uiUniqueSoldierIdValue );
		msg.U32( (UINT32)plan.iCost );
		msg.U8( (UINT8)( plan.trainers.size() - 1 ) );
		for ( size_t i = 1; i < plan.trainers.size(); i++ )
		{
			msg.U16( (UINT16)plan.trainers[i]->ubID );
			msg.U32( plan.trainers[i]->uiUniqueSoldierIdValue );
		}
		Submit( msg, COOP_MSG_CMD_MILITIA_TRAIN, NamesOf( plan.trainers ) + ", price shown $" + std::to_string( plan.iCost ) + " (" +
			std::to_string( plan.unpaid.size() ) + " unpaid sectors)" );
	}

	static MILITIA_PLAN	gMilitiaBox;					// client: what the open cost box asks for
	static UINT16		gusTrainAid = 0xFFFF;			// client: "/cmd train" waits for the map screen frame

	static void MilitiaCostBoxCallback( UINT8 bExitValue )
	{
		if ( bExitValue == MSG_BOX_RETURN_YES && !gMilitiaBox.trainers.empty() )
		{
			Log( "client: militia cost box: yes ($%d)", gMilitiaBox.iCost );
			SendMilitiaTrain( gMilitiaBox );
			ShowStatus( "Co-op: militia training sent to the host ($%d).", gMilitiaBox.iCost );
		}
		else
			Log( "client: militia cost box: no ($%d): nothing sent, nothing changed", gMilitiaBox.iCost );
		gMilitiaBox.trainers.clear();
	}

	static void MilitiaCantPayCallback( UINT8 /*bExitValue*/ )
	{
		Log( "client: militia cost box (balance too low) closed: nothing sent" );
		gMilitiaBox.trainers.clear();
	}

	// Test aid "/cmd trainhere <merc>" (both sides, the host first): UB's data allows militia training nowhere
	// (Data-UB TableData/Map: Cities.xml Varrez townMilitiaAllowed 0; Facilities.xml has no facility with
	// ubMilitiaTrainersAllowed; the SAM sectors have no SAM facility), so the cost box cannot be reached in UB. The aid
	// switches on, on this side, Rebel Command's "train militia anywhere" rule (CanTrainMilitiaAnywhere,
	// GetMaxTrainersForTrainMilitiaAnywhere: 2 trainers), and on the host it makes the merc's sector the player's
	// (StrategicMap fEnemyControlled, read by SectorOursAndPeaceful) and fills the volunteer and gun pools when those
	// options are on; the client gets both as the sector and laptop kinds. It logs every check of the menu.
	static BOOLEAN gfTestTrainAnywhere = FALSE;

	BOOLEAN TestTrainMilitiaAnywhere()
	{
		return gfTestTrainAnywhere && On();
	}

	static void TrainHereAid( SOLDIERTYPE *pSoldier )
	{
		gfTestTrainAnywhere = TRUE;
		if ( IsHost() )
		{
			StrategicMap[ CALCULATE_STRATEGIC_INDEX( pSoldier->sSectorX, pSoldier->sSectorY ) ].fEnemyControlled = FALSE;
			if ( gGameExternalOptions.fMilitiaVolunteerPool && GetVolunteerPool() < 10 )
				AddVolunteers( 10 );
			FLOAT fGun = 0, fArmour = 0, fMisc = 0;
			GetResources( fGun, fArmour, fMisc );
			if ( gGameExternalOptions.fMilitiaResources && fGun < 10 )
				AddResources( 10, 10, 10 );
		}
		std::vector<SOLDIERTYPE *> targets( 1, pSoldier );
		MILITIA_PLAN plan;
		PlanMilitia( targets, plan );
		FLOAT fGun = 0, fArmour = 0, fMisc = 0;
		GetResources( fGun, fArmour, fMisc );
		Log( "%s: /cmd trainhere %s in %s: basic %d, can %d, volunteers %d (option %d), guns %d (option %d), ours and peaceful %d, "
			"enemies %u, paid %d, price $%d, balance $%d", IsHost() ? "host" : "client", Name( pSoldier ).c_str(),
			StrategicSectorText( pSoldier->sSectorX, pSoldier->sSectorY, 0 ).c_str(), BasicCanCharacterTrainMilitia( pSoldier ),
			CanCharacterTrainMilitia( pSoldier ), GetVolunteerPool(), gGameExternalOptions.fMilitiaVolunteerPool, (INT32)fGun,
			gGameExternalOptions.fMilitiaResources, SectorOursAndPeaceful( pSoldier->sSectorX, pSoldier->sSectorY, 0 ),
			(UINT32)NumEnemiesInAnySector( pSoldier->sSectorX, pSoldier->sSectorY, 0 ),
			SectorInfo[ SECTOR( pSoldier->sSectorX, pSoldier->sSectorY ) ].fMilitiaTrainingPaid, plan.iCost, LaptopSaveInfo.iCurrentBalance );
		ShowStatus( "/cmd trainhere: %s may train militia in %s (test aid).", Name( pSoldier ).c_str(),
			StrategicSectorText( pSoldier->sSectorX, pSoldier->sSectorY, 0 ).c_str() );
	}

	BOOLEAN MilitiaTrainChoice( SOLDIERTYPE *pSoldier )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL || IsHost() )		// no merc check
			return FALSE;
		std::vector<SOLDIERTYPE *> targets;
		AssignTargets( pSoldier, targets );
		MILITIA_PLAN plan;
		PlanMilitia( targets, plan );
		if ( plan.unpaid.empty() )
		{
			// The engine: SetAssignmentForList( TRAIN_TOWN, 0 ), no box (every sector paid).
			SendMilitiaTrain( plan );
			ShowStatus( "Co-op: militia training sent to the host." );
			return TRUE;
		}
		if ( guiCurrentScreen != MAP_SCREEN )
		{
			ShowStatus( "Co-op: militia training needs the map screen." );
			return TRUE;
		}
		gMilitiaBox = plan;
		CHAR16 sString[ 256 ];
		if ( LaptopSaveInfo.iCurrentBalance < plan.iCost )
		{
			// HandleInterfaceMessageForCostOfTrainingMilitia's OK box (its callback would reset assignments: not here).
			swprintf( sString, pMilitiaConfirmStrings[ 8 ], plan.iCost );
			Log( "client: militia cost box: $%d, balance $%d: too low", plan.iCost, LaptopSaveInfo.iCurrentBalance );
			DoScreenIndependantMessageBox( sString, MSG_BOX_FLAG_OK, MilitiaCantPayCallback );
			return TRUE;
		}
		if ( plan.unpaid.size() > 1 )
			swprintf( sString, pMilitiaConfirmStrings[ 7 ], (INT32)plan.unpaid.size(), plan.iCost, pMilitiaConfirmStrings[ 1 ] );
		else
			swprintf( sString, L"%s%d. %s", pMilitiaConfirmStrings[ 0 ], plan.iCost, pMilitiaConfirmStrings[ 1 ] );
		Log( "client: militia cost box open: %s, $%d for %u sectors (balance $%d)", NamesOf( plan.trainers ).c_str(), plan.iCost,
			(UINT32)plan.unpaid.size(), LaptopSaveInfo.iCurrentBalance );
		DoMapMessageBox( MSG_BOX_BASIC_STYLE, sString, MAP_SCREEN, MSG_BOX_FLAG_YESNO, MilitiaCostBoxCallback );
		return TRUE;
	}

	BOOLEAN MapCmdsHostRunning()
	{
		return gfHostRunning;
	}

	UINT8 MapCmdsHostRunningFor()
	{
		return gubHostRunningFor;
	}

	BOOLEAN ContractRequest( SOLDIERTYPE *pSoldier, UINT8 ubAction )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		if ( IsHost() )
		{
			if ( gfInContractMenuFromRenewSequence )		// a world-event box: the host answers it for anyone
			{
				WorldBoxContractChoice( pSoldier, ubAction == CONTRACT_EXTEND_1_DAY ? "extend a day" : ubAction == CONTRACT_EXTEND_1_WEEK ?
					"extend a week" : ubAction == CONTRACT_EXTEND_2_WEEK ? "extend two weeks" : "extend" );
				return FALSE;
			}
			std::vector<SOLDIERTYPE *> targets( 1, pSoldier );
			return HostRefusesTargets( targets, "contract extension" );
		}
		SendContract( pSoldier, ubAction );
		ShowStatus( "Co-op: contract extension sent to the host." );
		return TRUE;
	}

	static void SendSleep( SOLDIERTYPE *pSoldier, BOOLEAN fWake )
	{
		CoopWriter msg( COOP_MSG_CMD_SLEEP, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( fWake ? 1 : 0 );
		Submit( msg, COOP_MSG_CMD_SLEEP, Name( pSoldier ) + ( fWake ? " awake" : " to sleep" ) );
	}

	// TeamListSleepRegionBtnCallBack: the clicked merc with the engine's box if it cannot, then the other selected ones.
	BOOLEAN UISleep( SOLDIERTYPE *pSoldier )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		if ( IsHost() )
		{
			std::vector<SOLDIERTYPE *> targets( 1, pSoldier );
			return HostRefusesTargets( targets, "sleep" );
		}
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ShowStatus( "%s", NotYours( pSoldier ).c_str() );
			return TRUE;
		}
		BOOLEAN fWake = pSoldier->flags.fMercAsleep;
		if ( fWake ? CanCharacterBeAwakened( pSoldier, TRUE ) : CanCharacterSleep( pSoldier, gGameExternalOptions.fSleepDisplayFailNotification ) )
			SendSleep( pSoldier, fWake );
		for ( INT32 i = 0; i < giMAXIMUM_NUMBER_OF_PLAYER_SLOTS; i++ )
		{
			if ( !gCharactersList[ i ].fValid || !IsEntryInSelectedListSet( (INT16)i ) )
				continue;
			SOLDIERTYPE *pOther = gCharactersList[ i ].usSolID;
			if ( pOther == pSoldier || !pOther->bActive || ControlOwnerOf( pOther ) != LocalPlayerID() || !CanChangeSleepStatusForSoldier( pOther ) ||
				(BOOLEAN)( pOther->flags.fMercAsleep != FALSE ) != (BOOLEAN)( fWake != FALSE ) )
				continue;
			if ( fWake ? CanCharacterBeAwakened( pOther, FALSE ) : CanCharacterSleep( pOther, FALSE ) )
				SendSleep( pOther, fWake );
		}
		return TRUE;
	}

	// p88-SW: the engine wakes a sleeper that is selected; on a client that changed only its own game.
	BOOLEAN UISelectWakes( SOLDIERTYPE *pSoldier )
	{
		if ( !On() || !IsClient() )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) == LocalPlayerID() )
			SendSleep( pSoldier, TRUE );
		return TRUE;
	}

	BOOLEAN DismissRequest( SOLDIERTYPE *pSoldier )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		if ( IsHost() )
		{
			if ( gfInContractMenuFromRenewSequence )
			{
				WorldBoxContractChoice( pSoldier, "let go" );
				return FALSE;
			}
			std::vector<SOLDIERTYPE *> targets( 1, pSoldier );
			return HostRefusesTargets( targets, "dismissal" );
		}
		SendPlain( pSoldier, COOP_MSG_CMD_DISMISS );
		ShowStatus( "Co-op: dismissal sent to the host." );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: running the commands

	static BOOLEAN HostRoute( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, BOOLEAN fCancel, std::string &sText )
	{
		NODES had, plotted;
		if ( !ReadNodes( msg, had ) || ( !fCancel && !ReadNodes( msg, plotted ) ) )
		{
			sText = "The host could not read the route order.";
			return FALSE;
		}
		std::vector<SOLDIERTYPE *> members;
		GroupMembers( pSoldier, members );
		if ( !ControlsAMember( ubPlayer, members ) )
		{
			sText = Name( pSoldier ) + "'s group (" + NamesOf( members ) + ") has none of your mercs.";
			return FALSE;
		}
		if ( pSoldier->bAssignment == IN_TRANSIT )
		{
			sText = Name( pSoldier ) + " is still on the way in.";
			return FALSE;
		}
		if ( pSoldier->bSectorZ != 0 )
		{
			sText = Name( pSoldier ) + " is underground: routes start on the surface.";
			return FALSE;
		}
		if ( pSoldier->bAssignment == VEHICLE && pSoldier->iVehicleId == iHelicopterVehicleId )
		{
			sText = "Helicopter routes are not in co-op yet.";
			return FALSE;
		}
		if ( pSoldier->bAssignment >= ON_DUTY && pSoldier->bAssignment != VEHICLE && !IsVehicleSoldier( pSoldier ) )
		{
			sText = Name( pSoldier ) + " is not in a squad or a vehicle.";
			return FALSE;
		}
		NODES now = PathNodes( GetSoldierMercPathPtr( pSoldier ) );
		if ( now != had )
		{
			sText = "The route of " + Name( pSoldier ) + "'s group changed meanwhile (now: " + NodesText( now ) + ").";
			return FALSE;
		}

		// Cancel (also a plot confirmed with no route left).
		if ( fCancel || plotted.size() < 2 )
		{
			if ( now.empty() )
			{
				sText = Name( pSoldier ) + "'s group has no route.";
				return FALSE;
			}
			if ( IsVehicleSoldier( pSoldier ) )
				CancelPathForVehicle( &pVehicleList[ pSoldier->bVehicleID ], FALSE );
			else
				CancelPathForCharacter( pSoldier );
			StopTimeCompression();
			NotifyRoute( ubPlayer, members, "" );
			sText = "Route of " + NamesOf( members ) + " cancelled.";
			return TRUE;
		}

		// The UI's checks (TeamListDestinationRegionBtnCallBack: CanChangeDestinationForCharSlot ->
		// CanEntireMovementGroupMercIsInMove, which runs CanCharacterMoveInStrategic for the group's members and for the
		// host's own selected mercs: here only for the group, Map Screen Interface.cpp:6618) and each step as the
		// strategic path finder accepts it (FindStratPath: on the map, not off its border; the plot click:
		// IsTheCursorAllowedToHighLightThisSector, not a GROUNDBARRIER; GetTravelTimeForGroup not 0xffffffff for that
		// group and direction).
		for ( size_t i = 0; i < members.size(); i++ )
		{
			INT8 bError = -1;
			if ( !CanCharacterMoveInStrategic( members[i], &bError ) )
			{
				sText = MoveErrorText( bError, members[i] );
				return FALSE;
			}
		}
		if ( pSoldier->bAssignment == VEHICLE || IsVehicleSoldier( pSoldier ) )
			SetUpMvtGroupForVehicle( pSoldier );		// as PlotPathForCharacter (Map Screen Interface Map.cpp:1941)
		UINT8 ubGroup = GetSoldierGroupId( pSoldier );
		if ( ubGroup == 0 || GetGroup( ubGroup ) == NULL )
		{
			sText = Name( pSoldier ) + " has no movement group.";
			return FALSE;
		}
		UINT16 usStart = now.empty() ? (UINT16)CALCULATE_STRATEGIC_INDEX( pSoldier->sSectorX, pSoldier->sSectorY ) : now[0];
		if ( plotted[0] != usStart )
		{
			sText = "The route does not start where " + Name( pSoldier ) + "'s group is (" + SectorOf( usStart ) + ").";
			return FALSE;
		}
		for ( size_t i = 1; i < plotted.size(); i++ )
		{
			INT32 iFrom = plotted[ i - 1 ], iTo = plotted[i], iDelta = iTo - iFrom;
			INT16 sX = (INT16)( iTo % MAP_WORLD_X ), sY = (INT16)( iTo / MAP_WORLD_X );
			UINT8 ubDir = iDelta == -MAP_WORLD_X ? 0 : iDelta == 1 ? 1 : iDelta == MAP_WORLD_X ? 2 : iDelta == -1 ? 3 : 4;
			BOOLEAN fOk = ubDir < 4 && sX > 0 && sX < MAP_WORLD_X - 1 && sY > 0 && sY < MAP_WORLD_X - 1 &&
				IsTheCursorAllowedToHighLightThisSector( sX, sY ) &&
				SectorInfo[ SECTOR( sX, sY ) ].ubTraversability[ THROUGH_STRATEGIC_MOVE ] != GROUNDBARRIER;
			if ( fOk )
				fOk = GetTravelTimeForGroup( (UINT8)SECTOR( iFrom % MAP_WORLD_X, iFrom / MAP_WORLD_X ), ubDir, ubGroup ) != (INT32)0xffffffff;
			if ( !fOk )
			{
				sText = Name( pSoldier ) + "'s group cannot go from " + SectorOf( (UINT16)iFrom ) + " to " + SectorOf( (UINT16)iTo ) + ".";
				return FALSE;
			}
		}

		sText = RouteInUse( ubPlayer, members );
		if ( !sText.empty() )
			return FALSE;

		// The path as the plot builds it (BuildAStrategicPath's first node, then AddSectorToPathList), then what the
		// confirm does: the copy to the squad or vehicle (PlotPathForCharacter) and RebuildWayPointsForGroupPath.
		PathStPtr pHead = (PathStPtr)MemAlloc( sizeof( PathSt ) );
		pHead->fSpeed = NORMAL_MVT;
		pHead->uiSectorId = plotted[0];
		pHead->uiEta = GetWorldTotalMin();
		pHead->pNext = NULL;
		pHead->pPrev = NULL;
		for ( size_t i = 1; i < plotted.size(); i++ )
			AddSectorToPathList( pHead, plotted[i] );
		pSoldier->pMercPath = ClearStrategicPathList( MoveToBeginningOfPathList( pSoldier->pMercPath ), -1 );
		pSoldier->pMercPath = pHead;
		if ( pSoldier->bAssignment == VEHICLE || IsVehicleSoldier( pSoldier ) )
			MoveCharactersPathToVehicle( pSoldier );
		else
			CopyPathToCharactersSquadIfInOne( pSoldier );
		RebuildWayPointsForGroupPath( GetSoldierMercPathPtr( pSoldier ), GetSoldierGroupId( pSoldier ) );

		// HandleNewDestConfirmation -> WakeUpAnySleepingSelectedMercsOnFootOrDriving (mapscreen.cpp), for the group.
		for ( size_t i = 0; i < members.size(); i++ )
		{
			SOLDIERTYPE *pMember = members[i];
			if ( pMember->flags.fMercAsleep && ( pMember->bAssignment < ON_DUTY ||
				( pMember->bAssignment == VEHICLE && SoldierMustDriveVehicle( pMember, pMember->iVehicleId, FALSE ) ) ) )
				SetMercAwake( pMember, FALSE, FALSE );
		}
		StopTimeCompression();
		NotifyRoute( ubPlayer, members, SectorOf( plotted.back() ) );
		sText = "Route of " + NamesOf( members ) + ": " + NodesText( plotted ) + ".";
		return TRUE;
	}

	static BOOLEAN AssignmentAllowed( INT8 bAssignment )
	{
		switch ( bAssignment )
		{
			case DOCTOR:
			case PATIENT:
			case RADIO_SCAN:
			case FORTIFICATION:
			case ADMINISTRATION:
			case EXPLORATION:
			case REPAIR:
			case TRAIN_SELF:
			case TRAIN_TEAMMATE:
			case TRAIN_BY_OTHER:
			case TRAIN_WORKERS:
			case DRILL_MILITIA:
			case DOCTOR_MILITIA:
			case VEHICLE:			// SetSoldierAssignment checks the vehicle (access, space)
				return TRUE;
		}
		return FALSE;
	}

	static BOOLEAN HostAssign( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		INT8	bAssignment = (INT8)msg.U8();
		INT32	iParam1 = (INT32)msg.U32(), iParam2 = (INT32)msg.U32(), iParam3 = (INT32)msg.U32();
		if ( !msg.OK() )
		{
			sText = "The host could not read the assignment order.";
			return FALSE;
		}
		if ( ControlOwnerOf( pSoldier ) != ubPlayer )
		{
			sText = NotYours( pSoldier );
			return FALSE;
		}
		if ( !AssignmentAllowed( bAssignment ) )
		{
			sText = AssignmentText( bAssignment ) + " is not possible for a client yet.";
			return FALSE;
		}
		// SetSoldierAssignment runs the CanCharacter... check of each assignment itself (Assignments.cpp:16781 ff.);
		// the menu's extra boxes (surgery before doctoring) are left out.
		INT8 bBefore = pSoldier->bAssignment;
		SetSoldierAssignment( pSoldier, bAssignment, iParam1, iParam2, iParam3 );
		BOOLEAN fTrain = bAssignment == TRAIN_SELF || bAssignment == TRAIN_TEAMMATE || bAssignment == TRAIN_BY_OTHER;
		if ( pSoldier->bAssignment != bAssignment || ( fTrain && pSoldier->bTrainStat != (INT8)iParam1 ) )
		{
			sText = Name( pSoldier ) + " cannot take " + AssignmentText( bAssignment ) + " now.";
			return FALSE;
		}
		StopTimeCompression();
		sText = Name( pSoldier ) + ": " + AssignmentText( bBefore ) + " -> " + AssignmentText( bAssignment ) + ".";
		return TRUE;
	}

	static BOOLEAN HostSquad( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		INT8 bSquad = (INT8)msg.U8();
		if ( !msg.OK() || bSquad < 0 || bSquad >= NUMBER_OF_SQUADS )
		{
			sText = "The host could not read the squad order.";
			return FALSE;
		}
		if ( ControlOwnerOf( pSoldier ) != ubPlayer )
		{
			sText = NotYours( pSoldier );
			return FALSE;
		}
		if ( pSoldier->bAssignment == VEHICLE && pSoldier->iVehicleId == iHelicopterVehicleId )
		{
			sText = "Leaving the helicopter is not possible for a client yet.";
			return FALSE;
		}
		INT8 bCan = CanCharacterSquad( pSoldier, bSquad );
		if ( bCan == CHARACTER_CANT_JOIN_SQUAD_ALREADY_IN_IT )
		{
			sText = Name( pSoldier ) + " is in squad " + std::to_string( bSquad + 1 ) + " already.";
			return TRUE;
		}
		if ( bCan != CHARACTER_CAN_JOIN_SQUAD )
		{
			// The texts of SquadMenuBtnCallback's refusal box (Assignments.cpp).
			CHAR16 sString[ 256 ];
			INT32 iText = bCan == CHARACTER_CANT_JOIN_SQUAD_SQUAD_MOVING ? 36 : bCan == CHARACTER_CANT_JOIN_SQUAD_VEHICLE ? 37 :
				bCan == CHARACTER_CANT_JOIN_SQUAD_TOO_FAR ? 20 : bCan == CHARACTER_CANT_JOIN_SQUAD_FULL ? 19 : 38;
			swprintf( sString, pMapErrorString[ iText ], pSoldier->GetName(), pLongAssignmentStrings[ bSquad ] );
			sText = WideToUtf8( sString );
			return FALSE;
		}
		// SquadMenuBtnCallback's change for the menu's merc (its helicopter branch is refused above).
		pSoldier->bOldAssignment = pSoldier->bAssignment;
		if ( pSoldier->bOldAssignment == VEHICLE )
			TakeSoldierOutOfVehicle( pSoldier );
		AddCharacterToSquad( pSoldier, bSquad );
		if ( SPY_LOCATION( pSoldier->bOldAssignment ) )
		{
			UpdateMercsInSector( pSoldier->sSectorX, pSoldier->sSectorY, pSoldier->bSectorZ );
			GroupArrivedAtSector( pSoldier->ubGroupID, TRUE, TRUE );
		}
		if ( pSoldier->bOldAssignment == VEHICLE )
			SetSoldierExitVehicleInsertionData( pSoldier, pSoldier->iVehicleId, pSoldier->ubGroupID );
		pSoldier->ubNumTraversalsAllowedToMerge = 0;
		pSoldier->ubDesiredSquadAssignment = NO_ASSIGNMENT;
		MakeSoldiersTacticalAnimationReflectAssignment( pSoldier );
		if ( pSoldier->bAssignment != bSquad )
		{
			sText = Name( pSoldier ) + " could not join squad " + std::to_string( bSquad + 1 ) + ".";
			return FALSE;
		}
		StopTimeCompression();
		sText = Name( pSoldier ) + " is in squad " + std::to_string( bSquad + 1 ) + ".";
		return TRUE;
	}

	static BOOLEAN HostContract( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		UINT8 ubAction = msg.U8();
		if ( !msg.OK() || ( ubAction != CONTRACT_EXTEND_1_DAY && ubAction != CONTRACT_EXTEND_1_WEEK && ubAction != CONTRACT_EXTEND_2_WEEK ) )
		{
			sText = "The host could not read the contract order.";
			return FALSE;
		}
		if ( ControlOwnerOf( pSoldier ) != ubPlayer )
		{
			sText = NotYours( pSoldier );
			return FALSE;
		}
		// CanExtendContractForCharSlot (mapscreen.cpp) and MercContractHandling's own checks (Merc Contract.cpp:313).
		if ( pSoldier->bAssignment == ASSIGNMENT_POW )
		{
			sText = Name( pSoldier ) + " is a prisoner.";
			return FALSE;
		}
		if ( pSoldier->ubWhatKindOfMercAmI != MERC_TYPE__AIM_MERC )
		{
			sText = "Only A.I.M. mercs extend their contracts.";
			return FALSE;
		}
		if ( gfInContractMenuFromRenewSequence )
		{
			sText = "The host is in a contract renewal; try again.";
			return FALSE;
		}
		MERCPROFILESTRUCT &profile = gMercProfiles[ pSoldier->ubProfile ];
		INT32 iCost = ubAction == CONTRACT_EXTEND_1_DAY ? profile.sSalary : ubAction == CONTRACT_EXTEND_1_WEEK ?
			(INT32)profile.uiWeeklySalary : (INT32)profile.uiBiWeeklySalary;
		if ( LaptopSaveInfo.iCurrentBalance < iCost )
		{
			sText = "The extension costs $" + std::to_string( iCost ) + "; the balance is $" + std::to_string( LaptopSaveInfo.iCurrentBalance ) + ".";
			return FALSE;
		}
		INT32 iEndBefore = pSoldier->iEndofContractTime;
		if ( !MercContractHandling( pSoldier, ubAction ) )
		{
			sText = Name( pSoldier ) + " does not renew.";
			return FALSE;
		}
		StopTimeCompression();
		sText = Name( pSoldier ) + "'s contract extended by " + std::to_string( ( pSoldier->iEndofContractTime - iEndBefore ) / 1440 ) +
			" days ($" + std::to_string( iCost ) + ").";
		return TRUE;
	}

	static BOOLEAN HostDismiss( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, std::string &sText )
	{
		if ( ControlOwnerOf( pSoldier ) != ubPlayer )
		{
			sText = NotYours( pSoldier );
			return FALSE;
		}
		// BeginRemoveMercFromContract's checks (Assignments.cpp), and the contract menu's: not in a battle in the sector.
		if ( pSoldier->stats.bLife <= 0 || pSoldier->bAssignment == ASSIGNMENT_POW )
		{
			sText = Name( pSoldier ) + " cannot be dismissed now.";
			return FALSE;
		}
		if ( ( gTacticalStatus.uiFlags & INCOMBAT ) && pSoldier->bInSector )
		{
			sText = "Not during a battle in " + Name( pSoldier ) + "'s sector.";
			return FALSE;
		}
#ifdef JA2UB
		if ( !CanMercBeAllowedToLeaveTeam( pSoldier ) )
		{
			sText = Name( pSoldier ) + " will not leave the team now.";
			return FALSE;
		}
#endif
		std::string sName = Name( pSoldier );
		DismissMercFromContract( pSoldier );
		StopTimeCompression();
		sText = sName + " is dismissed.";
		return TRUE;
	}

	static BOOLEAN HostSleep( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		BOOLEAN fWake = msg.U8() != 0;
		if ( !msg.OK() )
		{
			sText = "The host could not read the order.";
			return FALSE;
		}
		if ( ControlOwnerOf( pSoldier ) != ubPlayer )
		{
			sText = NotYours( pSoldier );
			return FALSE;
		}
		if ( !CanChangeSleepStatusForSoldier( pSoldier ) || !( fWake ? SetMercAwake( pSoldier, FALSE, FALSE ) : SetMercAsleep( pSoldier, FALSE ) ) )
		{
			sText = Name( pSoldier ) + ( fWake ? " cannot be woken now." : " cannot sleep now." );
			return FALSE;
		}
		if ( fWake )		// as the engine's click: a trainer with its trainees
			HandleTrainingWakeSynchronize( pSoldier );
		else
			HandleTrainingSleepSynchronize( pSoldier );
		sText = Name( pSoldier ) + ( fWake ? " is awake." : " sleeps." );
		return TRUE;
	}

	static BOOLEAN HostMilitiaTrain( SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		INT32 iShown = (INT32)msg.U32();
		UINT8 ubOthers = msg.U8();
		std::vector<SOLDIERTYPE *> targets( 1, pSoldier );
		for ( UINT8 i = 0; i < ubOthers && msg.OK(); i++ )
		{
			UINT16 usID = msg.U16();
			UINT32 uiUnique = msg.U32();
			SOLDIERTYPE *pOther = msg.OK() ? TeamMerc( usID, uiUnique ) : NULL;
			if ( pOther == NULL )
			{
				sText = "A merc of the training order is not on the host's team.";
				return FALSE;
			}
			targets.push_back( pOther );
		}
		if ( !msg.OK() )
		{
			sText = "The host could not read the training order.";
			return FALSE;
		}
		// MilitiaMenuBtnCallback's checks for the menu's merc (Assignments.cpp: BasicCanCharacterTrainMilitia, then
		// CanCharacterTrainMilitiaWithErrorReport's, which are CanCharacterTrainMilitia's), the others as the cost box
		// lists them (BuildListOfUnpaidTrainableSectors: CanCharacterTrainMilitia); then the price the box asks for.
		for ( size_t i = 0; i < targets.size(); i++ )
		{
			if ( ( i == 0 && !BasicCanCharacterTrainMilitia( targets[i] ) ) || !CanCharacterTrainMilitia( targets[i] ) )
			{
				sText = Name( targets[i] ) + " cannot train militia here now.";
				return FALSE;
			}
		}
		MILITIA_PLAN plan;
		PlanMilitia( targets, plan );
		if ( plan.iCost != iShown )
		{
			sText = "Militia training costs $" + std::to_string( plan.iCost ) + " now, not the $" + std::to_string( iShown ) + " shown.";
			return FALSE;
		}
		if ( LaptopSaveInfo.iCurrentBalance < plan.iCost )
		{
			sText = "Militia training costs $" + std::to_string( plan.iCost ) + "; the balance is $" + std::to_string( LaptopSaveInfo.iCurrentBalance ) + ".";
			return FALSE;
		}
		// The price shown is paid, split evenly over the unpaid sectors (the box's price is one sector's price times the
		// count; the engine's own payment, PayForTrainingInSector, applies the promotion multiplier to the first sector
		// only). Paid before the assignment, so SetSoldierAssignment's own cost box (TRAIN_TOWN in an unpaid sector) does
		// not open on the host.
		for ( size_t i = 0; i < plan.unpaid.size(); i++ )
			PayForMilitiaTrainingInSector( plan.unpaid[i], plan.iCost / (INT32)plan.unpaid.size() );
		for ( size_t i = 0; i < plan.trainers.size(); i++ )
		{
			SetSoldierAssignment( plan.trainers[i], TRAIN_TOWN, 0, 0, 0 );
			if ( plan.trainers[i]->bAssignment != TRAIN_TOWN )
			{
				sText = Name( plan.trainers[i] ) + " could not start training militia" + ( plan.iCost ? " (paid $" + std::to_string( plan.iCost ) + ")." : "." );
				return FALSE;
			}
		}
		StopTimeCompression();
		sText = NamesOf( plan.trainers ) + ( plan.trainers.size() > 1 ? " train" : " trains" ) + " militia in " +
			StrategicSectorText( pSoldier->sSectorX, pSoldier->sSectorY, 0 ) + ( plan.iCost ? " ($" + std::to_string( plan.iCost ) + " paid)." : "." );
		return TRUE;
	}

	static void HostRun( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		CoopReader	msg( data );
		UINT16		usCmd = msg.Type();
		UINT16		usID = 0xFFFF;
		UINT32		uiUnique = 0;
		std::string	sText;
		BOOLEAN		fDone = FALSE;
		BOOLEAN		fLaptop = LaptopCmdIs( usCmd );		// not about a merc of the team

		if ( !fLaptop )
		{
			usID = msg.U16();
			uiUnique = msg.U32();
		}
		SOLDIERTYPE *pSoldier = !fLaptop && msg.OK() ? TeamMerc( usID, uiUnique ) : NULL;
		if ( fLaptop )
		{
			CoopReader peek( data );	// the CMD_RESULT names the first field (profile, soldier or 0xFFFF)
			usID = peek.U16();
			gubHostRunningFor = ubPlayer;
			gfHostRunning = TRUE;
			fDone = LaptopHostRun( ubPlayer, msg, sText );
			gfHostRunning = FALSE;
		}
		else if ( pSoldier == NULL )
			sText = "That merc is not on the host's team.";
		else
		{
			gubHostRunningFor = ubPlayer;
			gfHostRunning = TRUE;
			switch ( usCmd )
			{
				case COOP_MSG_CMD_ROUTE:			fDone = HostRoute( ubPlayer, pSoldier, msg, FALSE, sText ); break;
				case COOP_MSG_CMD_ROUTE_CANCEL:		fDone = HostRoute( ubPlayer, pSoldier, msg, TRUE, sText ); break;
				case COOP_MSG_CMD_ASSIGN:			fDone = HostAssign( ubPlayer, pSoldier, msg, sText ); break;
				case COOP_MSG_CMD_SQUAD:			fDone = HostSquad( ubPlayer, pSoldier, msg, sText ); break;
				case COOP_MSG_CMD_CONTRACT:			fDone = HostContract( ubPlayer, pSoldier, msg, sText ); break;
				case COOP_MSG_CMD_DISMISS:			fDone = HostDismiss( ubPlayer, pSoldier, sText ); break;
				case COOP_MSG_CMD_SLEEP:			fDone = HostSleep( ubPlayer, pSoldier, msg, sText ); break;
				case COOP_MSG_CMD_MILITIA_TRAIN:	fDone = HostMilitiaTrain( pSoldier, msg, sText ); break;
				case COOP_MSG_CMD_RENEWAL:			fDone = WorldBoxHostRenewal( ubPlayer, pSoldier, msg, sText ); break;
				default:							sText = "Unknown order."; break;
			}
			gfHostRunning = FALSE;
		}
		if ( sText.size() > COOP_MAX_TEXT_LENGTH )
			sText.resize( COOP_MAX_TEXT_LENGTH );
		Log( "host: %s seq %u from %s: %s: %s", MsgTypeName( usCmd ), msg.Seq(), PlayerName( ubPlayer ).c_str(),
			fDone ? "done" : "refused", sText.c_str() );
		if ( ubPlayer == LocalPlayerID() )
			ShowStatus( "%s", sText.c_str() );
		else
			ControlSendResult( ubPlayer, usCmd, msg.Seq(), usID, fDone, sText );
	}

	void MapCmdsHostReceived( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		CoopReader msg( data );
		PENDING pending;
		pending.ubPlayer = ubPlayer;
		pending.data = data;
		gPending.push_back( pending );
		Log( "host: %s seq %u from %s queued for the map screen frame (%u waiting)", MsgTypeName( msg.Type() ), msg.Seq(),
			PlayerName( ubPlayer ).c_str(), (UINT32)gPending.size() );
	}

	// The host plays tactical: a client's command may move the host player's squad or selection (AddCharacterToSquad
	// calls SetCurrentSquad for the selected merc or an empty current squad, Squads.cpp:378-393). Host command code does not
	// change the host player's UI: both are put back afterwards when they still can be.
	static void HostRunInTactical( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		INT32	iSquad = iCurrentTacticalSquad;
		UINT16	usSelected = gusSelectedSoldier < TOTAL_SOLDIERS ? (UINT16)gusSelectedSoldier : 0xFFFF;
		HostRun( ubPlayer, data );
		if ( iCurrentTacticalSquad != iSquad && iSquad >= 0 && iSquad < NUMBER_OF_SQUADS && NumberOfPeopleInSquad( (INT8)iSquad ) > 0 )
		{
			Log( "host: the command moved my squad view %d -> %d: put back", iSquad, iCurrentTacticalSquad );
			SetCurrentSquad( iSquad, TRUE );
		}
		if ( (UINT16)gusSelectedSoldier != usSelected && usSelected != 0xFFFF && MercPtrs[ usSelected ] != NULL && MercPtrs[ usSelected ]->bActive &&
			MercPtrs[ usSelected ]->bInSector && MercPtrs[ usSelected ]->stats.bLife >= OKLIFE )
		{
			Log( "host: the command changed my selected merc %u -> %u: put back", usSelected, (UINT16)gusSelectedSoldier );
			SelectSoldier( usSelected, FALSE, TRUE );
		}
	}

	void MapCmdsUpdate()
	{
		if ( IsClient() && !gPlotHad.empty() && !Plotting() )
			gPlotHad.clear();		// the plot ended without a confirm (abort)
		if ( IsClient() && gusTrainAid != 0xFFFF && guiCurrentScreen == MAP_SCREEN )
		{
			// "/cmd train": MilitiaMenuBtnCallback's train branch for that merc (its checks, then the co-op hook).
			SOLDIERTYPE *pSoldier = MercPtrs[ gusTrainAid ];
			gusTrainAid = 0xFFFF;
			if ( !BasicCanCharacterTrainMilitia( pSoldier ) )
				Log( "client: /cmd train %s: BasicCanCharacterTrainMilitia says no (the menu line is shaded)", Name( pSoldier ).c_str() );
			else if ( !CanCharacterTrainMilitiaWithErrorReport( pSoldier ) )
				Log( "client: /cmd train %s: CanCharacterTrainMilitiaWithErrorReport says no (its box shows why)", Name( pSoldier ).c_str() );
			else
				MilitiaTrainChoice( pSoldier );
		}
		if ( !IsHost() || gPending.empty() )
			return;
		// also from the host's tactical frame, for clients on their map
		// screen or laptop. Refused only while the host's mode is not known.
		if ( !StrategicHostInStrategic() && !StrategicHostInTactical() )
		{
			while ( !gPending.empty() )
			{
				PENDING pending = gPending.front();
				gPending.pop_front();
				CoopReader msg( pending.data );
				UINT16 usCmd = msg.Type();
				UINT16 usID = msg.U16();
				std::string sText = "The host is in tactical: map screen orders need the map screen.";
				Log( "host: %s seq %u from %s: refused: %s", MsgTypeName( usCmd ), msg.Seq(), PlayerName( pending.ubPlayer ).c_str(), sText.c_str() );
				if ( pending.ubPlayer == LocalPlayerID() )
					ShowStatus( "%s", sText.c_str() );
				else
					ControlSendResult( pending.ubPlayer, usCmd, msg.Seq(), usID, FALSE, sText );
			}
			return;
		}
		// The engine calls behind the commands check the screen (SetCurrentSquad works its tactical panel unless on the
		// map screen or laptop, Tactical/Squads.cpp:851): only from those screens and tactical (there the
		// host player's squad and selection are put back after each command, HostRunInTactical), not inside a box or the
		// chat box.
		if ( guiCurrentScreen != MAP_SCREEN && guiCurrentScreen != LAPTOP_SCREEN && guiCurrentScreen != GAME_SCREEN )
		{
			if ( !gfWaitLogged )
				Log( "host: %u map screen orders wait (screen %u)", (UINT32)gPending.size(), guiCurrentScreen );
			gfWaitLogged = TRUE;
			return;
		}
		gfWaitLogged = FALSE;
		while ( !gPending.empty() )
		{
			PENDING pending = gPending.front();
			gPending.pop_front();
			if ( guiCurrentScreen == GAME_SCREEN )
				HostRunInTactical( pending.ubPlayer, pending.data );
			else
				HostRun( pending.ubPlayer, pending.data );
		}
	}

	void MapCmdsStop()
	{
		gPending.clear();
		gPlotHad.clear();
		gfHostRunning = FALSE;
		gfWaitLogged = FALSE;
		gMilitiaBox.trainers.clear();
		gusTrainAid = 0xFFFF;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat aids

	BOOLEAN MapCmdsChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 5, "/cmd " ) != 0 )
			return FALSE;
		char	zWhat[32] = "", zMerc[64] = "", zArg[32] = "";
		int		iA = 0, iB = 0, iC = 0, iD = 0;
		if ( sscanf( sText.c_str() + 5, "%31s %63s", zWhat, zMerc ) != 2 )
			return ShowStatus( "Usage: /cmd route|cancel|assign|squad|contract|dismiss|train|trainhere <merc> ..." ), TRUE;
		SOLDIERTYPE *pSoldier = TeamMercByName( zMerc );
		if ( pSoldier == NULL )
			return ShowStatus( "/cmd: no merc called '%s' on the team.", zMerc ), TRUE;
		const char *pRest = sText.c_str() + 5 + strlen( zWhat ) + 1 + strlen( zMerc );
		std::string sWhat = zWhat;

		if ( sWhat == "route" )
		{
			if ( sscanf( pRest, "%d %d", &iA, &iB ) != 2 || iA < 1 || iA > 16 || iB < 1 || iB > 16 )
				return ShowStatus( "Usage: /cmd route <merc> <x> <y>" ), TRUE;
			// The merc's route plus the engine's path from its end (as a plot click: PlotPathForCharacter), built apart.
			NODES had = PathNodes( GetSoldierMercPathPtr( pSoldier ) );
			PathStPtr pLeg = BuildAStrategicPath( NULL, GetLastSectorIdInCharactersPath( pSoldier ), (INT16)( iA + iB * MAP_WORLD_X ),
				GetSoldierGroupId( pSoldier ), FALSE );
			NODES leg = PathNodes( pLeg );
			ClearStrategicPathList( MoveToBeginningOfPathList( pLeg ), -1 );
			if ( leg.size() < 2 )
				return ShowStatus( "/cmd route: no path for %s to %s.", zMerc, StrategicSectorText( (INT16)iA, (INT16)iB, 0 ).c_str() ), TRUE;
			NODES plotted = had;
			for ( size_t i = plotted.empty() ? 0 : 1; i < leg.size(); i++ )
				plotted.push_back( leg[i] );
			SendRoute( pSoldier, had, plotted );
			return TRUE;
		}
		if ( sWhat == "cancel" )
		{
			SendCancel( pSoldier, PathNodes( GetSoldierMercPathPtr( pSoldier ) ) );
			return TRUE;
		}
		if ( sWhat == "assign" )
		{
			int n = sscanf( pRest, "%d %d %d %d", &iA, &iB, &iC, &iD );
			if ( n < 1 )
				return ShowStatus( "Usage: /cmd assign <merc> <assignment> [p1 [p2 [p3]]]" ), TRUE;
			if ( n < 4 && iA == REPAIR )
				iD = -1;		// repair of items: no vehicle (RepairMenuBtnCallback's REPAIR_MENU_ITEMS)
			SendAssign( pSoldier, (INT8)iA, iB, iC, iD );
			return TRUE;
		}
		if ( sWhat == "squad" )
		{
			if ( sscanf( pRest, "%d", &iA ) != 1 || iA < 1 || iA > NUMBER_OF_SQUADS )
				return ShowStatus( "Usage: /cmd squad <merc> <1-%d>", NUMBER_OF_SQUADS ), TRUE;
			SendSquad( pSoldier, (INT8)( iA - 1 ) );
			return TRUE;
		}
		if ( sWhat == "contract" )
		{
			if ( sscanf( pRest, "%31s", zArg ) != 1 )
				return ShowStatus( "Usage: /cmd contract <merc> day|week|2weeks" ), TRUE;
			std::string sArg = zArg;
			UINT8 ubAction = sArg == "day" ? CONTRACT_EXTEND_1_DAY : sArg == "week" ? CONTRACT_EXTEND_1_WEEK : CONTRACT_EXTEND_2_WEEK;
			if ( sArg != "day" && sArg != "week" && sArg != "2weeks" )
				return ShowStatus( "Usage: /cmd contract <merc> day|week|2weeks" ), TRUE;
			SendContract( pSoldier, ubAction );
			return TRUE;
		}
		if ( sWhat == "sleep" )
		{
			if ( !UISleep( pSoldier ) )
				SendSleep( pSoldier, pSoldier->flags.fMercAsleep );		// the host's own
			return TRUE;
		}
		if ( sWhat == "dismiss" )
		{
			SendPlain( pSoldier, COOP_MSG_CMD_DISMISS );
			return TRUE;
		}
		if ( sWhat == "train" )
		{
			if ( IsClient() )
			{
				// The menu's path (MilitiaMenuBtnCallback's checks, then the cost box) on the next map screen frame: the
				// chat box is a screen of its own.
				gusTrainAid = (UINT16)pSoldier->ubID;
				Log( "client: /cmd train %s: on the next map screen frame", Name( pSoldier ).c_str() );
				return TRUE;
			}
			std::vector<SOLDIERTYPE *> targets( 1, pSoldier );
			MILITIA_PLAN plan;
			PlanMilitia( targets, plan );
			SendMilitiaTrain( plan );
			return TRUE;
		}
		if ( sWhat == "trainhere" )
		{
			TrainHereAid( pSoldier );
			return TRUE;
		}
		return ShowStatus( "Usage: /cmd route|cancel|assign|squad|contract|dismiss|train|trainhere <merc> ..." ), TRUE;
	}
}
