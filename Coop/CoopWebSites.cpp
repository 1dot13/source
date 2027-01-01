#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "types.h"
#include "Campaign Types.h"
#include "CampaignStats.h"
#include "DynamicDialogue.h"
#include "finances.h"
#include "Game Clock.h"
#include "GameSettings.h"
#include "laptop.h"
#include "LaptopSave.h"
#include "Militia Control.h"
#include "MilitiaIndividual.h"
#include "Overhead.h"
#include "PMC.h"
#include "Quests.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Strategic Town Loyalty.h"
#include "Text.h"
#include "Town Militia.h"

// The laptop, part 3: the pages of 1.13's optional systems. As in CoopSites.cpp the pages run locally over mirrored
// state (strategic kinds campaign, opinion, luafacts, pmc, militia and quests, CoopStratGroups.cpp); what a page would
// change goes to the host as CMD_WEBSITE (0xFFFF, op, three numbers) and the host checks it again with its own state.
//   - WHO: subscribe or end it (WEB_WHO: on). The two facts are in the quests kind.
//   - PMC: hire (WEB_PMC: regulars, veterans, sector, the price shown). First order wins; a later one the PMC has not
//     enough people for is refused. As in single player the balance may go below zero.
//   - Factories: a production line on or off (WEB_FACTORY: sector, facility type, line, on), sent when the page is left
//     (where it writes its changes). A line that is in that state already keeps its progress.
//   - Militia roster: a militia dismissed (WEB_MILITIA_FIRE: its id). Not from the loaded sector while a fight goes on there.
//   - Campaign history and merc comparison only show; nothing to order.
// The intel market and A.R.C. use the same order: CoopArc.cpp.
// Chat aids: "/web" logs this side's state; "/webopts" switches the optional systems on here (test: on each side);
//   "/who on|off", "/pmc <regulars> <veterans> <sector 0-255>", "/factory <sector> <type> <line> on|off",
//   "/militiafire <id>" send the page's order; "/webgive" (host) makes an incident, a militia record, an opinion and a
//   script fact; "/webown <sector 0-255>" (host) makes a sector ours, without enemies, its town loyal.

// Engine without a header.
void	PMCHireWith( UINT8 ubRegulars, UINT8 ubVeterans, UINT8 ubSector );		// Laptop/PMC.cpp
void	PMCPageRefresh( BOOLEAN fOrderDone );
UINT16	GetMilitiaCostPMC( UINT8 aSoldierClass );
INT32	GetFactoryLeftoverProgress( INT16 sSectorX, INT16 sSectorY, INT8 bSectorZ, UINT16 usFacilityType, UINT16 usProductionNumber );
void	SetFacilityProductionState( INT16 sSectorX, INT16 sSectorY, INT8 bSectorZ, UINT16 usFacilityType, UINT16 usProductionNumber, BOOLEAN aOn );
void	AddOpinionEvent( UINT16 usProfileA, UINT16 usProfileB, UINT8 usEvent, BOOLEAN fStartDialogue );
extern UINT32	guiCurrentScreen;
extern INT32	gubModderLuaData[ MODDER_LUA_DATA_MAX ];
extern BOOLEAN	gfMilitiaWebsiteMainRedraw;			// Laptop/MilitiaWebsite.cpp
extern BOOLEAN	gfMilitiaWebsiteRedoFilters;
extern BOOLEAN	gfMilitiaDetailsOpen;

#define TEST_LUA_FACT	( MODDER_LUA_DATA_MAX - 1 )

namespace coop
{
	enum
	{
		WEB_WHO = 0,
		WEB_PMC,
		WEB_FACTORY,
		WEB_MILITIA_FIRE,
	};

	static std::string SectorText( UINT8 ubSector )
	{
		return StrategicSectorText( SECTORX( ubSector ), SECTORY( ubSector ), 0 );
	}

	static INT32 PmcPrice( UINT32 uiRegulars, UINT32 uiVeterans )
	{
		return (INT32)( uiRegulars * GetMilitiaCostPMC( REGULAR_MILITIA ) + uiVeterans * GetMilitiaCostPMC( ELITE_MILITIA ) );
	}

	void WebSiteSend( UINT8 ubOp, UINT32 uiA, UINT32 uiB, UINT32 uiC, UINT32 uiD, const std::string &sWhat )
	{
		CoopWriter msg( COOP_MSG_CMD_WEBSITE, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U8( ubOp );
		msg.U32( uiA );
		msg.U32( uiB );
		msg.U32( uiC );
		msg.U32( uiD );
		MapCmdsSubmit( msg, COOP_MSG_CMD_WEBSITE, sWhat );
	}

	static BOOLEAN ClientOn()
	{
		return IsClient() && SessionIsConnected();
	}

	static void SendWho( BOOLEAN fOn )
	{
		WebSiteSend( WEB_WHO, fOn ? 1 : 0, 0, 0, 0, fOn ? "subscribe to the WHO" : "end the WHO subscription" );
	}

	static void SendPmc( UINT32 uiRegulars, UINT32 uiVeterans, UINT8 ubSector )
	{
		INT32 iPrice = PmcPrice( uiRegulars, uiVeterans );
		WebSiteSend( WEB_PMC, uiRegulars, uiVeterans, ubSector, (UINT32)iPrice, "PMC: " + std::to_string( uiRegulars ) + " regulars, " +
			std::to_string( uiVeterans ) + " veterans to " + SectorText( ubSector ) + ", price shown $" + std::to_string( iPrice ) );
	}

	static void SendFactory( UINT32 uiSector, UINT32 uiFacility, UINT32 uiLine, BOOLEAN fOn )
	{
		WebSiteSend( WEB_FACTORY, uiSector, uiFacility, uiLine, fOn ? 1 : 0, "factory " + std::to_string( uiFacility ) + " in " +
			SectorText( (UINT8)uiSector ) + ", line " + std::to_string( uiLine ) + ( fOn ? " on" : " off" ) );
	}

	static void SendMilitiaFire( UINT32 uiMilitia )
	{
		WebSiteSend( WEB_MILITIA_FIRE, uiMilitia, 0, 0, 0, "dismiss militia " + std::to_string( uiMilitia ) );
	}

	BOOLEAN WHOSubscribeRequest( BOOLEAN fSubscribe )
	{
		if ( !ClientOn() )
			return FALSE;
		SendWho( fSubscribe );
		return TRUE;
	}

	BOOLEAN PMCHireRequest( UINT8 ubRegulars, UINT8 ubVeterans, UINT8 ubSector )
	{
		if ( !ClientOn() )
			return FALSE;
		SendPmc( ubRegulars, ubVeterans, ubSector );
		ShowStatus( "Co-op: the PMC order went to the host ($%d).", PmcPrice( ubRegulars, ubVeterans ) );
		return TRUE;
	}

	BOOLEAN FactoryRequest( UINT32 uiSector, UINT32 uiFacility, UINT32 uiLine, BOOLEAN fOn )
	{
		if ( !ClientOn() )
			return FALSE;
		SendFactory( uiSector, uiFacility, uiLine, fOn );
		return TRUE;
	}

	BOOLEAN MilitiaFireRequest( UINT32 uiMilitia )
	{
		if ( !ClientOn() )
			return FALSE;
		SendMilitiaFire( uiMilitia );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	static BOOLEAN HostWho( BOOLEAN fOn, std::string &sText )
	{
		if ( !gGameExternalOptions.fDisease || !gGameExternalOptions.fDiseaseStrategic )
		{
			sText = "The WHO's site is not in this game.";
			return FALSE;
		}
		if ( ( gubFact[ FACT_DISEASE_WHODATA_SUBSCRIBED ] != 0 ) == ( fOn != 0 ) )
		{
			sText = fOn ? "The WHO's data is subscribed already." : "The WHO subscription has ended already.";
			return FALSE;
		}
		// SelectLinkRegionCallBack_WHO_Contract: today's data is paid at once, unless it was paid before.
		gubFact[ FACT_DISEASE_WHODATA_SUBSCRIBED ] = fOn ? TRUE : FALSE;
		INT32 iPaid = 0;
		if ( fOn && !gubFact[ FACT_DISEASE_WHODATA_ACCESS ] )
		{
			gubFact[ FACT_DISEASE_WHODATA_ACCESS ] = TRUE;
			iPaid = (INT32)gGameExternalOptions.sDiseaseWHOSubscriptionCost;
			AddTransactionToPlayersBook( WHO_SUBSCRIPTION, 0, GetWorldTotalMin(), -iPaid );
		}
		sText = fOn ? "WHO data subscribed ($" + std::to_string( iPaid ) + ")." : "WHO subscription ended.";
		return TRUE;
	}

	// EnterPMCContract's list of arrival sectors.
	static BOOLEAN PmcSector( UINT8 ubSector )
	{
		if ( !SectorOursAndPeaceful( SECTORX( ubSector ), SECTORY( ubSector ), 0 ) )
			return FALSE;
		for ( UINT16 i = 0; i < NUM_FACILITY_TYPES; i++ )
		{
			if ( gFacilityLocations[ ubSector ][ i ].fFacilityHere && ( gFacilityTypes[ i ].usFacilityFlags & FACILITYTYPE_PMCENTRYPOINT ) )
				return TRUE;
		}
		return FALSE;
	}

	static BOOLEAN HostPmc( UINT32 uiRegulars, UINT32 uiVeterans, UINT32 uiSector, INT32 iShown, std::string &sText )
	{
		if ( !gGameExternalOptions.fPMC )
		{
			sText = "The PMC's site is not in this game.";
			return FALSE;
		}
		if ( uiRegulars + uiVeterans == 0 || uiRegulars > gPMCData.usRegularsAvailable || uiVeterans > gPMCData.usVeteransAvailable )
		{
			sText = "The PMC has " + std::to_string( gPMCData.usRegularsAvailable ) + " regulars and " +
				std::to_string( gPMCData.usVeteransAvailable ) + " veterans now.";
			return FALSE;
		}
		if ( uiSector > 255 || !PmcSector( (UINT8)uiSector ) )
		{
			sText = "The PMC's people cannot arrive there now.";
			return FALSE;
		}
		INT32 iPrice = PmcPrice( uiRegulars, uiVeterans );
		if ( iPrice != iShown )
		{
			sText = "The PMC asks $" + std::to_string( iPrice ) + " now, not the $" + std::to_string( iShown ) + " shown.";
			return FALSE;
		}
		PMCHireWith( (UINT8)uiRegulars, (UINT8)uiVeterans, (UINT8)uiSector );
		PMCPageRefresh( FALSE );		// the host's own page may be open with more people chosen than are left
		StopTimeCompression();
		sText = std::to_string( uiRegulars ) + " regulars and " + std::to_string( uiVeterans ) + " veterans hired from the PMC ($" +
			std::to_string( iPrice ) + "); they arrive in " + SectorText( (UINT8)uiSector ) + " in about a day.";
		return TRUE;
	}

	static BOOLEAN HostFactory( UINT32 uiSector, UINT32 uiFacility, UINT32 uiLine, BOOLEAN fOn, std::string &sText )
	{
		// FilterProductionData's list and its can_turnon.
		if ( !gGameExternalOptions.fFactories || uiSector > 255 || uiFacility >= NUM_FACILITY_TYPES ||
			!gFacilityLocations[ uiSector ][ uiFacility ].fFacilityHere || uiLine >= gFacilityTypes[ uiFacility ].ProductionData.size() ||
			StrategicMap[ SECTOR_INFO_TO_STRATEGIC_INDEX( uiSector ) ].fEnemyControlled )
		{
			sText = "That factory is not ours.";
			return FALSE;
		}
		INT16	sX = SECTORX( uiSector ), sY = SECTORY( uiSector );
		UINT8	ubTown = GetTownIdForSector( sX, sY );
		INT32	iProgress = GetFactoryLeftoverProgress( sX, sY, 0, (UINT16)uiFacility, (UINT16)uiLine );
		if ( iProgress < -10 || ( ubTown != BLANK_SECTOR &&
			gTownLoyalty[ ubTown ].ubRating < gFacilityTypes[ uiFacility ].ProductionData[ uiLine ].usOptional_LoyaltyRequired ) )
		{
			sText = "That production line cannot be used now.";
			return FALSE;
		}
		std::string sLine = "Production line " + std::to_string( uiLine + 1 ) + " in " + SectorText( (UINT8)uiSector );
		if ( ( iProgress > -1 ) != ( fOn != 0 ) )
			SetFacilityProductionState( sX, sY, 0, (UINT16)uiFacility, (UINT16)uiLine, fOn );
		sText = sLine + ( fOn ? " is on." : " is off." );
		return TRUE;
	}

	static BOOLEAN HostMilitiaFire( UINT32 uiMilitia, std::string &sText )
	{
		MILITIA militia;
		if ( !GetMilitia( uiMilitia, &militia ) || ( militia.flagmask & ( MILITIAFLAG_DEAD | MILITIAFLAG_FIRED | MILITIAFLAG_DESERTION ) ) )
		{
			sText = "That militia does not serve any more.";
			return FALSE;
		}
		INT16 sX = SECTORX( militia.sector ), sY = SECTORY( militia.sector );
		if ( ( gTacticalStatus.uiFlags & INCOMBAT ) && sX == gWorldSectorX && sY == gWorldSectorY && gbWorldSectorZ == 0 )
		{
			sText = "No dismissals while there is a fight in that sector.";
			return FALSE;
		}
		// MilitiaPersonalDataTableFireConfirmationCallback.
		militia.Fire();
		UpdateMilitia( militia );
		StrategicRemoveMilitiaFromSector( sX, sY, militia.militiarank, 1 );
		ResetMilitia();
		WebSitesMilitiaRedraw();
		sText = "Militia " + WideToUtf8( militia.GetName() ) + " in " + SectorText( militia.sector ) + " dismissed.";
		return TRUE;
	}

	BOOLEAN WebSitesHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		msg.U16();
		UINT8	ubOp = msg.U8();
		UINT32	uiA = msg.U32(), uiB = msg.U32(), uiC = msg.U32(), uiD = msg.U32();
		BOOLEAN	fDone = FALSE;
		if ( !msg.OK() )
		{
			sText = "The host could not read the order.";
			return FALSE;
		}
		switch ( ubOp )
		{
			case WEB_WHO:			fDone = HostWho( uiA != 0, sText ); break;
			case WEB_PMC:			fDone = HostPmc( uiA, uiB, uiC, (INT32)uiD, sText ); break;
			case WEB_FACTORY:		fDone = HostFactory( uiA, uiB, uiC, uiD != 0, sText ); break;
			case WEB_MILITIA_FIRE:	fDone = HostMilitiaFire( uiA, sText ); break;
			default:
			{
				const UINT32 auiArgs[4] = { uiA, uiB, uiC, uiD };
				fDone = ArcHostRun( ubPlayer, ubOp, auiArgs, sText );
				break;
			}
		}
		if ( !fDone )
			return FALSE;
		// The clients get the new state before the answer; the other players are told what was done.
		StratGroupsFlush( "a web site order's answer" );
		WebSitesPageRedraw( LAPTOP_MODE_WHO_CONTRACT, LAPTOP_MODE_WHO_CONTRACT );
		std::string sLine = PlayerName( ubPlayer ) + ": " + sText;
		std::vector<UINT8> players = ClientPlayerIDs();
		players.push_back( LocalPlayerID() );
		for ( size_t i = 0; i < players.size(); i++ )
		{
			if ( players[i] != ubPlayer )
				SendAlert( players[i], sLine );
		}
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Pages

	void WebSitesClientResult( BOOLEAN fDone )
	{
		if ( fDone && guiCurrentLaptopMode == LAPTOP_MODE_PMC_CONTRACT_MILITIA )
			PMCPageRefresh( TRUE );
	}

	void WebSitesPageRedraw( UINT32 uiFirstMode, UINT32 uiLastMode )
	{
		if ( guiCurrentScreen == LAPTOP_SCREEN && guiCurrentLaptopMode >= uiFirstMode && guiCurrentLaptopMode <= uiLastMode )
			fPausedReDrawScreenFlag = TRUE;
	}

	void WebSitesMilitiaRedraw()
	{
		if ( guiCurrentScreen != LAPTOP_SCREEN || guiCurrentLaptopMode != LAPTOP_MODE_MILITIAROSTER_MAIN )
			return;
		gfMilitiaWebsiteMainRedraw = TRUE;
		if ( !gfMilitiaDetailsOpen )		// the filters rebuild the list's mouse regions, off while a record is open
			gfMilitiaWebsiteRedoFilters = TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat aids

	static void LogState()
	{
		const char *pSide = IsHost() ? "host" : "client";
		INT32 iOpinions = 0;
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->ubProfile >= NUM_PROFILES )
				continue;
			for ( UINT32 p = 0; p < NUM_PROFILES; p++ )
				for ( UINT32 m = 0; m < OPINION_FLAGMASKS_NUMBER; m++ )
					if ( gMercProfiles[ pSoldier->ubProfile ].usDynamicOpinionFlagmask[p][m] )
						iOpinions++;
		}
		UINT32 uiFired = 0;
		for ( size_t i = 0; i < gIndividualMilitiaVector.size(); i++ )
			if ( gIndividualMilitiaVector[i].flagmask & MILITIAFLAG_FIRED )
				uiFired++;
		UINT32 uiShots = 0, uiKills = 0;
		for ( UINT32 i = 0; i < CAMPAIGNHISTORY_SD_MAX; i++ )
		{
			uiShots += gCampaignStats.usShots[i];
			uiKills += gCampaignStats.usKills[i];
		}
		Log( "%s: web: incidents %u of %u, shots %u, kills %u, earned %d, opinions %d, militia %u (%u fired), pmc %u+%u hired %u+%u waiting %u, "
			"who %u access %u, luafact %d", pSide, gCampaignStats.usNumIncidents, (UINT32)gCampaignStats.mIncidentVector.size(), uiShots, uiKills,
			gCampaignStats.sMoneyEarned[ CAMPAIGN_MONEY_ETC ], iOpinions, (UINT32)gIndividualMilitiaVector.size(), uiFired,
			gPMCData.usRegularsAvailable, gPMCData.usVeteransAvailable, gPMCData.usRegularsHired, gPMCData.usVeteransHired,
			(UINT32)gPMCHiringEvents.size(), gubFact[ FACT_DISEASE_WHODATA_SUBSCRIBED ], gubFact[ FACT_DISEASE_WHODATA_ACCESS ],
			gubModderLuaData[ TEST_LUA_FACT ] );
		std::string sMarks;
		for ( UINT32 i = 0; i < MAX_BOOKMARKS && LaptopSaveInfo.iBookMarkList[i] != -1; i++ )
			sMarks += " " + std::to_string( LaptopSaveInfo.iBookMarkList[i] );
		Log( "%s: web: bookmarks%s", pSide, sMarks.c_str() );
		for ( UINT32 s = 0; s < 256; s++ )
		{
			if ( StrategicMap[ SECTOR_INFO_TO_STRATEGIC_INDEX( s ) ].fEnemyControlled )
				continue;
			if ( PmcSector( (UINT8)s ) )
				Log( "%s: web: pmc sector %u (%s)", pSide, s, SectorText( (UINT8)s ).c_str() );
			for ( UINT16 f = 0; f < NUM_FACILITY_TYPES; f++ )
			{
				if ( !gFacilityLocations[s][f].fFacilityHere )
					continue;
				for ( size_t l = 0; l < gFacilityTypes[f].ProductionData.size(); l++ )
					Log( "%s: web: factory %u %u %u (%s): %d", pSide, s, f, (UINT32)l, SectorText( (UINT8)s ).c_str(),
						GetFactoryLeftoverProgress( SECTORX( s ), SECTORY( s ), 0, f, (UINT16)l ) );
			}
		}
		ShowStatus( "/web: see coop.log." );
	}

	static void HostGive()
	{
		SOLDIERTYPE *pFirst = NULL, *pSecond = NULL;
		for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID && pSecond == NULL; i++ )
		{
			if ( MercPtrs[i] == NULL || !MercPtrs[i]->bActive || MercPtrs[i]->ubProfile >= NUM_PROFILES )
				continue;
			( pFirst == NULL ? pFirst : pSecond ) = MercPtrs[i];
		}
		if ( pSecond != NULL )
			AddOpinionEvent( pFirst->ubProfile, pSecond->ubProfile, OPINIONEVENT_FRIENDLYFIRE, FALSE );
		Incident_Stats incident;
		memset( incident.usFiller, 0, sizeof(incident.usFiller) );
		incident.clear();
		incident.usID = ++gCampaignStats.usHighestID;
		incident.usTime = GetWorldTotalSeconds();
		incident.usSector = SECTOR( gWorldSectorX > 0 ? gWorldSectorX : 1, gWorldSectorY > 0 ? gWorldSectorY : 1 );
		incident.usShots[ CAMPAIGNHISTORY_SD_MERC ] = 7;
		incident.usKills[ CAMPAIGNHISTORY_SD_ENEMY_ARMY ] = 2;
		incident.usIncidentFlags = INCIDENT_WIN | INCIDENT_ATTACK_PLAYERSIDE;
		gCampaignStats.AddNewIncident( incident );
		UINT32 uiMilitia = CreateNewIndividualMilitia( GREEN_MILITIA, MO_ARULCO, incident.usSector );
		if ( uiMilitia > 0 )
			StrategicAddMilitiaToSector( SECTORX( incident.usSector ), SECTORY( incident.usSector ), GREEN_MILITIA, 1 );
		gubModderLuaData[ TEST_LUA_FACT ]++;
		Log( "host: /webgive: incident %u, militia %u, opinion %d, luafact %d", incident.usID, uiMilitia, pSecond != NULL, gubModderLuaData[ TEST_LUA_FACT ] );
		ShowStatus( "/webgive: done (test aid)." );
	}

	BOOLEAN WebSitesChatCommand( const std::string &sText )
	{
		int a = 0, b = 0, c = 0;
		char zOn[8] = "";
		if ( ArcChatCommand( sText ) )
			return TRUE;
		if ( sText == "/web" )
			return LogState(), TRUE;
		if ( sText == "/webopts" )
		{
			gGameExternalOptions.fDisease = TRUE;
			gGameExternalOptions.fDiseaseStrategic = TRUE;
			gGameExternalOptions.fFactories = TRUE;
			gGameExternalOptions.fPMC = TRUE;
			gGameExternalOptions.fIndividualMilitia = TRUE;
			gGameExternalOptions.fDynamicOpinions = TRUE;
			gGameExternalOptions.fCampaignHistoryWebSite = TRUE;
			if ( IsHost() )
			{
				// The laptop's own list (EnterLaptop) and the enrico emails' two.
				SetBookMark( CAMPAIGNHISTORY_BOOKMARK );
				SetBookMark( MERCCOMPARE_BOOKMARK );
				SetBookMark( WHO_BOOKMARK );
				SetBookMark( PRODUCTION_BOOKMARK );
				SetBookMark( PMC_BOOKMARK );
				SetBookMark( MILITIAROSTER_BOOKMARK );
			}
			Log( "%s: /webopts: the optional web sites' systems are on here (test aid)", IsHost() ? "host" : "client" );
			return ShowStatus( "/webopts: on (test aid)." ), TRUE;
		}
		if ( sText == "/webgive" )
		{
			if ( !IsHost() )
				return ShowStatus( "/webgive: host only." ), TRUE;
			return HostGive(), TRUE;
		}
		if ( sscanf( sText.c_str(), "/webown %d", &a ) == 1 && a >= 0 && a <= 255 )
		{
			if ( !IsHost() )
				return ShowStatus( "/webown: host only." ), TRUE;
			SECTORINFO &sector = SectorInfo[ a ];
			sector.ubNumAdmins = sector.ubNumTroops = sector.ubNumElites = 0;
			StrategicMap[ SECTOR_INFO_TO_STRATEGIC_INDEX( a ) ].fEnemyControlled = FALSE;
			UINT8 ubTown = GetTownIdForSector( SECTORX( a ), SECTORY( a ) );
			if ( ubTown != BLANK_SECTOR && ubTown < MAX_TOWNS )
				gTownLoyalty[ ubTown ].ubRating = 100;
			Log( "host: /webown: %s ours, pmc sector %d", SectorText( (UINT8)a ).c_str(), PmcSector( (UINT8)a ) );
			return ShowStatus( "/webown: done (test aid)." ), TRUE;
		}
		BOOLEAN fWho = sText == "/who on" || sText == "/who off";
		BOOLEAN fPmc = sscanf( sText.c_str(), "/pmc %d %d %d", &a, &b, &c ) == 3;
		BOOLEAN fFactory = !fPmc && sscanf( sText.c_str(), "/factory %d %d %d %7s", &a, &b, &c, zOn ) == 4;
		BOOLEAN fFire = !fPmc && !fFactory && sscanf( sText.c_str(), "/militiafire %d", &a ) == 1;
		if ( !fWho && !fPmc && !fFactory && !fFire )
			return FALSE;
		if ( !( IsHost() || IsClient() ) || !SessionIsConnected() )
			return ShowStatus( "Co-op is not running." ), TRUE;
		if ( fWho )
			SendWho( sText == "/who on" );
		else if ( fPmc )
			SendPmc( (UINT32)a, (UINT32)b, (UINT8)c );
		else if ( fFactory )
			SendFactory( (UINT32)a, (UINT32)b, (UINT32)c, strcmp( zOn, "on" ) == 0 );
		else
			SendMilitiaFire( (UINT32)a );
		return TRUE;
	}
}
