#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Campaign Types.h"
#include "Game Clock.h"
#include "GameSettings.h"
#include "Interface.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Border.h"
#include "Map Screen Interface Map.h"
#include "MemMan.h"
#include "Militia Control.h"
#include "MilitiaIndividual.h"
#include "MilitiaSquads.h"
#include "Overhead.h"
#include "Queen Command.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Strategic Movement.h"
#include "Strategic Pathing.h"
#include "Strategic Town Loyalty.h"
#include "Text.h"
#include "Town Militia.h"
#include "mapscreen.h"

// Militia on the map screen: the town box and the routes of militia groups.
//
// The town box (militia shown on the map, a click on a town sector). The engine moves the counts at every click: from a
// sector to the cursor and back. A client does that on its own copy only: when the box opens it notes the town's garrisons,
// when it closes (in any way; the engine has then put the cursor's militia somewhere) it puts its copy back and sends one
// order, CMD_MILITIA_MAP TOWN, with the garrisons before and after. The host runs it when "before" is still true. "Done"
// with militia on the cursor disbands them after a question, as in single player. While the box is open the host's
// state goes into the noted garrisons (MilitiaBoxGarrison: what the strategic state writes and compares); a garrison
// changed by somebody else meanwhile closes the box with a line.
//
// Routes (option ALLOW_MILITIA_STRATEGIC_COMMAND). The engine makes the group at the first click, before a route is
// drawn, with all militia of the sector. A client asks for that (OPEN); the host makes the group, or takes the last one
// there, and names it (MILITIA_PLOT); the drawing starts when the group is here. Moving men between garrison and group is
// an order for each click (MEN). The route is drawn on the client's copy of the group's path (gHeld keeps the host's one
// meanwhile, as for the state) and goes to the host when it is confirmed (ROUTE), cancelled (CANCEL) or given up
// (ABORT: the group is dissolved, as in single player). Left in any other way: FINISH, a group that does not move goes
// back into the garrison. One player at a time draws for a group; a player who leaves is finished too.
//
// Host: the engine's own functions, with its player's map screen globals put back after each order.

extern UINT8		gMilitiaGroupId;			// Strategic/mapscreen.cpp: the slot in gMilitiaPath
extern UINT8		gNewMilitiaGroupId;
extern UINT32		gMilitiaPlotStartSector;
extern PathStPtr	gpMilitiaPreviousMercPath;
extern BOOLEAN		fPlotForMilitia;
extern BOOLEAN		fPlotForHelicopter;
extern UINT16		sSelMapX, sSelMapY;
extern BOOLEAN		fShowMilitia;
extern INT16		sSelectedMilitiaTown;		// Map Screen Interface Map.cpp
extern INT16		sRegularsOnCursor, sElitesOnCursor;
extern BOOLEAN		CanRedistributeMilitiaInSector( INT16 sClickedSectorX, INT16 sClickedSectorY, INT8 bClickedTownId );
extern BOOLEAN		CanGiveStrategicMilitiaMoveOrder( INT16 sMapX, INT16 sMapY );
extern UINT32		guiCurrentScreen;
extern BOOLEAN		gfMilitiaAllowedInTown[ MAX_TOWNS ];		// Strategic Town Loyalty.cpp
void CreateMilitiaGroupBox();
void SetUpCursorForStrategicMap( void );

namespace coop
{
	enum MapOp
	{
		MAP_TOWN = 0,		// town, disband, sectors: garrison before, after
		MAP_OPEN,			// sector x, y: a group to draw a route for
		MAP_MEN,			// group, rank, into the group (1) or out of it (0)
		MAP_ROUTE,			// group, the route's sectors
		MAP_CANCEL,			// group: its route
		MAP_ABORT,			// group: the drawing given up
		MAP_FINISH,			// the map or the militia view left while drawing
	};

	#define OPEN_WAIT			8000	// ms: no group after the host's answer: forgotten
	#define MAX_ROUTE_NODES		256

	struct GARRISON
	{
		UINT16 ausMen[ MAX_MILITIA_LEVELS ];
		bool operator==( const GARRISON &o ) const	{ return memcmp( ausMen, o.ausMen, sizeof(ausMen) ) == 0; }
		UINT32 Total() const						{ UINT32 n = 0; for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ ) n += ausMen[i]; return n; }
	};

	// Client: the open box. The host's garrisons of the town's sectors (the counts in SectorInfo are the player's plan).
	static struct
	{
		INT16						sTown;
		BOOLEAN						fDisband;
		BOOLEAN						fChanged;	// by somebody else: nothing is sent
		std::map<UINT8, GARRISON>	host;
	} gBox;

	enum PlotState { PLOT_NONE = 0, PLOT_ASKED, PLOT_NAMED, PLOT_ON };
	static struct
	{
		PlotState	eState;
		UINT8		ubGroup;
		INT16		sX, sY;
		UINT32		uiSince;
		UINT32		uiOrder;		// my OPEN's number
	} gPlot;							// client
	static INT16		gsHeldSlot = -1;	// client: the slot whose path is being drawn on
	static PathStPtr	gpHeld = NULL;		// its path on the host

	static std::map<UINT8, UINT8>	gHostPlots;		// host: player -> the group it draws for (OPEN)

	static std::string SectorName( INT16 sX, INT16 sY )
	{
		return StrategicSectorText( sX, sY, 0 );
	}

	static GARRISON GarrisonOf( UINT8 ubSector )
	{
		GARRISON g;
		for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
			g.ausMen[i] = SectorInfo[ ubSector ].ubNumberOfCivsAtLevel[i];
		return g;
	}

	static void SetGarrison( UINT8 ubSector, const GARRISON &g )
	{
		for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
			SectorInfo[ ubSector ].ubNumberOfCivsAtLevel[i] = g.ausMen[i];
	}

	static std::string GarrisonText( const GARRISON &g )
	{
		return std::to_string( g.ausMen[ GREEN_MILITIA ] ) + "/" + std::to_string( g.ausMen[ REGULAR_MILITIA ] ) + "/" + std::to_string( g.ausMen[ ELITE_MILITIA ] );
	}

	static GROUP *MilitiaGroup( INT32 iGroup )
	{
		GROUP *pGroup = iGroup > 0 && iGroup <= 255 ? GetGroup( (UINT8)iGroup ) : NULL;
		return pGroup != NULL && pGroup->usGroupTeam == MILITIA_TEAM && pGroup->pEnemyGroup != NULL ? pGroup : NULL;
	}

	static BOOLEAN ClientOn()
	{
		return IsClient() && SessionIsConnected();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: sending

	static CoopWriter Begin( UINT8 ubOp )
	{
		CoopWriter msg( COOP_MSG_CMD_MILITIA_MAP, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U8( ubOp );
		return msg;
	}

	static void Send( CoopWriter &msg, const std::string &sWhat )
	{
		MapCmdsSubmit( msg, COOP_MSG_CMD_MILITIA_MAP, sWhat );
	}

	static void SendGroup( UINT8 ubOp, UINT8 ubGroup, const char *pWhat )
	{
		CoopWriter msg = Begin( ubOp );
		msg.U8( ubGroup );
		Send( msg, std::string( pWhat ) + " group " + std::to_string( ubGroup ) );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the town box

	void MilitiaBoxOpened( INT16 sTown )
	{
		if ( !ClientOn() )
			return;
		gBox.sTown = sTown;
		gBox.fDisband = gBox.fChanged = FALSE;
		gBox.host.clear();
		std::string sText;
		for ( INT32 i = 0; i < 256; i++ )
		{
			if ( GetTownIdForSector( SECTORX( i ), SECTORY( i ) ) != sTown )
				continue;
			gBox.host[ (UINT8)i ] = GarrisonOf( (UINT8)i );
			sText += " " + SectorName( SECTORX( i ), SECTORY( i ) ) + " " + GarrisonText( gBox.host[ (UINT8)i ] );
		}
		Log( "client: militia box of town %d open:%s", sTown, sText.c_str() );
	}

	// "Yes, disband": what is on the cursor goes with the order.
	BOOLEAN MilitiaBoxDisband()
	{
		if ( !ClientOn() || gBox.sTown == 0 )
			return FALSE;
		gBox.fDisband = TRUE;
		sGreensOnCursor = sRegularsOnCursor = sElitesOnCursor = 0;
		sSelectedMilitiaTown = 0;		// closes the box in the next frame
		fMapPanelDirty = TRUE;
		return TRUE;
	}

	void MilitiaBoxClosed()
	{
		if ( gBox.sTown == 0 )
			return;
		std::map<UINT8, GARRISON> plan;
		BOOLEAN fDiffers = FALSE;
		for ( std::map<UINT8, GARRISON>::iterator it = gBox.host.begin(); it != gBox.host.end(); ++it )
		{
			plan[ it->first ] = GarrisonOf( it->first );
			fDiffers |= !( plan[ it->first ] == it->second );
			SetGarrison( it->first, it->second );		// the host's again; the result comes as its state
		}
		gfStrategicMilitiaChangesMade = FALSE;
		INT16 sTown = gBox.sTown;
		gBox.sTown = 0;
		fMapPanelDirty = TRUE;
		if ( !ClientOn() || gBox.fChanged || !fDiffers )
		{
			Log( "client: militia box of town %d closed: %s", sTown, gBox.fChanged ? "changed by somebody else" : "nothing changed" );
			return;
		}
		CoopWriter msg = Begin( MAP_TOWN );
		msg.U8( (UINT8)sTown );
		msg.U8( gBox.fDisband ? 1 : 0 );
		msg.U8( (UINT8)plan.size() );
		std::string sText;
		for ( std::map<UINT8, GARRISON>::iterator it = plan.begin(); it != plan.end(); ++it )
		{
			const GARRISON &before = gBox.host[ it->first ];
			msg.U8( it->first );
			for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
				msg.U16( before.ausMen[i] );
			for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
				msg.U16( it->second.ausMen[i] );
			sText += " " + SectorName( SECTORX( it->first ), SECTORY( it->first ) ) + " " + GarrisonText( before ) + " -> " + GarrisonText( it->second );
		}
		Send( msg, "town " + std::to_string( sTown ) + ( gBox.fDisband ? ", the rest disbanded:" : ":" ) + sText );
	}

	// The strategic state's garrison of a sector: the host's while the box is open.
	void MilitiaBoxGarrisonRead( UINT32 uiSector, UINT16 *pusMen )
	{
		std::map<UINT8, GARRISON>::iterator it = gBox.host.find( (UINT8)uiSector );
		if ( gBox.sTown != 0 && it != gBox.host.end() )
			memcpy( pusMen, it->second.ausMen, sizeof(it->second.ausMen) );
	}

	// The host's sector was just written over the plan (planned: its garrison before).
	void MilitiaBoxGarrisonWritten( UINT32 uiSector, const UINT16 *pusPlanned )
	{
		std::map<UINT8, GARRISON>::iterator it = gBox.host.find( (UINT8)uiSector );
		if ( gBox.sTown == 0 || it == gBox.host.end() )
			return;
		GARRISON now = GarrisonOf( (UINT8)uiSector );
		if ( !( now == it->second ) && !gBox.fChanged )
		{
			Log( "client: militia box: %s changed on the host %s -> %s: closed", SectorName( SECTORX( uiSector ), SECTORY( uiSector ) ).c_str(),
				GarrisonText( it->second ).c_str(), GarrisonText( now ).c_str() );
			ShowStatus( "Co-op: the militia of this town changed meanwhile: nothing was moved." );
			gBox.fChanged = TRUE;
			sGreensOnCursor = sRegularsOnCursor = sElitesOnCursor = 0;
			sSelectedMilitiaTown = 0;
		}
		it->second = now;
		if ( !gBox.fChanged )
		{
			GARRISON planned;
			memcpy( planned.ausMen, pusPlanned, sizeof(planned.ausMen) );
			SetGarrison( (UINT8)uiSector, planned );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: drawing a route

	// The slot's path as the host has it (the strategic state reads and writes this one).
	PathStPtr *MilitiaPathOfSlot( INT32 iSlot )
	{
		return iSlot == gsHeldSlot ? &gpHeld : &gMilitiaPath[ iSlot ].path;
	}

	static void Hold( INT16 sSlot )
	{
		if ( sSlot == gsHeldSlot )
			return;
		if ( gsHeldSlot >= 0 )
		{
			gMilitiaPath[ gsHeldSlot ].path = ClearStrategicPathList( MoveToBeginningOfPathList( gMilitiaPath[ gsHeldSlot ].path ), -1 );
			gMilitiaPath[ gsHeldSlot ].path = gpHeld;
			gpHeld = NULL;
		}
		gsHeldSlot = sSlot;
		if ( sSlot >= 0 )
			gpHeld = CopyPaths( MoveToBeginningOfPathList( gMilitiaPath[ sSlot ].path ), NULL );
		fMapPanelDirty = TRUE;
	}

	static UINT8 DrawnGroup()
	{
		return MilitiaGroup( gMilitiaPath[ gMilitiaGroupId ].sGroupid ) != NULL ? (UINT8)gMilitiaPath[ gMilitiaGroupId ].sGroupid : 0;
	}

	static void PlotOver()
	{
		gPlot.eState = PLOT_NONE;
		Hold( -1 );
	}

	static BOOLEAN gfAidLate = FALSE;	// "/milcmd late" (client): the next group asked for is given up at once, as after OPEN_WAIT

	BOOLEAN MilitiaPlotOpen( INT16 sX, INT16 sY )
	{
		if ( !ClientOn() )
			return FALSE;
		if ( gPlot.eState != PLOT_NONE )
			return TRUE;		// asked already
		gPlot.eState = PLOT_ASKED;
		gPlot.sX = sX;
		gPlot.sY = sY;
		gPlot.uiSince = GetTickCount();
		CoopWriter msg = Begin( MAP_OPEN );
		gPlot.uiOrder = CoopReader( msg.Data() ).Seq();
		msg.U8( (UINT8)sX );
		msg.U8( (UINT8)sY );
		Send( msg, "a group in " + SectorName( sX, sY ) );
		if ( gfAidLate )
			gPlot.eState = PLOT_NONE;
		gfAidLate = FALSE;
		return TRUE;
	}

	void MilitiaMapClientPlot( CoopReader &msg )
	{
		UINT8	ubGroup = msg.U8();
		UINT32	uiOrder = msg.U32();
		if ( !msg.OK() )
			return;
		Log( "client: MILITIA_PLOT group %u", ubGroup );
		if ( gPlot.eState != PLOT_ASKED || gPlot.uiOrder != uiOrder )
		{
			// Too late (given up after OPEN_WAIT, or a sync was loaded). A newer OPEN has freed this group on the host already.
			Log( "client: militia group %u: not asked for any more", ubGroup );
			if ( gPlot.eState == PLOT_NONE )
			{
				CoopWriter over = Begin( MAP_FINISH );
				Send( over, "the group came too late" );
			}
			return;
		}
		gPlot.eState = PLOT_NAMED;
		gPlot.ubGroup = ubGroup;
		gPlot.uiSince = GetTickCount();
	}

	void MilitiaMapClientResult( UINT16 usCmd, BOOLEAN fDone, UINT32 uiOrder )
	{
		if ( usCmd == COOP_MSG_CMD_MILITIA_MAP && !fDone && gPlot.eState == PLOT_ASKED && gPlot.uiOrder == uiOrder )
			gPlot.eState = PLOT_NONE;
	}

	// The group is here (the state comes at the host's time, after MILITIA_PLOT): as RequestGiveMilitiaNewDestination goes on.
	static void ClientStartDrawing()
	{
		GROUP	*pGroup = MilitiaGroup( gPlot.ubGroup );
		INT16	sSlot = pGroup != NULL ? GetMilitiaPathSlot( gPlot.ubGroup ) : -1;
		BOOLEAN	fCanDraw = guiCurrentScreen == MAP_SCREEN && fShowMilitia && sSelectedMilitiaTown == 0 && GetSelectedDestChar() == -1 && !fPlotForHelicopter && !fPlotForMilitia;
		if ( sSlot < 0 && fCanDraw && GetTickCount() - gPlot.uiSince < OPEN_WAIT )
			return;
		if ( sSlot < 0 || !fCanDraw )
		{
			Log( "client: militia group %u: not drawn (%s)", gPlot.ubGroup, sSlot < 0 ? "no such group here" : "the map screen does something else" );
			CoopWriter msg = Begin( MAP_FINISH );
			Send( msg, "nothing drawn" );
			return PlotOver();
		}
		gMilitiaGroupId = (UINT8)sSlot;
		gNewMilitiaGroupId = gPlot.ubGroup;
		gMilitiaPlotStartSector = CALCULATE_STRATEGIC_INDEX( gPlot.sX, gPlot.sY );
		Hold( sSlot );
		fPlotForMilitia = TRUE;
		CreateMilitiaGroupBox();
		SetUpCursorForStrategicMap();
		gpMilitiaPreviousMercPath = CopyPaths( gMilitiaPath[ sSlot ].path, gpMilitiaPreviousMercPath );
		fMapPanelDirty = TRUE;
		gPlot.eState = PLOT_ON;
		Log( "client: drawing a route for militia group %u in %s", gPlot.ubGroup, SectorName( gPlot.sX, gPlot.sY ).c_str() );
	}

	// Click on the route's last sector.
	BOOLEAN MilitiaRouteConfirm()
	{
		if ( !ClientOn() || !fPlotForMilitia )
			return FALSE;
		UINT8 ubGroup = DrawnGroup();
		if ( gPlot.eState == PLOT_ON && ubGroup != 0 )
		{
			std::vector<UINT16> nodes;
			for ( PathStPtr p = MoveToBeginningOfPathList( gMilitiaPath[ gMilitiaGroupId ].path ); p != NULL && nodes.size() < MAX_ROUTE_NODES; p = p->pNext )
				nodes.push_back( (UINT16)p->uiSectorId );
			CoopWriter msg = Begin( MAP_ROUTE );
			msg.U8( ubGroup );
			msg.U16( (UINT16)nodes.size() );
			std::string sText;
			for ( size_t i = 0; i < nodes.size(); i++ )
			{
				msg.U16( nodes[i] );
				sText += " " + SectorName( nodes[i] % MAP_WORLD_X, nodes[i] / MAP_WORLD_X );
			}
			Send( msg, "route of group " + std::to_string( ubGroup ) + ":" + sText );
		}
		PlotOver();
		return TRUE;
	}

	BOOLEAN MilitiaRouteCancel( UINT8 ubGroup )
	{
		if ( !ClientOn() )
			return FALSE;
		if ( MilitiaGroup( ubGroup ) != NULL )
			SendGroup( MAP_CANCEL, ubGroup, "cancel the route of" );
		PlotOver();
		gMilitiaPlotStartSector = 0;
		fPlotForMilitia = FALSE;
		fMapPanelDirty = TRUE;
		return TRUE;
	}

	BOOLEAN MilitiaPlotAborted()
	{
		if ( !ClientOn() )
			return FALSE;
		if ( gPlot.eState == PLOT_ON && DrawnGroup() != 0 )
			SendGroup( MAP_ABORT, DrawnGroup(), "give up drawing for" );
		PlotOver();
		gMilitiaPlotStartSector = 0;
		return TRUE;
	}

	BOOLEAN MilitiaPlotCompleted()
	{
		if ( !ClientOn() )
			return FALSE;
		gMilitiaPlotStartSector = 0;		// the group's size and end are the host's (ROUTE)
		return TRUE;
	}

	// + and - of the group box. Host: its own click on a group a client draws for.
	BOOLEAN MilitiaGroupMen( UINT8 ubGroup, UINT8 ubRank, BOOLEAN fIntoGroup )
	{
		if ( MilitiaGroupInUse( ubGroup ) )
			return TRUE;
		if ( !ClientOn() )
			return FALSE;
		CoopWriter msg = Begin( MAP_MEN );
		msg.U8( ubGroup );
		msg.U8( ubRank );
		msg.U8( fIntoGroup ? 1 : 0 );
		Send( msg, std::string( fIntoGroup ? "one into group " : "one out of group " ) + std::to_string( ubGroup ) + ", rank " + std::to_string( ubRank ) );
		return TRUE;
	}

	// The host's game was loaded over this one.
	void MilitiaMapClientSyncLoaded()
	{
		gBox.sTown = 0;
		gBox.host.clear();
		sGreensOnCursor = sRegularsOnCursor = sElitesOnCursor = 0;
		sSelectedMilitiaTown = 0;
		gPlot.eState = PLOT_NONE;
		gsHeldSlot = -1;
		gpHeld = ClearStrategicPathList( gpHeld, -1 );
		fPlotForMilitia = FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	// The map screen globals the engine's functions use, for one order.
	struct AsIfDrawing
	{
		UINT8 ubSlot, ubNew; UINT32 uiStart; UINT16 sX, sY;
		AsIfDrawing() : ubSlot( gMilitiaGroupId ), ubNew( gNewMilitiaGroupId ), uiStart( gMilitiaPlotStartSector ), sX( sSelMapX ), sY( sSelMapY ) {}
		~AsIfDrawing()
		{
			gMilitiaGroupId = ubSlot;
			gNewMilitiaGroupId = ubNew;
			gMilitiaPlotStartSector = uiStart;
			sSelMapX = sX;
			sSelMapY = sY;
		}
	};

	static std::string DrawnBy( UINT8 ubGroup, UINT8 ubPlayer )
	{
		for ( std::map<UINT8, UINT8>::iterator it = gHostPlots.begin(); it != gHostPlots.end(); ++it )
		{
			if ( it->second == ubGroup && it->first != ubPlayer )
				return PlayerName( it->first );
		}
		if ( ubPlayer != LocalPlayerID() && fPlotForMilitia && gMilitiaPath[ gMilitiaGroupId ].sGroupid == ubGroup )
			return PlayerName( LocalPlayerID() );
		return "";
	}

	BOOLEAN MilitiaGroupInUse( UINT8 ubGroup )
	{
		if ( !IsHost() )
			return FALSE;
		std::string sWho = DrawnBy( ubGroup, LocalPlayerID() );
		if ( sWho.empty() )
			return FALSE;
		ShowStatus( "Co-op: %s is giving orders to this militia group.", sWho.c_str() );
		return TRUE;
	}

	// MilitiaplotFinish: a group that does not move goes back into the garrison.
	static BOOLEAN HostFinishGroup( UINT8 ubGroup )
	{
		GROUP	*pGroup = MilitiaGroup( ubGroup );
		INT16	sSlot = pGroup != NULL ? GetMilitiaPathSlot( ubGroup ) : -1;
		if ( sSlot < 0 )
			return FALSE;
		AsIfDrawing keep;
		pGroup->ubGroupSize = pGroup->pEnemyGroup->ubNumAdmins + pGroup->pEnemyGroup->ubNumTroops + pGroup->pEnemyGroup->ubNumElites;
		gMilitiaGroupId = (UINT8)sSlot;
		MilitiaplotFinish();
		BOOLEAN fGone = gMilitiaPath[ sSlot ].sGroupid < 0;
		if ( fGone )
			gMilitiaPath[ sSlot ].path = ClearStrategicPathList( MoveToBeginningOfPathList( gMilitiaPath[ sSlot ].path ), -1 );
		Log( "host: militia group %u: %s", ubGroup, fGone ? "back into the garrison" : "on its way" );
		fMapPanelDirty = TRUE;
		return !fGone;
	}

	static void HostPlotOver( UINT8 ubPlayer )
	{
		std::map<UINT8, UINT8>::iterator it = gHostPlots.find( ubPlayer );
		if ( it == gHostPlots.end() )
			return;
		UINT8 ubGroup = it->second;
		gHostPlots.erase( it );
		HostFinishGroup( ubGroup );
	}

	void MilitiaMapPlayerLeft( UINT8 ubPlayer )
	{
		HostPlotOver( ubPlayer );
	}

	// That player loaded the host's game: it draws no more.
	void MilitiaMapHostPlayerSynced( UINT8 ubPlayer )
	{
		if ( IsHost() && gHostPlots.count( ubPlayer ) )
		{
			Log( "host: %s loaded the game: its militia drawing is over", PlayerName( ubPlayer ).c_str() );
			HostPlotOver( ubPlayer );
		}
	}

	// The groups drawn for were the old game's.
	void MilitiaMapHostGameLoads()
	{
		gHostPlots.clear();
	}

	static BOOLEAN HostTown( CoopReader &msg, std::string &sText )
	{
		UINT8	ubTown = msg.U8(), ubDisband = msg.U8(), ubCount = msg.U8();
		std::map<UINT8, GARRISON> before, after;
		for ( UINT8 n = 0; n < ubCount && msg.OK(); n++ )
		{
			UINT8 ubSector = msg.U8();
			for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
				before[ ubSector ].ausMen[i] = msg.U16();
			for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
				after[ ubSector ].ausMen[i] = msg.U16();
		}
		if ( !msg.OK() || ubTown == BLANK_SECTOR || ubTown >= NUM_TOWNS || before.size() != ubCount || ubCount == 0 )
		{
			sText = "The host could not read the militia order.";
			return FALSE;
		}
		INT32	aiGone[ MAX_MILITIA_LEVELS ] = { 0 };
		BOOLEAN	fAllowed = FALSE, fLoaded = FALSE;
		for ( std::map<UINT8, GARRISON>::iterator it = before.begin(); it != before.end(); ++it )
		{
			INT16			sX = SECTORX( it->first ), sY = SECTORY( it->first );
			const GARRISON	&a = after[ it->first ];
			if ( GetTownIdForSector( sX, sY ) != ubTown || !( GarrisonOf( it->first ) == it->second ) )
			{
				sText = "The militia of " + SectorName( sX, sY ) + " changed meanwhile: nothing was moved.";
				return FALSE;
			}
			fAllowed |= MilitiaTrainingAllowedInSector( sX, sY, 0 );
			for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
				aiGone[i] += (INT32)it->second.ausMen[i] - a.ausMen[i];
			if ( a == it->second )
				continue;
			if ( !SectorOursAndPeaceful( sX, sY, 0 ) )
			{
				sText = SectorName( sX, sY ) + " is not ours, or there is a fight.";
				return FALSE;
			}
			if ( a.Total() > it->second.Total() && a.Total() > (UINT32)gGameExternalOptions.iMaxMilitiaPerSector )
			{
				sText = "Too many militia for " + SectorName( sX, sY ) + ".";
				return FALSE;
			}
			fLoaded |= sX == gWorldSectorX && sY == gWorldSectorY;
		}
		if ( !fAllowed )
		{
			sText = "There can be no militia in this town.";
			return FALSE;
		}
		UINT32 uiGone = 0;
		for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
		{
			if ( aiGone[i] < 0 || ( aiGone[i] > 0 && !ubDisband ) )
			{
				Log( "host: militia order: rank %d: %d gone, disband %u", i, aiGone[i], ubDisband );
				sText = "The militia order does not add up: nothing was moved.";
				return FALSE;
			}
			uiGone += aiGone[i];
		}
		INT16 sFirstX = SECTORX( before.begin()->first ), sFirstY = SECTORY( before.begin()->first );
		if ( !CanRedistributeMilitiaInSector( sFirstX, sFirstY, (INT8)ubTown ) || ( fLoaded && gTacticalStatus.ubAttackBusyCount > 0 ) )
		{
			sText = WideToUtf8( pMilitiaString[ 2 ] );		// not during a fight
			return FALSE;
		}
		if ( sGreensOnCursor || sRegularsOnCursor || sElitesOnCursor )
		{
			sText = PlayerName( LocalPlayerID() ) + " is moving militia now: try again.";
			return FALSE;
		}

		// As the box does it (PickUpATownPersonFromSector, DropAPersonInASector), all sectors at once.
		for ( int iPass = 0; iPass < 2; iPass++ )
		{
			for ( std::map<UINT8, GARRISON>::iterator it = before.begin(); it != before.end(); ++it )
			{
				for ( int i = 0; i < MAX_MILITIA_LEVELS; i++ )
				{
					INT32 iMore = (INT32)after[ it->first ].ausMen[i] - it->second.ausMen[i];
					if ( iPass == 0 && iMore < 0 )
						PickIndividualMilitia( it->first, (UINT8)i, (UINT16)-iMore );
					else if ( iPass == 1 && iMore > 0 )
						DropIndividualMilitia( it->first, (UINT8)i, (UINT16)iMore );
				}
				if ( iPass == 1 )
					SetGarrison( it->first, after[ it->first ] );
			}
		}
		if ( uiGone > 0 )
		{
			// MilitiaDisbandYesNoBoxCallback: the town likes it. The records fired are those just picked up.
			UINT32 uiMen = aiGone[ GREEN_MILITIA ] + 2 * aiGone[ REGULAR_MILITIA ] + 3 * aiGone[ ELITE_MILITIA ];
			DecrementTownLoyalty( ubTown, ( LOYALTY_BONUS_FOR_TOWN_TRAINING * uiMen ) / gGameExternalOptions.iTrainingSquadSize );
			for ( size_t i = 0; i < gIndividualMilitiaVector.size(); i++ )
			{
				MILITIA &m = gIndividualMilitiaVector[i];
				if ( !( m.flagmask & MILITIAFLAG_NEEDS_SECTOR ) || ( m.flagmask & ( MILITIAFLAG_DEAD | MILITIAFLAG_FIRED | MILITIAFLAG_DESERTION ) ) ||
					m.militiarank >= MAX_MILITIA_LEVELS || aiGone[ m.militiarank ] <= 0 )
					continue;
				aiGone[ m.militiarank ]--;
				m.flagmask &= ~MILITIAFLAG_NEEDS_SECTOR;
				m.Fire();
			}
		}
		if ( fLoaded )
		{
			gfStrategicMilitiaChangesMade = TRUE;
			ResetMilitia();		// the soldiers in the sector
		}
		fMapPanelDirty = TRUE;
		sText = "Militia in " + WideToUtf8( pTownNames[ ubTown ] ) + " moved" + ( uiGone ? ", " + std::to_string( uiGone ) + " disbanded." : "." );
		return TRUE;
	}

	static BOOLEAN HostOpen( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		INT16 sX = msg.U8(), sY = msg.U8();
		if ( !msg.OK() || sX < 1 || sX > 16 || sY < 1 || sY > 16 )
		{
			sText = "The host could not read the militia order.";
			return FALSE;
		}
		HostPlotOver( ubPlayer );
		if ( !CanGiveStrategicMilitiaMoveOrder( sX, sY ) )
		{
			sText = WideToUtf8( szMilitiaStrategicMovementText[ 0 ] );
			return FALSE;
		}
		// RequestGiveMilitiaNewDestination: all militia there are in groups: the last one; else a new one.
		UINT8	ubGroup = 0;
		INT32	iFree = 0;
		for ( UINT8 i = 0; i < MAX_MILITIA_LEVELS; i++ )
			iFree += MilitiaInSectorOfRankStationary( sX, sY, i );
		if ( iFree == 0 )
		{
			if ( !GetLastMilitiaGroupInSector( sX, sY, ubGroup ) || GetMilitiaPathSlot( ubGroup ) < 0 )
			{
				sText = "There are no militia in " + SectorName( sX, sY ) + ".";
				return FALSE;
			}
			std::string sWho = DrawnBy( ubGroup, ubPlayer );
			if ( !sWho.empty() )
			{
				sText = sWho + " is giving orders to this militia group.";
				return FALSE;
			}
		}
		else
		{
			AsIfDrawing keep;
			sSelMapX = sX;
			sSelMapY = sY;
			if ( !MilitiaPlotStart() )
			{
				sText = "There are too many militia groups on the map.";
				return FALSE;
			}
			ubGroup = (UINT8)gMilitiaPath[ gMilitiaGroupId ].sGroupid;
		}
		gHostPlots[ ubPlayer ] = ubGroup;
		Log( "host: militia group %u (%s) in %s for %s", ubGroup, iFree ? "new" : "was there", SectorName( sX, sY ).c_str(), PlayerName( ubPlayer ).c_str() );
		StratGroupsFlush( "a militia group to draw for" );
		if ( ubPlayer != LocalPlayerID() )
		{
			CoopWriter plot( COOP_MSG_MILITIA_PLOT, NextSeq() );
			plot.U8( ubGroup );
			plot.U32( msg.Seq() );
			SendToPlayer( ubPlayer, plot );
		}
		return TRUE;
	}

	// Of the orders for one group: the group, not another player's, near enough to order.
	static GROUP *HostGroup( UINT8 ubPlayer, UINT8 ubGroup, std::string &sText )
	{
		GROUP *pGroup = MilitiaGroup( ubGroup );
		if ( pGroup == NULL || GetMilitiaPathSlot( ubGroup ) < 0 )
		{
			sText = "That militia group is gone.";
			return NULL;
		}
		std::string sWho = DrawnBy( ubGroup, ubPlayer );
		if ( !sWho.empty() )
		{
			sText = sWho + " is giving orders to this militia group.";
			return NULL;
		}
		if ( !CanGiveStrategicMilitiaMoveOrder( pGroup->ubSectorX, pGroup->ubSectorY ) )
		{
			sText = WideToUtf8( szMilitiaStrategicMovementText[ 0 ] );
			return NULL;
		}
		return pGroup;
	}

	// MilitiaGroupBoxButtonCallback.
	static BOOLEAN HostMen( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		UINT8	ubGroup = msg.U8(), ubRank = msg.U8(), ubInto = msg.U8();
		if ( !msg.OK() || ubRank >= MAX_MILITIA_LEVELS )
		{
			sText = "The host could not read the militia order.";
			return FALSE;
		}
		GROUP *pGroup = HostGroup( ubPlayer, ubGroup, sText );
		if ( pGroup == NULL )
			return FALSE;
		UINT16	&usMen = ubRank == GREEN_MILITIA ? pGroup->pEnemyGroup->ubNumAdmins : ubRank == REGULAR_MILITIA ? pGroup->pEnemyGroup->ubNumTroops :
			pGroup->pEnemyGroup->ubNumElites;
		if ( ubInto ? MilitiaInSectorOfRankStationary( pGroup->ubSectorX, pGroup->ubSectorY, ubRank ) < 1 : usMen < 1 )
		{
			sText = "No more of them there.";
			return FALSE;
		}
		if ( ubInto )
		{
			StrategicRemoveMilitiaFromSector( pGroup->ubSectorX, pGroup->ubSectorY, ubRank, 1 );
			usMen++;
		}
		else
		{
			StrategicAddMilitiaToSector( pGroup->ubSectorX, pGroup->ubSectorY, ubRank, 1 );
			usMen--;
		}
		fMapPanelDirty = TRUE;
		return TRUE;
	}

	static BOOLEAN HostRoute( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		UINT8				ubGroup = msg.U8();
		UINT16				usCount = msg.U16();
		std::vector<UINT16>	nodes;
		for ( UINT16 i = 0; i < usCount && i < MAX_ROUTE_NODES && msg.OK(); i++ )
			nodes.push_back( msg.U16() );
		if ( !msg.OK() || nodes.empty() || nodes.size() != usCount )
		{
			sText = "The host could not read the militia route.";
			return FALSE;
		}
		GROUP *pGroup = HostGroup( ubPlayer, ubGroup, sText );
		if ( pGroup == NULL )
			return FALSE;
		INT16	sSlot = GetMilitiaPathSlot( ubGroup );
		UINT16	usHere = (UINT16)CALCULATE_STRATEGIC_INDEX( pGroup->ubSectorX, pGroup->ubSectorY );
		// What lies behind the group is dropped (CheckIfClickOnLastSectorInPath); it may have moved on while the client drew.
		for ( size_t i = 1; i < nodes.size(); i++ )
		{
			if ( nodes[i] == usHere && nodes[0] != usHere )
			{
				nodes.erase( nodes.begin(), nodes.begin() + i );
				break;
			}
		}
		if ( nodes[0] != usHere )
		{
			sText = "The militia are in " + SectorName( pGroup->ubSectorX, pGroup->ubSectorY ) + " now: the route does not start there.";
			return FALSE;
		}
		for ( size_t i = 1; i < nodes.size(); i++ )
		{
			if ( !MapCmdsRouteStep( nodes[ i - 1 ], nodes[i], ubGroup ) )
			{
				sText = "The militia cannot go from " + SectorName( nodes[ i - 1 ] % MAP_WORLD_X, nodes[ i - 1 ] / MAP_WORLD_X ) + " to " +
					SectorName( nodes[i] % MAP_WORLD_X, nodes[i] / MAP_WORLD_X ) + ".";
				return FALSE;
			}
		}
		PathStPtr pHead = (PathStPtr)MemAlloc( sizeof(PathSt) );
		memset( pHead, 0, sizeof(PathSt) );
		pHead->fSpeed = NORMAL_MVT;
		pHead->uiSectorId = nodes[0];
		pHead->uiEta = GetWorldTotalMin();
		for ( size_t i = 1; i < nodes.size(); i++ )
			AddSectorToPathList( pHead, nodes[i] );
		gMilitiaPath[ sSlot ].path = ClearStrategicPathList( MoveToBeginningOfPathList( gMilitiaPath[ sSlot ].path ), -1 );
		gMilitiaPath[ sSlot ].path = pHead;
		pGroup->ubGroupSize = pGroup->pEnemyGroup->ubNumAdmins + pGroup->pEnemyGroup->ubNumTroops + pGroup->pEnemyGroup->ubNumElites;
		RebuildWayPointsForGroupPath( pHead, ubGroup );
		BOOLEAN fGoes = HostFinishGroup( ubGroup );
		HostPlotOver( ubPlayer );		// the group made for it, if the route was for another one
		StopTimeCompression();
		sText = fGoes ? "Militia go to " + SectorName( nodes.back() % MAP_WORLD_X, nodes.back() / MAP_WORLD_X ) + "." :
			std::string( "The militia stay." );
		return TRUE;
	}

	// CancelPathForMilitiaGroup, or with fDissolve AbortMovementPlottingMode.
	static BOOLEAN HostStop( UINT8 ubPlayer, CoopReader &msg, BOOLEAN fDissolve, std::string &sText )
	{
		UINT8 ubGroup = msg.U8();
		GROUP *pGroup = msg.OK() ? HostGroup( ubPlayer, ubGroup, sText ) : NULL;
		if ( pGroup == NULL )
			return FALSE;
		INT16 sSlot = GetMilitiaPathSlot( ubGroup );
		if ( fDissolve )
		{
			DissolveMilitiaGroup( ubGroup );
			gMilitiaPath[ sSlot ].path = ClearStrategicPathList( MoveToBeginningOfPathList( gMilitiaPath[ sSlot ].path ), -1 );
			gMilitiaPath[ sSlot ].sGroupid = -1;
			Log( "host: militia group %u dissolved", ubGroup );
		}
		else
		{
			gMilitiaPath[ sSlot ].path = ClearStrategicPathList( MoveToBeginningOfPathList( gMilitiaPath[ sSlot ].path ), ubGroup );
			RebuildWayPointsForGroupPath( NULL, ubGroup );
			pGroup->ubNextX = pGroup->ubSectorX;
			pGroup->ubNextY = pGroup->ubSectorY;
			pGroup->ubPrevX = pGroup->ubPrevY = 0;
			HostFinishGroup( ubGroup );
			sText = "The militia stay.";
		}
		HostPlotOver( ubPlayer );
		fMapPanelDirty = TRUE;
		return TRUE;
	}

	BOOLEAN MilitiaMapHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		msg.U16();
		UINT8	ubOp = msg.U8();
		BOOLEAN	fDone = FALSE;
		if ( !msg.OK() )
			ubOp = 0xFF;
		switch ( ubOp )
		{
			case MAP_TOWN:		fDone = HostTown( msg, sText ); break;
			case MAP_OPEN:		fDone = HostOpen( ubPlayer, msg, sText ); break;
			case MAP_MEN:		fDone = HostMen( ubPlayer, msg, sText ); break;
			case MAP_ROUTE:		fDone = HostRoute( ubPlayer, msg, sText ); break;
			case MAP_CANCEL:	fDone = HostStop( ubPlayer, msg, FALSE, sText ); break;
			case MAP_ABORT:		fDone = HostStop( ubPlayer, msg, TRUE, sText ); break;
			case MAP_FINISH:	HostPlotOver( ubPlayer ); fDone = TRUE; break;
			default:			sText = "The host could not read the militia order."; break;
		}
		if ( !fDone && ( ubOp == MAP_ROUTE || ubOp == MAP_CANCEL || ubOp == MAP_ABORT ) )
			HostPlotOver( ubPlayer );		// the client draws no more
		if ( fDone )
			StratGroupsFlush( "a militia order's answer" );
		return fDone;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void MilitiaMapUpdate()
	{
		if ( !IsClient() )
			return;
		if ( gPlot.eState == PLOT_NAMED )
			ClientStartDrawing();
		else if ( gPlot.eState == PLOT_ASKED && GetTickCount() - gPlot.uiSince > OPEN_WAIT )
			gPlot.eState = PLOT_NONE;
		else if ( gPlot.eState == PLOT_ON && !fPlotForMilitia )
		{
			CoopWriter msg = Begin( MAP_FINISH );
			Send( msg, "the drawing was left" );
			PlotOver();
		}
		else if ( gPlot.eState == PLOT_ON && gsHeldSlot != gMilitiaGroupId )
			Hold( gMilitiaGroupId );		// another group chosen in the box
	}

	void MilitiaMapStop()
	{
		if ( gBox.sTown != 0 )
			MilitiaBoxClosed();
		gBox.host.clear();
		PlotOver();
		gHostPlots.clear();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids (both sides): "/milcmd on" switches the option for militia routes on and allows militia in every town; "/milcmd list": every garrison and militia group, its men and its
	// route, the same line on both sides when they agree.

	BOOLEAN MilitiaMapChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 7, "/milcmd" ) != 0 )
			return FALSE;
		const char *pSide = IsHost() ? "host" : "client";
		if ( sText == "/milcmd late" )
		{
			gfAidLate = TRUE;
			Log( "%s: /milcmd: the next group comes too late", pSide );
			return TRUE;
		}
		if ( sText == "/milcmd on" )
		{
			gGameExternalOptions.fMilitiaStrategicCommand = TRUE;
			for ( INT32 i = 1; i < MAX_TOWNS; i++ )
				gfMilitiaAllowedInTown[i] = TRUE;
			Log( "%s: /milcmd: militia routes on", pSide );
			return ShowStatus( "/milcmd: militia routes on (test aid)." ), TRUE;
		}
		std::string sAll;
		for ( INT32 i = 0; i < 256; i++ )
		{
			if ( GarrisonOf( (UINT8)i ).Total() > 0 )
				sAll += " " + SectorName( SECTORX( i ), SECTORY( i ) ) + " " + GarrisonText( GarrisonOf( (UINT8)i ) );
		}
		for ( INT32 iSlot = 0; iSlot < MILITIA_PATROLS_MAX; iSlot++ )
		{
			GROUP *pGroup = MilitiaGroup( gMilitiaPath[ iSlot ].sGroupid );
			if ( pGroup == NULL )
				continue;
			sAll += " [slot " + std::to_string( iSlot ) + " group " + std::to_string( pGroup->ubGroupID ) + " " + SectorName( pGroup->ubSectorX, pGroup->ubSectorY ) +
				" next " + std::to_string( pGroup->ubNextX ) + "," + std::to_string( pGroup->ubNextY ) + " men " + std::to_string( pGroup->pEnemyGroup->ubNumAdmins ) +
				"/" + std::to_string( pGroup->pEnemyGroup->ubNumTroops ) + "/" + std::to_string( pGroup->pEnemyGroup->ubNumElites ) + " route";
			for ( PathStPtr p = MoveToBeginningOfPathList( *MilitiaPathOfSlot( iSlot ) ); p != NULL; p = p->pNext )
				sAll += " " + SectorName( p->uiSectorId % MAP_WORLD_X, p->uiSectorId / MAP_WORLD_X );
			sAll += "]";
		}
		Log( "%s: /milcmd: militia:%s", pSide, sAll.empty() ? " none" : sAll.c_str() );
		return ShowStatus( "/milcmd: see the log." ), TRUE;
	}
}
