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
#include "Facilities.h"
#include "finances.h"
#include "Interface.h"
#include "Game Clock.h"
#include "Game Event Hook.h"
#include "Game Events.h"
#include "MiniEvents.h"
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
#include "PreBattle Interface.h"
#include "Queen Command.h"
#include "Quests.h"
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
// "/cmd facility <merc> <type> <work> [vehicle]", "interrogate <merc> <flag>", "snitch <merc> <flag> <0|1>", "paydebt <merc>
// <amount>", "removeepc <merc>" (ASSIGN_...), "/cmd workhere <merc> <type> [debt]" and "/cmd diseaseon <merc>" (test aids).
//
// Assignments: every line of the assignment menu is an order. The questions the engine asks around one (surgery before
// doctoring, a facility's hourly cost, its unpaid debt) are asked at the client first; the answer sends the order.

// Helicopter: the client draws on its own copy of the helicopter's path (gpHeldHeli keeps the host's meanwhile, for the
// state too) and sends CMD_TRAVEL at the confirm. Who may: a player with a merc aboard; nobody aboard: any player. The
// host drops what lies behind the helicopter from the route (it may have flown on while it was drawn). Skyrider answers a client's
// clicks on its own screen; his lines about the flight go to every client on the map (SKYRIDER_LINE).
// Arrival sector: CMD_TRAVEL too; the sector is mirrored with the helicopter's state.

// Engine state without a header (Strategic/mapscreen.cpp, Map Screen Interface.cpp, Assignments.cpp).
extern PathStPtr	gpCharacterPreviousMercPath[ CODE_MAXIMUM_NUMBER_OF_PLAYER_SLOTS ];
extern CHAR16		gsCustomErrorString[ 128 ];
extern UINT32		guiCurrentScreen;
void	RestorePreviousPaths( void );
BOOLEAN	BasicCanCharacterTrainMilitia( SOLDIERTYPE *pCharacter );
BOOLEAN	BasicCanCharacterFacility( SOLDIERTYPE *pSoldier );
BOOLEAN	CanCharacterRepairVehicle( SOLDIERTYPE *pSoldier, INT32 iVehicleId );
BOOLEAN	MakeSureToolKitIsInHand( SOLDIERTYPE *pSoldier );
void	MakeSoldierKnownAsMercInPrison( SOLDIERTYPE *pSoldier, INT16 sMapX, INT16 sMapY );
BOOLEAN	CanSoldierBeHealedByDoctor( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pDoctor, BOOLEAN fIgnoreAssignment, BOOLEAN fThisHour, BOOLEAN fSkipKitCheck, BOOLEAN fSkipSkillCheck, BOOLEAN fCheckForSurgery );
void	SurgeryBeforeDoctoringRequesterCallback( UINT8 bExitValue );
void	SurgeryBeforePatientingRequesterCallback( UINT8 bExitValue );
extern SOLDIERTYPE	*pAutomaticSurgeryDoctor;
extern SOLDIERTYPE	*pAutomaticSurgeryPatient;
extern BOOLEAN		fShowAssignmentMenu;
extern BOOLEAN		fShowPrisonerMenu;
extern INT32		giAssignHighLine;
extern BOOLEAN		fMapScreenBottomDirty;
extern BOOLEAN		CheckConditionsForBattle( GROUP *pGroup );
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

	// What a CMD_ASSIGN changes. ASSIGN_SET: the assignment, parameters as SetSoldierAssignment takes them, but for doctor and
	// patient (1: the answer of the surgery box, SURGERY_...) and moving items (1: the sector, 2: leave the militia's gear).
	enum
	{
		ASSIGN_SET,
		ASSIGN_FACILITY,		// facility type, FAC_..., vehicle
		ASSIGN_INTERROGATE,		// SOLDIER_INTERROGATE_... flag: whom an interrogator questions
		ASSIGN_SNITCH,			// SOLDIER_SNITCHING_OFF or SOLDIER_PREVENT_MISBEHAVIOUR_OFF, 1: set
		ASSIGN_PAY_DEBT,		// the amount the box showed; the merc is only the sender's
		ASSIGN_REMOVE_EPC,
		ASSIGN_KINDS
	};
	static const char *gpAssignKind[ ASSIGN_KINDS ] = { "assignment", "facility", "interrogate", "snitch", "pay the facilities' debt", "remove the escorted person" };
	enum { SURGERY_NONE, SURGERY_BLOOD_BAG, SURGERY_YES };

	static void SendAssign( SOLDIERTYPE *pSoldier, INT8 bAssignment, INT32 iParam1, INT32 iParam2, INT32 iParam3, UINT8 ubKind = ASSIGN_SET )
	{
		CoopWriter msg( COOP_MSG_CMD_ASSIGN, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ubKind );
		msg.U8( (UINT8)bAssignment );
		msg.U32( (UINT32)iParam1 );
		msg.U32( (UINT32)iParam2 );
		msg.U32( (UINT32)iParam3 );
		char zText[128];
		if ( ubKind == ASSIGN_SET )
			_snprintf( zText, sizeof(zText), "%s, assignment %d (%s; %d %d %d)", Name( pSoldier ).c_str(), (int)bAssignment,
				AssignmentText( bAssignment ).c_str(), iParam1, iParam2, iParam3 );
		else
			_snprintf( zText, sizeof(zText), "%s, %s (%d %d %d)", Name( pSoldier ).c_str(), gpAssignKind[ ubKind ], iParam1, iParam2, iParam3 );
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

	// The questions the engine asks around an assignment (surgery before doctoring, what a facility costs an hour) are asked
	// here before the order goes out, one at a time (DoMessageBox drops a second one).
	struct ASSIGN_BOX
	{
		UINT16	usID;
		UINT32	uiUnique;
		INT8	bAssignment;
		INT32	iType, iWork, iVehicle;		// facility
	};
	static ASSIGN_BOX gAssignBox;

	static SOLDIERTYPE *AssignBoxMerc()
	{
		SOLDIERTYPE *pSoldier = gAssignBox.usID < TOTAL_SOLDIERS ? MercPtrs[ gAssignBox.usID ] : NULL;
		return pSoldier != NULL && pSoldier->bActive && pSoldier->uiUniqueSoldierIdValue == gAssignBox.uiUnique ? pSoldier : NULL;
	}

	static void AssignAskBox( const CHAR16 *pText, UINT32 uiFlags, MSGBOX_CALLBACK pCallback )
	{
		SGPRect rect = { 0, 0, 640, INV_INTERFACE_START_Y };
		CHAR16	zText[ 512 ];
		wcsncpy( zText, pText, 511 );
		zText[ 511 ] = 0;
		Log( "client: assignment question: %s", WideToUtf8( zText ).c_str() );
		if ( guiCurrentScreen == MAP_SCREEN )
			DoMapMessageBox( MSG_BOX_BASIC_STYLE, zText, MAP_SCREEN, uiFlags, pCallback );
		else
			DoMessageBox( MSG_BOX_BASIC_STYLE, zText, GAME_SCREEN, uiFlags, pCallback, &rect );
	}

	// The surgery the engine offers when that merc becomes a doctor (AssignmentMenuBtnCallback) or a patient
	// (CheckForSurgery): the doctor, the patient (the first, for a doctor), how many. The host looks again before it operates.
	static UINT32 SurgeryOffer( SOLDIERTYPE *pSoldier, INT8 bAssignment, SOLDIERTYPE *&pDoctor, SOLDIERTYPE *&pPatient )
	{
		UINT32 uiCount = 0;
		pDoctor = pPatient = NULL;
		if ( !gGameOptions.fNewTraitSystem )
			return 0;
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *p = MercPtrs[ i ];
			if ( p == NULL || !p->bActive )
				continue;
			if ( bAssignment == DOCTOR )
			{
				if ( NUM_SKILL_TRAITS( pSoldier, DOCTOR_NT ) < gSkillTraitValues.ubDONumberTraitsNeededForSurgery ||
					!CanSoldierBeHealedByDoctor( p, pSoldier, FALSE, HEALABLE_EVER, FALSE, FALSE, TRUE ) )
					continue;
				pDoctor = pSoldier;
				if ( uiCount++ == 0 )
					pPatient = p;
			}
			else
			{
				if ( pSoldier->iHealableInjury < 100 || p == pSoldier || !p->bInSector || IsVehicleSoldier( p ) || !IS_DOCTOR( p->bAssignment ) ||
					FindMedKit( p ) == NO_SLOT || p->stats.bLife < OKLIFE || p->bCollapsed || p->stats.bMedical <= 0 ||
					NUM_SKILL_TRAITS( p, DOCTOR_NT ) < gSkillTraitValues.ubDONumberTraitsNeededForSurgery ||
					( pDoctor != NULL && NUM_SKILL_TRAITS( p, DOCTOR_NT ) <= NUM_SKILL_TRAITS( pDoctor, DOCTOR_NT ) ) )
					continue;
				pDoctor = p;
				pPatient = pSoldier;
				uiCount = 1;
			}
		}
		return uiCount;
	}

	static void SurgeryBoxCallback( UINT8 ubExit )
	{
		SOLDIERTYPE *pSoldier = AssignBoxMerc();
		if ( pSoldier == NULL )
			return;
		// The engine's reading of the same buttons (SurgeryBeforeDoctoringRequesterCallback).
		INT32 iAnswer = ubExit == 1 ? SURGERY_BLOOD_BAG : ubExit == MSG_BOX_RETURN_YES ? SURGERY_YES : SURGERY_NONE;
		SendAssign( pSoldier, gAssignBox.bAssignment, iAnswer, 0, 0 );
	}

	// TRUE: asked, the answer sends the order.
	static BOOLEAN AskSurgery( SOLDIERTYPE *pSoldier, INT8 bAssignment )
	{
		SOLDIERTYPE	*pDoctor, *pPatient;
		UINT32		uiCount = bAssignment == DOCTOR || bAssignment == PATIENT ? SurgeryOffer( pSoldier, bAssignment, pDoctor, pPatient ) : 0;
		if ( uiCount == 0 )
			return FALSE;
		gAssignBox.usID = pSoldier->ubID;
		gAssignBox.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		gAssignBox.bAssignment = bAssignment;
		CHAR16	zText[ 512 ];
		INT32	iPercent = gSkillTraitValues.ubDOSurgeryHealPercentBase + gSkillTraitValues.ubDOSurgeryHealPercentOnTop * NUM_SKILL_TRAITS( pDoctor, DOCTOR_NT );
		INT32	iWithout = pPatient->iHealableInjury * iPercent / 10000;
		INT32	iWith = pPatient->iHealableInjury * ( iPercent + gSkillTraitValues.ubDOSurgeryHealPercentBloodbag ) / 10000;
		if ( uiCount == 1 && gSkillTraitValues.ubDOSurgeryHealPercentBloodbag > 0 && pDoctor->GetObjectWithItemFlag( BLOOD_BAG ) != NULL && iWith > iWithout )
		{
			swprintf( zText, New113Message[ MSG113_SURGERY_BEFORE_DOCTOR_ASSIGNMENT_BLOODBAG ], pPatient->GetName(), iWithout, iWith );
			wcscpy( gzUserDefinedButton[0], New113Message[ MSG113_BLOODBAGOPTIONS_YESSTAR ] );
			wcscpy( gzUserDefinedButton[1], New113Message[ MSG113_BLOODBAGOPTIONS_YES ] );
			wcscpy( gzUserDefinedButton[2], New113Message[ MSG113_BLOODBAGOPTIONS_NO ] );
			wcscpy( gzUserDefinedButton[3], New113Message[ MSG113_BLOODBAGOPTIONS_NO ] );
			AssignAskBox( zText, MSG_BOX_FLAG_GENERIC_FOUR_BUTTONS | MSG_BOX_BUTTONS_HORIZONTAL_ORIENTATION, SurgeryBoxCallback );
			return TRUE;
		}
		if ( bAssignment == DOCTOR )
			swprintf( zText, New113Message[ MSG113_SURGERY_BEFORE_DOCTOR_ASSIGNMENT ], uiCount );
		else
			swprintf( zText, New113Message[ MSG113_SURGERY_BEFORE_PATIENT_ASSIGNMENT ] );
		AssignAskBox( zText, MSG_BOX_FLAG_YESNO, SurgeryBoxCallback );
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
		// The surgery question is about the menu's merc only, as in the engine.
		for ( size_t i = AskSurgery( pSoldier, bAssignment ) ? 1 : 0; i < targets.size(); i++ )
			SendAssign( targets[i], bAssignment, iParam1, iParam2, iParam3 );
		ShowStatus( "Co-op: assignment sent to the host." );
		return TRUE;
	}

	static void CloseAssignMenu()
	{
		fShowAssignmentMenu = FALSE;
		fShowPrisonerMenu = FALSE;
		giAssignHighLine = -1;
		fTeamPanelDirty = TRUE;
		fMapScreenBottomDirty = TRUE;
	}

	// Client: a facility's work goes to the host. Interrogation: the menu of whom to question opens at once, as in the engine;
	// its order runs after this one.
	static void SendFacility( SOLDIERTYPE *pSoldier, INT32 iType, INT32 iWork, INT32 iVehicle )
	{
		SendAssign( pSoldier, NO_ASSIGNMENT, iType, iWork, iVehicle, ASSIGN_FACILITY );
		if ( iWork != FAC_INTERROGATE_PRISONERS )
			return CloseAssignMenu();
		fShowAssignmentMenu = TRUE;
		fShowPrisonerMenu = TRUE;
		DetermineBoxPositions();
	}

	static void FacilityCostCallback( UINT8 ubExit )
	{
		SOLDIERTYPE *pSoldier = AssignBoxMerc();
		if ( ubExit == MSG_BOX_RETURN_YES && pSoldier != NULL )
			SendFacility( pSoldier, gAssignBox.iType, gAssignBox.iWork, gAssignBox.iVehicle );
		else
			CloseAssignMenu();
	}

	BOOLEAN FacilityChoice( SOLDIERTYPE *pSoldier, UINT8 ubType, UINT8 ubWork, INT16 sVehicle )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		if ( IsHost() )
		{
			if ( !HostRefusesTargets( std::vector<SOLDIERTYPE *>( 1, pSoldier ), "facility work" ) )
				return FALSE;
			CloseAssignMenu();
			return TRUE;
		}
		INT32 iCost = gFacilityTypes[ ubType ].AssignmentData[ ubWork ].sCostPerHour;
		if ( iCost <= 0 )
		{
			SendFacility( pSoldier, ubType, ubWork, sVehicle );
			return TRUE;
		}
		// The engine sets the assignment, asks, and takes it back on "no": here the question comes first.
		gAssignBox.usID = pSoldier->ubID;
		gAssignBox.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		gAssignBox.iType = ubType;
		gAssignBox.iWork = ubWork;
		gAssignBox.iVehicle = sVehicle;
		CHAR16 zText[ 256 ];
		swprintf( zText, New113HAMMessage[13], iCost );
		AssignAskBox( zText, MSG_BOX_FLAG_YESNO, FacilityCostCallback );
		return TRUE;
	}

	BOOLEAN FacilityDebtPay( SOLDIERTYPE *pSoldier )
	{
		if ( !IsClient() || !On() )
			return FALSE;
		// The menu may have closed under the box: any merc of this player carries the order.
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; pSoldier == NULL && i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
			if ( MercPtrs[i] != NULL && MercPtrs[i]->bActive && ControlOwnerOf( MercPtrs[i] ) == LocalPlayerID() )
				pSoldier = MercPtrs[i];
		if ( pSoldier != NULL )
			SendAssign( pSoldier, NO_ASSIGNMENT, giTotalOwedForFacilityOperationsToday, 0, 0, ASSIGN_PAY_DEBT );
		return TRUE;
	}

	BOOLEAN InterrogateChoice( SOLDIERTYPE *pSoldier, UINT32 uiFlag )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL )
			return FALSE;
		if ( IsHost() && !HostRefusesTargets( std::vector<SOLDIERTYPE *>( 1, pSoldier ), "interrogation" ) )
			return FALSE;
		if ( IsClient() )
			SendAssign( pSoldier, NO_ASSIGNMENT, (INT32)uiFlag, 0, 0, ASSIGN_INTERROGATE );
		CloseAssignMenu();
		return TRUE;
	}

	BOOLEAN SnitchChoice( SOLDIERTYPE *pSoldier, INT32 iValue )
	{
		if ( !On() || gfHostRunning || pSoldier == NULL || iValue == SNITCH_MENU_TOGGLE_CANCEL )
			return FALSE;
		if ( IsHost() )
			return HostRefusesTargets( std::vector<SOLDIERTYPE *>( 1, pSoldier ), "snitch order" );
		BOOLEAN	fSnitching = iValue == SNITCH_MENU_TOGGLE_ON || iValue == SNITCH_MENU_TOGGLE_OFF;
		SendAssign( pSoldier, NO_ASSIGNMENT, fSnitching ? SOLDIER_SNITCHING_OFF : SOLDIER_PREVENT_MISBEHAVIOUR_OFF,
			iValue == SNITCH_MENU_TOGGLE_OFF || iValue == SNITCH_MENU_MISBEHAVIOUR_OFF, 0, ASSIGN_SNITCH );
		return TRUE;
	}

	// A menu line that opens a submenu sets the merc's old assignment to the present one, for the submenu's choice. On a client
	// nothing here uses it and it is the host's value: put back in the next frame.
	static UINT16	gusOldAssignMerc = 0xFFFF;
	static INT8		gbOldAssign = 0;

	static BOOLEAN KeepOldAssignment( SOLDIERTYPE *pSoldier )
	{
		gusOldAssignMerc = pSoldier->ubID;
		gbOldAssign = pSoldier->bOldAssignment;
		return FALSE;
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
				case EPC_MENU_VEHICLE:	return FALSE;		// its submenu's leaf is hooked (VehicleMenuBtnCallback)
				case EPC_MENU_PATIENT:	bLeaf = PATIENT; fCan = CanCharacterPatient( pSoldier ); break;
				case EPC_MENU_REMOVE:
					// In tactical the engine starts the person's talk about the wrong sector (UnEscortEPC).
					if ( guiCurrentScreen != MAP_SCREEN )
						ShowStatus( "Co-op: let %s go on the map screen.", Name( pSoldier ).c_str() );
					else
						SendAssign( pSoldier, NO_ASSIGNMENT, 0, 0, 0, ASSIGN_REMOVE_EPC );
					return TRUE;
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
				case ASSIGN_MENU_SNITCH:
				case ASSIGN_MENU_FACILITY:
				case ASSIGN_MENU_DOCTOR_DIAGNOSIS:
				case ASSIGN_MENU_MOVE_ITEMS:
				case ASSIGN_MENU_SPY:
					return KeepOldAssignment( pSoldier );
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

	// Test aid "/cmd workhere <merc> <facility type> [debt]" (both sides): that facility stands in the merc's sector (static data
	// of each game); on the host the sector is ours, and debt dollars are owed for facilities.
	static void WorkHereAid( SOLDIERTYPE *pSoldier, const char *pArgs )
	{
		int iType = 0, iDebt = 0;
		if ( sscanf( pArgs, "%d %d", &iType, &iDebt ) < 1 || iType <= 0 || iType >= NUM_FACILITY_TYPES )
			return ShowStatus( "Usage: /cmd workhere <merc> <facility type> [debt]" );
		UINT8 ubSector = SECTOR( pSoldier->sSectorX, pSoldier->sSectorY );
		gFacilityLocations[ ubSector ][ iType ].fFacilityHere = TRUE;
		if ( IsHost() )
		{
			StrategicMap[ CALCULATE_STRATEGIC_INDEX( pSoldier->sSectorX, pSoldier->sSectorY ) ].fEnemyControlled = FALSE;
			if ( iDebt > 0 )
			{
				giTotalOwedForFacilityOperationsToday = iDebt;
				gfOutstandingFacilityDebt = TRUE;
			}
		}
		std::string sWork;
		for ( UINT8 i = 1; i < NUM_FACILITY_ASSIGNMENTS; i++ )
		{
			if ( gFacilityTypes[ iType ].AssignmentData[ i ].ubStaffLimit )
				sWork += " " + std::to_string( i ) + ( CanCharacterFacility( pSoldier, (UINT8)iType, i ) ? "+" : "-" );
		}
		Log( "%s: /cmd workhere %s: facility %d (%s), basic %d, work%s", IsHost() ? "host" : "client", Name( pSoldier ).c_str(), iType,
			WideToUtf8( gFacilityTypes[ iType ].szFacilityName ).c_str(), BasicCanCharacterFacility( pSoldier ), sWork.c_str() );
		ShowStatus( "/cmd workhere: facility %d is here.", iType );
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

	// One step of a route as the strategic path finder accepts it (see HostRoute).
	BOOLEAN MapCmdsRouteStep( UINT16 usFrom, UINT16 usTo, UINT8 ubGroup )
	{
		INT32 iFrom = usFrom, iTo = usTo, iDelta = iTo - iFrom;
		INT16 sX = (INT16)( iTo % MAP_WORLD_X ), sY = (INT16)( iTo / MAP_WORLD_X );
		UINT8 ubDir = iDelta == -MAP_WORLD_X ? 0 : iDelta == 1 ? 1 : iDelta == MAP_WORLD_X ? 2 : iDelta == -1 ? 3 : 4;
		return ubDir < 4 && sX > 0 && sX < MAP_WORLD_X - 1 && sY > 0 && sY < MAP_WORLD_X - 1 &&
			IsTheCursorAllowedToHighLightThisSector( sX, sY ) &&
			SectorInfo[ SECTOR( sX, sY ) ].ubTraversability[ THROUGH_STRATEGIC_MOVE ] != GROUNDBARRIER &&
			GetTravelTimeForGroup( (UINT8)SECTOR( iFrom % MAP_WORLD_X, iFrom / MAP_WORLD_X ), ubDir, ubGroup ) != (INT32)0xffffffff;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The arrival sector and the helicopter (see the head comment)

	enum TravelOp { TRAVEL_ARRIVAL = 0, TRAVEL_HELI };	// sector x, y; the route it had, the new one (empty: cancel)

	static BOOLEAN		gfHeliDrawing = FALSE;		// client: this player draws the helicopter's route
	static PathStPtr	gpHeldHeli = NULL;			// client: its path on the host meanwhile
	static NODES		gHeliHad;					// client: that path when the drawing began

	struct path **HeliPathHeld()
	{
		return gfHeliDrawing ? &gpHeldHeli : NULL;
	}

	static BOOLEAN HeliExists()
	{
		return iHelicopterVehicleId >= 0 && pVehicleList != NULL && iHelicopterVehicleId < ubNumberOfVehicles && pVehicleList[ iHelicopterVehicleId ].fValid;
	}

	static std::vector<SOLDIERTYPE *> HeliPassengers()
	{
		std::vector<SOLDIERTYPE *> aboard;
		for ( INT32 i = 0; i < gNewVehicle[ pVehicleList[ iHelicopterVehicleId ].ubVehicleType ].iNewSeatingCapacities; i++ )
		{
			if ( pVehicleList[ iHelicopterVehicleId ].pPassengers[i] != NULL )
				aboard.push_back( pVehicleList[ iHelicopterVehicleId ].pPassengers[i] );
		}
		return aboard;
	}

	static void HeliDrawingOver()
	{
		if ( !gfHeliDrawing )
			return;
		gfHeliDrawing = FALSE;
		if ( HeliExists() )
		{
			PathStPtr &pPath = pVehicleList[ iHelicopterVehicleId ].pMercPath;
			pPath = ClearStrategicPathList( MoveToBeginningOfPathList( pPath ), -1 );
			pPath = gpHeldHeli;
			gpHeldHeli = NULL;
		}
		else
			gpHeldHeli = ClearStrategicPathList( gpHeldHeli, -1 );
		fMapPanelDirty = TRUE;
		fTeamPanelDirty = TRUE;
	}

	// The drawing begins (RequestGiveSkyriderNewDestination: nothing is drawn yet in that frame) or ended without an order.
	static void HeliDrawingUpdate()
	{
		if ( gfHeliDrawing && ( !fPlotForHelicopter || !IsClient() || !HeliExists() ) )
			HeliDrawingOver();
		else if ( !gfHeliDrawing && fPlotForHelicopter && IsClient() && On() && HeliExists() )
		{
			gpHeldHeli = CopyPaths( MoveToBeginningOfPathList( pVehicleList[ iHelicopterVehicleId ].pMercPath ), NULL );
			gHeliHad = PathNodes( gpHeldHeli );
			gfHeliDrawing = TRUE;
			Log( "client: drawing the helicopter's route (had %s)", NodesText( gHeliHad ).c_str() );
		}
	}

	void HeliMapSyncLoaded()
	{
		gfHeliDrawing = FALSE;
		gpHeldHeli = ClearStrategicPathList( gpHeldHeli, -1 );
		fPlotForHelicopter = FALSE;
	}

	static void SendHeliRoute( const NODES &had, const NODES &plotted )
	{
		CoopWriter msg( COOP_MSG_CMD_TRAVEL, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U8( TRAVEL_HELI );
		WriteNodes( msg, had );
		WriteNodes( msg, plotted );
		Submit( msg, COOP_MSG_CMD_TRAVEL, "helicopter, had " + NodesText( had ) + ", now " + NodesText( plotted ) );
	}

	BOOLEAN HeliRouteConfirm()
	{
		if ( !On() || gfHostRunning || !HeliExists() )
			return FALSE;
		if ( IsHost() )
		{
			std::vector<SOLDIERTYPE *> aboard = HeliPassengers();
			if ( !ControlsAMember( LocalPlayerID(), aboard ) )
			{
				RestorePreviousPaths();
				ShowStatus( "None of your mercs is in the helicopter: route not changed." );
				return TRUE;
			}
			if ( !aboard.empty() )
				NotifyRoute( LocalPlayerID(), aboard, SectorOf( (UINT16)GetLastSectorOfHelicoptersPath() ) );
			return FALSE;
		}
		if ( !gfHeliDrawing )
			return FALSE;
		NODES plotted = PathNodes( pVehicleList[ iHelicopterVehicleId ].pMercPath );
		if ( plotted == gHeliHad )
			Log( "client: the helicopter's route is unchanged: not sent" );
		else
		{
			SendHeliRoute( gHeliHad, plotted );
			if ( !gGameSettings.fOptions[ TOPTION_SILENT_SKYRIDER ] )
				SkyRiderTalk( CONFIRM_DESTINATION );
		}
		HeliDrawingOver();
		return TRUE;
	}

	BOOLEAN HeliRouteCancel( INT32 iVehicle )
	{
		if ( !IsClient() || !On() || !gfHeliDrawing || iVehicle != iHelicopterVehicleId )
			return FALSE;
		if ( !gHeliHad.empty() )
			SendHeliRoute( gHeliHad, NODES() );
		HeliDrawingOver();
		fPlotForHelicopter = FALSE;
		return TRUE;
	}

	BOOLEAN ArrivalSectorRequest( INT16 sX, INT16 sY )
	{
		if ( !IsClient() || !On() )
			return FALSE;
		CoopWriter msg( COOP_MSG_CMD_TRAVEL, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U8( TRAVEL_ARRIVAL );
		msg.U8( (UINT8)sX );
		msg.U8( (UINT8)sY );
		Submit( msg, COOP_MSG_CMD_TRAVEL, "arrival sector " + SectorOf( (UINT16)CALCULATE_STRATEGIC_INDEX( sX, sY ) ) );
		return TRUE;
	}

	// HandleMapUI's checks and change.
	static BOOLEAN HostArrivalSector( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		INT16 sX = msg.U8(), sY = msg.U8();
		if ( !msg.OK() || sX < 1 || sX > 16 || sY < 1 || sY > 16 )
		{
			sText = "The host could not read the arrival sector.";
			return FALSE;
		}
		std::string sSector = StrategicSectorText( sX, sY, 0 );
		if ( gTacticalStatus.fDidGameJustStart || !IsTheCursorAllowedToHighLightThisSector( sX, sY ) ||
			SectorInfo[ SECTOR( sX, sY ) ].ubTraversability[ THROUGH_STRATEGIC_MOVE ] == GROUNDBARRIER )
		{
			sText = "Mercs cannot arrive in " + sSector + ".";
			return FALSE;
		}
		if ( StrategicMap[ CALCULATE_STRATEGIC_INDEX( sX, sY ) ].usAirType & AIRSPACE_ENEMY_ACTIVE )
		{
			sText = WideToUtf8( pBullseyeStrings[ 2 ] );
			return FALSE;
		}
		gsMercArriveSectorX = sX;
		gsMercArriveSectorY = sY;
		UpdateAnyInTransitMercsWithGlobalArrivalSector();
		fTeamPanelDirty = TRUE;
		fMapPanelDirty = TRUE;
		CHAR16 sSub[ 64 ], sString[ 128 ];
		GetSectorIDString( sX, sY, 0, sSub, FALSE );
		swprintf( sString, pBullseyeStrings[ 1 ], sSub );
		sText = WideToUtf8( sString );
		std::vector<UINT8> players = ClientPlayerIDs();
		players.push_back( LocalPlayerID() );
		for ( size_t i = 0; i < players.size(); i++ )
		{
			if ( players[i] != ubPlayer )
				SendAlert( players[i], PlayerName( ubPlayer ) + ": " + sText );
		}
		return TRUE;
	}

	static BOOLEAN HostHeliRoute( UINT8 ubPlayer, const NODES &had, NODES plotted, std::string &sText )
	{
		if ( !HeliExists() || !CanHelicopterFly() )
		{
			sText = "The helicopter cannot fly now.";
			return FALSE;
		}
		std::vector<SOLDIERTYPE *> aboard = HeliPassengers();
		if ( !ControlsAMember( ubPlayer, aboard ) )
		{
			sText = "None of your mercs is in the helicopter (" + NamesOf( aboard ) + ").";
			return FALSE;
		}
		if ( ubPlayer != LocalPlayerID() && fPlotForHelicopter )
		{
			sText = PlayerName( LocalPlayerID() ) + " is planning the helicopter's route now.";
			return FALSE;
		}
		VEHICLETYPE	&heli = pVehicleList[ iHelicopterVehicleId ];
		NODES		now = PathNodes( heli.pMercPath );
		// It flies on while the client draws: the same goal is the same route.
		if ( now.empty() != had.empty() || ( !now.empty() && now.back() != had.back() ) )
		{
			sText = "The helicopter's route changed meanwhile (now: " + NodesText( now ) + ").";
			return FALSE;
		}
		UINT16 usHere = (UINT16)CALCULATE_STRATEGIC_INDEX( heli.sSectorX, heli.sSectorY );
		for ( size_t i = 1; i < plotted.size() && plotted[0] != usHere; i++ )
		{
			if ( plotted[i] == usHere )
			{
				plotted.erase( plotted.begin(), plotted.begin() + i );
				break;
			}
		}
		if ( plotted.size() < 2 )
		{
			BOOLEAN fMine = fPlotForHelicopter;		// CancelPathForVehicle ends the player's drawing
			CancelPathForVehicle( &heli, FALSE );
			fPlotForHelicopter = fMine;
			StopTimeCompression();
			NotifyRoute( ubPlayer, aboard, "" );
			sText = "The helicopter's route is cancelled.";
			return TRUE;
		}
		if ( plotted[0] != usHere )
		{
			sText = "The helicopter is in " + SectorOf( usHere ) + " now: the route does not start there.";
			return FALSE;
		}
		SetUpHelicopterForMovement();
		// Each step as the path finder takes it for an air group (FindStratPath: GetTravelTimeForGroup); the goal as the click does.
		for ( size_t i = 1; i < plotted.size(); i++ )
		{
			INT32 iFrom = plotted[ i - 1 ], iTo = plotted[i], iDelta = iTo - iFrom;
			INT16 sX = (INT16)( iTo % MAP_WORLD_X ), sY = (INT16)( iTo / MAP_WORLD_X );
			UINT8 ubDir = iDelta == -MAP_WORLD_X ? 0 : iDelta == 1 ? 1 : iDelta == MAP_WORLD_X ? 2 : iDelta == -1 ? 3 : 4;
			if ( ubDir > 3 || sX < 1 || sX > MAP_WORLD_X - 2 || sY < 1 || sY > MAP_WORLD_X - 2 ||
				GetTravelTimeForGroup( (UINT8)SECTOR( iFrom % MAP_WORLD_X, iFrom / MAP_WORLD_X ), ubDir, heli.ubMovementGroup ) == (INT32)0xffffffff ||
				( i + 1 == plotted.size() && !IsTheCursorAllowedToHighLightThisSector( sX, sY ) ) )
			{
				sText = "The helicopter cannot fly from " + SectorOf( (UINT16)iFrom ) + " to " + SectorOf( (UINT16)iTo ) + ".";
				return FALSE;
			}
		}
		PathStPtr pHead = (PathStPtr)MemAlloc( sizeof( PathSt ) );
		memset( pHead, 0, sizeof( PathSt ) );
		pHead->fSpeed = NORMAL_MVT;
		pHead->uiSectorId = plotted[0];
		pHead->uiEta = GetWorldTotalMin();
		for ( size_t i = 1; i < plotted.size(); i++ )
			AddSectorToPathList( pHead, plotted[i] );
		TakeOffHelicopter();
		heli.pMercPath = ClearStrategicPathList( MoveToBeginningOfPathList( heli.pMercPath ), -1 );
		heli.pMercPath = pHead;
		RebuildWayPointsForGroupPath( heli.pMercPath, heli.ubMovementGroup );
		SetFactTrue( FACT_SKYRIDER_USED_IN_MAPSCREEN );
		StopTimeCompression();
		NotifyRoute( ubPlayer, aboard, SectorOf( plotted.back() ) );
		fMapPanelDirty = TRUE;
		sText = "The helicopter flies " + NodesText( plotted ) + ".";
		return TRUE;
	}

	BOOLEAN TravelHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		msg.U16();
		UINT8 ubOp = msg.U8();
		if ( msg.OK() && ubOp == TRAVEL_ARRIVAL )
			return HostArrivalSector( ubPlayer, msg, sText );
		NODES had, plotted;
		if ( msg.OK() && ubOp == TRAVEL_HELI && ReadNodes( msg, had ) && ReadNodes( msg, plotted ) )
			return HostHeliRoute( ubPlayer, had, plotted, sText );
		sText = "The host could not read the order.";
		return FALSE;
	}

	// Skyrider's lines about the flight; not his answers to a click of the host's.
	void SkyriderHostLine( UINT16 usQuote )
	{
		switch ( usQuote )
		{
			case ENEMIES_SPOTTED_EN_ROUTE_IN_FRIENDLY_SECTOR_A:
			case ENEMIES_SPOTTED_EN_ROUTE_IN_FRIENDLY_SECTOR_B:
			case ARRIVED_IN_NON_HOSTILE_SECTOR:
			case ARRIVED_IN_HOSTILE_SECTOR:
			case HELI_HOT_DROP:
			case HOVERING_A_WHILE:
			case RETURN_TO_BASE:
			case HELI_TOOK_MINOR_DAMAGE:
			case HELI_TOOK_MAJOR_DAMAGE:
			case HELI_GOING_DOWN:
				break;
			default:
				return;
		}
		CoopWriter msg( COOP_MSG_SKYRIDER_LINE, NextSeq() );
		msg.U16( usQuote );
		std::vector<UINT8> players = ClientPlayerIDs();
		for ( size_t i = 0; i < players.size(); i++ )
			SendToPlayer( players[i], msg );
		Log( "host: SKYRIDER_LINE %u", usQuote );
	}

	void SkyriderClientLine( CoopReader &msg )
	{
		UINT16	usQuote = msg.U16();
		BOOLEAN	fPlay = msg.OK() && guiCurrentScreen == MAP_SCREEN && fSkyRiderAvailable;
		Log( "client: SKYRIDER_LINE %u%s", usQuote, fPlay ? "" : ": not on the map screen" );
		if ( fPlay )
			SkyRiderTalk( usQuote );
	}

	static void TravelAid( const std::string &sText )
	{
		int iX = 0, iY = 0;
		if ( sscanf( sText.c_str(), "/heli %d %d", &iX, &iY ) == 2 && iX >= 1 && iX <= 16 && iY >= 1 && iY <= 16 )
		{
			if ( !IsHost() )
				return ShowStatus( "/heli <x> <y>: host only." );
			SetUpHelicopterForPlayer( (INT16)iX, (INT16)iY, gNewVehicle[ HELICOPTER ].NewPilot, HELICOPTER );
			return ShowStatus( "/heli: vehicle %d, can fly: %d.", iHelicopterVehicleId, CanHelicopterFly() );
		}
		if ( sText == "/heli sky" )
		{
			if ( !IsHost() )
				return ShowStatus( "/heli sky: host only." );
			for ( int i = 0; i < NUMBER_OF_SAMS; i++ )
				StrategicMap[ SECTOR_INFO_TO_STRATEGIC_INDEX( pSamList[i] ) ].fEnemyControlled = FALSE;
			UpdateAirspaceControl();
			Log( "host: /heli sky: %u SAM sites ours", (UINT32)NUMBER_OF_SAMS );
			return ShowStatus( "/heli sky: the SAM sites are ours (test aid)." );
		}
		std::string sHeli = "none";
		if ( HeliExists() )
		{
			VEHICLETYPE &heli = pVehicleList[ iHelicopterVehicleId ];
			sHeli = SectorOf( (UINT16)CALCULATE_STRATEGIC_INDEX( heli.sSectorX, heli.sSectorY ) ) + ", in the air " + std::to_string( fHelicopterIsAirBorne ) +
				", aboard " + NamesOf( HeliPassengers() ) + ", route " + NodesText( PathNodes( gfHeliDrawing ? gpHeldHeli : heli.pMercPath ) );
		}
		Log( "%s: /heli: %s; arrival sector %s", IsHost() ? "host" : "client", sHeli.c_str(),
			SectorOf( (UINT16)CALCULATE_STRATEGIC_INDEX( gsMercArriveSectorX, gsMercArriveSectorY ) ).c_str() );
		ShowStatus( "/heli: see the log." );
	}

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
			// A passenger's route or cancel from the list: the helicopter's.
			return HostHeliRoute( ubPlayer, had, fCancel ? NODES() : plotted, sText );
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
			if ( !MapCmdsRouteStep( plotted[ i - 1 ], plotted[i], ubGroup ) )
			{
				sText = Name( pSoldier ) + "'s group cannot go from " + SectorOf( plotted[ i - 1 ] ) + " to " + SectorOf( plotted[i] ) + ".";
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
			case SNITCH_SPREAD_PROPAGANDA:
			case SNITCH_GATHER_RUMOURS:
			case DISEASE_DIAGNOSE:
			case DISEASE_DOCTOR_SECTOR:
				return TRUE;
		}
		return FALSE;
	}

	// The steps the menus' own leaves share, for the ones SetSoldierAssignment does not know (SpyMenuBtnCallback leaves the
	// squad and the group alone, FacilityAssignmentMenuBtnCallback the time).
	static void HostPutOn( SOLDIERTYPE *pSoldier, INT8 bAssignment, BOOLEAN fTime, BOOLEAN fSquad )
	{
		pSoldier->bOldAssignment = pSoldier->bAssignment;
		if ( fTime && pSoldier->bAssignment != bAssignment )
			SetTimeOfAssignmentChangeForMerc( pSoldier );
		if ( pSoldier->bOldAssignment == VEHICLE )
			TakeSoldierOutOfVehicle( pSoldier );
		if ( fSquad )
			RemoveCharacterFromSquads( pSoldier );
		ChangeSoldiersAssignment( pSoldier, bAssignment );
		if ( fSquad )
			AssignMercToAMovementGroup( pSoldier );
	}

	// FacilityAssignmentMenuBtnCallback for that merc, without its boxes: the player answered the cost before.
	static BOOLEAN HostFacility( SOLDIERTYPE *pSoldier, INT32 iType, INT32 iWork, INT32 iVehicle, std::string &sText )
	{
		if ( iType <= 0 || iType >= NUM_FACILITY_TYPES || iType >= MAX_NUM_FACILITY_TYPES || iWork <= FAC_AMBIENT || iWork >= NUM_FACILITY_ASSIGNMENTS )
		{
			sText = "The host could not read the facility order.";
			return FALSE;
		}
		if ( !BasicCanCharacterFacility( pSoldier ) || !CanCharacterFacility( pSoldier, (UINT8)iType, (UINT8)iWork ) ||
			( iWork == FAC_REPAIR_VEHICLE && ( iVehicle < 0 || iVehicle >= ubNumberOfVehicles || !CanCharacterRepairVehicle( pSoldier, iVehicle ) ) ) )
		{
			sText = Name( pSoldier ) + " cannot do that there now.";
			return FALSE;
		}
		if ( gFacilityTypes[ iType ].AssignmentData[ iWork ].sCostPerHour > 0 && giTotalOwedForFacilityOperationsToday && gfOutstandingFacilityDebt )
		{
			sText = "The debt for the facilities must be paid first.";
			return FALSE;
		}

		// The trained stat, in the order of FAC_PRACTICE_..., FAC_STUDENT_... and FAC_TRAINER_....
		static const INT8	bStats[] = { STRENGTH, DEXTERITY, AGILITY, HEALTH, MARKSMANSHIP, MEDICAL, MECHANICAL, LEADERSHIP, EXPLOSIVE_ASSIGN };
		static_assert( FAC_STUDENT_STRENGTH - FAC_PRACTICE_STRENGTH == 9 && FAC_TRAINER_STRENGTH - FAC_STUDENT_STRENGTH == 9 &&
			FAC_PRACTICE_EXPLOSIVES - FAC_PRACTICE_STRENGTH == 8 && FAC_PRACTICE_LEADERSHIP - FAC_PRACTICE_STRENGTH == 7, "the facility stats' order" );
		INT8	bNew = NO_ASSIGNMENT, bStat = -1;
		BOOLEAN	fRepair = iWork == FAC_REPAIR_ITEMS || iWork == FAC_REPAIR_VEHICLE || iWork == FAC_REPAIR_ROBOT;
		if ( iWork >= FAC_PRACTICE_STRENGTH && iWork <= FAC_TRAINER_EXPLOSIVES )
		{
			INT32 iGroup = ( iWork - FAC_PRACTICE_STRENGTH ) / 9;
			bStat = bStats[ ( iWork - FAC_PRACTICE_STRENGTH ) % 9 ];
			bNew = iGroup == 0 ? TRAIN_SELF : iGroup == 1 ? TRAIN_BY_OTHER : TRAIN_TEAMMATE;
		}
		else switch ( iWork )
		{
			case FAC_STAFF:							bNew = FACILITY_STAFF; break;
			case FAC_FOOD:							bNew = FACILITY_EAT; break;
			case FAC_REST:							bNew = FACILITY_REST; break;
			case FAC_REPAIR_ITEMS:
			case FAC_REPAIR_VEHICLE:
			case FAC_REPAIR_ROBOT:					bNew = FACILITY_REPAIR; break;
			case FAC_DOCTOR:						bNew = FACILITY_DOCTOR; break;
			case FAC_PATIENT:						bNew = FACILITY_PATIENT; break;
			case FAC_INTERROGATE_PRISONERS:			bNew = FACILITY_INTERROGATE_PRISONERS; break;
			case FAC_PRISON_SNITCH:					bNew = FACILITY_PRISON_SNITCH; break;
			case FAC_SPREAD_PROPAGANDA:				bNew = FACILITY_SPREAD_PROPAGANDA; break;
			case FAC_SPREAD_PROPAGANDA_GLOBAL:		bNew = FACILITY_SPREAD_PROPAGANDA_GLOBAL; break;
			case FAC_GATHER_RUMOURS:				bNew = FACILITY_GATHER_RUMOURS; break;
			case FAC_STRATEGIC_MILITIA_MOVEMENT:	bNew = FACILITY_STRATEGIC_MILITIA_MOVEMENT; break;
		}
		if ( bNew == NO_ASSIGNMENT )
		{
			sText = "The host does not know that work.";
			return FALSE;
		}
		if ( fRepair )
			MakeSureToolKitIsInHand( pSoldier );
		if ( iWork == FAC_DOCTOR )
			MakeSureMedKitIsInHand( pSoldier );
		if ( iWork == FAC_INTERROGATE_PRISONERS )
			MakeSoldierKnownAsMercInPrison( pSoldier, pSoldier->sSectorX, pSoldier->sSectorY );
		if ( bStat >= 0 )
			pSoldier->bTrainStat = bStat;
		INT8 bBefore = pSoldier->bAssignment;
		HostPutOn( pSoldier, bNew, FALSE, TRUE );
		if ( fRepair )
		{
			pSoldier->flags.fFixingRobot = iWork == FAC_REPAIR_ROBOT;
			pSoldier->bVehicleUnderRepairID = iWork == FAC_REPAIR_VEHICLE ? (INT8)iVehicle : -1;
		}
		MakeSoldiersTacticalAnimationReflectAssignment( pSoldier );
		pSoldier->sFacilityTypeOperated = (INT16)iType;
		StopTimeCompression();
		sText = Name( pSoldier ) + ": " + AssignmentText( bBefore ) + " -> " + AssignmentText( bNew ) + " (" +
			WideToUtf8( gFacilityTypes[ iType ].szFacilityName ) + ").";
		return TRUE;
	}

	// DisplayMoveItemsMenu's sectors: ours and peaceful, in this merc's town or beside it.
	static BOOLEAN MoveItemsFrom( SOLDIERTYPE *pSoldier, INT32 iSector )
	{
		if ( iSector < 0 || iSector > 255 || pSoldier->bSectorZ != 0 )
			return FALSE;
		INT16	sX = SECTORX( iSector ), sY = SECTORY( iSector );
		UINT8	ubTown = GetTownIdForSector( pSoldier->sSectorX, pSoldier->sSectorY ), ubThere = GetTownIdForSector( sX, sY );
		if ( ubTown == BLANK_SECTOR || ( sX == pSoldier->sSectorX && sY == pSoldier->sSectorY ) || !SectorOursAndPeaceful( sX, sY, 0 ) )
			return FALSE;
		return ubThere == ubTown || ( ubThere == BLANK_SECTOR &&
			( GetTownIdForSector( min( sX + 1, MAP_WORLD_X - 2 ), sY ) == ubTown || GetTownIdForSector( max( sX - 1, 1 ), sY ) == ubTown ||
			GetTownIdForSector( sX, min( sY + 1, MAP_WORLD_Y - 2 ) ) == ubTown || GetTownIdForSector( sX, max( sY - 1, 1 ) ) == ubTown ) );
	}

	// The kinds of CMD_ASSIGN that change something else than the assignment.
	static BOOLEAN HostAssignDetail( SOLDIERTYPE *pSoldier, UINT8 ubKind, INT32 iParam1, INT32 iParam2, std::string &sText )
	{
		switch ( ubKind )
		{
			case ASSIGN_INTERROGATE:
				if ( pSoldier->bAssignment != FACILITY_INTERROGATE_PRISONERS || ( iParam1 & SOLDIER_INTERROGATE_ALL ) != iParam1 ||
					iParam1 == 0 || ( iParam1 & ( iParam1 - 1 ) ) != 0 )
				{
					sText = Name( pSoldier ) + " does not interrogate prisoners.";
					return FALSE;
				}
				pSoldier->usSoldierFlagMask2 = ( pSoldier->usSoldierFlagMask2 & ~SOLDIER_INTERROGATE_ALL ) | (UINT32)iParam1;
				sText = Name( pSoldier ) + " questions other prisoners now.";
				return TRUE;
			case ASSIGN_SNITCH:
				if ( ( iParam1 != SOLDIER_SNITCHING_OFF && iParam1 != SOLDIER_PREVENT_MISBEHAVIOUR_OFF ) || !CanCharacterSnitch( pSoldier ) )
				{
					sText = Name( pSoldier ) + " cannot snitch now.";
					return FALSE;
				}
				if ( iParam2 )
					pSoldier->usSoldierFlagMask2 |= (UINT32)iParam1;
				else
					pSoldier->usSoldierFlagMask2 &= ~(UINT32)iParam1;
				sText = Name( pSoldier ) + ( iParam1 == SOLDIER_SNITCHING_OFF ? ": reporting " : ": preventing misbehaviour " ) + ( iParam2 ? "off." : "on." );
				return TRUE;
			case ASSIGN_PAY_DEBT:
			{
				INT32 iOwed = giTotalOwedForFacilityOperationsToday;
				if ( iOwed <= 0 || iOwed != iParam1 || LaptopSaveInfo.iCurrentBalance < iOwed )
				{
					sText = iOwed <= 0 ? "Nothing is owed for facilities." : iOwed != iParam1 ? "The debt changed: ask again." : "Not enough money to pay the debt.";
					return FALSE;
				}
				// PayFacilityDebtManuallyYesNoBoxCallback's "yes".
				AddTransactionToPlayersBook( FACILITY_OPERATIONS, 0, GetWorldTotalMin(), -iOwed );
				giTotalOwedForFacilityOperationsToday = 0;
				gfOutstandingFacilityDebt = FALSE;
				sText = "Paid $" + std::to_string( iOwed ) + " for the facilities.";
				return TRUE;
			}
			case ASSIGN_REMOVE_EPC:
			{
				if ( pSoldier->ubWhatKindOfMercAmI != MERC_TYPE__EPC )
				{
					sText = Name( pSoldier ) + " is not escorted.";
					return FALSE;
				}
				// The order is one of the map screen; UnEscortEPC looks at the host's own screen.
				UINT32 uiOld = guiTacticalInterfaceFlags;
				guiTacticalInterfaceFlags |= INTERFACE_MAPSCREEN;
				UnEscortEPC( pSoldier );
				guiTacticalInterfaceFlags = uiOld;
				sText = Name( pSoldier ) + " is no longer escorted.";
				return TRUE;
			}
		}
		sText = "The host does not know that order.";
		return FALSE;
	}

	static BOOLEAN HostAssign( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		UINT8	ubKind = msg.U8();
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
		if ( ubKind == ASSIGN_FACILITY )
			return HostFacility( pSoldier, iParam1, iParam2, iParam3, sText );
		if ( ubKind != ASSIGN_SET )
			return HostAssignDetail( pSoldier, ubKind, iParam1, iParam2, sText );
		if ( bAssignment == MOVE_EQUIPMENT || bAssignment == BURIAL || SPY_LOCATION( bAssignment ) )
		{
			// SetSoldierAssignment does not know them, or (MOVE_EQUIPMENT) does not check: the menu's checks and steps.
			BOOLEAN fSpy = SPY_LOCATION( bAssignment );
			if ( fSpy ? !CanCharacterSpyAssignment( pSoldier ) : bAssignment == BURIAL ? !CanCharacterBurial( pSoldier ) :
				( !CanCharacterPractise( pSoldier ) || !MoveItemsFrom( pSoldier, iParam1 ) ) )
			{
				sText = Name( pSoldier ) + " cannot take " + AssignmentText( bAssignment ) + " now.";
				return FALSE;
			}
			INT8 bWas = pSoldier->bAssignment;
			HostPutOn( pSoldier, bAssignment, TRUE, !fSpy );
			if ( bAssignment == MOVE_EQUIPMENT )
			{
				pSoldier->usItemMoveSectorID = (UINT8)iParam1;
				if ( iParam2 )
					pSoldier->usSoldierFlagMask |= SOLDIER_MOVEITEM_RESTRICTED;
				else
					pSoldier->usSoldierFlagMask &= ~SOLDIER_MOVEITEM_RESTRICTED;
			}
			StopTimeCompression();
			sText = Name( pSoldier ) + ": " + AssignmentText( bWas ) + " -> " + AssignmentText( bAssignment ) + ".";
			return TRUE;
		}
		if ( !AssignmentAllowed( bAssignment ) )
		{
			sText = AssignmentText( bAssignment ) + " is not possible for a client yet.";
			return FALSE;
		}
		// SetSoldierAssignment runs the CanCharacter... check of each assignment itself.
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
		SOLDIERTYPE *pDoctor, *pPatient;
		if ( ( bAssignment == DOCTOR || bAssignment == PATIENT ) && ( iParam1 == SURGERY_BLOOD_BAG || iParam1 == SURGERY_YES ) &&
			SurgeryOffer( pSoldier, bAssignment, pDoctor, pPatient ) > 0 )
		{
			// The engine's callback with the player's answer. Its "Healed!" box goes to that player (CoopWorldBox.cpp).
			pAutomaticSurgeryDoctor = pDoctor;
			pAutomaticSurgeryPatient = pPatient;
			Log( "host: surgery by %s before the assignment, answer %d", Name( pDoctor ).c_str(), iParam1 );
			if ( bAssignment == DOCTOR )
				SurgeryBeforeDoctoringRequesterCallback( (UINT8)( iParam1 == SURGERY_BLOOD_BAG ? 1 : MSG_BOX_RETURN_YES ) );
			else
				SurgeryBeforePatientingRequesterCallback( (UINT8)( iParam1 == SURGERY_BLOOD_BAG ? 1 : MSG_BOX_RETURN_YES ) );
		}
		return TRUE;
	}

	static BOOLEAN HostSquad( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText )
	{
		BOOLEAN fHeliDrop = FALSE;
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
			// SquadMenuBtnCallback: out into a hostile sector: everybody aboard, and the fight begins.
			fHeliDrop = NumNonPlayerTeamMembersInSector( pSoldier->sSectorX, pSoldier->sSectorY, ENEMY_TEAM ) > 0;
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
		// SquadMenuBtnCallback's change for the menu's merc.
		pSoldier->bOldAssignment = pSoldier->bAssignment;
		if ( fHeliDrop )
		{
			UINT8 ubGroup = MoveAllInHelicopterToFootMovementGroup( bSquad );
			if ( gGameExternalOptions.ubSkyriderHotLZ == HOT_LZ_MAP_CENTER )
				gfCantRetreatInPBI = TRUE;
			CheckConditionsForBattle( GetGroup( ubGroup ) );
			StopTimeCompression();
			sText = "All leave the helicopter: there are enemies.";
			return TRUE;
		}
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

	// An order given for a game the host has left (it loaded a saved one).
	static void HostRefuseOldGame( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		CoopReader	msg( data );
		UINT16		usID = msg.U16();
		Log( "host: %s seq %u from player %u refused: it was given before the host loaded a saved game", MsgTypeName( msg.Type() ), msg.Seq(), ubPlayer );
		if ( ubPlayer != LocalPlayerID() )
			ControlSendResult( ubPlayer, msg.Type(), msg.Seq(), usID, FALSE, "The host loaded another game." );
	}

	void MapCmdsHostGameLoads()
	{
		std::deque<PENDING> old;
		old.swap( gPending );
		for ( size_t i = 0; i < old.size(); i++ )
			HostRefuseOldGame( old[i].ubPlayer, old[i].data );
	}

	void MapCmdsHostReceived( UINT8 ubPlayer, const std::vector<UINT8> &data )
	{
		if ( SyncHostOldGame( ubPlayer ) )
			return HostRefuseOldGame( ubPlayer, data );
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
		HeliDrawingUpdate();
		if ( IsClient() && !gPlotHad.empty() && !Plotting() )
			gPlotHad.clear();		// the plot ended without a confirm (abort)
		if ( gusOldAssignMerc != 0xFFFF )
		{
			if ( IsClient() && MercPtrs[ gusOldAssignMerc ]->bActive )
				MercPtrs[ gusOldAssignMerc ]->bOldAssignment = gbOldAssign;
			gusOldAssignMerc = 0xFFFF;
		}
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
		// Test aids "/heli <x> <y>" (host): Skyrider's helicopter, ready to fly, in that sector (the engine's own set-up);
		// "/heli sky" (host): the SAM sites are ours; "/heli" (both): where it is, who is aboard, its route, the arrival sector.
		if ( sText.compare( 0, 5, "/heli" ) == 0 )
			return TravelAid( sText ), TRUE;
		// Test aids "/minievent <n>" (host): the hidden mini event n comes in a minute; "/minievent send <merc> <hours>": the merc is away.
		if ( sText.compare( 0, 11, "/minievent " ) == 0 )
		{
			int iEvent = 0, iHours = 0;
			char zAway[64] = "";
			if ( !IsHost() )
				return ShowStatus( "/minievent: host only." ), TRUE;
			gGameExternalOptions.fMiniEventsEnabled = TRUE;
			InitMiniEvents();
			if ( sscanf( sText.c_str(), "/minievent send %63s %d", zAway, &iHours ) == 2 && TeamMercByName( zAway ) != NULL )
				MiniEventsRunLua( ( "CSendMercOnMiniEvent(" + std::to_string( (UINT32)TeamMercByName( zAway )->ubProfile ) + ", " + std::to_string( iHours ) + ")" ).c_str() );
			else if ( sscanf( sText.c_str(), "/minievent %d", &iEvent ) == 1 && iEvent > 0 )
				AddStrategicEvent( EVENT_MINIEVENT, GetWorldTotalMin() + 1, iEvent );
			else
				return ShowStatus( "Usage: /minievent <n> | /minievent send <merc> <hours>" ), TRUE;
			Log( "host: %s: done", sText.c_str() );
			ShowStatus( "/minievent: done (test aid)." );
			return TRUE;
		}
		// Test aid "/merc <merc>" (both sides): what the strategic kinds hold of its assignment.
		if ( sText.compare( 0, 6, "/merc " ) == 0 )
		{
			SOLDIERTYPE *p = TeamMercByName( sText.substr( 6 ).c_str() );
			if ( p == NULL )
				return ShowStatus( "/merc: no such merc." ), TRUE;
			Log( "%s: /merc %u: assignment %d, old %d, stat %d, facility %d, repairs %d/%d/%d, items from %u (%u), orders %u, healable %d, sector %d,%d,%d, exposed %u, owed %d/%d, away %u, traits %d %d %d %d, wisdom %d (%d)",
				IsHost() ? "host" : "client", (UINT16)p->ubID, p->bAssignment, p->bOldAssignment, p->bTrainStat, p->sFacilityTypeOperated,
				p->flags.fFixingSAMSite, p->flags.fFixingRobot, p->bVehicleUnderRepairID, p->usItemMoveSectorID,
				( p->usSoldierFlagMask & SOLDIER_MOVEITEM_RESTRICTED ) ? 1 : 0,
				p->usSoldierFlagMask2 & ( SOLDIER_SNITCHING_OFF | SOLDIER_PREVENT_MISBEHAVIOUR_OFF | SOLDIER_INTERROGATE_ALL ), p->iHealableInjury,
				p->sSectorX, p->sSectorY, p->bSectorZ, p->ubProfile < NUM_PROFILES ? gMercProfiles[ p->ubProfile ].ubSnitchExposedCooldown : 0,
				giTotalOwedForFacilityOperationsToday, gfOutstandingFacilityDebt ? 1 : 0, p->ubHoursRemainingOnMiniEvent,
				gMercProfiles[ p->ubProfile ].bSkillTraits[0], gMercProfiles[ p->ubProfile ].bSkillTraits[1], gMercProfiles[ p->ubProfile ].bSkillTraits[2], gMercProfiles[ p->ubProfile ].bSkillTraits[3],
				p->stats.bWisdom, gMercProfiles[ p->ubProfile ].bWisdomDelta );
			return TRUE;
		}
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
		if ( sWhat == "facility" || sWhat == "interrogate" || sWhat == "snitch" || sWhat == "paydebt" || sWhat == "removeepc" )
		{
			sscanf( pRest, "%d %d %d", &iA, &iB, &iC );
			SendAssign( pSoldier, NO_ASSIGNMENT, iA, iB, iC, sWhat == "facility" ? ASSIGN_FACILITY : sWhat == "interrogate" ? ASSIGN_INTERROGATE :
				sWhat == "snitch" ? ASSIGN_SNITCH : sWhat == "paydebt" ? ASSIGN_PAY_DEBT : ASSIGN_REMOVE_EPC );
			return TRUE;
		}
		if ( sWhat == "diseaseon" )		// test aid (both sides): the disease system, off in our data's options
		{
			gGameExternalOptions.fDisease = gGameExternalOptions.fDiseaseStrategic = TRUE;
			Log( "%s: /cmd diseaseon: diagnose %d, treat %d, bury %d", IsHost() ? "host" : "client", CanCharacterDiagnoseDisease( pSoldier ),
				CanCharacterTreatSectorDisease( pSoldier ), CanCharacterBurial( pSoldier ) );
			return TRUE;
		}
		if ( sWhat == "workhere" )
		{
			WorkHereAid( pSoldier, pRest );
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
