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
#ifndef JA2UB
#include "Meanwhile.h"
#endif
#include "worlddef.h"
#include "structure.h"
#include "Handle Doors.h"
#include "Keys.h"
#include "Map Information.h"
#include "Overhead.h"
#include "strategicmap.h"
#include "renderworld.h"
#include "SaveLoadMap.h"
#include "structure.h"
#include "worlddef.h"
#include "Render Fun.h"
#include "Fog Of War.h"
#include "Structure Wrap.h"
#include "environment.h"

// Doors and map changes of the host's sector on the clients.
//
// Doors. A door's real state is its structure (open or closed partner, SwapStructureForPartner); DOOR_STATUS holds
// open, perceived open, perceived not set and the tin can, and the door is drawn as perceived (the graphic changes
// when a merc sees the door). The lock entry (DoorTable: locked, trap, lock, perceived lock and trap, lock damage) is
// separate. All of them change by host logic (the door code, the AI, keys, lockpicks, traps), so the host scans both
// tables every DOOR_INTERVAL and sends what changed as DOOR, keyed by tile (DOOR_BUSY, the door's animation, is each
// side's own). A client never changes a door itself (the walk-through door code and the interaction script codes are
// held; MercLooksForDoors and the door close on newly arrived mercs are gated). It applies the host's state: a real
// open state that differs goes through the engine's own change (HandleDoorChangeFromGridNo with no soldier: structure
// swap, movement costs, the animation when the host's players saw it; no noise or sound), then the host's flags as they
// are, then the drawn door from the perceived state (InternalUpdateDoorGraphicFromStatus) unless an animation plays.
// Both tables are hashed (by tile) for the desync check; a difference makes the host send them all again, as a full
// list (the client drops entries the host has not).
//
// Map changes. Every lasting change of the map is a MODIFY_MAP record in the sector's temp file
// (SaveModifiedMapStructToMapTempFile): a container opened (structure swap), a structure destroyed or replaced, a roof
// removed, an exit grid. The host sends each live record of its loaded sector as MAP_CHANGE; the records the load saves
// back and the save's dumps (blood and smell, damage, decals, openables, mine flags) are not live and not sent
// (giCoopMapRecordsQuiet, SaveLoadMap.cpp). Window hits keep their own message (WINDOW_HIT: the client runs WindowHit).
// The client applies a record with the load's own code (ApplyMapChangeRecord) and then recompiles the movement costs
// and redraws. Both sides keep a count and a running hash of the records (the host: sent; the client: applied); a sync
// carries the host's values (the world index, CoopItems.cpp), and the desync check compares them. The records are
// numbered; a client that misses some gets exactly those again (MAP_FIX, below).
//
// Revealed tiles (the roof that stayed on a client after a door opened). Single player removes a room's
// roof, clears cave fog and marks the map explored when a merc of the local team sees a tile: RevealRoofsAndItems
// (Tactical/fov.cpp) sets MAPELEMENT_REVEALED and calls RemoveRoomRoof for a hidden room. Its main caller is
// HandleSight with SIGHT_RADIO (opplist.cpp: "if (PTR_OURTEAM) RevealRoofsAndItems(...)"), after a door opens (the
// script code after SoldierHandleInteractiveObject), at every new tile (HandleAtNewGridNo), after a turn or a stance
// change. On a client HandleSight returns at once (host logic), the door code is held and the tile logic is the host's
// (AtNewGridNo), so none of these reveal there. The host runs them for every merc of the team, so it scans
// MAPELEMENT_REVEALED every REVEAL_INTERVAL and sends the tiles newly set as REVEAL (runs of tiles). The client sets
// the flag as fov.cpp does and calls RemoveRoomRoof (without a soldier: no quote; the item part is gated) once per
// hidden room with a new tile. View only; the flag is what the save keeps, so a client that loads the host's save has
// the same. The client's own RevealRoofsAndItems calls that are not gated (teleport, end of an attack, items dropped,
// soldier added) stay: they reveal what the host reveals too.

#define DOOR_INTERVAL		250		// ms
#define REVEAL_INTERVAL		250		// ms
#define REVEAL_MAX_RUNS		4096	// per REVEAL message
#define DOOR_MAX_ENTRIES	1024	// per DOOR message

// Engine state and a function without a header (Tactical/Keys.cpp).
extern DOOR_STATUS	*gpDoorStatus;
extern UINT8		gubNumDoorStatus;
void InternalUpdateDoorGraphicFromStatus( DOOR_STATUS *pDoorStatus, BOOLEAN fUsePerceivedStatus, BOOLEAN fDirty );

namespace coop
{
	enum
	{
		DOOR_ENTRY_STATUS = 1,
		DOOR_ENTRY_LOCK = 2,
		DOOR_ENTRY_STATUS_GONE = 3,
		DOOR_ENTRY_LOCK_GONE = 4,
	};

	// The lock entry's values, packed (7 bytes).
	static UINT64 LockValue( const DOOR &door )
	{
		const UINT8 values[] = { (UINT8)door.fLocked, door.ubTrapLevel, door.ubTrapID, door.ubLockID, (UINT8)door.bPerceivedLocked,
			(UINT8)door.bPerceivedTrapped, (UINT8)door.bLockDamage };
		UINT64 uiValue = 0;
		for ( size_t i = 0; i < sizeof(values); i++ )
			uiValue |= (UINT64)values[i] << ( 8 * i );
		return uiValue;
	}

	static UINT8 StatusValue( const DOOR_STATUS &status )
	{
		return (UINT8)( status.ubFlags & ~DOOR_BUSY );
	}

	static void CurrentStatuses( std::map<INT32, UINT8> &statuses )
	{
		statuses.clear();
		for ( UINT32 i = 0; gpDoorStatus && i < gubNumDoorStatus; i++ )
			statuses[ gpDoorStatus[i].sGridNo ] = StatusValue( gpDoorStatus[i] );
	}

	static void CurrentLocks( std::map<INT32, UINT64> &locks )
	{
		locks.clear();
		for ( UINT32 i = 0; DoorTable && i < gubNumDoors; i++ )
			locks[ DoorTable[i].sGridNo ] = LockValue( DoorTable[i] );
	}

	static DOOR_STATUS *StatusAt( INT32 sGridNo )
	{
		for ( UINT32 i = 0; gpDoorStatus && i < gubNumDoorStatus; i++ )
			if ( gpDoorStatus[i].sGridNo == sGridNo )
				return &gpDoorStatus[i];
		return NULL;
	}

	static std::string FlagsText( UINT8 ubFlags )
	{
		std::string sText;
		if ( ubFlags & DOOR_OPEN )				sText += "open ";
		if ( ubFlags & DOOR_PERCEIVED_OPEN )	sText += "seen-open ";
		if ( ubFlags & DOOR_PERCEIVED_NOTSET )	sText += "seen-notset ";
		if ( ubFlags & DOOR_HAS_TIN_CAN )		sText += "tin-can ";
		if ( ubFlags & DOOR_BUSY )				sText += "busy ";
		if ( sText.empty() )
			return "closed";
		sText.erase( sText.size() - 1 );
		return sText;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Doors, host

	static std::map<INT32, UINT8>	gStatusSent;		// tile -> the flags the clients have
	static std::map<INT32, UINT64>	gLockSent;			// tile -> the lock values the clients have
	static BOOLEAN					gfDoorsFull = TRUE;	// send everything as a full list (a repair, the first scan)
	static BOOLEAN					gfDoorsRepair = FALSE;	// that full list is a repair (the client logs each change)
	static UINT32					guiLastDoorScan = 0;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty() && gfWorldLoaded;
	}

	struct DOOR_ENTRY
	{
		UINT8	ubKind;
		INT32	sGridNo;
		UINT8	ubFlags;
		UINT64	uiLock;
	};

	static void HostScanDoors( BOOLEAN fNow, const char *pWhy )
	{
		UINT32 uiNow = GetTickCount();
		if ( !HostSends() )
			return;
		if ( !fNow && uiNow - guiLastDoorScan < DOOR_INTERVAL )
			return;
		guiLastDoorScan = uiNow;

		std::map<INT32, UINT8>	statuses;
		std::map<INT32, UINT64>	locks;
		CurrentStatuses( statuses );
		CurrentLocks( locks );

		BOOLEAN					fFull = gfDoorsFull;
		BOOLEAN					fRepair = fFull && gfDoorsRepair;
		std::vector<DOOR_ENTRY>	entries;
		for ( std::map<INT32, UINT8>::iterator it = statuses.begin(); it != statuses.end(); ++it )
		{
			std::map<INT32, UINT8>::iterator sent = gStatusSent.find( it->first );
			if ( !fFull && sent != gStatusSent.end() && sent->second == it->second )
				continue;
			DOOR_ENTRY entry = { DOOR_ENTRY_STATUS, it->first, it->second, 0 };
			entries.push_back( entry );
		}
		for ( std::map<INT32, UINT64>::iterator it = locks.begin(); it != locks.end(); ++it )
		{
			std::map<INT32, UINT64>::iterator sent = gLockSent.find( it->first );
			if ( !fFull && sent != gLockSent.end() && sent->second == it->second )
				continue;
			DOOR_ENTRY entry = { DOOR_ENTRY_LOCK, it->first, 0, it->second };
			entries.push_back( entry );
		}
		if ( !fFull )
		{
			for ( std::map<INT32, UINT8>::iterator it = gStatusSent.begin(); it != gStatusSent.end(); ++it )
				if ( !statuses.count( it->first ) )
				{
					DOOR_ENTRY entry = { DOOR_ENTRY_STATUS_GONE, it->first, 0, 0 };
					entries.push_back( entry );
				}
			for ( std::map<INT32, UINT64>::iterator it = gLockSent.begin(); it != gLockSent.end(); ++it )
				if ( !locks.count( it->first ) )
				{
					DOOR_ENTRY entry = { DOOR_ENTRY_LOCK_GONE, it->first, 0, 0 };
					entries.push_back( entry );
				}
		}
		gStatusSent.swap( statuses );
		gLockSent.swap( locks );
		gfDoorsFull = FALSE;
		gfDoorsRepair = FALSE;
		if ( entries.empty() && !fFull )
			return;
		if ( entries.size() > DOOR_MAX_ENTRIES )
		{
			Log( "host: %u door entries, more than %u: only the first sent", (UINT32)entries.size(), DOOR_MAX_ENTRIES );
			entries.resize( DOOR_MAX_ENTRIES );
		}

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_DOOR, uiSeq );
		msg.U8( fRepair ? 2 : fFull ? 1 : 0 );		// 2: a full list for a repair
		msg.U16( (UINT16)entries.size() );
		for ( size_t k = 0; k < entries.size(); k++ )
		{
			msg.U8( entries[k].ubKind );
			msg.U32( (UINT32)entries[k].sGridNo );
			if ( entries[k].ubKind == DOOR_ENTRY_STATUS )
				msg.U8( entries[k].ubFlags );
			else if ( entries[k].ubKind == DOOR_ENTRY_LOCK )
				for ( int b = 0; b < 7; b++ )
					msg.U8( (UINT8)( entries[k].uiLock >> ( 8 * b ) ) );
		}
		SendToClients( msg );
		Log( "host: seq %u DOOR %u entries%s%s%s%s", uiSeq, (UINT32)entries.size(), fRepair ? ", full list, a repair" : fFull ? ", full list" : "",
			pWhy ? " (" : "", pWhy ? pWhy : "", pWhy ? ")" : "" );
		for ( size_t k = 0; k < entries.size() && k < 24; k++ )
		{
			const DOOR_ENTRY &e = entries[k];
			if ( e.ubKind == DOOR_ENTRY_STATUS )
				Log( "host: seq %u DOOR status at %d: %s", uiSeq, e.sGridNo, FlagsText( e.ubFlags ).c_str() );
			else if ( e.ubKind == DOOR_ENTRY_LOCK )
				Log( "host: seq %u DOOR lock at %d: locked %u, trap %u level %u, lock %u, seen locked %d, seen trapped %d, damage %d",
					uiSeq, e.sGridNo, (UINT32)( e.uiLock & 0xFF ), (UINT32)( ( e.uiLock >> 16 ) & 0xFF ), (UINT32)( ( e.uiLock >> 8 ) & 0xFF ),
					(UINT32)( ( e.uiLock >> 24 ) & 0xFF ), (INT8)( ( e.uiLock >> 32 ) & 0xFF ), (INT8)( ( e.uiLock >> 40 ) & 0xFF ),
					(INT8)( ( e.uiLock >> 48 ) & 0xFF ) );
			else
				Log( "host: seq %u DOOR %s at %d gone", uiSeq, e.ubKind == DOOR_ENTRY_STATUS_GONE ? "status" : "lock", e.sGridNo );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Doors, client

	static void ClientApplyStatus( UINT32 uiSeq, INT32 sGridNo, UINT8 ubFlags )
	{
		STRUCTURE *pStructure = FindStructure( sGridNo, STRUCTURE_ANYDOOR );
		STRUCTURE *pBase = pStructure ? FindBaseStructure( pStructure ) : NULL;
		if ( pBase == NULL )
		{
			Log( "client: seq %u DOOR status at %d: no door structure here", uiSeq, sGridNo );
			return;
		}
		BOOLEAN		fHostOpen = ( ubFlags & DOOR_OPEN ) != 0;
		BOOLEAN		fHostSeenOpen = ( ubFlags & DOOR_PERCEIVED_OPEN ) != 0;
		BOOLEAN		fOpenHere = ( pBase->fFlags & STRUCTURE_OPEN ) != 0;
		DOOR_STATUS	*pStatus = StatusAt( sGridNo );
		UINT8		ubWas = pStatus ? pStatus->ubFlags : 0;
		BOOLEAN		fChanged = FALSE;

		if ( fHostOpen != fOpenHere )
		{
			// The engine's own change: no soldier (no noise, no sound, no flash lights); an animation only when the
			// host's players see the door now (its perceived state follows the real one).
			HandleDoorChangeFromGridNo( NULL, sGridNo, fHostSeenOpen != fHostOpen );
			fChanged = TRUE;
			pStatus = StatusAt( sGridNo );
		}
		if ( pStatus == NULL )
		{
			// A status entry the client has not (the engine adds one at a door's first change).
			ModifyDoorStatus( sGridNo, fHostOpen, fHostSeenOpen );
			pStatus = StatusAt( sGridNo );
			if ( pStatus == NULL )
			{
				Log( "client: seq %u DOOR status at %d: could not add it here", uiSeq, sGridNo );
				return;
			}
		}
		BOOLEAN fBusy = ( pStatus->ubFlags & DOOR_BUSY ) != 0;
		pStatus->ubFlags = (UINT8)( ubFlags | ( fBusy ? DOOR_BUSY : 0 ) );
		if ( !fBusy )
			InternalUpdateDoorGraphicFromStatus( pStatus, TRUE, TRUE );		// the door as the players saw it
		SetRenderFlags( RENDER_FLAG_FULL );
		Log( "client: seq %u DOOR status at %d: %s (was %s, structure %s here%s)", uiSeq, sGridNo, FlagsText( ubFlags ).c_str(),
			FlagsText( ubWas ).c_str(), fOpenHere ? "open" : "closed", fChanged ? ( fBusy ? ", changed, animated" : ", changed" ) : "" );
	}

	static void ClientApplyLock( UINT32 uiSeq, INT32 sGridNo, UINT64 uiLock )
	{
		DOOR	*pDoor = FindDoorInfoAtGridNo( sGridNo );
		DOOR	door;
		BOOLEAN	fNew = ( pDoor == NULL );
		if ( pDoor )
			door = *pDoor;
		else
		{
			memset( &door, 0, sizeof(door) );
			door.sGridNo = sGridNo;
		}
		UINT64 uiWas = fNew ? 0 : LockValue( door );
		door.fLocked = (BOOLEAN)( uiLock & 0xFF );
		door.ubTrapLevel = (UINT8)( ( uiLock >> 8 ) & 0xFF );
		door.ubTrapID = (UINT8)( ( uiLock >> 16 ) & 0xFF );
		door.ubLockID = (UINT8)( ( uiLock >> 24 ) & 0xFF );
		door.bPerceivedLocked = (INT8)( ( uiLock >> 32 ) & 0xFF );
		door.bPerceivedTrapped = (INT8)( ( uiLock >> 40 ) & 0xFF );
		door.bLockDamage = (INT8)( ( uiLock >> 48 ) & 0xFF );
		if ( fNew )
			AddDoorInfoToTable( &door );
		else
			*pDoor = door;
		if ( fNew || uiWas != uiLock )
			Log( "client: seq %u DOOR lock at %d: locked %u, seen locked %d, damage %d%s", uiSeq, sGridNo, (UINT32)door.fLocked,
				door.bPerceivedLocked, door.bLockDamage, fNew ? " (new here)" : "" );
	}

	static void ClientApplyDoor( CoopReader &msg )
	{
		UINT8	ubFull = msg.U8();
		UINT16	usCount = msg.U16();
		std::map<INT32, BOOLEAN> statuses, locks;

		if ( !msg.OK() )
			return;
		if ( !gfWorldLoaded )
		{
			Log( "client: seq %u DOOR: no world here", msg.Seq() );
			return;
		}
		for ( UINT16 n = 0; n < usCount; n++ )
		{
			UINT8	ubKind = msg.U8();
			INT32	sGridNo = (INT32)msg.U32();
			if ( ubKind == DOOR_ENTRY_STATUS )
			{
				UINT8 ubFlags = msg.U8();
				if ( !msg.OK() )
					break;
				statuses[ sGridNo ] = TRUE;
				DOOR_STATUS *pStatus = StatusAt( sGridNo );
				if ( pStatus == NULL || StatusValue( *pStatus ) != ubFlags )
				{
					if ( ubFull == 2 )		// a repair says what it changes (a difference is a bug to find)
						Log( "client: seq %u REPAIR door status at %d: %s here, %s on the host", msg.Seq(), sGridNo,
							pStatus ? FlagsText( StatusValue( *pStatus ) ).c_str() : "none", FlagsText( ubFlags ).c_str() );
					ClientApplyStatus( msg.Seq(), sGridNo, ubFlags );
				}
			}
			else if ( ubKind == DOOR_ENTRY_LOCK )
			{
				UINT64 uiLock = 0;
				for ( int b = 0; b < 7; b++ )
					uiLock |= (UINT64)msg.U8() << ( 8 * b );
				if ( !msg.OK() )
					break;
				locks[ sGridNo ] = TRUE;
				if ( ubFull == 2 )
				{
					DOOR *pDoor = FindDoorInfoAtGridNo( sGridNo );
					if ( pDoor == NULL || LockValue( *pDoor ) != uiLock )
						Log( "client: seq %u REPAIR door lock at %d: %014llx here, %014llx on the host", msg.Seq(), sGridNo,
							pDoor ? LockValue( *pDoor ) : 0ULL, uiLock );
				}
				ClientApplyLock( msg.Seq(), sGridNo, uiLock );
			}
			else if ( ubKind == DOOR_ENTRY_LOCK_GONE )
			{
				if ( FindDoorInfoAtGridNo( sGridNo ) )
				{
					RemoveDoorInfoFromTable( sGridNo );
					Log( "client: seq %u DOOR lock at %d removed", msg.Seq(), sGridNo );
				}
			}
			else if ( ubKind == DOOR_ENTRY_STATUS_GONE )
				Log( "client: seq %u DOOR status at %d gone on the host (kept here: the engine never removes one)", msg.Seq(), sGridNo );
			else
			{
				Log( "client: seq %u DOOR: unknown entry kind %u", msg.Seq(), ubKind );
				return;
			}
		}
		if ( ubFull )
		{
			// A full list: what the host has not goes (lock entries; status entries only logged).
			std::vector<INT32> gone;
			for ( UINT32 i = 0; DoorTable && i < gubNumDoors; i++ )
				if ( !locks.count( DoorTable[i].sGridNo ) )
					gone.push_back( DoorTable[i].sGridNo );
			for ( size_t i = 0; i < gone.size(); i++ )
			{
				RemoveDoorInfoFromTable( gone[i] );
				Log( "client: seq %u %sDOOR lock at %d removed (not on the host)", msg.Seq(), ubFull == 2 ? "REPAIR " : "", gone[i] );
			}
			for ( UINT32 i = 0; gpDoorStatus && i < gubNumDoorStatus; i++ )
				if ( !statuses.count( gpDoorStatus[i].sGridNo ) )
					Log( "client: seq %u DOOR status at %d is not on the host", msg.Seq(), gpDoorStatus[i].sGridNo );
		}
		Log( "client: seq %u DOOR %u entries%s", msg.Seq(), usCount, ubFull == 2 ? ", full list, a repair" : ubFull ? ", full list" : "" );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Map changes

	// every record has the host's number (its count after it). The client keeps the records it applied by number
	// (since the last sync's values: guiMapBase), so the check finds which numbers it misses, the host sends exactly those
	// (MAP_FIX), and the count and hash are taken over the records in the host's order on both sides. A record a client
	// misses is a bug to find; the repair is the safety net. A record cannot be taken back: a client with a record the host
	// has not, or with the same numbers but other records, takes the full resync.
	// Open: the check compares the records (count and hash), not the map itself. A
	// check of the map limited to the tiles the records touched would go next to the count and hash: a hash of those
	// tiles' structures and objects (both sides have the same record list after this repair, so the same tile list), a
	// new GLOBAL_ flag in ClientApplyCheck (CoopDesync.cpp), and its repair here (the tile's state, or the full resync).
	static UINT32	guiMapCount = 0;		// host: records sent; client: applied (base + records kept)
	static UINT64	guiMapHash = 14695981039346656037ULL;
	static BOOLEAN	gfMapApplying = FALSE;	// client: applying the host's record (the hook stays quiet)

	struct MAP_LOG_ENTRY
	{
		UINT32		uiNumber;
		INT16		sSectorX, sSectorY;
		INT8		bSectorZ;
		MODIFY_MAP	rec;
	};
#define MAP_LOG_MAX			4096		// host: records kept for a repair
#define MAP_FIX_MAX			256			// numbers per report and per MAP_FIX
	static std::deque<MAP_LOG_ENTRY>		gMapLog;			// host: the records sent, oldest first
	static UINT32							guiMapBase = 0;		// client: the count at the last sync's values
	static UINT64							guiMapBaseHash = 14695981039346656037ULL;
	static std::map<UINT32, MODIFY_MAP>		gMapApplied;		// client: number -> record, numbers above the base
	static UINT8							gubMapSkip = 0;		// client test aid: 1 skip the records from now, 2 skipped one

	static void MapHashBytes( UINT64 &uiHash, const UINT8 *pData, UINT32 uiSize )
	{
		for ( UINT32 i = 0; i < uiSize; i++ )
		{
			uiHash ^= pData[i];
			uiHash *= 1099511628211ULL;
		}
	}

	static void MapHashRecord( const UINT8 *pData, UINT32 uiSize )
	{
		MapHashBytes( guiMapHash, pData, uiSize );
		guiMapCount++;
	}

	// Client: count and hash over the base and the records kept, in the host's order.
	static void ClientMapRecount()
	{
		guiMapCount = guiMapBase + (UINT32)gMapApplied.size();
		guiMapHash = guiMapBaseHash;
		for ( std::map<UINT32, MODIFY_MAP>::iterator it = gMapApplied.begin(); it != gMapApplied.end(); ++it )
			MapHashBytes( guiMapHash, (const UINT8 *)&it->second, sizeof(MODIFY_MAP) );
	}

	static UINT32 MapHashValue()
	{
		return (UINT32)( guiMapHash ^ ( guiMapHash >> 32 ) );
	}

	static const char *KindName( UINT8 ubType )
	{
		switch ( ubType )
		{
			case SLM_OBJECT:				return "object";
			case SLM_STRUCT:				return "struct";
			case SLM_REMOVE_STRUCT:			return "remove struct";
			case SLM_REMOVE_OBJECT:			return "remove object";
			case SLM_REMOVE_ROOF:			return "remove roof";
			case SLM_REMOVE_ONROOF:			return "remove on-roof";
			case SLM_BLOOD_SMELL:			return "blood/smell";
			case SLM_DAMAGED_STRUCT:		return "damaged struct";
			case SLM_EXIT_GRIDS:			return "exit grid";
			case SLM_OPENABLE_STRUCT:		return "openable";
			case SLM_WINDOW_HIT:			return "window hit";
#ifdef JA2UB
			case SLM_REMOVE_EXIT_GRID:		return "remove exit grid";
#endif
			case SLM_MINE_PRESENT:			return "mine";
			case SLM_REMOVE_MINE_PRESENT:	return "remove mine";
			case SLM_DECAL:					return "decal";
			default:						return "other";
		}
	}

	void MapChangeRecorded( const void *pRecord, UINT32 uiSize )
	{
		if ( !IsActive() || uiSize != sizeof(MODIFY_MAP) )
			return;
		const MODIFY_MAP *pMap = (const MODIFY_MAP *)pRecord;
		if ( IsClient() )
		{
			if ( !gfMapApplying && pMap->ubType != SLM_WINDOW_HIT && gfWorldLoaded && ClientSkipsHostLogic() && !SyncClientBusy() )
				Log( "client: map change %s at %d here, not from the host", KindName( pMap->ubType ), pMap->usGridNo );
			return;
		}
		if ( pMap->ubType == SLM_WINDOW_HIT || !HostSends() )
			return;		// WINDOW_HIT carries it; no client: the next sync has it

		UINT32		uiSeq = NextSeq();
		UINT32		uiNumber = guiMapCount + 1;
		CoopWriter	msg( COOP_MSG_MAP_CHANGE, uiSeq );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U32( uiNumber );
		msg.Bytes( (const UINT8 *)pMap, sizeof(MODIFY_MAP) );
		SendToClients( msg );
		MapHashRecord( (const UINT8 *)pMap, sizeof(MODIFY_MAP) );
		MAP_LOG_ENTRY entry;
		entry.uiNumber = uiNumber;
		entry.sSectorX = gWorldSectorX;
		entry.sSectorY = gWorldSectorY;
		entry.bSectorZ = gbWorldSectorZ;
		memcpy( &entry.rec, pMap, sizeof(MODIFY_MAP) );
		gMapLog.push_back( entry );
		if ( gMapLog.size() > MAP_LOG_MAX )
			gMapLog.pop_front();
		Log( "host: seq %u MAP_CHANGE %s at %d, type %u sub %u extra %u (record %u)", uiSeq, KindName( pMap->ubType ), pMap->usGridNo,
			pMap->usImageType, pMap->usSubImageIndex, pMap->ubExtra, guiMapCount );
	}

	// Client: one record of the host, numbered. FALSE: not applied (had it, or the base has it).
	static BOOLEAN ClientApplyRecord( UINT32 uiNumber, const MODIFY_MAP &rec )
	{
		if ( uiNumber <= guiMapBase || gMapApplied.count( uiNumber ) )
			return FALSE;
		MODIFY_MAP copy = rec;
		gfMapApplying = TRUE;
		ApplyMapChangeRecord( &copy );
		gfMapApplying = FALSE;
		gMapApplied[ uiNumber ] = rec;
		// What the live change does after it (HandleOpenableStruct, the explosion code): movement costs and a redraw.
		RecompileLocalMovementCosts( rec.usGridNo );
		InvalidateWorldRedundency();
		SetRenderFlags( RENDER_FLAG_FULL );
		return TRUE;
	}

	static BOOLEAN ClientReadSector( CoopReader &msg, const char *pWhat )
	{
		INT16	sSectorX = (INT16)msg.U16();
		INT16	sSectorY = (INT16)msg.U16();
		INT8	bSectorZ = (INT8)msg.U8();
		if ( !msg.OK() )
			return FALSE;
		if ( !gfWorldLoaded || sSectorX != gWorldSectorX || sSectorY != gWorldSectorY || bSectorZ != gbWorldSectorZ )
		{
			Log( "client: seq %u %s for another sector, skipped", msg.Seq(), pWhat );
			return FALSE;
		}
		return TRUE;
	}

	static void ClientApplyMapChange( CoopReader &msg )
	{
		if ( !ClientReadSector( msg, "MAP_CHANGE" ) )
			return;
		UINT32		uiNumber = msg.U32();
		UINT32		uiLength = 0;
		const UINT8	*pData = msg.Bytes( uiLength, 256 );

		if ( !msg.OK() || uiLength != sizeof(MODIFY_MAP) )
		{
			Log( "client: bad MAP_CHANGE from the host" );
			return;
		}
		MODIFY_MAP rec;
		memcpy( &rec, pData, sizeof(rec) );
		if ( gubMapSkip )
		{
			gubMapSkip = 2;
			Log( "client: /corrupt world map: MAP_CHANGE record %u (%s at %d) not applied here (test aid)", uiNumber, KindName( rec.ubType ),
				rec.usGridNo );
			return;
		}
		if ( !ClientApplyRecord( uiNumber, rec ) )
		{
			Log( "client: seq %u map record %u from MAP_CHANGE (%s, tile %d): had it already, not applied again", msg.Seq(), uiNumber,
				KindName( rec.ubType ), rec.usGridNo );
			return;
		}
		ClientMapRecount();
		Log( "client: seq %u MAP_CHANGE %s at %d (record %u)", msg.Seq(), KindName( rec.ubType ), rec.usGridNo, uiNumber );
	}

	// Client, at a check: the host's numbers up to its count that are not here. The test aid's skipping ends at
	// the first check after it skipped a record.
	void MapStateMissing( UINT32 uiHostCount, std::vector<UINT32> &missing )
	{
		missing.clear();
		if ( gubMapSkip == 2 )
		{
			gubMapSkip = 0;
			Log( "client: /corrupt world map: skipping ends at this check" );
		}
		for ( UINT32 n = guiMapBase + 1; n <= uiHostCount && missing.size() < MAP_FIX_MAX; n++ )
			if ( !gMapApplied.count( n ) )
				missing.push_back( n );
	}

	// Host: a client misses these records (numbers from its report). TRUE: sent as MAP_FIX; FALSE: they cannot be
	// sent this way (logged why): the caller takes the full resync.
	BOOLEAN MapStateSendFix( UINT8 ubPlayer, const std::vector<UINT32> &missing )
	{
		if ( missing.empty() )
		{
			Log( "host: map records to %s: the same numbers, other records (a record cannot be taken back)", PlayerName( ubPlayer ).c_str() );
			return FALSE;
		}
		std::map<UINT32, const MAP_LOG_ENTRY *> byNumber;
		for ( size_t k = 0; k < gMapLog.size(); k++ )
			byNumber[ gMapLog[k].uiNumber ] = &gMapLog[k];
		std::vector<const MAP_LOG_ENTRY *> fix;
		for ( size_t k = 0; k < missing.size(); k++ )
		{
			std::map<UINT32, const MAP_LOG_ENTRY *>::iterator it = byNumber.find( missing[k] );
			if ( it == byNumber.end() || it->second->sSectorX != gWorldSectorX || it->second->sSectorY != gWorldSectorY ||
				it->second->bSectorZ != gbWorldSectorZ )
			{
				Log( "host: map record %u for %s: not kept here for this sector", missing[k], PlayerName( ubPlayer ).c_str() );
				return FALSE;
			}
			fix.push_back( it->second );
		}
		// The client applied the later records already. A later record on the same tile as a missing one would then come
		// before it there: the map could differ in a way the records' hash does not show.
		std::set<UINT32> missingSet( missing.begin(), missing.end() );
		for ( size_t k = 0; k < fix.size(); k++ )
			for ( size_t j = 0; j < gMapLog.size(); j++ )
				if ( gMapLog[j].uiNumber > fix[k]->uiNumber && !missingSet.count( gMapLog[j].uiNumber ) &&
					gMapLog[j].rec.usGridNo == fix[k]->rec.usGridNo )
				{
					Log( "host: map record %u at %d for %s: the later record %u on that tile came first there", fix[k]->uiNumber,
						fix[k]->rec.usGridNo, PlayerName( ubPlayer ).c_str(), gMapLog[j].uiNumber );
					return FALSE;
				}

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_MAP_FIX, uiSeq );
		msg.U16( (UINT16)gWorldSectorX );
		msg.U16( (UINT16)gWorldSectorY );
		msg.U8( (UINT8)gbWorldSectorZ );
		msg.U32( guiMapCount );
		msg.U32( MapHashValue() );
		msg.U16( (UINT16)fix.size() );
		std::string sList;
		for ( size_t k = 0; k < fix.size(); k++ )
		{
			msg.U32( fix[k]->uiNumber );
			msg.Bytes( (const UINT8 *)&fix[k]->rec, sizeof(MODIFY_MAP) );
			if ( k < 12 )
				sList += " " + std::to_string( fix[k]->uiNumber ) + ":" + KindName( fix[k]->rec.ubType ) + "@" + std::to_string( fix[k]->rec.usGridNo );
		}
		if ( SyncHostHoldsWorldEvent( msg ) )
		{
			Log( "host: MAP_FIX not sent (a sector change is under way; the sync after it has the map)" );
			return TRUE;
		}
		SendToPlayer( ubPlayer, msg );
		Log( "host: seq %u MAP_FIX to %s: %u records%s%s (count %u, hash %08x)", uiSeq, PlayerName( ubPlayer ).c_str(), (UINT32)fix.size(),
			sList.c_str(), fix.size() > 12 ? " ..." : "", guiMapCount, MapHashValue() );
		return TRUE;
	}

	static void ClientApplyMapFix( CoopReader &msg )
	{
		if ( !ClientReadSector( msg, "MAP_FIX" ) )
			return;
		UINT32 uiHostCount = msg.U32();
		UINT32 uiHostHash = msg.U32();
		UINT16 usCount = msg.U16();
		UINT32 uiApplied = 0;
		for ( UINT16 n = 0; n < usCount && msg.OK(); n++ )
		{
			UINT32		uiNumber = msg.U32();
			UINT32		uiLength = 0;
			const UINT8	*pData = msg.Bytes( uiLength, 256 );
			if ( !msg.OK() || uiLength != sizeof(MODIFY_MAP) )
				break;
			MODIFY_MAP rec;
			memcpy( &rec, pData, sizeof(rec) );
			if ( ClientApplyRecord( uiNumber, rec ) )
			{
				uiApplied++;
				Log( "client: seq %u REPAIR map record %u (%s at %d): missing here; applied", msg.Seq(), uiNumber, KindName( rec.ubType ),
					rec.usGridNo );
			}
			else
				Log( "client: seq %u REPAIR map record %u (%s at %d): here already, not applied again", msg.Seq(), uiNumber,
					KindName( rec.ubType ), rec.usGridNo );
		}
		if ( !msg.OK() )
			Log( "client: bad MAP_FIX from the host" );
		ClientMapRecount();
		BOOLEAN fSame = ( guiMapCount == uiHostCount && MapHashValue() == uiHostHash );
		DesyncCountRepair( fSame );
		Log( "client: seq %u MAP_FIX %u records, %u applied; records %u here, %u on the host; hash %08x, host %08x: %s", msg.Seq(), usCount,
			uiApplied, guiMapCount, uiHostCount, MapHashValue(), uiHostHash, fSame ? "matches the host" : "STILL DIFFERS" );
	}

	// Host: the values a sync carries (the raw running hash: the client continues it).
	void MapChangesSyncValues( UINT32 &uiCount, UINT64 &uiHash )
	{
		uiCount = guiMapCount;
		uiHash = guiMapHash;
	}

	// Client test aid ("/corrupt world door <x> <y>" and "/corrupt world map").
	BOOLEAN MapStateCorrupt( const std::string &sKind, INT32 sGridNo )
	{
		if ( sKind == "map" )
		{
			gubMapSkip = 1;
			Log( "client: /corrupt world map: the next map change records are not applied here (until a check after one)" );
			return TRUE;
		}
		if ( sKind != "door" )
			return FALSE;
		DOOR *pDoor = FindDoorInfoAtGridNo( sGridNo );
		if ( pDoor != NULL )
		{
			pDoor->fLocked = !pDoor->fLocked;
			Log( "client: /corrupt world door at %d: lock entry locked -> %u here", sGridNo, (UINT32)pDoor->fLocked );
			return TRUE;
		}
		DOOR_STATUS *pStatus = StatusAt( sGridNo );
		if ( pStatus != NULL )
		{
			pStatus->ubFlags ^= DOOR_PERCEIVED_OPEN;
			Log( "client: /corrupt world door at %d: status -> %s here", sGridNo, FlagsText( pStatus->ubFlags ).c_str() );
			return TRUE;
		}
		ShowStatus( "/corrupt world door: no door at %d.", sGridNo );
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Revealed tiles (roofs, cave fog, explored map; see the top)

	#define TILE_REVEALED	1
	#define TILE_MINE		2		// MAPELEMENT_PLAYER_MINE_PRESENT: a mine the players know (planted, spotted, flagged)
	static std::vector<UINT8>	gRevealSent;		// host: per tile, what the clients have (TILE_*)
	static INT32				giRevealSector = -1;	// host: the sector gRevealSent belongs to
	static UINT32				guiLastRevealScan = 0;

	static INT32 RevealSectorKey()
	{
		return ( (INT32)gWorldSectorX << 16 ) | ( (INT32)gWorldSectorY << 8 ) | (UINT8)gbWorldSectorZ;
	}

	static void RevealCurrent( std::vector<UINT8> &revealed )
	{
		revealed.assign( WORLD_MAX, 0 );
		for ( INT32 i = 0; i < WORLD_MAX; i++ )
			if ( gpWorldLevelData[i].uiFlags & MAPELEMENT_REVEALED )
				revealed[i] = TILE_REVEALED;
		// The mine flag is set and cleared directly in many places of the engine: scanned with the revealed tiles.
		for ( INT32 i = 0; i < WORLD_MAX; i++ )
			if ( gpWorldLevelData[i].uiFlags & MAPELEMENT_PLAYER_MINE_PRESENT )
				revealed[i] |= TILE_MINE;
	}

	static void HostScanReveal( BOOLEAN fNow, const char *pWhy )
	{
		UINT32 uiNow = GetTickCount();
		if ( !HostSends() || gpWorldLevelData == NULL )
			return;
		if ( !fNow && uiNow - guiLastRevealScan < REVEAL_INTERVAL )
			return;
		guiLastRevealScan = uiNow;

		std::vector<UINT8> revealed;
		RevealCurrent( revealed );
		if ( giRevealSector != RevealSectorKey() || gRevealSent.size() != revealed.size() )
		{
			// Another sector (or the first scan): its state reaches the clients with the sector's sync (the save).
			Log( "host: revealed tiles: new sector, %s takes them as the clients' state", pWhy ? pWhy : "the scan" );
			gRevealSent.swap( revealed );
			giRevealSector = RevealSectorKey();
			return;
		}

		// Runs of tiles newly revealed. A tile that lost the flag (only a load clears it) is noted, not sent.
		std::vector< std::pair<INT32, UINT16> >	runs;
		UINT32									uiTiles = 0;
		std::vector< std::pair<INT32, UINT8> >	mines;		// tiles whose mine flag changed
		for ( INT32 i = 0; i < (INT32)revealed.size(); i++ )
		{
			if ( ( revealed[i] ^ gRevealSent[i] ) & TILE_MINE )
				mines.push_back( std::make_pair( i, (UINT8)( ( revealed[i] & TILE_MINE ) ? 1 : 0 ) ) );
			if ( !( revealed[i] & TILE_REVEALED ) || ( gRevealSent[i] & TILE_REVEALED ) )
				continue;
			if ( !runs.empty() && runs.back().first + runs.back().second == i && runs.back().second < 0xFFFF )
				runs.back().second++;
			else
				runs.push_back( std::make_pair( i, (UINT16)1 ) );
			uiTiles++;
		}
		gRevealSent.swap( revealed );
		if ( !mines.empty() )
		{
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_MINE_FLAGS, uiSeq );
			msg.U16( (UINT16)mines.size() );
			for ( size_t k = 0; k < mines.size() && k < 0xFFFF; k++ )
			{
				msg.U32( (UINT32)mines[k].first );
				msg.U8( mines[k].second );
			}
			SendToClients( msg );
			Log( "host: seq %u MINE_FLAGS %u tiles, first %d -> %u", uiSeq, (UINT32)mines.size(), mines[0].first, mines[0].second );
		}
		if ( runs.empty() )
			return;

		for ( size_t uiFirst = 0; uiFirst < runs.size(); uiFirst += REVEAL_MAX_RUNS )
		{
			size_t		uiEnd = (std::min)( runs.size(), uiFirst + (size_t)REVEAL_MAX_RUNS );
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_REVEAL, uiSeq );
			msg.U16( (UINT16)( uiEnd - uiFirst ) );
			for ( size_t k = uiFirst; k < uiEnd; k++ )
			{
				msg.U32( (UINT32)runs[k].first );
				msg.U16( runs[k].second );
			}
			SendToClients( msg );
			Log( "host: seq %u REVEAL runs %u-%u of %u (%u tiles in all), first at %d%s%s%s", uiSeq, (UINT32)uiFirst + 1, (UINT32)uiEnd,
				(UINT32)runs.size(), uiTiles, runs[uiFirst].first, pWhy ? " (" : "", pWhy ? pWhy : "", pWhy ? ")" : "" );
		}
	}

	static void ClientApplyMineFlags( CoopReader &msg )
	{
		UINT16 usCount = msg.U16();
		std::vector< std::pair<INT32, UINT8> > mines;
		for ( UINT16 k = 0; k < usCount && msg.OK(); k++ )
		{
			INT32 sGridNo = (INT32)msg.U32();
			mines.push_back( std::make_pair( sGridNo, msg.U8() ) );
		}
		if ( !msg.OK() || !gfWorldLoaded || gpWorldLevelData == NULL )
		{
			Log( "client: seq %u MINE_FLAGS: %s", msg.Seq(), msg.OK() ? "no world loaded, dropped" : "bad" );
			return;
		}
		for ( size_t k = 0; k < mines.size(); k++ )
		{
			if ( mines[k].first < 0 || mines[k].first >= WORLD_MAX )
				continue;
			if ( mines[k].second )
				gpWorldLevelData[ mines[k].first ].uiFlags |= MAPELEMENT_PLAYER_MINE_PRESENT;
			else
				gpWorldLevelData[ mines[k].first ].uiFlags &= ~( MAPELEMENT_PLAYER_MINE_PRESENT );
			Log( "client: seq %u MINE_FLAGS tile %d -> %u", msg.Seq(), mines[k].first, mines[k].second );
		}
	}

	static void ClientApplyReveal( CoopReader &msg )
	{
		UINT16 usRuns = msg.U16();
		std::vector< std::pair<INT32, UINT16> > runs;
		for ( UINT16 k = 0; k < usRuns; k++ )
		{
			INT32	iStart = (INT32)msg.U32();
			UINT16	usCount = msg.U16();
			runs.push_back( std::make_pair( iStart, usCount ) );
		}
		if ( !msg.OK() )
		{
			Log( "client: bad REVEAL from the host" );
			return;
		}
		if ( !gfWorldLoaded || gpWorldLevelData == NULL )
		{
			Log( "client: seq %u REVEAL: no world loaded, dropped", msg.Seq() );
			return;
		}

		UINT32					uiTiles = 0, uiNew = 0, uiBad = 0;
		std::map<UINT16, INT32>	rooms;		// hidden room with a tile new here -> that tile
		for ( size_t k = 0; k < runs.size(); k++ )
			for ( INT32 i = runs[k].first; i < runs[k].first + (INT32)runs[k].second; i++ )
			{
				if ( i < 0 || i >= WORLD_MAX )
				{
					uiBad++;
					continue;
				}
				uiTiles++;
				if ( gpWorldLevelData[i].uiFlags & MAPELEMENT_REVEALED )
					continue;
				uiNew++;
				// As RevealRoofsAndItems (fov.cpp): a hidden structure shows once its tile is revealed.
				BOOLEAN fHiddenStructVisible;
				if ( DoesGridNoContainHiddenStruct( i, &fHiddenStructVisible ) && !fHiddenStructVisible )
				{
					gpWorldLevelData[i].uiFlags |= MAPELEMENT_REDRAW;
					SetRenderFlags( RENDER_FLAG_MARKED );
					RecompileLocalMovementCosts( i );
				}
				gpWorldLevelData[i].uiFlags |= MAPELEMENT_REVEALED;
				if ( gfCaves )
					RemoveFogFromGridNo( i );
				UINT16 usRoom;
				if ( InAHiddenRoom( i, &usRoom ) && rooms.find( usRoom ) == rooms.end() )
					rooms[ usRoom ] = i;
			}
		std::string sRooms;
		for ( std::map<UINT16, INT32>::iterator it = rooms.begin(); it != rooms.end(); ++it )
		{
			RemoveRoomRoof( it->second, it->first, NULL );		// no soldier: no quote; its item part is gated here
			char zRoom[16];
			_snprintf( zRoom, sizeof(zRoom), " %u", (UINT32)it->first );
			zRoom[ sizeof(zRoom) - 1 ] = '\0';
			sRooms += zRoom;
		}
		if ( uiNew > 0 )
			SetRenderFlags( RENDER_FLAG_FULL );
		Log( "client: seq %u REVEAL %u tiles, %u new here, roofs removed:%s%s", msg.Seq(), uiTiles, uiNew, sRooms.empty() ? " none" : sRooms.c_str(),
			uiBad ? " (tiles outside the map skipped)" : "" );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Both

	void MapStateUpdate()
	{
		if ( IsHost() )
		{
			HostScanDoors( FALSE, NULL );
			HostScanReveal( FALSE, NULL );
		}
	}

	void MapStateFlush()
	{
		if ( IsHost() )
		{
			HostScanDoors( TRUE, NULL );
			HostScanReveal( TRUE, NULL );
		}
	}

	void MapStateSyncTaken()
	{
		if ( !IsHost() )
			return;
		HostScanDoors( TRUE, "sync" );		// for the clients that do not load it (older than the snapshot)
		CurrentStatuses( gStatusSent );
		CurrentLocks( gLockSent );
		gfDoorsFull = FALSE;
		HostScanReveal( TRUE, "sync" );	// the same; the loading client has them in the save
#ifndef JA2UB
		// Base JA2's meanwhile scene (the scene's room roof stayed on the client): a save taken in a scene
		// does not write the scene map's temp data (Tactical Save.cpp SaveCurrentSectorsInformationToTempItemFile:
		// "if( gfWasInMeanwhile ) { //Don't save a temp file for the meanwhile scene map."), and the revealed tiles are
		// in it (SaveBloodSmellAndRevealedStatesFromMapToTempFile). The loading client gets the scene map with nothing
		// revealed, so the host takes "nothing revealed" as the clients' state: its next scan (after this snapshot)
		// sends every revealed tile as REVEAL (the room the scene's NPCs see: RevealRoofsAndItems skips only enemies
		// and vehicles). A client that does not load this sync gets tiles it has: harmless.
		if ( AreInMeanwhile() && gpWorldLevelData != NULL )
		{
			gRevealSent.assign( WORLD_MAX, 0 );
			giRevealSector = RevealSectorKey();
			Log( "host: revealed tiles: a meanwhile scene's sync has none of them: all go out as REVEAL" );
		}
#endif
	}

	void MapStateResendDoors( const char *pWhy )
	{
		if ( !IsHost() )
			return;
		gfDoorsFull = TRUE;
		gfDoorsRepair = TRUE;
		Log( "host: doors sent again as a full list (%s)", pWhy );
	}

	UINT32 MapStateDoorHash()
	{
		std::map<INT32, UINT8>	statuses;
		std::map<INT32, UINT64>	locks;
		CurrentStatuses( statuses );
		CurrentLocks( locks );
		UINT64 uiHash = 14695981039346656037ULL;
		for ( std::map<INT32, UINT8>::iterator it = statuses.begin(); it != statuses.end(); ++it )
		{
			UINT8 bytes[] = { (UINT8)it->first, (UINT8)( it->first >> 8 ), (UINT8)( it->first >> 16 ), (UINT8)( it->first >> 24 ), it->second };
			for ( size_t i = 0; i < sizeof(bytes); i++ ) { uiHash ^= bytes[i]; uiHash *= 1099511628211ULL; }
		}
		uiHash ^= 0xFF; uiHash *= 1099511628211ULL;
		for ( std::map<INT32, UINT64>::iterator it = locks.begin(); it != locks.end(); ++it )
		{
			for ( int b = 0; b < 4; b++ ) { uiHash ^= (UINT8)( it->first >> ( 8 * b ) ); uiHash *= 1099511628211ULL; }
			for ( int b = 0; b < 7; b++ ) { uiHash ^= (UINT8)( it->second >> ( 8 * b ) ); uiHash *= 1099511628211ULL; }
		}
		return (UINT32)( uiHash ^ ( uiHash >> 32 ) );
	}

	std::string MapStateDoorText()
	{
		char zText[64];
		_snprintf( zText, sizeof(zText), "%u door statuses, %u lock entries", (UINT32)gubNumDoorStatus, (UINT32)gubNumDoors );
		zText[ sizeof(zText) - 1 ] = '\0';
		return zText;
	}

	void MapStateMapValues( UINT32 &uiCount, UINT32 &uiHash )
	{
		uiCount = guiMapCount;
		uiHash = MapHashValue();
	}

	// Client: after loading a sync, the host's values at the save.
	void MapChangesSyncLoaded( UINT32 uiCount, UINT64 uiHash )
	{
		guiMapBase = uiCount;
		guiMapBaseHash = uiHash;
		gMapApplied.clear();
		ClientMapRecount();
		Log( "client: map changes: %u records on the host at the sync", uiCount );
	}

	void MapStateStop()
	{
		gRevealSent.clear();
		giRevealSector = -1;
		gStatusSent.clear();
		gLockSent.clear();
		gfDoorsFull = TRUE;
		gfMapApplying = FALSE;
		gfDoorsRepair = FALSE;
		guiMapCount = 0;
		guiMapHash = 14695981039346656037ULL;
		gMapLog.clear();
		guiMapBase = 0;
		guiMapBaseHash = 14695981039346656037ULL;
		gMapApplied.clear();
		gubMapSkip = 0;
	}

	BOOLEAN MapStateClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_DOOR:			ClientApplyDoor( msg );			return TRUE;
			case COOP_MSG_MAP_CHANGE:	ClientApplyMapChange( msg );	return TRUE;
			case COOP_MSG_MAP_FIX:		ClientApplyMapFix( msg );		return TRUE;
			case COOP_MSG_REVEAL:		ClientApplyReveal( msg );		return TRUE;
			case COOP_MSG_MINE_FLAGS:	ClientApplyMineFlags( msg );	return TRUE;
			default:					return FALSE;
		}
	}
}
