#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <string>

#include "types.h"
#include "Isometric Utils.h"
#include "jascreens.h"
#include "Map Information.h"
#include "merc entering.h"
#include "Overhead.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "strategicmap.h"
#include "worlddef.h"

// Base JA2's helicopter arrival on clients. The host runs the engine's heli
// (Merc Entering.cpp: StartHelicopterRun, HandleHeliDrop) and places the mercs; each placement reaches the clients as
// MERC_PLACED, the rope-down as ANIM HELIDROP. This file sends when the host's heli runs (HELI: start with the drop
// tile, direction and seats; end), and a client plays the engine's heli as a display only: the shadow, the sound, the
// camera; it places nobody and waits over the drop tile until each seat's MERC_PLACED came (gates in Merc Entering.cpp).

extern BOOLEAN		gfHandleHeli;
extern SoldierID	gusHeliSeats[];
extern INT8			gbNumHeliSeatsOccupied;
extern INT32		gsGridNoSweetSpot;
extern UINT8		gHeliEnterDirection;
extern BOOLEAN		gfFirstHeliRun;
extern INT8			gbCurDrop;
extern UINT8		gubHeliState;

extern void InternalLocateGridNo( INT32 sGridNo, BOOLEAN fForce );

namespace coop
{
	static BOOLEAN	gfHeliSent = FALSE;			// host: a HELI start went for the heli that runs now
	static BOOLEAN	gfHeliDisplay = FALSE;		// client: the engine's heli runs here as the host's display
	static INT16	gsHeliSectorX = 0, gsHeliSectorY = 0;
	static INT8		gbHeliSectorZ = 0;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static std::string SeatsText()
	{
		std::string s;
		for ( INT8 i = 0; i < gbNumHeliSeatsOccupied; i++ )
		{
			SOLDIERTYPE *pSoldier = gusHeliSeats[ i ];
			if ( !s.empty() )
				s += ", ";
			s += pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : "?";
		}
		return s;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	void HeliUpdate()
	{
		if ( !IsHost() )
		{
			// Client: a display left over from another sector (a sync load replaced the world under it).
			if ( gfHeliDisplay && gfHandleHeli && ( !gfWorldLoaded || gWorldSectorX != gsHeliSectorX ||
				gWorldSectorY != gsHeliSectorY || gbWorldSectorZ != gbHeliSectorZ ) )
				HeliClientEnd( "the sector changed" );
			return;
		}

		if ( gfHandleHeli && !gfHeliSent )
		{
			// In a sector change the world events are held until the sync's save (CoopSync.cpp): wait for its end, so a
			// heli started on the first frame after the load still goes.
			if ( !HostSends() || SyncHostSectorLoading() )
				return;
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_HELI, uiSeq );
			msg.U8( 1 );
			msg.U16( (UINT16)gWorldSectorX );
			msg.U16( (UINT16)gWorldSectorY );
			msg.U8( (UINT8)gbWorldSectorZ );
			msg.U32( (UINT32)gsGridNoSweetSpot );
			msg.U8( gHeliEnterDirection );
			msg.U8( gfFirstHeliRun ? 1 : 0 );
			msg.U8( (UINT8)gbNumHeliSeatsOccupied );
			for ( INT8 i = 0; i < gbNumHeliSeatsOccupied; i++ )
				msg.U16( (UINT16)gusHeliSeats[ i ] );
			SendToClients( msg );
			gfHeliSent = TRUE;
			Log( "host: seq %u HELI start: drop tile %d, direction %u, first run %d, %d seats (%s), %d dropped already",
				uiSeq, gsGridNoSweetSpot, (UINT32)gHeliEnterDirection, gfFirstHeliRun, gbNumHeliSeatsOccupied,
				SeatsText().c_str(), gbCurDrop );
		}
		else if ( !gfHandleHeli && gfHeliSent )
		{
			gfHeliSent = FALSE;
			if ( !HostSends() )
				return;
			SoldiersFlush();		// the last MERC_PLACED before the end (an ESC places everyone at once)
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_HELI, uiSeq );
			msg.U8( 0 );
			SendToClients( msg );
			Log( "host: seq %u HELI end", uiSeq );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	BOOLEAN HostHoldsForLoad()
	{
		return SyncHostHolding();
	}

	BOOLEAN HeliClientDisplay()
	{
		return IsClient() && SessionIsConnected();
	}

	void HeliClientEnd( const char *pWhy )
	{
		if ( !gfHeliDisplay )
			return;
		gfHeliDisplay = FALSE;
		if ( gfHandleHeli )
		{
			Log( "client: heli display ended (%s): state %u, %d of %d seats down", pWhy, (UINT32)gubHeliState, gbCurDrop,
				gbNumHeliSeatsOccupied );
			EndHelicopterDisplay();
		}
		else
			Log( "client: heli display had ended already (%s)", pWhy );
	}

	void HeliClientDisplayDone()
	{
		if ( gfHeliDisplay )
			Log( "client: heli display done (its script ran out), %d seats down", gbCurDrop );		// the engine has reset the seat count by now
		gfHeliDisplay = FALSE;
	}

	SOLDIERTYPE *HeliClientSeatToSelect()
	{
		for ( INT8 i = 0; i < gbNumHeliSeatsOccupied; i++ )
		{
			SOLDIERTYPE *pSoldier = gusHeliSeats[ i ];
			if ( pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && ControlOwnerOf( pSoldier ) == LocalPlayerID() )
				return pSoldier;
		}
		return NULL;
	}

	static void ClientApplyHeli( CoopReader &msg )
	{
		UINT8 ubStart = msg.U8();
		if ( !ubStart )
		{
			if ( msg.OK() )
				HeliClientEnd( "the host's heli ended" );
			return;
		}

		INT16	sSectorX = (INT16)msg.U16();
		INT16	sSectorY = (INT16)msg.U16();
		INT8	bSectorZ = (INT8)msg.U8();
		INT32	sGridNo = (INT32)msg.U32();
		UINT8	ubDirection = msg.U8();
		UINT8	ubFirst = msg.U8();
		UINT8	ubSeats = msg.U8();
		UINT16	ausSeats[ 32 ];
		UINT8	ubTaken = 0;
		for ( UINT8 i = 0; i < ubSeats; i++ )
		{
			UINT16 usID = msg.U16();
			if ( usID < TOTAL_SOLDIERS && MercPtrs[ usID ] != NULL && MercPtrs[ usID ]->bActive && ubTaken < 32 )
				ausSeats[ ubTaken++ ] = usID;
		}
		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) || ubDirection >= NUM_WORLD_DIRECTIONS )
		{
			Log( "client: bad HELI from the host" );
			return;
		}
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
		{
			Log( "client: seq %u HELI start for another sector, not shown", msg.Seq() );
			return;
		}
		if ( ubTaken == 0 )
		{
			Log( "client: seq %u HELI start: none of its %u seats is here, not shown", msg.Seq(), (UINT32)ubSeats );
			return;
		}
		HeliClientEnd( "a new heli started" );

		ResetHeliSeats();
		for ( UINT8 i = 0; i < ubTaken; i++ )
			AddMercToHeli( ausSeats[ i ] );
		SetHelicopterDroppoint( sGridNo );
		SetHelicopterDropDirection( ubDirection );
		gfIngagedInDrop = FALSE;
		gsHeliSectorX = sSectorX;
		gsHeliSectorY = sSectorY;
		gbHeliSectorZ = bSectorZ;
		gfHeliDisplay = TRUE;
		InternalLocateGridNo( sGridNo, TRUE );
		StartHelicopterRun();
		Log( "client: seq %u HELI start: drop tile %d, direction %u, first run %u, seats %s (%u of %u here); display %s",
			msg.Seq(), sGridNo, (UINT32)ubDirection, (UINT32)ubFirst, SeatsText().c_str(), (UINT32)ubTaken, (UINT32)ubSeats,
			gfHandleHeli ? "runs" : "did not start" );
		if ( !gfHandleHeli )
			gfHeliDisplay = FALSE;
	}

	BOOLEAN HeliClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_HELI )
			return FALSE;
		ClientApplyHeli( msg );
		return TRUE;
	}

	void HeliStop()
	{
		gfHeliSent = FALSE;
		gfHeliDisplay = FALSE;
	}
}
