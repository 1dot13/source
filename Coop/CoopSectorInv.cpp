#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "GameSettings.h"
#include "Handle Items.h"
#include "Handle UI.h"
#include "Interface.h"
#include "Interface Control.h"
#include "Interface Cursors.h"
#include "Interface Items.h"
#include "Interface Panels.h"
#include "input.h"
#include "english.h"
#include "Isometric Utils.h"
#include "Item Types.h"
#include "Items.h"
#include "finances.h"
#include "Game Clock.h"
#include "LaptopSave.h"
#include "LOS.h"
#include "Map Information.h"
#include "message.h"
#include "MessageBoxScreen.h"
#include "opplist.h"
#include "Overhead.h"
#include "PATHAI.H"
#include "physics.h"
#include "Points.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier macros.h"
#include "Soldier Profile.h"
#include "Text.h"
#include "Weapons.h"
#include "worlddef.h"
#include "worldman.h"
#include "World Items.h"
#include "Tactical Save.h"
#include "Squads.h"
#include "Keys.h"
#include "Explosion Control.h"
#include "strategicmap.h"
#include "Map Screen Interface Map Inventory.h"
#include "Map Screen Interface.h"
#include "Map Screen Interface Map.h"

// the shared session list. The engine's sector inventory is a copy of the sector's items (BuildStashForSelectedSector, sorted at
// every open); clicks change only the copy (PlaceObjectInInventoryStash) and the close writes it back over the world
// (SaveSeenAndUnseenItems: TrashWorldItems + RefreshItemPools, or UpdateWorldItems). In co-op the host keeps one list
// per sector while any player has that sector's inventory open (a session): built and sorted as the engine does at the
// first open, each slot linked to its world item (loaded sector) or written back after each change (another sector).
// Every player's stash is a view of it (pInventoryPoolList built from it; a filter shows the matching slots only and
// maps view slots to shared slots). Commands name the shared slot (CMD_ITEM_MOVE); the host changes the list and the
// world items together and sends the changed slots (SECTOR_LIST) to everyone viewing that sector. The close no longer
// writes anything back. The host's own clicks run the same take and place code at once (its cursor holds what it took,
// out of the world, as a client's holder).
//
//   CMD_SECTOR_VIEW (client -> host): x, y, z, open (1) / close (0)
//   SECTOR_LIST (host -> client): x, y, z, version, full (1: the whole list, the first part clears), part, parts,
//     hash (the list's after this version), count, then per entry: slot, exists, [tile, level, flags, height,
//     visible, soldier, object bytes]

extern BOOLEAN		fShowMapInventoryPool;
extern BOOLEAN		fMapPanelDirty;
extern UINT16		sSelMapX;
extern UINT16		sSelMapY;
extern INT32		iCurrentMapSectorZ;
extern std::vector<WORLDITEM>	pInventoryPoolList;
extern UINT32		uiNumberOfUnSeenItems;
extern INT32		iCurrentInventoryPoolPage;
extern INT32		iLastInventoryPoolPage;
extern INT32		giDesiredNumMapInventorySlots;
extern UINT32		guiMapInventoryFilter;
extern WorldItems	gAllWorldItems;
INT32 MapScreenSectorInventoryCompare( const void *pNum1, const void *pNum2 );
BOOLEAN ItemDescHeadlessRun( UINT8 ubKind, INT32 iArg, SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, UINT8 ubStatusIndex, OBJECTTYPE *pParent, UINT32 uiScreen );
void SetLastTimePlayerWasInSector( INT16 sSectorX, INT16 sSectorY, INT8 bSectorZ );
// The sector inventory's sort buttons (Map Screen Interface Map Inventory.cpp), run by the host on a shared list.
void SortSectorInventoryAmmo( bool useBoxes );
void SortSectorInventoryEjectAmmo();
void SortSectorInventoryEmptyLBE();
void SortSectorInventorySeparateAttachments();
void SortSectorInventoryStackAndMerge( bool ammoOnly );

#define SLOT_NONE				0xFFFFFFFF
#define LIST_PART_ENTRIES		64

namespace coop
{
	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Shared helpers

	// What the stash lists (IsMapScreenWorldItemVisibleInMapInventory without the player's filter).
	static BOOLEAN Listed( WORLDITEM &w )
	{
		return w.fExists && w.bVisible == 1 && w.object.exists() && w.object.usItem != SWITCH && w.object.usItem != ACTION_ITEM &&
			w.object[0]->data.bTrap <= 0;
	}

	static BOOLEAN SlotUsed( WORLDITEM &w )
	{
		return w.fExists && w.object.exists();
	}

	static WORLDITEM EmptyEntry()
	{
		WORLDITEM w;
		w.fExists = FALSE;
		w.usFlags = 0;
		w.object.initialize();
		return w;
	}

	static UINT32 Mix( UINT32 h, UINT32 v )
	{
		return ( h ^ v ) * 16777619u;
	}

	static UINT32 SlotHash( WORLDITEM &w )
	{
		if ( !SlotUsed( w ) )
			return 0;
		UINT32 h = 2166136261u;
		h = Mix( h, GroupsObjectHash( w.object ) );
		h = Mix( h, (UINT32)w.sGridNo );
		h = Mix( h, w.ubLevel );
		h = Mix( h, w.usFlags );
		h = Mix( h, (UINT8)w.bVisible );
		return h ? h : 1;
	}

	static UINT32 ListHash( std::vector<WORLDITEM> &list )
	{
		UINT32 h = 2166136261u;
		for ( size_t i = 0; i < list.size(); i++ )
		{
			UINT32 s = SlotHash( list[i] );
			if ( s )
				h = Mix( Mix( h, (UINT32)i ), s );
		}
		return h;
	}

	static void TrimList( std::vector<WORLDITEM> &list )
	{
		while ( !list.empty() && !SlotUsed( list.back() ) )
			list.pop_back();
	}

	static BOOLEAN IsLoaded( INT16 sX, INT16 sY, INT8 bZ )
	{
		return gfWorldLoaded && sX == gWorldSectorX && sY == gWorldSectorY && bZ == gbWorldSectorZ;
	}

	static std::string SectorText( INT16 sX, INT16 sY, INT8 bZ )
	{
		char z[32];
		_snprintf( z, sizeof(z) - 1, "%d,%d,%d", sX, sY, bZ );
		z[ sizeof(z) - 1 ] = '\0';
		return z;
	}

	// The engine's open sort (SortSectorInventory: MapScreenSectorInventoryCompare) on the order of the entries.
	static void SortEntries( std::vector<WORLDITEM> &items, std::vector<INT32> *pWorld )
	{
		std::vector<size_t> order( items.size() );
		for ( size_t i = 0; i < order.size(); i++ )
			order[i] = i;
		std::stable_sort( order.begin(), order.end(), [&items]( size_t a, size_t b ) {
			return MapScreenSectorInventoryCompare( &items[a], &items[b] ) < 0;
		} );
		std::vector<WORLDITEM>	sorted;
		std::vector<INT32>		world;
		sorted.reserve( items.size() );
		for ( size_t i = 0; i < order.size(); i++ )
		{
			sorted.push_back( items[ order[i] ] );
			if ( pWorld != NULL )
				world.push_back( (*pWorld)[ order[i] ] );
		}
		items.swap( sorted );
		if ( pWorld != NULL )
			pWorld->swap( world );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: the sessions

	struct INV_SESSION
	{
		INT16					sX = 0;
		INT16					sY = 0;
		INT8					bZ = 0;
		BOOLEAN					fLoaded = FALSE;
		std::vector<WORLDITEM>	list;			// the shared list (an empty slot: not SlotUsed)
		std::vector<INT32>		world;			// loaded sector: the world item of each slot (-1: none)
		std::vector<WORLDITEM>	unseen;			// another sector: its items the list does not show (written back after it)
		UINT32					uiStoredHash = 0;	// another sector: its stored list after my last write
		std::set<UINT8>			viewers;
		std::set<UINT8>			needFull;		// players who get the whole list next
		UINT32					uiVersion = 0;
		std::vector<UINT32>		sent;			// the slot hashes the viewers have
		BOOLEAN					fReach = FALSE;	// loaded sector: reachability to compute again (new items)
	};

	static std::vector<INV_SESSION>	gSessions;
	static INT32		giPendingSlot = -1;		// host: the slot the next world item added goes to (a command's placement)
	static INT16		gsPendingX = 0, gsPendingY = 0;
	static INT8			gbPendingZ = 0;
	static BOOLEAN		gfHostDirty = FALSE;	// host: a session changed: publish (and my view built again)
	static DWORD		guiLastReconcile = 0;
	static DWORD		guiLastReach = 0;

	static INV_SESSION *FindSession( INT16 sX, INT16 sY, INT8 bZ )
	{
		for ( size_t i = 0; i < gSessions.size(); i++ )
			if ( gSessions[i].sX == sX && gSessions[i].sY == sY && gSessions[i].bZ == bZ )
				return &gSessions[i];
		return NULL;
	}

	static UINT32 StoredHash( INT16 sX, INT16 sY, INT8 bZ )
	{
		INT32 ii = FindWorldItemSector( sX, sY, bZ );
		if ( ii < 0 )
			return 0;
		UINT32 h = 2166136261u;
		std::vector<WORLDITEM> &items = gAllWorldItems.Items[ ii ];
		for ( UINT32 i = 0; i < gAllWorldItems.NumItems[ ii ] && i < items.size(); i++ )
			if ( items[i].fExists )
				h = Mix( Mix( h, i ), SlotHash( items[i] ) );
		return h;
	}

	static void StoredItems( INT16 sX, INT16 sY, INT8 bZ, std::vector<WORLDITEM> &items )
	{
		items.clear();
		INT32 ii = FindWorldItemSector( sX, sY, bZ );
		if ( ii < 0 )
			return;
		items = gAllWorldItems.Items[ ii ];
		if ( items.size() > gAllWorldItems.NumItems[ ii ] )
			items.resize( gAllWorldItems.NumItems[ ii ] );
	}

	static UINT32 FirstFree( INV_SESSION &s )
	{
		for ( size_t i = 0; i < s.list.size(); i++ )
			if ( !SlotUsed( s.list[i] ) )
				return (UINT32)i;
		return (UINT32)s.list.size();
	}

	static void EnsureSlot( INV_SESSION &s, UINT32 uiSlot )
	{
		if ( uiSlot >= s.list.size() )
		{
			s.list.resize( uiSlot + 1, EmptyEntry() );
			s.world.resize( uiSlot + 1, -1 );
		}
		if ( s.world.size() < s.list.size() )
			s.world.resize( s.list.size(), -1 );
	}

	static void ClearSlot( INV_SESSION &s, UINT32 uiSlot )
	{
		if ( uiSlot < s.list.size() )
			s.list[ uiSlot ] = EmptyEntry();
		if ( uiSlot < s.world.size() )
			s.world[ uiSlot ] = -1;
	}

	// Built as the engine's open does (the listed items, sorted); another sector: the open's cool-down too
	// (HandleSectorCooldownFunctions, written back at once; the engine's own call on the view is skipped in co-op).
	static void BuildSession( INV_SESSION &s )
	{
		s.list.clear();
		s.world.clear();
		s.unseen.clear();
		s.fLoaded = IsLoaded( s.sX, s.sY, s.bZ );
		if ( s.fLoaded )
		{
			HandleAllReachAbleItemsInTheSector( gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
			for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
				if ( Listed( gWorldItems[i] ) )
				{
					s.list.push_back( gWorldItems[i] );
					s.world.push_back( (INT32)i );
				}
			SortEntries( s.list, &s.world );
		}
		else
		{
			std::vector<WORLDITEM> items;
			StoredItems( s.sX, s.sY, s.bZ, items );
			for ( size_t i = 0; i < items.size(); i++ )
			{
				if ( Listed( items[i] ) )
					s.list.push_back( items[i] );
				else if ( items[i].fExists )
					s.unseen.push_back( items[i] );
			}
			SortEntries( s.list, NULL );
			if ( !s.list.empty() )
				HandleSectorCooldownFunctions( s.sX, s.sY, s.bZ, s.list, (UINT32)s.list.size(), TRUE );
			s.world.assign( s.list.size(), -1 );
			std::vector<WORLDITEM> back = s.list;
			back.insert( back.end(), s.unseen.begin(), s.unseen.end() );
			if ( !s.list.empty() )
				UpdateWorldItems( s.sX, s.sY, s.bZ, (UINT32)back.size(), back );
			s.uiStoredHash = StoredHash( s.sX, s.sY, s.bZ );
		}
		s.sent.clear();
		s.needFull.insert( s.viewers.begin(), s.viewers.end() );
		s.uiVersion++;
		gfHostDirty = TRUE;
		Log( "host: sector list %s built (%s): %u entries%s", SectorText( s.sX, s.sY, s.bZ ).c_str(), s.fLoaded ? "the loaded sector" : "another sector",
			(UINT32)s.list.size(), s.fLoaded ? "" : ( ", " + std::to_string( s.unseen.size() ) + " not listed" ).c_str() );
	}

	// Another sector: the list and the items it does not show written back (UpdateWorldItems, as the stash's close).
	static void WriteBack( INV_SESSION &s )
	{
		std::vector<WORLDITEM> back;
		for ( size_t i = 0; i < s.list.size(); i++ )
			if ( SlotUsed( s.list[i] ) )
				back.push_back( s.list[i] );
		back.insert( back.end(), s.unseen.begin(), s.unseen.end() );
		UpdateWorldItems( s.sX, s.sY, s.bZ, (UINT32)back.size(), back );
		s.uiStoredHash = StoredHash( s.sX, s.sY, s.bZ );
	}

	// Loaded sector: the list follows the world items (changed in place, gone, newly listed: into the first gap).
	static void ReconcileLoaded( INV_SESSION &s )
	{
		std::vector<INT32> slotOf( guiNumWorldItems, -1 );
		UINT32 uiGone = 0, uiNew = 0;
		for ( size_t k = 0; k < s.list.size(); k++ )
		{
			INT32 i = k < s.world.size() ? s.world[k] : -1;
			if ( i < 0 )
			{
				if ( SlotUsed( s.list[k] ) )
					ClearSlot( s, (UINT32)k );
				continue;
			}
			if ( (UINT32)i < guiNumWorldItems && (UINT32)i < gWorldItems.size() && Listed( gWorldItems[i] ) && slotOf[i] < 0 )
			{
				s.list[k] = gWorldItems[i];
				slotOf[i] = (INT32)k;
			}
			else
			{
				ClearSlot( s, (UINT32)k );
				uiGone++;
			}
		}
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
			if ( slotOf[i] < 0 && Listed( gWorldItems[i] ) )
			{
				UINT32 k = FirstFree( s );
				EnsureSlot( s, k );
				s.list[k] = gWorldItems[i];
				s.world[k] = (INT32)i;
				uiNew++;
			}
		TrimList( s.list );
		s.world.resize( s.list.size(), -1 );
		if ( uiNew )
			s.fReach = TRUE;
		if ( uiGone || uiNew )
			Log( "host: sector list %s follows the world: %u gone, %u new", SectorText( s.sX, s.sY, s.bZ ).c_str(), uiGone, uiNew );
	}

	// Another sector changed outside the list (a strategic event, a Ctrl+click into it): the slots of items still
	// there stay, the gone ones empty, new ones into the first gaps.
	static void ReconcileOther( INV_SESSION &s )
	{
		UINT32 uiHash = StoredHash( s.sX, s.sY, s.bZ );
		if ( uiHash == s.uiStoredHash )
			return;
		std::vector<WORLDITEM> items;
		StoredItems( s.sX, s.sY, s.bZ, items );
		std::multimap<UINT32, size_t> fresh;
		s.unseen.clear();
		for ( size_t i = 0; i < items.size(); i++ )
		{
			if ( Listed( items[i] ) )
				fresh.insert( std::make_pair( SlotHash( items[i] ), i ) );
			else if ( items[i].fExists )
				s.unseen.push_back( items[i] );
		}
		UINT32 uiGone = 0, uiNew = 0;
		for ( size_t k = 0; k < s.list.size(); k++ )
		{
			if ( !SlotUsed( s.list[k] ) )
				continue;
			std::multimap<UINT32, size_t>::iterator it = fresh.find( SlotHash( s.list[k] ) );
			if ( it != fresh.end() )
				fresh.erase( it );
			else
			{
				ClearSlot( s, (UINT32)k );
				uiGone++;
			}
		}
		for ( std::multimap<UINT32, size_t>::iterator it = fresh.begin(); it != fresh.end(); ++it )
		{
			UINT32 k = FirstFree( s );
			EnsureSlot( s, k );
			s.list[k] = items[ it->second ];
			uiNew++;
		}
		TrimList( s.list );
		s.world.assign( s.list.size(), -1 );
		s.uiStoredHash = uiHash;
		Log( "host: sector list %s: the sector changed outside the list: %u gone, %u new", SectorText( s.sX, s.sY, s.bZ ).c_str(), uiGone, uiNew );
	}

	static void WriteEntry( CoopWriter &msg, UINT32 uiSlot, WORLDITEM &w )
	{
		msg.U32( uiSlot );
		if ( !SlotUsed( w ) )
		{
			msg.U8( 0 );
			return;
		}
		std::vector<UINT8> data;
		if ( !SyncObjectToBytes( w.object, data ) )
			Log( "host: sector list slot %u (item %u) could not be written", uiSlot, w.object.usItem );
		msg.U8( 1 );
		msg.U32( (UINT32)w.sGridNo );
		msg.U8( w.ubLevel );
		msg.U16( w.usFlags );
		msg.U8( (UINT8)w.bRenderZHeightAboveLevel );
		msg.U8( (UINT8)w.bVisible );
		msg.U16( (UINT16)w.soldierID );
		msg.Bytes( data.data(), (UINT32)data.size() );
	}

	static void SendList( UINT8 ubPlayer, INV_SESSION &s, BOOLEAN fFull, const std::vector<UINT32> &slots, UINT32 uiHash )
	{
		UINT16 usParts = (UINT16)( slots.empty() ? 1 : ( slots.size() + LIST_PART_ENTRIES - 1 ) / LIST_PART_ENTRIES );
		for ( UINT16 p = 0; p < usParts; p++ )
		{
			size_t uiFirst = (size_t)p * LIST_PART_ENTRIES, uiEnd = min( slots.size(), uiFirst + LIST_PART_ENTRIES );
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_SECTOR_LIST, uiSeq );
			msg.U16( (UINT16)s.sX );
			msg.U16( (UINT16)s.sY );
			msg.U8( (UINT8)s.bZ );
			msg.U32( s.uiVersion );
			msg.U8( fFull ? 1 : 0 );
			msg.U16( p );
			msg.U16( usParts );
			msg.U32( uiHash );
			msg.U16( (UINT16)( uiEnd - uiFirst ) );
			WORLDITEM empty = EmptyEntry();
			for ( size_t k = uiFirst; k < uiEnd; k++ )
				WriteEntry( msg, slots[k], slots[k] < s.list.size() ? s.list[ slots[k] ] : empty );
			SendToPlayer( ubPlayer, msg );
		}
		Log( "host: SECTOR_LIST %s v%u to %s: %s, %u slots, hash %08x", SectorText( s.sX, s.sY, s.bZ ).c_str(), s.uiVersion,
			PlayerName( ubPlayer ).c_str(), fFull ? "the whole list" : "changed slots", (UINT32)slots.size(), uiHash );
	}

	static void HostViewDirty();

	// The changed slots to the viewers (the whole list to new ones).
	static void Publish( INV_SESSION &s )
	{
		std::vector<UINT32> changed;
		size_t uiMax = max( s.list.size(), s.sent.size() );
		std::vector<UINT32> now( s.list.size() );
		for ( size_t k = 0; k < s.list.size(); k++ )
			now[k] = SlotHash( s.list[k] );
		for ( size_t k = 0; k < uiMax; k++ )
		{
			UINT32 a = k < now.size() ? now[k] : 0, b = k < s.sent.size() ? s.sent[k] : 0;
			if ( a != b )
				changed.push_back( (UINT32)k );
		}
		BOOLEAN fFullAny = FALSE;
		for ( std::set<UINT8>::iterator it = s.needFull.begin(); it != s.needFull.end(); ++it )
			if ( *it != LocalPlayerID() && s.viewers.count( *it ) )
				fFullAny = TRUE;
		if ( changed.empty() && !fFullAny )
		{
			s.needFull.clear();
			return;
		}
		if ( !changed.empty() )
		{
			s.uiVersion++;
			// My own view too: also changes no take or placement of mine made (the reachability pass, the world's
			// changes; before, a canteen added by /ground stayed greyed in the host's view, reachable on the client).
			if ( s.viewers.count( LocalPlayerID() ) )
				HostViewDirty();
		}
		UINT32 uiHash = ListHash( s.list );
		std::vector<UINT32> all;
		for ( size_t k = 0; k < s.list.size(); k++ )
			if ( now[k] )
				all.push_back( (UINT32)k );
		for ( std::set<UINT8>::iterator it = s.viewers.begin(); it != s.viewers.end(); ++it )
		{
			if ( *it == LocalPlayerID() )
				continue;
			if ( s.needFull.count( *it ) )
				SendList( *it, s, TRUE, all, uiHash );
			else if ( !changed.empty() )
				SendList( *it, s, FALSE, changed, uiHash );
		}
		s.needFull.clear();
		s.sent = now;
	}

	static INV_SESSION &OpenSession( INT16 sX, INT16 sY, INT8 bZ, UINT8 ubPlayer )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL )
		{
			gSessions.push_back( INV_SESSION() );
			p = &gSessions.back();
			p->sX = sX;
			p->sY = sY;
			p->bZ = bZ;
			p->viewers.insert( ubPlayer );
			BuildSession( *p );
		}
		else
		{
			p->viewers.insert( ubPlayer );
			p->needFull.insert( ubPlayer );
		}
		Log( "host: %s views the sector list %s (%u viewers)", PlayerName( ubPlayer ).c_str(), SectorText( sX, sY, bZ ).c_str(), (UINT32)p->viewers.size() );
		return *p;
	}

	static void CloseSession( INT16 sX, INT16 sY, INT8 bZ, UINT8 ubPlayer )
	{
		for ( size_t i = 0; i < gSessions.size(); i++ )
		{
			INV_SESSION &s = gSessions[i];
			if ( s.sX != sX || s.sY != sY || s.bZ != bZ || !s.viewers.count( ubPlayer ) )
				continue;
			s.viewers.erase( ubPlayer );
			s.needFull.erase( ubPlayer );
			Log( "host: %s closed the sector list %s (%u viewers left)", PlayerName( ubPlayer ).c_str(), SectorText( sX, sY, bZ ).c_str(),
				(UINT32)s.viewers.size() );
			if ( s.viewers.empty() )
			{
				Log( "host: sector list %s dropped", SectorText( sX, sY, bZ ).c_str() );
				gSessions.erase( gSessions.begin() + i );
			}
			return;
		}
	}

	// Host: the world item hooks (World Items.cpp AddItemToWorld / RemoveItemFromWorld through WorldItemAdded/Removed).
	void SectorInvWorldAdded( INT32 iIndex )
	{
		if ( !IsHost() || !IsActive() || gSessions.empty() )
			return;
		INV_SESSION *p = FindSession( gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
		if ( p == NULL || !p->fLoaded )
			return;
		if ( giPendingSlot >= 0 && gsPendingX == p->sX && gsPendingY == p->sY && gbPendingZ == p->bZ )
		{
			UINT32 k = (UINT32)giPendingSlot;
			giPendingSlot = -1;
			EnsureSlot( *p, k );
			p->list[k] = gWorldItems[ iIndex ];
			p->world[k] = iIndex;
			gfHostDirty = TRUE;
			return;
		}
		if ( Listed( gWorldItems[ iIndex ] ) )
		{
			UINT32 k = FirstFree( *p );
			EnsureSlot( *p, k );
			p->list[k] = gWorldItems[ iIndex ];
			p->world[k] = iIndex;
			p->fReach = TRUE;
			gfHostDirty = TRUE;
			Log( "host: sector list %s: world item %d (item %u x%u) added into slot %u", SectorText( p->sX, p->sY, p->bZ ).c_str(), iIndex,
				gWorldItems[ iIndex ].object.usItem, gWorldItems[ iIndex ].object.ubNumberOfObjects, k );
		}
	}

	void SectorInvWorldRemoved( INT32 iIndex )
	{
		if ( !IsHost() || !IsActive() || gSessions.empty() )
			return;
		INV_SESSION *p = FindSession( gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
		if ( p == NULL || !p->fLoaded )
			return;
		for ( size_t k = 0; k < p->world.size(); k++ )
			if ( p->world[k] == iIndex )
			{
				ClearSlot( *p, (UINT32)k );
				gfHostDirty = TRUE;
			}
	}

	// A list for one run while nobody has that sector's inventory open (CoopInvKeys.cpp). Open: TRUE: made; then close it.
	BOOLEAN SectorInvHostTemp( INT16 sX, INT16 sY, INT8 bZ, BOOLEAN fOpen )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( fOpen )
		{
			if ( p != NULL )
				return FALSE;
			gSessions.push_back( INV_SESSION() );
			gSessions.back().sX = sX;
			gSessions.back().sY = sY;
			gSessions.back().bZ = bZ;
			BuildSession( gSessions.back() );
			return TRUE;
		}
		if ( p != NULL && p->viewers.empty() )
			gSessions.erase( gSessions.begin() + ( p - &gSessions[0] ) );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: take and place (a client's CMD_ITEM_MOVE and the host's own clicks)

	BOOLEAN SectorInvHostHasSession( INT16 sX, INT16 sY, INT8 bZ )
	{
		return FindSession( sX, sY, bZ ) != NULL;
	}

	BOOLEAN SectorInvHostTakeCheck( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT16 usItem, UINT8 ubCount, UINT32 uiBeforeHash,
		UINT8 ubCursorCount, UINT32 uiCursorHash, OBJECTTYPE &taken, std::string &sWhy )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL )
		{
			sWhy = "The host has no open list of that sector's inventory (open it again).";
			return FALSE;
		}
		if ( uiSlot >= p->list.size() || !SlotUsed( p->list[ uiSlot ] ) )
		{
			sWhy = "That sector item is not in the sector inventory any more on the host (an order before yours took it).";
			return FALSE;
		}
		WORLDITEM &w = p->list[ uiSlot ];
		UINT32 uiHash = GroupsObjectHash( w.object );
		if ( w.object.usItem != usItem || w.object.ubNumberOfObjects != ubCount || uiHash != uiBeforeHash )
		{
			Log( "host: sector list %s slot %u here item %u x%u hash %08x, the order's item %u x%u hash %08x", SectorText( sX, sY, bZ ).c_str(),
				uiSlot, w.object.usItem, w.object.ubNumberOfObjects, uiHash, usItem, ubCount, uiBeforeHash );
			sWhy = "That sector item is not the same on the host any more (an order before yours changed it).";
			return FALSE;
		}
		if ( !( w.usFlags & WORLD_ITEM_REACHABLE ) )
		{
			sWhy = "That sector item cannot be reached.";
			return FALSE;
		}
		OBJECTTYPE rest = w.object;
		taken.initialize();
		rest.MoveThisObjectTo( taken, ubCursorCount >= ubCount ? ALL_OBJECTS : ubCursorCount );
		if ( !taken.exists() || GroupsObjectHash( taken ) != uiCursorHash )
		{
			Log( "host: sector list slot %u: taking x%u gave item %u x%u hash %08x, the order's cursor hash %08x", uiSlot, ubCursorCount,
				taken.usItem, taken.ubNumberOfObjects, GroupsObjectHash( taken ), uiCursorHash );
			sWhy = "That sector item could not be taken the same way on the host.";
			return FALSE;
		}
		return TRUE;
	}

	BOOLEAN SectorInvHostSlotItem( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, INT32 &sGridNo, UINT8 &ubLevel )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL || uiSlot >= p->list.size() || !SlotUsed( p->list[ uiSlot ] ) )
			return FALSE;
		sGridNo = p->list[ uiSlot ].sGridNo;
		ubLevel = p->list[ uiSlot ].ubLevel;
		return TRUE;
	}

	BOOLEAN SectorInvHostDestMatches( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT16 usItem, UINT8 ubCount, UINT32 uiHash )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL )
			return FALSE;
		if ( uiSlot == SLOT_NONE )
			return TRUE;
		if ( uiSlot >= p->list.size() || !SlotUsed( p->list[ uiSlot ] ) )
			return usItem == NOTHING;
		WORLDITEM &w = p->list[ uiSlot ];
		return w.object.usItem == usItem && w.object.ubNumberOfObjects == ubCount && GroupsObjectHash( w.object ) == uiHash;
	}

	// A loaded sector's slot gets a new object: its world item removed, the new one added at that tile into this slot.
	static void SetLoadedSlot( INV_SESSION &s, UINT32 uiSlot, OBJECTTYPE &obj, INT32 sGridNo, UINT8 ubLevel, INT8 bVisible, UINT16 usFlags,
		INT8 bHeight, SoldierID soldierID )
	{
		EnsureSlot( s, uiSlot );
		INT32 iOld = s.world[ uiSlot ];
		ControlApplying( +1 );
		if ( iOld >= 0 && (UINT32)iOld < guiNumWorldItems && gWorldItems[ iOld ].fExists )
		{
			WORLDITEM w = gWorldItems[ iOld ];
			if ( !RemoveItemFromPool( w.sGridNo, iOld, w.ubLevel ) )
				RemoveItemFromWorld( iOld );
		}
		ClearSlot( s, uiSlot );
		if ( obj.exists() )
		{
			giPendingSlot = (INT32)uiSlot;
			gsPendingX = s.sX;
			gsPendingY = s.sY;
			gbPendingZ = s.bZ;
			OBJECTTYPE copy = obj;
			AddItemToPool( sGridNo, &copy, bVisible, ubLevel, usFlags, bHeight, soldierID );
			if ( giPendingSlot >= 0 )
			{
				Log( "host: sector list slot %u: the world item added at %d did not reach the list (open item)", uiSlot, sGridNo );
				giPendingSlot = -1;
			}
		}
		ControlApplying( -1 );
		gfHostDirty = TRUE;
	}

	// The take a placement made: x ubCount off the slot (the rest stays there, at its tile).
	void SectorInvHostApplyTake( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT8 ubCount )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL || uiSlot >= p->list.size() || !SlotUsed( p->list[ uiSlot ] ) )
		{
			Log( "host: sector list %s slot %u: nothing to take (open item)", SectorText( sX, sY, bZ ).c_str(), uiSlot );
			return;
		}
		WORLDITEM w = p->list[ uiSlot ];
		OBJECTTYPE rest = w.object, taken;
		rest.MoveThisObjectTo( taken, ubCount >= w.object.ubNumberOfObjects ? ALL_OBJECTS : ubCount );
		if ( p->fLoaded )
			SetLoadedSlot( *p, uiSlot, rest, w.sGridNo, w.ubLevel, w.bVisible, w.usFlags, w.bRenderZHeightAboveLevel, w.soldierID );
		else
		{
			if ( rest.exists() )
				p->list[ uiSlot ].object = rest;
			else
				ClearSlot( *p, uiSlot );
			WriteBack( *p );
			gfHostDirty = TRUE;
		}
		Log( "host: sector list %s slot %u: x%u of item %u taken, %s", SectorText( sX, sY, bZ ).c_str(), uiSlot, (UINT32)taken.ubNumberOfObjects,
			w.object.usItem, rest.exists() ? ( "x" + std::to_string( rest.ubNumberOfObjects ) + " stay" ).c_str() : "the slot is empty" );
	}

	// PlaceObjectInInventoryStash on the shared slot: an empty slot takes obj (at sGridNo, ubLevel; another sector: the
	// entry point), the same stackable item stacks (what does not fit stays in obj), else a swap (the slot's item into
	// obj; the new one at the old one's tile). SLOT_NONE: the first empty slot.
	UINT32 SectorInvHostApplyPlace( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, OBJECTTYPE &obj, INT32 sGridNo, UINT8 ubLevel )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL || !obj.exists() )
			return SLOT_NONE;
		if ( uiSlot == SLOT_NONE )
			uiSlot = FirstFree( *p );
		EnsureSlot( *p, uiSlot );
		WORLDITEM	old = p->list[ uiSlot ];
		UINT16		usPlaced = obj.usItem;
		const char	*pHow;
		if ( !SlotUsed( old ) )
		{
			pHow = "placed";
			OBJECTTYPE newObj;
			obj.MoveThisObjectTo( newObj );
			if ( p->fLoaded )
				SetLoadedSlot( *p, uiSlot, newObj, sGridNo, ubLevel, 1, WORLD_ITEM_REACHABLE, 0, NOBODY );
			else
			{
				WORLDITEM w = EmptyEntry();
				w.fExists = TRUE;
				w.sGridNo = -1;
				w.ubLevel = 0;
				w.bVisible = 1;
				w.usFlags = WORLD_ITEM_REACHABLE | WORLD_ITEM_GRIDNO_NOT_SET_USE_ENTRY_POINT;
				w.object = newObj;
				p->list[ uiSlot ] = w;
			}
		}
		else
		{
			OBJECTTYPE newObj = old.object;
			if ( obj.usItem == old.object.usItem && ItemSlotLimit( &obj, STACK_SIZE_LIMIT ) >= 2 )
			{
				pHow = "stacked";
				newObj.AddObjectsToStack( obj );
			}
			else
			{
				pHow = "swapped";
				OBJECTTYPE out = old.object;
				newObj = obj;
				obj = out;
			}
			if ( p->fLoaded )
				SetLoadedSlot( *p, uiSlot, newObj, old.sGridNo, old.ubLevel, old.bVisible, old.usFlags, old.bRenderZHeightAboveLevel, old.soldierID );
			else
				p->list[ uiSlot ].object = newObj;
		}
		if ( !p->fLoaded )
		{
			WriteBack( *p );
			gfHostDirty = TRUE;
		}
		Log( "host: sector list %s slot %u: item %u %s%s", SectorText( sX, sY, bZ ).c_str(), uiSlot, usPlaced, pHow,
			obj.exists() ? ( "; item " + std::to_string( obj.usItem ) + " x" + std::to_string( obj.ubNumberOfObjects ) + " back on the cursor" ).c_str() : "" );
		return uiSlot;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: the sort buttons and the TAB flags as commands on the shared list

	static BOOLEAN gfSortPlacing = FALSE;		// a sort runs on a working copy (AutoPlaceObjectToWorld places into it)

	BOOLEAN SectorInvSortPlacing()
	{
		return gfSortPlacing;
	}

	UINT32 SectorInvSlotHash( WORLDITEM &w )
	{
		return SlotHash( w );
	}

	// One shared slot set to w (not used: emptied); in the loaded sector its world item with it (SetLoadedSlot).
	static void SetSlot( INV_SESSION &s, UINT32 uiSlot, WORLDITEM &w )
	{
		if ( s.fLoaded )
		{
			OBJECTTYPE obj;
			obj.initialize();
			if ( SlotUsed( w ) )
				obj = w.object;
			SetLoadedSlot( s, uiSlot, obj, w.sGridNo, w.ubLevel, w.bVisible, w.usFlags, w.bRenderZHeightAboveLevel, w.soldierID );
			return;
		}
		EnsureSlot( s, uiSlot );
		if ( SlotUsed( w ) )
			s.list[ uiSlot ] = w;
		else
			ClearSlot( s, uiSlot );
		s.world[ uiSlot ] = -1;
	}

	static const char *SortName( UINT8 ubOp )
	{
		switch ( ubOp )
		{
			case SORT_AMMO:			return "sort ammo";
			case SORT_AMMO_BOXES:	return "sort ammo into boxes";
			case SORT_STACK_MERGE:	return "stack and merge";
			case SORT_ATTACHMENTS:	return "separate attachments";
			case SORT_EMPTY_LBE:	return "empty carrying gear";
			case SORT_EJECT_AMMO:	return "eject ammo";
			default:				return "?";
		}
	}

	// The map screen's globals the engine's stash code reads, set for a run on a working copy of a shared list (as the
	// selected merc pMerc, in that sector, the copy as pInventoryPoolList) and the host's own again at the end. Then
	// MergeBack: each changed entry to its shared slot, each new one into the first free slot.
	struct COPY_RUN
	{
		INT16	bOldChar;
		UINT16	usOldX, usOldY;
		INT32	iOldZ, iOldPage, iOldLast, iOldDesired;
		BOOLEAN	fOldDirty, fOldShow;
	};

	static void CopyRunBegin( COPY_RUN &r, INT16 bChar, INT16 sX, INT16 sY, INT8 bZ, std::vector<WORLDITEM> &work, BOOLEAN fShowPool )
	{
		r.bOldChar = bSelectedInfoChar;
		r.usOldX = sSelMapX;
		r.usOldY = sSelMapY;
		r.iOldZ = iCurrentMapSectorZ;
		r.iOldPage = iCurrentInventoryPoolPage;
		r.iOldLast = iLastInventoryPoolPage;
		r.iOldDesired = giDesiredNumMapInventorySlots;
		r.fOldDirty = fMapPanelDirty;
		r.fOldShow = fShowMapInventoryPool;
		bSelectedInfoChar = bChar;
		sSelMapX = (UINT16)sX;
		sSelMapY = (UINT16)sY;
		iCurrentMapSectorZ = bZ;
		iCurrentInventoryPoolPage = 0;
		if ( fShowPool )
			fShowMapInventoryPool = TRUE;		// TransformObject and the menu see a pool item only with the stash shown
		pInventoryPoolList.swap( work );
		gfSortPlacing = TRUE;
	}

	static void CopyRunEnd( COPY_RUN &r, std::vector<WORLDITEM> &work )
	{
		gfSortPlacing = FALSE;
		pInventoryPoolList.swap( work );
		fShowMapInventoryPool = r.fOldShow;
		bSelectedInfoChar = r.bOldChar;
		sSelMapX = r.usOldX;
		sSelMapY = r.usOldY;
		iCurrentMapSectorZ = r.iOldZ;
		iCurrentInventoryPoolPage = r.iOldPage;
		iLastInventoryPoolPage = r.iOldLast;
		giDesiredNumMapInventorySlots = r.iOldDesired;
		fMapPanelDirty = r.fOldDirty || fShowMapInventoryPool;
	}

	static void MergeBack( INV_SESSION &s, std::vector<WORLDITEM> &work, std::vector<WORLDITEM> &before, std::vector<UINT32> &slotOf,
		UINT32 &uiChanged, UINT32 &uiNew )
	{
		uiChanged = uiNew = 0;
		for ( size_t i = 0; i < work.size(); i++ )
		{
			if ( i < slotOf.size() )
			{
				if ( SlotHash( work[ i ] ) == SlotHash( before[ i ] ) )
					continue;
				SetSlot( s, slotOf[ i ], work[ i ] );
				uiChanged++;
			}
			else if ( SlotUsed( work[ i ] ) )
			{
				SetSlot( s, FirstFree( s ), work[ i ] );
				uiNew++;
			}
		}
		if ( !s.fLoaded && uiChanged + uiNew > 0 )
			WriteBack( s );
	}

	static INT16 CharacterOf( SOLDIERTYPE *pMerc )
	{
		for ( INT16 i = 0; pMerc != NULL && i < giMAXIMUM_NUMBER_OF_PLAYER_SLOTS; i++ )
			if ( gCharactersList[ i ].fValid && gCharactersList[ i ].usSolID == pMerc->ubID )
				return i;
		return -1;
	}

	// The engine's sort function on the entries the player's filter shows (single player: the filter takes the others
	// out of pInventoryPoolList, RefreshSeenAndUnseenPools), as pMerc (the functions read the selected merc: the new
	// items' tile, AutoPlaceObjectToWorld) and in that sector (their message names sSelMapX/Y). The stash list, the
	// selection and the page globals are the host's own again after it. Then each changed entry goes to its shared
	// slot and each new one into the first free slot (the world items with them in the loaded sector).
	BOOLEAN SectorInvHostSort( INT16 sX, INT16 sY, INT8 bZ, UINT8 ubOp, UINT32 uiFilter, SOLDIERTYPE *pMerc, std::string &sWhy )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL )
		{
			sWhy = "Nobody has that sector's inventory open.";
			return FALSE;
		}
		if ( ubOp >= SORT_OPS || pMerc == NULL )
		{
			sWhy = "The host could not read the sort order.";
			return FALSE;
		}
		INT16 bChar = CharacterOf( pMerc );
		if ( bChar < 0 )
		{
			sWhy = "That merc is not in the map screen's list.";
			return FALSE;
		}
		BOOLEAN					fFiltered = ( uiFilter & IC_MAPFILTER_ALL ) != IC_MAPFILTER_ALL;
		std::vector<WORLDITEM>	work, before;
		std::vector<UINT32>		slotOf;
		for ( size_t k = 0; k < p->list.size(); k++ )
		{
			WORLDITEM &w = p->list[ k ];
			if ( !SlotUsed( w ) || ( fFiltered && !( Item[ w.object.usItem ].usItemClass & uiFilter ) ) )
				continue;
			work.push_back( w );
			slotOf.push_back( (UINT32)k );
		}
		before = work;
		work.resize( work.size() + max( 1, MAP_INVENTORY_POOL_SLOT_COUNT ), EmptyEntry() );	// room for new items

		COPY_RUN r;
		CopyRunBegin( r, bChar, sX, sY, bZ, work, FALSE );
		switch ( ubOp )
		{
			case SORT_AMMO:			SortSectorInventoryAmmo( false ); break;
			case SORT_AMMO_BOXES:	SortSectorInventoryAmmo( true ); break;
			case SORT_STACK_MERGE:	SortSectorInventoryStackAndMerge( false ); break;
			case SORT_ATTACHMENTS:	SortSectorInventorySeparateAttachments(); break;
			case SORT_EMPTY_LBE:	SortSectorInventoryEmptyLBE(); break;
			case SORT_EJECT_AMMO:	SortSectorInventoryEjectAmmo(); break;
		}
		CopyRunEnd( r, work );

		UINT32 uiChanged = 0, uiNew = 0;
		MergeBack( *p, work, before, slotOf, uiChanged, uiNew );
		gfHostDirty = TRUE;
		Log( "host: sector list %s: %s as soldier %u (filter %08x, %u entries): %u changed, %u new", SectorText( sX, sY, bZ ).c_str(), SortName( ubOp ),
			(UINT32)pMerc->ubID, uiFilter, (UINT32)slotOf.size(), uiChanged, uiNew );
		return TRUE;
	}

	// The two TAB branches of MAPInvenPoolSlots (Map Screen Interface Map Inventory.cpp, the same lines in both), on w.
	static void TabFlags( WORLDITEM &w, BOOLEAN fCtrl )
	{
		if ( fCtrl )
		{
			if ( w.usFlags & WORLD_ITEM_MOVE_ASSIGNMENT_IGNORE )
				w.usFlags &= ~WORLD_ITEM_MOVE_ASSIGNMENT_IGNORE;
			else
				w.usFlags |= WORLD_ITEM_MOVE_ASSIGNMENT_IGNORE;
			return;
		}
		w.object[0]->data.sObjectFlag &= ~(TAKEN_BY_MILITIA_TABOO_GREEN|TAKEN_BY_MILITIA_TABOO_BLUE);
		if ( w.usFlags & WORLD_ITEM_TABOO_FOR_MILITIA_EQ_ELITE )
			w.usFlags &= ~WORLD_ITEM_TABOO_FOR_MILITIA_EQ_ALL;
		else if ( w.usFlags & WORLD_ITEM_TABOO_FOR_MILITIA_EQ_BLUE )
			w.usFlags |= WORLD_ITEM_TABOO_FOR_MILITIA_EQ_ELITE;
		else if ( w.usFlags & WORLD_ITEM_TABOO_FOR_MILITIA_EQ_GREEN )
			w.usFlags |= WORLD_ITEM_TABOO_FOR_MILITIA_EQ_BLUE;
		else
		{
			w.usFlags |= WORLD_ITEM_TABOO_FOR_MILITIA_EQ_GREEN;
			// if we do not use class specific taboos, set all flags at once
			if ( !gGameExternalOptions.fMilitiaUseSectorClassSpecificTaboos )
				w.usFlags |= WORLD_ITEM_TABOO_FOR_MILITIA_EQ_ALL;
		}
	}

	BOOLEAN SectorInvHostTabFlags( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT32 uiHash, BOOLEAN fCtrl, std::string &sWhy )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL )
		{
			sWhy = "Nobody has that sector's inventory open.";
			return FALSE;
		}
		if ( !fCtrl && !gGameExternalOptions.fMilitiaUseSectorInventory )
		{
			sWhy = "The militia does not use the sector inventory in this game.";
			return FALSE;
		}
		if ( uiSlot >= p->list.size() || !SlotUsed( p->list[ uiSlot ] ) || SlotHash( p->list[ uiSlot ] ) != uiHash )
		{
			sWhy = "That sector item changed meanwhile.";
			return FALSE;
		}
		WORLDITEM w = p->list[ uiSlot ];
		UINT16 usOld = w.usFlags;
		TabFlags( w, fCtrl );
		SetSlot( *p, uiSlot, w );
		if ( !p->fLoaded )
			WriteBack( *p );
		gfHostDirty = TRUE;
		Log( "host: sector list %s slot %u: %s, flags %04x -> %04x", SectorText( sX, sY, bZ ).c_str(), uiSlot, fCtrl ? "Ctrl+TAB" : "TAB",
			usOld, w.usFlags );
		return TRUE;
	}

	// Engine code on a working copy of a shared
	// list, as pMerc in that sector with the stash shown (the engine's pool tests, the selected merc), headless; what the
	// engine places into the stash (AutoPlaceObjectToWorld while gfSortPlacing) lands in the copy; then MergeBack. Entry
	// mode (uiSlot != SLOT_NONE): only that entry, as pInventoryPoolList[0] (it must still be usItem x ubCount with that
	// object hash); fn gets its object. List mode: every used entry uiFilter shows (as the sort); fn gets NULL. fn FALSE:
	// refused before any change (nothing merged).
	BOOLEAN SectorInvHostRun( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT16 usItem, UINT8 ubCount, UINT32 uiHash, UINT32 uiFilter,
		SOLDIERTYPE *pMerc, const std::function<BOOLEAN( OBJECTTYPE * )> &fn, std::string &sWhy )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL )
		{
			sWhy = "The host has no open list of that sector's inventory (open it again).";
			return FALSE;
		}
		if ( uiSlot != SLOT_NONE && ( uiSlot >= p->list.size() || !SlotUsed( p->list[ uiSlot ] ) || p->list[ uiSlot ].object.usItem != usItem ||
			p->list[ uiSlot ].object.ubNumberOfObjects != ubCount || GroupsObjectHash( p->list[ uiSlot ].object ) != uiHash ) )
		{
			sWhy = "That sector item is not the same on the host any more (an order before yours changed it).";
			return FALSE;
		}
		if ( uiSlot != SLOT_NONE && !( p->list[ uiSlot ].usFlags & WORLD_ITEM_REACHABLE ) )
		{
			sWhy = "That sector item cannot be reached.";
			return FALSE;
		}
		INT16 bChar = CharacterOf( pMerc );
		if ( bChar < 0 )
		{
			sWhy = "That merc is not in the map screen's list.";
			return FALSE;
		}
		std::vector<WORLDITEM>	work, before;
		std::vector<UINT32>		slotOf;
		if ( uiSlot != SLOT_NONE )
		{
			work.push_back( p->list[ uiSlot ] );
			slotOf.push_back( uiSlot );
		}
		else
		{
			BOOLEAN fFiltered = ( uiFilter & IC_MAPFILTER_ALL ) != IC_MAPFILTER_ALL;
			for ( size_t k = 0; k < p->list.size(); k++ )
			{
				WORLDITEM &w = p->list[ k ];
				if ( !SlotUsed( w ) || ( fFiltered && !( Item[ w.object.usItem ].usItemClass & uiFilter ) ) )
					continue;
				work.push_back( w );
				slotOf.push_back( (UINT32)k );
			}
		}
		before = work;
		work.resize( work.size() + max( 1, MAP_INVENTORY_POOL_SLOT_COUNT ), EmptyEntry() );	// room for new items
		COPY_RUN r;
		CopyRunBegin( r, bChar, sX, sY, bZ, work, TRUE );
		BOOLEAN fRun = fn( uiSlot != SLOT_NONE ? &pInventoryPoolList[ 0 ].object : NULL );
		CopyRunEnd( r, work );
		if ( !fRun )
			return FALSE;
		UINT32 uiChanged = 0, uiNew = 0;
		MergeBack( *p, work, before, slotOf, uiChanged, uiNew );
		gfHostDirty = TRUE;
		if ( uiSlot != SLOT_NONE )
			Log( "host: sector list %s slot %u (item %u) run as soldier %u: %u changed, %u new", SectorText( sX, sY, bZ ).c_str(), uiSlot, usItem,
				(UINT32)pMerc->ubID, uiChanged, uiNew );
		else
			Log( "host: sector list %s (filter %08x, %u entries) run as soldier %u: %u changed, %u new", SectorText( sX, sY, bZ ).c_str(), uiFilter,
				(UINT32)slotOf.size(), (UINT32)pMerc->ubID, uiChanged, uiNew );
		return TRUE;
	}

	// Host, the sector stack list: object ubObj of a shared slot taken (RemoveObjectAtIndex) checks against the
	// order (the slot as the client had it, the taken object's hash); Apply takes it.
	BOOLEAN SectorInvHostTakeAtCheck( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT8 ubObj, UINT16 usItem, UINT8 ubCount, UINT32 uiBeforeHash,
		UINT32 uiCursorHash, OBJECTTYPE &taken, std::string &sWhy )
	{
		if ( !SectorInvHostDestMatches( sX, sY, bZ, uiSlot, usItem, ubCount, uiBeforeHash ) || usItem == NOTHING )
		{
			sWhy = "That sector item is not the same on the host any more (an order before yours changed it).";
			return FALSE;
		}
		INV_SESSION *p = FindSession( sX, sY, bZ );
		WORLDITEM &w = p->list[ uiSlot ];
		if ( !( w.usFlags & WORLD_ITEM_REACHABLE ) || ubObj >= w.object.ubNumberOfObjects )
		{
			sWhy = !( w.usFlags & WORLD_ITEM_REACHABLE ) ? "That sector item cannot be reached." : "The host could not read the item order.";
			return FALSE;
		}
		OBJECTTYPE rest = w.object;
		taken.initialize();
		if ( !rest.RemoveObjectAtIndex( ubObj, &taken ) || GroupsObjectHash( taken ) != uiCursorHash )
		{
			sWhy = "That sector item could not be taken the same way on the host.";
			return FALSE;
		}
		return TRUE;
	}

	void SectorInvHostApplyTakeAt( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT8 ubObj )
	{
		INV_SESSION *p = FindSession( sX, sY, bZ );
		if ( p == NULL || uiSlot >= p->list.size() || !SlotUsed( p->list[ uiSlot ] ) || ubObj >= p->list[ uiSlot ].object.ubNumberOfObjects )
		{
			Log( "host: sector list %s slot %u: no object %u to take (open item)", SectorText( sX, sY, bZ ).c_str(), uiSlot, ubObj );
			return;
		}
		WORLDITEM w = p->list[ uiSlot ];
		OBJECTTYPE taken;
		w.object.RemoveObjectAtIndex( ubObj, &taken );
		SetSlot( *p, uiSlot, w );
		if ( !p->fLoaded )
			WriteBack( *p );
		gfHostDirty = TRUE;
		Log( "host: sector list %s slot %u: object %u (item %u) taken, x%u stay", SectorText( sX, sY, bZ ).c_str(), uiSlot, ubObj, taken.usItem,
			(UINT32)( SlotUsed( w ) ? w.object.ubNumberOfObjects : 0 ) );
	}

	// Host: after a command or the host's own click: the viewers get the changed slots at once.
	void SectorInvHostPublish()
	{
		for ( size_t i = 0; i < gSessions.size(); i++ )
			Publish( gSessions[i] );
		if ( gfHostDirty )
			HostViewDirty();
		gfHostDirty = FALSE;
	}

	void SectorInvHostReceived( UINT8 ubPlayer, CoopReader &msg )
	{
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT8	ubOpen = msg.U8();
		if ( !msg.OK() || sX < 1 || sX > 16 || sY < 1 || sY > 16 || bZ < 0 || bZ > 3 )
		{
			Log( "host: bad CMD_SECTOR_VIEW from %s", PlayerName( ubPlayer ).c_str() );
			return;
		}
		if ( ubOpen )
		{
			// One sector at a time per player: an open closes its other one.
			for ( size_t i = gSessions.size(); i-- > 0; )
				if ( gSessions[i].viewers.count( ubPlayer ) && !( gSessions[i].sX == sX && gSessions[i].sY == sY && gSessions[i].bZ == bZ ) )
					CloseSession( gSessions[i].sX, gSessions[i].sY, gSessions[i].bZ, ubPlayer );
			OpenSession( sX, sY, bZ, ubPlayer );
		}
		else
			CloseSession( sX, sY, bZ, ubPlayer );
		SectorInvHostPublish();
	}

	void SectorInvPlayerLeft( UINT8 ubPlayer )
	{
		for ( size_t i = gSessions.size(); i-- > 0; )
			if ( gSessions[i].viewers.count( ubPlayer ) )
				CloseSession( gSessions[i].sX, gSessions[i].sY, gSessions[i].bZ, ubPlayer );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the list I view

	struct CLIENT_LIST
	{
		BOOLEAN					fOpen = FALSE;		// I told the host I view this sector
		INT16					sX = 0;
		INT16					sY = 0;
		INT8					bZ = 0;
		BOOLEAN					fHave = FALSE;		// the whole list arrived
		UINT32					uiVersion = 0;
		std::vector<WORLDITEM>	list;
		UINT32					uiAskedAt = 0;		// the version a repair was asked at (one ask per version)
	};
	static CLIENT_LIST	gMine;

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Both: the view (pInventoryPoolList) built from the shared list

	static std::vector<UINT32>	gViewMap;		// view slot -> shared slot (SLOT_NONE: none)
	static BOOLEAN				gfViewFiltered = FALSE;
	static BOOLEAN				gfViewDirty = FALSE;
	static INT16				gsViewX = 0, gsViewY = 0;
	static INT8					gbViewZ = -1;		// the sector my view shows (-1: none)
	static BOOLEAN				gfStashShared = FALSE;	// the open stash was built as a co-op view (its close writes nothing back)

	static void HostViewDirty()
	{
		gfViewDirty = TRUE;
	}

	static std::vector<WORLDITEM> *SharedList()
	{
		if ( IsHost() )
		{
			INV_SESSION *p = FindSession( gsViewX, gsViewY, gbViewZ );
			return p != NULL ? &p->list : NULL;
		}
		if ( gMine.fOpen && gMine.sX == gsViewX && gMine.sY == gsViewY && gMine.bZ == gbViewZ )
			return &gMine.list;
		return NULL;
	}

	static void FillView()
	{
		std::vector<WORLDITEM>	*pShared = SharedList();
		std::vector<WORLDITEM>	view;
		gViewMap.clear();
		gfViewFiltered = ( guiMapInventoryFilter & IC_MAPFILTER_ALL ) != IC_MAPFILTER_ALL;
		if ( pShared != NULL )
		{
			for ( size_t k = 0; k < pShared->size(); k++ )
			{
				WORLDITEM &w = (*pShared)[k];
				if ( gfViewFiltered && !( SlotUsed( w ) && ( Item[ w.object.usItem ].usItemClass & guiMapInventoryFilter ) ) )
					continue;
				view.push_back( SlotUsed( w ) ? w : EmptyEntry() );
				gViewMap.push_back( (UINT32)k );
			}
		}
		INT32 iPage = max( 1, MAP_INVENTORY_POOL_SLOT_COUNT );
		size_t uiSize = ( view.size() / iPage + 1 ) * iPage;
		uiSize = max( uiSize, (size_t)max( 0, giDesiredNumMapInventorySlots ) );
		view.resize( uiSize, EmptyEntry() );
		pInventoryPoolList.swap( view );
		uiNumberOfUnSeenItems = 0;
		iLastInventoryPoolPage = (INT32)( pInventoryPoolList.size() / iPage ) - 1;
		if ( iCurrentInventoryPoolPage > iLastInventoryPoolPage )
			iCurrentInventoryPoolPage = max( 0, iLastInventoryPoolPage );
		fMapPanelDirty = TRUE;
		gfViewDirty = FALSE;
	}

	// my view built again now (nothing may point into it: the caller closed the box), and the
	// view entry of shared slot uiSlot (-1: not shown).
	INT32 SectorInvRebuildViewFor( UINT32 uiSlot )
	{
		if ( gbViewZ < 0 || !fShowMapInventoryPool )
			return -1;
		FillView();
		for ( size_t i = 0; i < gViewMap.size(); i++ )
			if ( gViewMap[ i ] == uiSlot )
				return (INT32)i;
		return -1;
	}

	UINT32 SectorInvViewToShared( INT32 iIndex )
	{
		if ( iIndex < 0 )
			return SLOT_NONE;
		if ( (size_t)iIndex < gViewMap.size() )
			return gViewMap[ iIndex ];
		return gfViewFiltered ? SLOT_NONE : (UINT32)iIndex;		// past the list: that slot (unfiltered), else the first free
	}

	BOOLEAN SectorInvViewedSector( INT16 &sX, INT16 &sY, INT8 &bZ )
	{
		if ( gbViewZ < 0 )
			return FALSE;
		sX = gsViewX;
		sY = gsViewY;
		bZ = gbViewZ;
		return TRUE;
	}

	BOOLEAN SectorInvSharedEntry( UINT32 uiSlot, WORLDITEM &w )
	{
		std::vector<WORLDITEM> *pShared = SharedList();
		if ( pShared == NULL || ( IsClient() && !gMine.fHave ) )
			return FALSE;
		w = uiSlot < pShared->size() ? (*pShared)[ uiSlot ] : EmptyEntry();
		return TRUE;
	}

	static void ClientSendView( INT16 sX, INT16 sY, INT8 bZ, BOOLEAN fOpen )
	{
		CoopWriter msg( COOP_MSG_CMD_SECTOR_VIEW, NextSeq() );
		msg.U16( (UINT16)sX );
		msg.U16( (UINT16)sY );
		msg.U8( (UINT8)bZ );
		msg.U8( fOpen ? 1 : 0 );
		SendToHost( msg );
		Log( "client: CMD_SECTOR_VIEW %s %s", SectorText( sX, sY, bZ ).c_str(), fOpen ? "open" : "close" );
	}

	static void ViewStops()
	{
		if ( gbViewZ < 0 )
			return;
		if ( IsHost() )
			CloseSession( gsViewX, gsViewY, gbViewZ, LocalPlayerID() );
		else if ( gMine.fOpen )
		{
			ClientSendView( gMine.sX, gMine.sY, gMine.bZ, FALSE );
			gMine = CLIENT_LIST();
		}
		gbViewZ = -1;
		gViewMap.clear();
	}

	// From BuildStashForSelectedSector: in co-op the stash is my view of the shared list. TRUE: done (the engine skips).
	BOOLEAN SectorInvBuildView( INT16 sMapX, INT16 sMapY, INT16 sMapZ )
	{
		if ( !IsActive() || !SessionIsConnected() )
			return FALSE;
		INT16 sX = sMapX, sY = sMapY;
		INT8 bZ = (INT8)sMapZ;
		if ( gbViewZ >= 0 && ( gsViewX != sX || gsViewY != sY || gbViewZ != bZ ) )
			ViewStops();
		if ( gbViewZ < 0 )
		{
			gsViewX = sX;
			gsViewY = sY;
			gbViewZ = bZ;
			if ( IsHost() )
				OpenSession( sX, sY, bZ, LocalPlayerID() );
			else
			{
				gMine = CLIENT_LIST();
				gMine.fOpen = TRUE;
				gMine.sX = sX;
				gMine.sY = sY;
				gMine.bZ = bZ;
				ClientSendView( sX, sY, bZ, TRUE );
			}
		}
		gfStashShared = TRUE;
		if ( IsHost() )
			SectorInvHostPublish();
		FillView();
		return TRUE;
	}

	// From RefreshSeenAndUnseenPools (a filter button): the view again with the new filter. TRUE: done.
	BOOLEAN SectorInvRefreshView()
	{
		if ( !IsActive() || gbViewZ < 0 )
			return FALSE;
		FillView();
		return TRUE;
	}

	// The close: nothing is written back (the host changed the world at each command); my view ends. Only for a stash
	// built as a co-op view (one opened before the co-op game began is the engine's own, saved as in single player).
	BOOLEAN SectorInvCloseView()
	{
		if ( !gfStashShared )
			return FALSE;
		gfStashShared = FALSE;
		INT16 sX = (INT16)sSelMapX, sY = (INT16)sSelMapY;
		INT8 bZ = (INT8)iCurrentMapSectorZ;
		if ( IsHost() )
		{
			SetLastTimePlayerWasInSector( sX, sY, bZ );
			if ( IsLoaded( sX, sY, bZ ) )
			{
				UINT32 uiVisible = 0;
				for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
					if ( Listed( gWorldItems[i] ) )
						uiVisible += gWorldItems[i].object.ubNumberOfObjects;
				SetNumberOfVisibleWorldItemsInSectorStructureForSector( gWorldSectorX, gWorldSectorY, gbWorldSectorZ, uiVisible );
			}
		}
		Log( "%s: the sector inventory closes (%s): its view is not written back (the shared list)", IsHost() ? "host" : "client",
			SectorText( sX, sY, bZ ).c_str() );
		ViewStops();
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: SECTOR_LIST

	BOOLEAN SectorInvClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_SECTOR_LIST )
			return FALSE;
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT32	uiVersion = msg.U32();
		UINT8	ubFull = msg.U8();
		UINT16	usPart = msg.U16();
		UINT16	usParts = msg.U16();
		UINT32	uiHash = msg.U32();
		UINT16	usCount = msg.U16();
		if ( !msg.OK() )
			return TRUE;
		if ( !gMine.fOpen || gMine.sX != sX || gMine.sY != sY || gMine.bZ != bZ )
		{
			Log( "client: seq %u SECTOR_LIST %s v%u: not the list I view (skipped)", msg.Seq(), SectorText( sX, sY, bZ ).c_str(), uiVersion );
			return TRUE;
		}
		if ( ubFull && usPart == 0 )
			gMine.list.clear();
		for ( UINT16 n = 0; n < usCount; n++ )
		{
			UINT32 uiSlot = msg.U32();
			UINT8 ubExists = msg.U8();
			if ( !msg.OK() || uiSlot > 100000 )
				break;
			if ( uiSlot >= gMine.list.size() )
				gMine.list.resize( uiSlot + 1, EmptyEntry() );
			if ( !ubExists )
			{
				gMine.list[ uiSlot ] = EmptyEntry();
				continue;
			}
			WORLDITEM w = EmptyEntry();
			w.fExists = TRUE;
			w.sGridNo = (INT32)msg.U32();
			w.ubLevel = msg.U8();
			w.usFlags = msg.U16();
			w.bRenderZHeightAboveLevel = (INT8)msg.U8();
			w.bVisible = (INT8)msg.U8();
			w.soldierID = (SoldierID)msg.U16();
			UINT32 uiLength = 0;
			const UINT8 *pData = msg.Bytes( uiLength, 1 << 20 );
			if ( !msg.OK() || !SyncObjectFromBytes( pData, uiLength, w.object ) )
			{
				Log( "client: seq %u SECTOR_LIST slot %u could not be read", msg.Seq(), uiSlot );
				break;
			}
			gMine.list[ uiSlot ] = w;
		}
		if ( usPart + 1 < usParts )
			return TRUE;
		TrimList( gMine.list );
		if ( ubFull )
			gMine.fHave = TRUE;
		gMine.uiVersion = uiVersion;
		UINT32 uiMine = ListHash( gMine.list );
		if ( uiMine != uiHash && gMine.fHave )
		{
			Log( "client: DESYNC sector list %s v%u: hash %08x here, host %08x; the whole list asked again", SectorText( sX, sY, bZ ).c_str(),
				uiVersion, uiMine, uiHash );
			if ( gMine.uiAskedAt != uiVersion )
			{
				gMine.uiAskedAt = uiVersion;
				ClientSendView( sX, sY, bZ, TRUE );
			}
		}
		else
			Log( "client: seq %u SECTOR_LIST %s v%u: %s, %u slots, hash %08x matches", msg.Seq(), SectorText( sX, sY, bZ ).c_str(), uiVersion,
				ubFull ? "the whole list" : "changed slots", (UINT32)gMine.list.size(), uiMine );
		gfViewDirty = TRUE;
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Frame

	void SectorInvViewDirty()
	{
		gfViewDirty = TRUE;
	}

	BOOLEAN SectorInvViewing()
	{
		return gfStashShared;
	}

	// The map screen's selected merc (the engine's stash clicks need it in the shown sector).
	SOLDIERTYPE *SectorInvSelectedMerc()
	{
		if ( bSelectedInfoChar < 0 || !gCharactersList[ bSelectedInfoChar ].fValid )
			return NULL;
		SOLDIERTYPE *pSoldier = gCharactersList[ bSelectedInfoChar ].usSolID;
		return pSoldier;
	}

	// Lines for the test aid "/pool log": the shared list as I have it.
	void SectorInvLog( const char *pSide )
	{
		std::vector<WORLDITEM> *pShared = SharedList();
		if ( pShared == NULL )
		{
			Log( "%s: /pool log: no shared list", pSide );
			return;
		}
		Log( "%s: /pool log: shared list %s, %u slots, hash %08x%s", pSide, SectorText( gsViewX, gsViewY, gbViewZ ).c_str(), (UINT32)pShared->size(),
			ListHash( *pShared ), gfViewFiltered ? ", filtered view" : "" );
		for ( size_t k = 0; k < pShared->size(); k++ )
			if ( SlotUsed( (*pShared)[k] ) )
				Log( "%s:   shared slot %u: item %u x%u at %d level %u flags %04x%s", pSide, (UINT32)k, (*pShared)[k].object.usItem,
					(*pShared)[k].object.ubNumberOfObjects, (*pShared)[k].sGridNo, (*pShared)[k].ubLevel, (*pShared)[k].usFlags,
					( (*pShared)[k].usFlags & WORLD_ITEM_REACHABLE ) ? "" : " (not reachable)" );
	}

	void SectorInvUpdate()
	{
		if ( !IsActive() )
			return;
		// My view ends if the stash closed without the close hook (a screen change).
		if ( gbViewZ >= 0 && !fShowMapInventoryPool )
			ViewStops();
		if ( IsHost() && !gSessions.empty() )
		{
			DWORD uiNow = GetTickCount();
			if ( uiNow - guiLastReconcile >= 250 )
			{
				guiLastReconcile = uiNow;
				for ( size_t i = 0; i < gSessions.size(); i++ )
				{
					INV_SESSION &s = gSessions[i];
					if ( s.fLoaded != IsLoaded( s.sX, s.sY, s.bZ ) )
					{
						Log( "host: sector list %s: the loaded sector changed; built again", SectorText( s.sX, s.sY, s.bZ ).c_str() );
						BuildSession( s );
					}
					else if ( s.fLoaded )
					{
						if ( s.fReach && uiNow - guiLastReach >= 1000 )
						{
							guiLastReach = uiNow;
							s.fReach = FALSE;
							HandleAllReachAbleItemsInTheSector( gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
							Log( "host: sector list %s: reachability computed again (new items)", SectorText( s.sX, s.sY, s.bZ ).c_str() );
						}
						ReconcileLoaded( s );
					}
					else
						ReconcileOther( s );
				}
			}
			SectorInvHostPublish();
		}
		if ( gfViewDirty && gbViewZ >= 0 && fShowMapInventoryPool )
		{
			// Not while something points into the view (a sector item on the cursor, the sector stack popup, a box).
			if ( ( gpItemPointer != NULL && gpItemPointerSoldier == NULL ) || InSectorStackPopup() || InItemDescriptionBox() )
				return;
			FillView();
		}
	}

	void SectorInvStop()
	{
		gSessions.clear();
		gMine = CLIENT_LIST();
		gViewMap.clear();
		gbViewZ = -1;
		gfStashShared = FALSE;
		gfViewDirty = FALSE;
		giPendingSlot = -1;
	}
}
