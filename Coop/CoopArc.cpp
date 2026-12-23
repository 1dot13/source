#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "types.h"
#include "ASD.h"
#include "Assignments.h"
#include "Campaign.h"
#include "Campaign Types.h"
#include "finances.h"
#include "Game Clock.h"
#include "Game Event Hook.h"
#include "Game Events.h"
#include "GameSettings.h"
#include "Intelmarket.h"
#include "laptop.h"
#include "LaptopSave.h"
#include "LuaInitNPCs.h"
#include "Map Information.h"
#include "MessageBoxScreen.h"
#include "Overhead.h"
#include "Quests.h"
#include "random.h"
#include "Rebel Command.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier macros.h"
#include "Soldier Profile.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Strategic Status.h"
#include "Strategic Town Loyalty.h"
#include "Text.h"
#include "Town Militia.h"

// The laptop, part 4: the intel market (Laptop/Intelmarket.cpp) and A.R.C. (Strategic/Rebel Command.cpp). As in
// CoopWebSites.cpp the pages run on every side over the host's state; what a page would change is an order (CMD_WEBSITE,
// ops WEB_ARC_... and WEB_INTEL_...). An order carries what the page showed (price, level, status): the host refuses it
// when that changed meanwhile, so the first order wins.
//   - Intel: a piece of information, a map scan, photos handed in. The offers are the host's; a client does not work them
//     out (they look at things that are not mirrored). State: the kind intel. The balance is in the kind laptop, the
//     photos are script facts (luafacts).
//   - A.R.C.: directive, its improvement, admin teams, actions (level, on or off, another one), militia upgrade, agent
//     missions. The engine's own functions run where they take everything as arguments. A mission: PrepareMission for
//     that agent with its question answered "yes" (ArcMissionBox); the host rolls the success. State: the kind arc (the
//     save's struct and the mission events; missionMap is made from the events as RebelCommand::Load does).
//   - Whose agent: the sender's own merc, on the host's page too. Not one in a fight, on the way to us or underground
//     (the mission's "sector + 9" would lose a merc's level there).
//   - A page changes in its own frame only (IntelmarketStateChanged, RebelCommand::StateChanged): a question that is
//     open over it still means what the page showed.
// A merc away for hours (a mission, a mini event) leaves the loaded sector's tactical world and comes back to its centre:
// in single player nobody is there to see it stand around (MercSentAway, MercCameBack).
// Chat aids (both sides; on the host its order goes through the same checks, as player 0):
//   "/arc" and "/intel" log this side's state; "/arc directive <d>", "improve <d>", "team <town>", "action <town> <0-5>",
//   "active <town> <1-5>", "change <town> <action>", "militia", "mission <mission> <merc>|rebel";
//   "/intel buy <0|1>", "map <0-15> <0|1 advanced>", "photo <fact>".
//   Test only: "/arc on" (each side: the option; host: a new A.R.C. with supplies, its bookmarks), and on the host
//   "/arc town <town>" (loyal to us), "/arc missions <a> <b>" (on offer), "/arc ready" (the missions being prepared begin
//   next minute and succeed), "/arc end" (the running ones end), "/intel offers" (500 intel; a general and an enemy
//   helicopter on offer), "/intel taken <fact>" (a photo).

// Engine without a header.
extern int	intelarray[];						// Strategic/Assignments.cpp
extern INT32	gubModderLuaData[ MODDER_LUA_DATA_MAX ];
extern std::vector<std::pair<INT16, STR16> >	gPhotoFactsTakenVector;		// Laptop/Intelmarket.cpp

namespace RebelCommand
{
	extern INT8	agentIndex[ NUM_ARC_AGENT_SLOTS ];
	extern std::unordered_map<RebelCommandAgentMissions, UINT32> missionMap;
	void	DeployOrReactivateAdminTeam( INT16 regionId );
	void	PurchaseAdminAction( INT32 regionId, INT32 actionIndex );
	void	PrepareMission( INT8 index );
	INT32	GetAdminActionCostForRegion( INT16 regionId );
	INT32	GetMissionCost();
}

#define INTEL_ARRAY_SIZE		128		// INTEL_MAXINFO (Strategic/Assignments.cpp)
#define INTEL_REGIONS			16
#define CHANGE_ACTION_COST		15000	// ADMIN_ACTION_CHANGE_COST (Strategic/Rebel Command.cpp)
#define MAX_ACTION_LEVEL		2		// SetupAdminActionBox
#define VIP_FLAGS				( ENEMY_VIP_PRESENT | ENEMY_VIP_PRESENT_KNOWN )
#define MISSION_SECOND_EVENT	0x80000000		// Rebel Command.h, "FIRST EVENT BREAKDOWN"
#define MISSION_OWN_MERC		0x01000000
#define NO_AGENT				0xFFFF

namespace coop
{
	using namespace RebelCommand;

	enum
	{
		WEB_ARC_DIRECTIVE = WEB_ARC_FIRST,
		WEB_ARC_IMPROVE,
		WEB_ARC_TEAM,
		WEB_ARC_ACTION,
		WEB_ARC_ACTIVE,
		WEB_ARC_CHANGE,
		WEB_ARC_MILITIA,
		WEB_ARC_MISSION,
		WEB_INTEL_INFO,
		WEB_INTEL_MAP,
		WEB_INTEL_PHOTO,
	};

	typedef std::vector< std::pair<UINT32, UINT32> > EVENTS;

	static EVENTS	gMissionEvents;								// client: the host's
	static int		gaiOffers[ INTELINFO_MAXNUMBER ] = { -2, -2 };	// client: the host's (-2: none, -1: sold)
	static BOOLEAN	gfRunningOrder = FALSE;						// host: PrepareMission asks nothing

	static BOOLEAN ClientOn()
	{
		return IsClient() && SessionIsConnected();
	}

	static BOOLEAN HostOn()
	{
		return IsHost() && SessionIsConnected();
	}

	static const char *Side()
	{
		return IsHost() ? "host" : "client";
	}

	static std::string Money( INT32 iAmount )
	{
		return "$" + std::to_string( iAmount );
	}

	static std::string DirectiveName( INT32 iDirective )	{ return WideToUtf8( szRebelCommandDirectivesText[ iDirective * 4 ] ); }
	static std::string ActionName( INT32 iAction )			{ return WideToUtf8( szRebelCommandAdminActionsText[ iAction * 2 ] ); }
	static std::string MissionName( INT32 iMission )		{ return WideToUtf8( szRebelCommandAgentMissionsText[ iMission * 2 ] ); }
	static std::string TownName( INT32 iTown )				{ return WideToUtf8( pTownNames[ iTown ] ); }

	static BOOLEAN IsDirective( INT32 iDirective )			{ return iDirective > RCD_NONE && iDirective < RCD_NUM_DIRECTIVES; }
	static BOOLEAN IsMission( INT32 iMission )				{ return iMission > RCAM_NONE && iMission < RCAM_NUM_MISSIONS; }
	// The regional page's towns; Omerta has only a text there.
	static BOOLEAN IsRegion( INT32 iTown )					{ return iTown > FIRST_TOWN && iTown < NUM_TOWNS && gfTownUsesLoyalty[ iTown ]; }

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// What the pages work out from the state (on both sides)

	// RenderRegionalOverview's button for an admin team.
	static INT32 TeamCost( INT32 iTown )
	{
		INT16 sTeams = 0;
		for ( INT32 i = FIRST_TOWN + 1; i < NUM_TOWNS; i++ )
			if ( rebelCommandSaveInfo.regions[i].adminStatus != RAS_NONE )
				sTeams++;
		RegionSaveInfo &region = rebelCommandSaveInfo.regions[ iTown ];
		return region.adminStatus == RAS_INACTIVE ? region.GetAdminReactivateCost( sTeams ) : region.GetAdminDeployCost( sTeams );
	}

	static SOLDIERTYPE *Merc( UINT32 uiID, UINT32 uiUnique )
	{
		if ( uiID < (UINT32)gTacticalStatus.Team[ OUR_TEAM ].bFirstID || uiID > (UINT32)gTacticalStatus.Team[ OUR_TEAM ].bLastID )
			return NULL;
		SOLDIERTYPE *pSoldier = MercPtrs[ uiID ];
		return pSoldier != NULL && pSoldier->bActive && pSoldier->uiUniqueSoldierIdValue == uiUnique &&
			!( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) ? pSoldier : NULL;
	}

	static SOLDIERTYPE *MercOfProfile( UINT8 ubProfile )
	{
		for ( UINT32 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= (UINT32)gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
			if ( MercPtrs[i] != NULL && MercPtrs[i]->bActive && MercPtrs[i]->ubProfile == ubProfile && !( MercPtrs[i]->flags.uiStatusFlags & SOLDIER_VEHICLE ) )
				return MercPtrs[i];
		return NULL;
	}

	static BOOLEAN BattleHere()
	{
		return ( gTacticalStatus.uiFlags & INCOMBAT ) || gTacticalStatus.fEnemyInSector;
	}

	// Besides the page's own conditions. "": may go.
	static std::string AgentRefusal( SOLDIERTYPE *pSoldier, UINT8 ubPlayer )
	{
		std::string sName = WideToUtf8( pSoldier->GetName() );
		if ( ControlOwnerOf( pSoldier ) != ubPlayer )
			return sName + " is " + PlayerName( ControlOwnerOf( pSoldier ) ) + "'s merc.";
		if ( pSoldier->bInSector && BattleHere() )
			return "Not during a battle in " + sName + "'s sector.";
		if ( pSoldier->stats.bLife <= 0 || pSoldier->bAssignment == ASSIGNMENT_DEAD || pSoldier->bAssignment == IN_TRANSIT )
			return sName + " cannot go now.";
		if ( pSoldier->bSectorZ > 0 && pSoldier->bSectorZ < 10 && pSoldier->bAssignment != ASSIGNMENT_REBELCOMMAND && pSoldier->bAssignment != ASSIGNMENT_MINIEVENT )
			return sName + " must come up to the surface first.";
		return "";
	}

	BOOLEAN ArcAgentRefused( SOLDIERTYPE *pSoldier, CHAR16 *sWhy )
	{
		if ( !( HostOn() || ClientOn() ) )
			return FALSE;
		std::string sText = AgentRefusal( pSoldier, LocalPlayerID() );
		if ( sText.empty() )
			return FALSE;
		wcsncpy( sWhy, Utf8ToWide( sText ).c_str(), 199 );
		sWhy[199] = 0;
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the pages' orders

	static void SendDirective( INT32 iDirective )
	{
		WebSiteSend( WEB_ARC_DIRECTIVE, iDirective, 0, 0, 0, "A.R.C. directive " + DirectiveName( iDirective ) );
	}

	static void SendImprove( INT32 iDirective, INT32 iCost )
	{
		WebSiteSend( WEB_ARC_IMPROVE, iDirective, rebelCommandSaveInfo.directives[ iDirective ].iLevel, iCost, 0,
			"improve " + DirectiveName( iDirective ) + ", price shown " + Money( iCost ) );
	}

	static void SendTeam( INT32 iTown )
	{
		WebSiteSend( WEB_ARC_TEAM, iTown, rebelCommandSaveInfo.regions[ iTown ].adminStatus, TeamCost( iTown ), 0,
			"admin team for " + TownName( iTown ) + ", " + std::to_string( TeamCost( iTown ) ) + " supplies" );
	}

	static void SendAction( INT32 iTown, INT32 iIndex, INT32 iCost )
	{
		WebSiteSend( WEB_ARC_ACTION, iTown, iIndex, rebelCommandSaveInfo.regions[ iTown ].GetLevel( iIndex ), iCost,
			TownName( iTown ) + ": raise action " + std::to_string( iIndex ) + ", " + std::to_string( iCost ) + " supplies" );
	}

	static void SendActive( INT32 iTown, INT32 iIndex, BOOLEAN fOn )
	{
		WebSiteSend( WEB_ARC_ACTIVE, iTown, iIndex, fOn ? 1 : 0, 0, TownName( iTown ) + ": action " + std::to_string( iIndex ) + ( fOn ? " on" : " off" ) );
	}

	static void SendChange( INT32 iTown, INT32 iAction )
	{
		WebSiteSend( WEB_ARC_CHANGE, iTown, iAction, rebelCommandSaveInfo.regions[ iTown ].actions[5], 0, TownName( iTown ) + ": change to " + ActionName( iAction ) );
	}

	static void SendMilitia()
	{
		WebSiteSend( WEB_ARC_MILITIA, rebelCommandSaveInfo.iMilitiaStatsLevel, 0, 0, 0, "upgrade the militia" );
	}

	static void SendMission( INT32 iMission, SOLDIERTYPE *pSoldier )
	{
		WebSiteSend( WEB_ARC_MISSION, iMission, pSoldier != NULL ? (UINT32)(UINT16)pSoldier->ubID : NO_AGENT, pSoldier != NULL ? pSoldier->uiUniqueSoldierIdValue : 0,
			GetMissionCost(), MissionName( iMission ) + " with " + ( pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : std::string( "a rebel" ) ) );
	}

	static void SendInfo( INT32 iInfo, INT32 iCost )
	{
		WebSiteSend( WEB_INTEL_INFO, iInfo, iCost, 0, 0, "intel: information " + std::to_string( iInfo ) + " for " + std::to_string( iCost ) );
	}

	static void SendMap( INT32 iRegion, BOOLEAN fAdvanced )
	{
		WebSiteSend( WEB_INTEL_MAP, iRegion, fAdvanced ? 1 : 0, 0, 0, "intel: scan of region " + std::to_string( iRegion ) + ( fAdvanced ? ", advanced" : "" ) );
	}

	static void SendPhoto( INT32 iFact )
	{
		WebSiteSend( WEB_INTEL_PHOTO, iFact, 0, 0, 0, "intel: photo " + std::to_string( iFact ) );
	}

	// The list's close calls this too: only another directive than the host's is an order.
	BOOLEAN ArcDirectiveRequest( INT32 iDirective )
	{
		if ( !ClientOn() || !IsDirective( iDirective ) || iDirective == rebelCommandSaveInfo.iSelectedDirective )
			return FALSE;
		SendDirective( iDirective );
		return TRUE;
	}

	BOOLEAN ArcImproveRequest( INT32 iDirective, INT32 iCost )
	{
		if ( !ClientOn() )
			return FALSE;
		SendImprove( iDirective, iCost );
		return TRUE;
	}

	// First in DeployOrReactivateAdminTeam: with too few supplies or an unsafe town its own boxes say why.
	BOOLEAN ArcTeamRequest( INT16 sRegion )
	{
		if ( !ClientOn() || TeamCost( sRegion ) > rebelCommandSaveInfo.iSupplies ||
			( rebelCommandSaveInfo.regions[ sRegion ].adminStatus == RAS_INACTIVE && IsTownUnderCompleteControlByEnemy( (INT8)sRegion ) ) )
			return FALSE;
		SendTeam( sRegion );
		return TRUE;
	}

	BOOLEAN ArcActionRequest( INT32 iRegion, INT32 iIndex, INT32 iCost )
	{
		if ( !ClientOn() )
			return FALSE;
		SendAction( iRegion, iIndex, iCost );
		return TRUE;
	}

	BOOLEAN ArcActiveRequest( UINT8 ubRegion, UINT8 ubIndex )
	{
		if ( !ClientOn() )
			return FALSE;
		BOOLEAN fOn = !rebelCommandSaveInfo.regions[ ubRegion ].IsActive( ubIndex );
		if ( !fOn || rebelCommandSaveInfo.iSupplies > 0 )		// as the page
			SendActive( ubRegion, ubIndex, fOn );
		return TRUE;
	}

	BOOLEAN ArcChangeRequest( INT16 sRegion, INT32 iAction, INT32 /*iCost*/ )
	{
		if ( !ClientOn() )
			return FALSE;
		SendChange( sRegion, iAction );
		return TRUE;
	}

	BOOLEAN ArcMilitiaRequest()
	{
		if ( !ClientOn() )
			return FALSE;
		SendMilitia();
		return TRUE;
	}

	BOOLEAN ArcMissionRequest( UINT32 uiParam )
	{
		if ( !ClientOn() )
			return FALSE;
		SOLDIERTYPE *pSoldier = ( uiParam & MISSION_OWN_MERC ) ? MercOfProfile( (UINT8)( uiParam >> 16 ) ) : NULL;
		if ( ( uiParam & MISSION_OWN_MERC ) && pSoldier == NULL )
			ShowStatus( "Co-op: that merc is not on the team any more." );
		else
			SendMission( ( uiParam >> 8 ) & 0xFF, pSoldier );
		return TRUE;
	}

	void ArcMissionBox( UINT8 ubStyle, const STR16 zString, UINT32 uiExitScreen, UINT8 ubFlags, void (*ReturnCallback)( UINT8 ) )
	{
		if ( gfRunningOrder )
			ReturnCallback( MSG_BOX_RETURN_YES );
		else
			DoLapTopMessageBox( ubStyle, zString, uiExitScreen, ubFlags, ReturnCallback );
	}

	void ArcMissionEvents( EVENTS &missions )
	{
		if ( ClientOn() )
			missions = gMissionEvents;
	}

	BOOLEAN IntelInfoRequest( INT32 iInfo, INT32 iCost )
	{
		if ( !ClientOn() )
			return FALSE;
		SendInfo( iInfo, iCost );
		return TRUE;
	}

	BOOLEAN IntelMapRequest( INT16 sRegion, BOOLEAN fAdvanced )
	{
		if ( !ClientOn() )
			return FALSE;
		SendMap( sRegion, fAdvanced );
		return TRUE;
	}

	BOOLEAN IntelPhotoRequest( INT16 sFact )
	{
		if ( !ClientOn() )
			return FALSE;
		SendPhoto( sFact );
		return TRUE;
	}

	BOOLEAN IntelHostOffers( int *piOffers )
	{
		if ( !ClientOn() )
			return FALSE;
		memcpy( piOffers, gaiOffers, sizeof(gaiOffers) );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: A.R.C.

	// DropdownSetup's list.
	static BOOLEAN DirectiveOnList( INT32 iDirective )
	{
		const REBELCOMMAND_SETTINGS &s = gRebelCommandSettings;
		UINT8 ubProgress = HighestPlayerProgressPercentage();
		switch ( iDirective )
		{
			case RCD_GATHER_SUPPLIES:	return TRUE;
			case RCD_SUPPORT_MILITIA:	return ubProgress >= s.uSupportMilitiaProgressRequirement;
			case RCD_TRAIN_MILITIA:		return ubProgress >= s.uTrainMilitiaProgressRequirement;
			case RCD_CREATE_PROPAGANDA:	return ubProgress >= s.uCreatePropagandaProgressRequirement;
			case RCD_ELITE_MILITIA:		return ubProgress >= s.uEliteMilitiaProgressRequirement;
			case RCD_HVT_STRIKES:		return ubProgress >= s.uHvtStrikesProgressRequirement && gGameExternalOptions.fEnemyRoles;
			case RCD_SPOTTERS:			return ubProgress >= s.uSpottersProgressRequirement;
			case RCD_RAID_MINES:		return ubProgress >= s.uRaidMinesProgressRequirement;
			case RCD_CREATE_TURNCOATS:	return ubProgress >= s.uCreateTurncoatsProgressRequirement;
			case RCD_DRAFT:				return ubProgress >= s.uDraftProgressRequirement && gGameExternalOptions.fMilitiaVolunteerPool;
		}
		return FALSE;
	}

	static BOOLEAN HostDirective( INT32 iDirective, std::string &sText )
	{
		if ( !IsDirective( iDirective ) || !DirectiveOnList( iDirective ) )
		{
			sText = "That directive is not on the list.";
			return FALSE;
		}
		rebelCommandSaveInfo.iSelectedDirective = iDirective;
		sText = "A.R.C. directive: " + DirectiveName( iDirective ) + ( iDirective == rebelCommandSaveInfo.iActiveDirective ? "." : ", from midnight on." );
		return TRUE;
	}

	static BOOLEAN HostImprove( INT32 iDirective, INT32 iLevel, INT32 iShown, std::string &sText )
	{
		if ( !IsDirective( iDirective ) || !DirectiveOnList( iDirective ) || !rebelCommandSaveInfo.directives[ iDirective ].CanImprove() )
		{
			sText = "That directive cannot be improved.";
			return FALSE;
		}
		DirectiveSaveInfo &directive = rebelCommandSaveInfo.directives[ iDirective ];
		if ( directive.iLevel != iLevel || directive.GetCostToImprove() != iShown )
		{
			sText = DirectiveName( iDirective ) + " was improved already: the next step costs " + Money( directive.GetCostToImprove() ) + ".";
			return FALSE;
		}
		if ( LaptopSaveInfo.iCurrentBalance < iShown )
		{
			sText = "Improving " + DirectiveName( iDirective ) + " costs " + Money( iShown ) + "; the balance is " + Money( LaptopSaveInfo.iCurrentBalance ) + ".";
			return FALSE;
		}
		directive.Improve();
		AddTransactionToPlayersBook( REBEL_COMMAND_SPENDING, 0, GetWorldTotalMin(), -iShown );
		sText = DirectiveName( iDirective ) + " improved (" + Money( iShown ) + ").";
		return TRUE;
	}

	static BOOLEAN HostTeam( INT32 iTown, INT32 iStatus, INT32 iShown, std::string &sText )
	{
		if ( !IsRegion( iTown ) || !gTownLoyalty[ iTown ].fStarted || gTownLoyalty[ iTown ].ubRating == 0 )
		{
			sText = "No admin team can go there now.";
			return FALSE;
		}
		RegionSaveInfo &region = rebelCommandSaveInfo.regions[ iTown ];
		INT32 iCost = TeamCost( iTown );
		if ( region.adminStatus == RAS_ACTIVE || region.adminStatus != iStatus || iCost != iShown )
		{
			sText = region.adminStatus == RAS_ACTIVE ? TownName( iTown ) + " has an admin team already." :
				"The admin team for " + TownName( iTown ) + " costs " + std::to_string( iCost ) + " supplies now.";
			return FALSE;
		}
		if ( rebelCommandSaveInfo.iSupplies < iCost || ( region.adminStatus == RAS_INACTIVE && IsTownUnderCompleteControlByEnemy( (INT8)iTown ) ) )
		{
			sText = rebelCommandSaveInfo.iSupplies < iCost ? "Not enough supplies for an admin team (" + std::to_string( iCost ) + ")." :
				TownName( iTown ) + " is not safe for the admin team.";
			return FALSE;
		}
		DeployOrReactivateAdminTeam( (INT16)iTown );
		sText = "An admin team works in " + TownName( iTown ) + " (" + std::to_string( iCost ) + " supplies).";
		return TRUE;
	}

	static BOOLEAN ActionThere( INT32 iTown, INT32 iIndex, std::string &sText )
	{
		if ( IsRegion( iTown ) && rebelCommandSaveInfo.regions[ iTown ].adminStatus == RAS_ACTIVE && iIndex >= 0 &&
			iIndex < REBEL_COMMAND_MAX_ACTIONS_PER_REGION && rebelCommandSaveInfo.regions[ iTown ].actions[ iIndex ] != RCAA_NONE )
			return TRUE;
		sText = "There is no such action now.";
		return FALSE;
	}

	static BOOLEAN HostAction( INT32 iTown, INT32 iIndex, INT32 iLevel, INT32 iShown, std::string &sText )
	{
		if ( !ActionThere( iTown, iIndex, sText ) )
			return FALSE;
		RegionSaveInfo &region = rebelCommandSaveInfo.regions[ iTown ];
		std::string sWhat = ActionName( region.actions[ iIndex ] ) + " in " + TownName( iTown );
		INT32 iCost = GetAdminActionCostForRegion( (INT16)iTown );
		if ( iIndex == 0 ? region.ubMaxLoyalty >= MAX_LOYALTY_VALUE : region.GetLevel( iIndex ) >= MAX_ACTION_LEVEL )
		{
			sText = sWhat + " is at its highest level.";
			return FALSE;
		}
		if ( region.GetLevel( iIndex ) != iLevel || iCost != iShown || rebelCommandSaveInfo.iSupplies < iCost )
		{
			sText = sWhat + " costs " + std::to_string( iCost ) + " supplies now; there are " + std::to_string( rebelCommandSaveInfo.iSupplies ) + ".";
			return FALSE;
		}
		PurchaseAdminAction( iTown, iIndex );
		sText = sWhat + ": level " + std::to_string( region.GetLevel( iIndex ) ) + " (" + std::to_string( iCost ) + " supplies).";
		return TRUE;
	}

	static BOOLEAN HostActive( INT32 iTown, INT32 iIndex, BOOLEAN fOn, std::string &sText )
	{
		if ( !ActionThere( iTown, iIndex, sText ) )
			return FALSE;
		RegionSaveInfo &region = rebelCommandSaveInfo.regions[ iTown ];
		std::string sWhat = ActionName( region.actions[ iIndex ] ) + " in " + TownName( iTown );
		if ( region.actions[ iIndex ] == RCAA_SUPPLY_LINE || region.GetLevel( iIndex ) == 0 || ( fOn && rebelCommandSaveInfo.iSupplies <= 0 ) )
		{
			sText = sWhat + " cannot be switched now.";
			return FALSE;
		}
		if ( fOn )
			region.SetActive( (UINT8)iIndex );
		else
			region.SetInactive( (UINT8)iIndex );
		sText = sWhat + ( fOn ? " is on." : " is off." );
		return TRUE;
	}

	static BOOLEAN HostChange( INT32 iTown, INT32 iAction, INT32 iOld, std::string &sText )
	{
		if ( !ActionThere( iTown, 5, sText ) )
			return FALSE;
		RegionSaveInfo &region = rebelCommandSaveInfo.regions[ iTown ];
		BOOLEAN fFree = iAction > RCAA_NONE && iAction < RCAA_NUM_ACTIONS && region.actions[5] == iOld;
		for ( INT32 i = 0; i < REBEL_COMMAND_MAX_ACTIONS_PER_REGION; i++ )
			if ( region.actions[i] == iAction )
				fFree = FALSE;
		if ( !fFree )
		{
			sText = "The actions in " + TownName( iTown ) + " changed.";
			return FALSE;
		}
		if ( LaptopSaveInfo.iCurrentBalance < CHANGE_ACTION_COST )
		{
			sText = "Another action costs " + Money( CHANGE_ACTION_COST ) + "; the balance is " + Money( LaptopSaveInfo.iCurrentBalance ) + ".";
			return FALSE;
		}
		// The "yes" of its question (SetupAdminActionBox).
		region.actionLevels[5] = 0;
		region.actions[5] = (RebelCommandAdminActions)iAction;
		AddTransactionToPlayersBook( REBEL_COMMAND_SPENDING, 0, GetWorldTotalMin(), -CHANGE_ACTION_COST );
		sText = TownName( iTown ) + ": " + ActionName( iAction ) + " instead of " + ActionName( iOld ) + " (" + Money( CHANGE_ACTION_COST ) + ").";
		return TRUE;
	}

	static BOOLEAN HostMilitia( INT32 iLevel, std::string &sText )
	{
		const std::vector<INT32> &costs = gRebelCommandSettings.iMilitiaUpgradeCosts;
		INT32 iNow = rebelCommandSaveInfo.iMilitiaStatsLevel;
		if ( iNow >= (INT32)costs.size() || iNow != iLevel )
		{
			sText = iNow >= (INT32)costs.size() ? "The militia is at its highest level." : "The militia was upgraded already.";
			return FALSE;
		}
		if ( LaptopSaveInfo.iCurrentBalance < costs[ iNow ] )
		{
			sText = "The militia upgrade costs " + Money( costs[ iNow ] ) + "; the balance is " + Money( LaptopSaveInfo.iCurrentBalance ) + ".";
			return FALSE;
		}
		// The "yes" of UpgradeMilitiaStats' question.
		rebelCommandSaveInfo.iMilitiaStatsLevel++;
		AddTransactionToPlayersBook( REBEL_COMMAND_SPENDING, 0, GetWorldTotalMin(), -costs[ iNow ] );
		sText = "Militia upgraded to level " + std::to_string( iNow + 1 ) + " (" + Money( costs[ iNow ] ) + ").";
		return TRUE;
	}

	static BOOLEAN HostMission( UINT8 ubPlayer, INT32 iMission, UINT32 uiAgent, UINT32 uiUnique, INT32 iShown, std::string &sText )
	{
		INT8 bSlot = -1;
		for ( INT8 i = 0; i < NUM_ARC_AGENT_SLOTS; i++ )
			if ( IsMission( iMission ) && rebelCommandSaveInfo.availableMissions[i] == iMission )
				bSlot = i;
		if ( bSlot < 0 )
		{
			sText = "That mission is not on offer any more.";
			return FALSE;
		}
		if ( GetMissionCost() != iShown || rebelCommandSaveInfo.iSupplies < iShown )
		{
			sText = "The mission costs " + std::to_string( GetMissionCost() ) + " supplies now; there are " + std::to_string( rebelCommandSaveInfo.iSupplies ) + ".";
			return FALSE;
		}
		// SetupMissionAgentBox's conditions for its start button.
		SOLDIERTYPE *pSoldier = NULL;
		if ( uiAgent == NO_AGENT )
		{
			if ( iMission == RCAM_SEND_SUPPLIES_TO_TOWN || iMission == RCAM_FORGE_TRANSPORT_ORDERS || BattleHere() )
			{
				sText = BattleHere() ? "Not during a battle." : "That mission needs one of our mercs.";
				return FALSE;
			}
		}
		else
		{
			pSoldier = Merc( uiAgent, uiUnique );
			sText = pSoldier == NULL ? "That merc is not on the host's team." : AgentRefusal( pSoldier, ubPlayer );
			if ( !sText.empty() )
				return FALSE;
			std::string sName = WideToUtf8( pSoldier->GetName() );
			UINT8 ubTown = GetTownIdForSector( pSoldier->sSectorX, pSoldier->sSectorY );
			if ( ubTown < FIRST_TOWN || ubTown >= NUM_TOWNS || !gfTownUsesLoyalty[ ubTown ] )
				sText = sName + " must be in a town.";
			else if ( gTownLoyalty[ ubTown ].ubRating < gRebelCommandSettings.iMinLoyaltyForMission && iMission != RCAM_SEND_SUPPLIES_TO_TOWN )
				sText = TownName( ubTown ) + " is not loyal enough.";
			else if ( pSoldier->bAssignment == ASSIGNMENT_POW || pSoldier->bAssignment == ASSIGNMENT_MINIEVENT || pSoldier->bAssignment == ASSIGNMENT_REBELCOMMAND )
				sText = sName + " is away.";
			else if ( pSoldier->ubWhatKindOfMercAmI == MERC_TYPE__AIM_MERC && pSoldier->iEndofContractTime - (INT32)GetWorldTotalMin() < 24 * 60 )
				sText = sName + "'s contract ends too soon.";
			if ( !sText.empty() )
				return FALSE;
		}
		// The agent's place in the page's list (SetupMissionAgentBox: the team without vehicles, a rebel after them).
		INT8 bAgent = 0;
		for ( UINT32 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= (UINT32)gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			if ( pSoldier != NULL && MercPtrs[i] == pSoldier )
				break;
			if ( MercPtrs[i] != NULL && MercPtrs[i]->bActive && !( MercPtrs[i]->flags.uiStatusFlags & SOLDIER_VEHICLE ) )
				bAgent++;
		}
		INT8	bShown = agentIndex[ bSlot ];
		INT32	iBefore = rebelCommandSaveInfo.iSupplies;
		agentIndex[ bSlot ] = bAgent;
		gfRunningOrder = TRUE;
		PrepareMission( bSlot );
		gfRunningOrder = FALSE;
		agentIndex[ bSlot ] = bShown;
		StopTimeCompression();
		sText = ( pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : std::string( "A rebel" ) ) + " prepares the mission " + MissionName( iMission ) + " (" +
			std::to_string( iBefore - rebelCommandSaveInfo.iSupplies ) + " supplies).";
		return TRUE;
	}

	void MercSentAway( SOLDIERTYPE *pSoldier )
	{
		if ( !HostOn() || pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector || !gfWorldLoaded )
			return;
		Log( "host: %s goes away from the loaded sector", WideToUtf8( pSoldier->GetName() ).c_str() );
		RemoveSoldierFromTacticalSector( pSoldier, TRUE );		// as a group that leaves (Strategic Movement.cpp)
		CheckAndHandleUnloadingOfCurrentWorld();
	}

	void MercCameBack( SOLDIERTYPE *pSoldier )
	{
		if ( !HostOn() || !pSoldier->bActive || pSoldier->bInSector || !gfWorldLoaded || pSoldier->flags.fBetweenSectors ||
			pSoldier->sSectorX != gWorldSectorX || pSoldier->sSectorY != gWorldSectorY || pSoldier->bSectorZ != gbWorldSectorZ )
			return;
		Log( "host: %s is back in the loaded sector", WideToUtf8( pSoldier->GetName() ).c_str() );
		pSoldier->flags.uiStatusFlags &= ~SOLDIER_IS_TACTICALLY_VALID;		// not to its old tile, which may be taken
		pSoldier->ubInsertionDirection = DIRECTION_IRRELEVANT;
		pSoldier->ubStrategicInsertionCode = INSERTION_CODE_CENTER;
		UpdateMercInSector( pSoldier, pSoldier->sSectorX, pSoldier->sSectorY, pSoldier->bSectorZ );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: the intel market

	static BOOLEAN HostInfo( INT32 iInfo, INT32 iShown, std::string &sText )
	{
		int		aiOffers[ INTELINFO_MAXNUMBER ];
		CHAR16	sWhat[800];
		int		iCost = 0;
		BuildIntelInfoArray();
		GetIntelInfoOfferings( aiOffers );
		BOOLEAN fOffered = FALSE;
		for ( INT32 i = 0; i < INTELINFO_MAXNUMBER; i++ )
			if ( iInfo >= 0 && aiOffers[i] == iInfo )
				fOffered = TRUE;
		if ( fOffered )
			GetIntelInfoTextAndPrice( iInfo, sWhat, iCost );
		if ( !fOffered || iCost != iShown )
		{
			sText = "That information is not on offer any more.";
			return FALSE;
		}
		if ( GetIntel() < iCost )
		{
			sText = "That information costs " + std::to_string( iCost ) + " intel; there are " + std::to_string( (INT32)GetIntel() ) + ".";
			return FALSE;
		}
		BuyIntelInfo( iInfo );
		AddIntel( (FLOAT)-iCost, TRUE );
		sText = "Information bought for " + std::to_string( iCost ) + " intel: " + WideToUtf8( sWhat );
		return TRUE;
	}

	static BOOLEAN HostMap( INT32 iRegion, BOOLEAN fAdvanced, std::string &sText )
	{
		INT32 iCost = fAdvanced ? 70 : 50;		// IntelBuyButtonCallback
		// The page lists only regions without a scan.
		if ( iRegion < 0 || iRegion >= INTEL_REGIONS || ( LaptopSaveInfo.usMapIntelFlags & ( 1u << iRegion ) ) )
		{
			sText = "There is a scan of that region already.";
			return FALSE;
		}
		if ( GetIntel() < iCost )
		{
			sText = "The scan costs " + std::to_string( iCost ) + " intel; there are " + std::to_string( (INT32)GetIntel() ) + ".";
			return FALSE;
		}
		AddIntel( (FLOAT)-iCost, TRUE );
		LaptopSaveInfo.usMapIntelFlags |= 1u << iRegion;
		if ( fAdvanced )
			LaptopSaveInfo.usMapIntelFlags |= 1u << ( 16 + iRegion );
		sText = std::string( fAdvanced ? "Advanced scan" : "Scan" ) + " of " + WideToUtf8( szIntelWebsiteText[ TEXT_INTEL_MAPREGION_1 + iRegion ] ) +
			" bought (" + std::to_string( iCost ) + " intel).";
		return TRUE;
	}

	static BOOLEAN HostPhoto( INT32 iFact, std::string &sText )
	{
		// The photos to hand in as the page lists them; the host's own page keeps its list.
		std::vector<std::pair<INT16, STR16> > shown;
		shown.swap( gPhotoFactsTakenVector );
		LuaGetPhotoData( PHOTOFACT_TAKEN );
		shown.swap( gPhotoFactsTakenVector );
		std::string sWhat;
		for ( size_t i = 0; i < shown.size(); i++ )
			if ( shown[i].first == iFact )
				sWhat = WideToUtf8( shown[i].second );
		if ( sWhat.empty() )
		{
			sText = "That photo was handed in already.";
			return FALSE;
		}
		LuaSetPhotoState( (INT16)iFact, PHOTOFACT_UPLOADED );		// IntelSellButtonCallback
		AddStrategicEvent( EVENT_INTEL_PHOTOFACT_VERIFY, GetWorldTotalMin() + ( ( 2 + Random( 3 ) ) * 60 ), (UINT32)iFact );
		sText = "Photo handed in: " + sWhat;
		return TRUE;
	}

	BOOLEAN ArcHostRun( UINT8 ubPlayer, UINT8 ubOp, const UINT32 *puiArgs, std::string &sText )
	{
		INT32	iA = (INT32)puiArgs[0], iB = (INT32)puiArgs[1], iC = (INT32)puiArgs[2], iD = (INT32)puiArgs[3];
		BOOLEAN	fDone = FALSE;
		if ( ubOp < WEB_ARC_DIRECTIVE || ubOp > WEB_INTEL_PHOTO )
		{
			sText = "Unknown order.";
			return FALSE;
		}
		if ( ubOp >= WEB_INTEL_INFO ? !gGameExternalOptions.fIntelResource : !IsWebsiteAvailable() )
		{
			sText = "That site is not in this game now.";
			return FALSE;
		}
		switch ( ubOp )
		{
			case WEB_ARC_DIRECTIVE:	fDone = HostDirective( iA, sText ); break;
			case WEB_ARC_IMPROVE:	fDone = HostImprove( iA, iB, iC, sText ); break;
			case WEB_ARC_TEAM:		fDone = HostTeam( iA, iB, iC, sText ); break;
			case WEB_ARC_ACTION:	fDone = HostAction( iA, iB, iC, iD, sText ); break;
			case WEB_ARC_ACTIVE:	fDone = HostActive( iA, iB, iC != 0, sText ); break;
			case WEB_ARC_CHANGE:	fDone = HostChange( iA, iB, iC, sText ); break;
			case WEB_ARC_MILITIA:	fDone = HostMilitia( iA, sText ); break;
			case WEB_ARC_MISSION:	fDone = HostMission( ubPlayer, iA, puiArgs[1], puiArgs[2], iD, sText ); break;
			case WEB_INTEL_INFO:	fDone = HostInfo( iA, iB, sText ); break;
			case WEB_INTEL_MAP:		fDone = HostMap( iA, iB != 0, sText ); break;
			case WEB_INTEL_PHOTO:	fDone = HostPhoto( iA, sText ); break;
		}
		// The host's own page may be open: a refused order may have worked the offers out again too.
		IntelmarketStateChanged();
		RebelCommand::StateChanged();
		fMapPanelDirty = TRUE;
		return fDone;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The state (strategic kinds arc and intel)

	template<typename T> static void Put( std::vector<UINT8> &bytes, const T &value )
	{
		const UINT8 *p = (const UINT8 *)&value;
		bytes.insert( bytes.end(), p, p + sizeof(T) );
	}

	template<typename T> static BOOLEAN Get( const UINT8 *&p, UINT32 &uiLeft, T &value )
	{
		if ( uiLeft < sizeof(T) )
			return FALSE;
		memcpy( &value, p, sizeof(T) );
		p += sizeof(T);
		uiLeft -= sizeof(T);
		return TRUE;
	}

	static EVENTS MissionEvents()
	{
		return IsClient() ? gMissionEvents : GetAllStrategicEventsOfType( EVENT_REBELCOMMAND );
	}

	void ArcStateRead( std::vector<UINT8> &bytes )
	{
		bytes.clear();
		Put( bytes, rebelCommandSaveInfo );
		EVENTS events = MissionEvents();
		for ( size_t i = 0; i < events.size(); i++ )
		{
			Put( bytes, events[i].first );
			Put( bytes, events[i].second );
		}
	}

	void ArcStateWrite( const UINT8 *pBytes, UINT32 uiLength )
	{
		if ( uiLength < sizeof(rebelCommandSaveInfo) || ( uiLength - sizeof(rebelCommandSaveInfo) ) % ( 2 * sizeof(UINT32) ) != 0 )
		{
			Log( "client: A.R.C. state from the host does not fit (%u bytes)", uiLength );
			return;
		}
		Get( pBytes, uiLength, rebelCommandSaveInfo );
		gMissionEvents.clear();
		missionMap.clear();
		UINT32 uiTime = 0, uiParam = 0;
		while ( Get( pBytes, uiLength, uiTime ) && Get( pBytes, uiLength, uiParam ) )
		{
			gMissionEvents.push_back( std::make_pair( uiTime, uiParam ) );
			UINT32 uiMission = ( uiParam & MISSION_SECOND_EVENT ) ? uiParam & 0xFF : ( uiParam >> 8 ) & 0xFF;
			missionMap.insert( std::make_pair( (RebelCommandAgentMissions)uiMission, uiParam ) );
		}
		RebelCommand::StateChanged();
	}

	// What a page opened now would offer, without touching the host's open page (it reads intelarray).
	static void Offers( int *piOffers )
	{
		if ( IsClient() )
		{
			memcpy( piOffers, gaiOffers, sizeof(gaiOffers) );
			return;
		}
		for ( INT32 i = 0; i < INTELINFO_MAXNUMBER; i++ )
			piOffers[i] = -2;
		if ( !gGameExternalOptions.fIntelResource )
			return;
		int aiSaved[ INTEL_ARRAY_SIZE ];
		memcpy( aiSaved, intelarray, sizeof(aiSaved) );
		BuildIntelInfoArray();
		GetIntelInfoOfferings( piOffers );
		memcpy( intelarray, aiSaved, sizeof(aiSaved) );
	}

	void IntelStateRead( std::vector<UINT8> &bytes )
	{
		int aiOffers[ INTELINFO_MAXNUMBER ];
		Offers( aiOffers );
		bytes.clear();
		Put( bytes, LaptopSaveInfo.usMapIntelFlags );
		Put( bytes, LaptopSaveInfo.sIntelInfoForThisHour );
		Put( bytes, aiOffers );
		UINT16 usHelis = (UINT16)gEnemyHeliVector.size();
		Put( bytes, usHelis );
		for ( UINT16 i = 0; i < usHelis; i++ )
			Put( bytes, gEnemyHeliVector[i] );
		// The generals' flags stand at StrategicMap[ SECTOR() ] (Overhead.cpp), entries the sector kind has only in part.
		for ( UINT16 i = 0; i < MAP_WORLD_X * MAP_WORLD_Y; i++ )
		{
			if ( StrategicMap[i].usFlags & VIP_FLAGS )
			{
				UINT32 uiFlags = StrategicMap[i].usFlags & VIP_FLAGS;
				Put( bytes, i );
				Put( bytes, uiFlags );
			}
		}
	}

	void IntelStateWrite( const UINT8 *pBytes, UINT32 uiLength )
	{
		UINT32	uiMap = 0;
		INT16	asHour[ INTELINFO_MAXNUMBER ];
		int		aiOffers[ INTELINFO_MAXNUMBER ];
		UINT16	usHelis = 0;
		if ( !Get( pBytes, uiLength, uiMap ) || !Get( pBytes, uiLength, asHour ) || !Get( pBytes, uiLength, aiOffers ) ||
			!Get( pBytes, uiLength, usHelis ) || uiLength < usHelis * sizeof(ENEMY_HELI) )
		{
			Log( "client: intel state from the host does not fit" );
			return;
		}
		LaptopSaveInfo.usMapIntelFlags = uiMap;
		memcpy( LaptopSaveInfo.sIntelInfoForThisHour, asHour, sizeof(asHour) );
		memcpy( gaiOffers, aiOffers, sizeof(gaiOffers) );
		gEnemyHeliVector.resize( usHelis );
		for ( UINT16 i = 0; i < usHelis; i++ )
			Get( pBytes, uiLength, gEnemyHeliVector[i] );
		for ( UINT32 i = 0; i < MAP_WORLD_X * MAP_WORLD_Y; i++ )
			StrategicMap[i].usFlags &= ~VIP_FLAGS;
		UINT16	usEntry = 0;
		UINT32	uiFlags = 0;
		while ( Get( pBytes, uiLength, usEntry ) && Get( pBytes, uiLength, uiFlags ) )
			if ( usEntry < MAP_WORLD_X * MAP_WORLD_Y )
				StrategicMap[ usEntry ].usFlags |= uiFlags & VIP_FLAGS;
		IntelmarketStateChanged();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat aids

	static void LogArc()
	{
		const SaveInfo &s = rebelCommandSaveInfo;
		std::string sLevels, sTowns, sEvents;
		for ( INT32 i = 0; i < RCD_NUM_DIRECTIVES; i++ )
			sLevels += std::to_string( s.directives[i].iLevel );
		for ( INT32 i = FIRST_TOWN + 1; i < NUM_TOWNS; i++ )
		{
			if ( s.regions[i].adminStatus == RAS_NONE )
				continue;
			sTowns += " " + std::to_string( i ) + ":" + std::to_string( (INT32)s.regions[i].adminStatus ) + "/" + std::to_string( s.regions[i].ubMaxLoyalty );
			for ( INT32 a = 0; a < REBEL_COMMAND_MAX_ACTIONS_PER_REGION; a++ )
				sTowns += "," + std::to_string( (INT32)s.regions[i].actions[a] ) + "=" + std::to_string( s.regions[i].actionLevels[a] );
		}
		EVENTS events = MissionEvents();
		for ( size_t i = 0; i < events.size(); i++ )
		{
			char zEvent[48];
			_snprintf( zEvent, sizeof(zEvent), " %u:%08x", events[i].first, events[i].second );
			zEvent[ sizeof(zEvent) - 1 ] = '\0';
			sEvents += zEvent;
		}
		Log( "%s: arc: on %d, supplies %d, directive %d now %d, levels %s, militia %d, on offer %d %d, cost %d, running %u, train anywhere %d, towns%s, events%s", Side(),
			gGameExternalOptions.fRebelCommandEnabled, s.iSupplies, s.iSelectedDirective, s.iActiveDirective, sLevels.c_str(), s.iMilitiaStatsLevel,
			s.availableMissions[0], s.availableMissions[1], GetMissionCost(), (UINT32)missionMap.size(), CanTrainMilitiaAnywhere(), sTowns.c_str(), sEvents.c_str() );
		ShowStatus( "/arc: see coop.log." );
	}

	static void LogIntel()
	{
		int aiOffers[ INTELINFO_MAXNUMBER ];
		Offers( aiOffers );
		std::string sVips, sPhotos;
		for ( UINT32 i = 0; i < MAP_WORLD_X * MAP_WORLD_Y; i++ )
			if ( StrategicMap[i].usFlags & ENEMY_VIP_PRESENT )
				sVips += " " + std::to_string( i ) + ( ( StrategicMap[i].usFlags & ENEMY_VIP_PRESENT_KNOWN ) ? "+" : "-" );
		for ( INT32 i = 60; i < 120 && i < MODDER_LUA_DATA_MAX; i++ )		// Overhead.lua's PHOTO_FLAGS_...
			if ( gubModderLuaData[i] )
				sPhotos += " " + std::to_string( i ) + "=" + std::to_string( gubModderLuaData[i] );
		Log( "%s: intel: on %d, %d points, scans %08x, offers %d %d, helis %u known %u, generals%s, photos%s", Side(), gGameExternalOptions.fIntelResource,
			(INT32)GetIntel(), LaptopSaveInfo.usMapIntelFlags, aiOffers[0], aiOffers[1], (UINT32)gEnemyHeliVector.size(),
			(UINT32)GetEnemyHeliSectors( TRUE ).size(), sVips.c_str(), sPhotos.c_str() );
		ShowStatus( "/intel: see coop.log." );
	}

	static void AidOn()
	{
		gGameExternalOptions.fRebelCommandEnabled = TRUE;
		if ( IsHost() )
		{
			RebelCommand::Init();
			gubQuest[ QUEST_FOOD_ROUTE ] = QUESTDONE;
			rebelCommandSaveInfo.iSupplies = 5000;
			gStrategicStatus.ubHighestProgress = 60;		// every directive on the list
			SetBookMark( REBELCOMMAND_BOOKMARK );
			SetBookMark( INTELMARKET_BOOKMARK );
		}
		Log( "%s: /arc on: A.R.C. is on here (test aid)", Side() );
	}

	static void AidEvents( BOOLEAN fReady )
	{
		EVENTS events = GetAllStrategicEventsOfType( EVENT_REBELCOMMAND );
		DeleteAllStrategicEventsOfType( EVENT_REBELCOMMAND );
		for ( size_t i = 0; i < events.size(); i++ )
		{
			UINT32	uiParam = events[i].second, uiMinute = events[i].first / 60;
			BOOLEAN	fSecond = ( uiParam & MISSION_SECOND_EVENT ) != 0;
			if ( fReady != fSecond )
				uiMinute = GetWorldTotalMin() + 1;
			if ( fReady && !fSecond && ( uiParam & 0xFF ) == 0 )
				uiParam |= 48;		// hours: a success
			AddStrategicEvent( EVENT_REBELCOMMAND, uiMinute, uiParam );
		}
		Log( "host: /arc %s: %u mission event(s)", fReady ? "ready" : "end", (UINT32)events.size() );
	}

	static void AidOffers()
	{
		gStrategicStatus.usVIPsTotal = gStrategicStatus.usVIPsLeft = 1;
		StrategicMap[ SECTOR( 1, 15 ) ].usFlags |= ENEMY_VIP_PRESENT;		// an entry the sector kind does not have (x 0)
		if ( gEnemyHeliVector.empty() )
		{
			ENEMY_HELI heli;
			memset( &heli, 0, sizeof(heli) );
			heli.hp = 100;
			heli.sector_current = heli.sector_home = (UINT8)SECTOR( 13, 14 );
			gEnemyHeliVector.push_back( heli );
		}
		LaptopSaveInfo.sIntelInfoForThisHour[0] = 0;									// BuildIntelInfoArray: the generals,
		LaptopSaveInfo.sIntelInfoForThisHour[1] = gStrategicStatus.usVIPsTotal;			// then the helicopters
		AddIntel( 500, FALSE );
		SetBookMark( INTELMARKET_BOOKMARK );
		IntelmarketStateChanged();
		Log( "host: /intel offers: done" );
	}

	static BOOLEAN ArcAid( const std::string &sText )
	{
		int		iA = 0, iB = 0;
		char	zWhat[16] = "", zMerc[64] = "";
		if ( sText == "/arc" )
			return LogArc(), TRUE;
		sscanf( sText.c_str(), "/arc %15s %d %d", zWhat, &iA, &iB );
		std::string sWhat = zWhat;
		if ( sWhat == "on" )
			return AidOn(), TRUE;
		if ( sWhat == "town" || sWhat == "missions" || sWhat == "ready" || sWhat == "end" )
		{
			if ( !IsHost() )
				return ShowStatus( "/arc %s: host only.", zWhat ), TRUE;
			if ( sWhat == "town" && ( iA == OMERTA || IsRegion( iA ) ) )
			{
				gTownLoyalty[ iA ].fStarted = TRUE;
				gTownLoyalty[ iA ].ubRating = 60;
				Log( "host: /arc town: %s is loyal", TownName( iA ).c_str() );
			}
			else if ( sWhat == "missions" )
			{
				rebelCommandSaveInfo.availableMissions[0] = (INT8)iA;
				rebelCommandSaveInfo.availableMissions[1] = (INT8)iB;
				Log( "host: /arc missions: %d %d on offer", iA, iB );
			}
			else if ( sWhat != "town" )
				AidEvents( sWhat == "ready" );
			RebelCommand::StateChanged();
			return TRUE;
		}
		if ( !( HostOn() || ClientOn() ) )
			return ShowStatus( "Co-op is not running." ), TRUE;
		if ( sWhat == "militia" )
			SendMilitia();
		else if ( sWhat == "directive" && IsDirective( iA ) )
			SendDirective( iA );
		else if ( sWhat == "improve" && IsDirective( iA ) )
			SendImprove( iA, rebelCommandSaveInfo.directives[ iA ].CanImprove() ? rebelCommandSaveInfo.directives[ iA ].GetCostToImprove() : 0 );
		else if ( sWhat == "team" && IsRegion( iA ) )
			SendTeam( iA );
		else if ( sWhat == "action" && IsRegion( iA ) )
			SendAction( iA, iB, GetAdminActionCostForRegion( (INT16)iA ) );
		else if ( sWhat == "active" && IsRegion( iA ) && iB >= 0 && iB < REBEL_COMMAND_MAX_ACTIONS_PER_REGION )
			SendActive( iA, iB, !rebelCommandSaveInfo.regions[ iA ].IsActive( (UINT8)iB ) );
		else if ( sWhat == "change" && IsRegion( iA ) && iB >= 0 && iB < RCAA_NUM_ACTIONS )
			SendChange( iA, iB );
		else if ( sWhat == "mission" && IsMission( iA ) && sscanf( sText.c_str(), "/arc mission %d %63s", &iA, zMerc ) == 2 )
		{
			SOLDIERTYPE *pSoldier = NULL;
			for ( UINT32 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= (UINT32)gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
				if ( MercPtrs[i] != NULL && MercPtrs[i]->bActive && _stricmp( WideToUtf8( MercPtrs[i]->GetName() ).c_str(), zMerc ) == 0 )
					pSoldier = MercPtrs[i];
			if ( pSoldier == NULL && strcmp( zMerc, "rebel" ) != 0 )
				return ShowStatus( "/arc mission: no merc called '%s'.", zMerc ), TRUE;
			SendMission( iA, pSoldier );
		}
		else
			ShowStatus( "Usage: /arc [directive|improve|team|action|active|change|militia|mission|on|town|missions|ready|end] ..." );
		return TRUE;
	}

	static BOOLEAN IntelAid( const std::string &sText )
	{
		int		iA = 0, iB = 0;
		char	zWhat[16] = "";
		if ( sText == "/intel" )
			return LogIntel(), TRUE;
		sscanf( sText.c_str(), "/intel %15s %d %d", zWhat, &iA, &iB );
		std::string sWhat = zWhat;
		if ( sWhat == "offers" || sWhat == "taken" )
		{
			if ( !IsHost() )
				return ShowStatus( "/intel %s: host only.", zWhat ), TRUE;
			if ( sWhat == "offers" )
				return AidOffers(), TRUE;
			LuaSetPhotoState( (INT16)iA, PHOTOFACT_TAKEN );
			IntelmarketStateChanged();
			Log( "host: /intel taken: photo %d", iA );
			return TRUE;
		}
		if ( !( HostOn() || ClientOn() ) )
			return ShowStatus( "Co-op is not running." ), TRUE;
		if ( sWhat == "buy" && iA >= 0 && iA < INTELINFO_MAXNUMBER )
		{
			int		aiOffers[ INTELINFO_MAXNUMBER ], iCost = 0;
			CHAR16	sInfo[800];
			Offers( aiOffers );
			GetIntelInfoTextAndPrice( aiOffers[ iA ], sInfo, iCost );
			SendInfo( aiOffers[ iA ], iCost );
		}
		else if ( sWhat == "map" )
			SendMap( iA, iB != 0 );
		else if ( sWhat == "photo" )
			SendPhoto( iA );
		else
			ShowStatus( "Usage: /intel [buy <0|1>|map <0-15> <0|1>|photo <fact>|offers|taken <fact>]" );
		return TRUE;
	}

	BOOLEAN ArcChatCommand( const std::string &sText )
	{
		if ( sText == "/arc" || sText.compare( 0, 5, "/arc " ) == 0 )
			return ArcAid( sText );
		if ( sText == "/intel" || sText.compare( 0, 7, "/intel " ) == 0 )
			return IntelAid( sText );
		return FALSE;
	}
}
