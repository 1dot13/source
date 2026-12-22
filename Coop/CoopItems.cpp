#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "types.h"
#include "Item Types.h"
#include "worlddef.h"
#include "Rotting Corpses.h"
#include "World Items.h"
#include "Handle Items.h"
#include "Map Information.h"
#include "Overhead.h"
#include "renderworld.h"
#include "Isometric Utils.h"

// Engine function without a header (Tactical/Handle Items.cpp).
void HandleItemObscuredFlag( INT32 sGridNo, UINT8 ubLevel );

// World items and corpses on the clients.
//
// Both tables fill the first free slot (GetFreeWorldItemIndex, GetFreeRottingCorpse), so the host's table has holes,
// while a client that loaded the host's save has its entries packed in save order (the save writes only existing ones,
// in index order; the load adds them one by one). So indices differ even right after a join, and later events
// (ITEM_ADD, ITEM_REMOVE, CORPSE) need a host -> client index map.
//
// With every sync the host sends its existing entries in index order (index, tile and item or body type), taken right
// after the save. After loading, the client pairs them with its own existing entries in order and checks tile and
// item; a mismatch is logged and the client asks for the game again. The desync check carries one hash over the world
// items and one over the corpses, both in the host's index order (the client goes through the map); a difference is
// repaired by the host's whole table, compared entry by entry on the client (ITEMS_REPAIR below).
// Visibility: an item's bVisible and its pool node's are set in many places (the mercs' sight,
// opening a container, a search, the end of a battle), so the host scans its existing items every VIS_INTERVAL and
// sends what changed as ITEM_VIS (host index, both values). A client does not reveal items by its own sight (gated in
// RevealRoofsAndItems and RemoveRoomRoof): it takes the host's values, as single player shows what the team saw. A new
// item goes out once more as ITEM_VIS after its ITEM_ADD (the client's pool sets its node's value itself). The desync
// check carries a hash of both values in the host's index order; a difference is repaired by sending every item's
// values again.
//
// Step 5 (attack results): the host hooks the lowest functions, AddItemToWorld / RemoveItemFromWorld and
// AddRottingCorpse / RemoveCorpse, and sends ITEM_ADD / ITEM_REMOVE / CORPSE / CORPSE_GONE with its index. The client
// makes the same change with the host's values (AddItemToPoolAndGetIndex with the host's final tile, AddRottingCorpse
// with the host's definition) and adds the pair to the map. A new corpse goes out at the host's next frame (or before
// its next item event): TurnSoldierIntoCorpse makes it visible only after AddRottingCorpse returns. On a client these
// tables change only by the host's messages; any other change is logged (it would break the pairing).

namespace coop
{
	static std::map<UINT32, UINT32>	gItemMap;		// client: host world item index -> client index
	static std::map<UINT32, UINT32>	gCorpseMap;		// client: the same for corpses
	static BOOLEAN				gfMapValid = FALSE;
	static BOOLEAN				gfApplying = FALSE;		// client: making the host's change (the hooks stay quiet)
	static std::vector<INT32>	gPendingCorpses;		// host: made, not sent yet
	static std::vector< std::pair<INT32, UINT8> >	gPendingLocators;	// host: item pool locators set, not sent yet (tile, level)
	static std::map<UINT32, UINT16>	gVisSent;		// host: index -> the visibility values the clients have (VisValue)
	static UINT32				guiLastVisScan = 0;
	static BOOLEAN				gfVisRepair = FALSE;	// host: the next scan is a repair (every item, marked as one)

#define VIS_INTERVAL		250		// ms
#define VIS_MAX_ENTRIES		2048	// per ITEM_VIS
#define VIS_NO_POOL			0x80	// the pool byte when the item is in no pool

	// Client: the host's index of a corpse here. FALSE: not known.
	BOOLEAN ItemsHostCorpse( UINT32 uiLocal, UINT32 &uiHost )
	{
		if ( gfMapValid )
			for ( std::map<UINT32, UINT32>::iterator it = gCorpseMap.begin(); it != gCorpseMap.end(); ++it )
				if ( it->second == uiLocal )
				{
					uiHost = it->first;
					return TRUE;
				}
		return FALSE;
	}

	static void PutU32( std::vector<UINT8> &bytes, UINT32 uiValue )
	{
		for ( int b = 0; b < 4; b++ )
			bytes.push_back( (UINT8)( uiValue >> ( 8 * b ) ) );
	}

	static BOOLEAN GetU32( const std::vector<UINT8> &bytes, size_t &uiPos, UINT32 &uiValue )
	{
		if ( uiPos + 4 > bytes.size() )
			return FALSE;
		uiValue = 0;
		for ( int b = 0; b < 4; b++ )
			uiValue |= (UINT32)bytes[ uiPos + b ] << ( 8 * b );
		uiPos += 4;
		return TRUE;
	}

	static BOOLEAN ItemExists( UINT32 i )
	{
		return i < guiNumWorldItems && i < gWorldItems.size() && gWorldItems[i].fExists;
	}

	static BOOLEAN CorpseExists( UINT32 i )
	{
		return (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size() && gRottingCorpse[i].fActivated;
	}

	static ITEM_POOL *PoolNode( UINT32 i )
	{
		ITEM_POOL *pPool = NULL;
		if ( !GetItemPool( gWorldItems[i].sGridNo, &pPool, gWorldItems[i].ubLevel ) )
			return NULL;
		for ( ; pPool != NULL; pPool = pPool->pNext )
			if ( pPool->iItemIndex == (INT32)i )
				return pPool;
		return NULL;
	}

	// The item's bVisible (low byte) and its pool node's (high byte; VIS_NO_POOL: in no pool).
	static UINT16 VisValue( UINT32 i )
	{
		ITEM_POOL *pNode = PoolNode( i );
		return (UINT16)( (UINT8)gWorldItems[i].bVisible | ( ( pNode ? (UINT8)pNode->bVisible : VIS_NO_POOL ) << 8 ) );
	}

	static void HostScanVis( BOOLEAN fNow, const char *pWhy );

	// Host: right after the sync's save. Items: count, then index, tile, item; corpses: count, then index, tile, body.
	void ItemsHostIndex( std::vector<UINT8> &bytes )
	{
		// The clients that do not load this sync get what changed before it (a seq older than the snapshot: the one
		// that loads drops it and takes the values from this index: the save has the items' values, not the pool nodes').
		HostScanVis( TRUE, "sync" );
		gVisSent.clear();
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
			if ( ItemExists( i ) )
				gVisSent[i] = VisValue( i );
		MapStateSyncTaken();
		EffectsSyncTaken();

		std::vector<UINT32> items, corpses;
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
			if ( ItemExists( i ) )
				items.push_back( i );
		for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
			if ( CorpseExists( i ) )
				corpses.push_back( i );

		bytes.clear();
		PutU32( bytes, (UINT32)items.size() );
		for ( size_t k = 0; k < items.size(); k++ )
		{
			PutU32( bytes, items[k] );
			PutU32( bytes, (UINT32)gWorldItems[ items[k] ].sGridNo );
			PutU32( bytes, gWorldItems[ items[k] ].object.usItem );
			// the visibility values too. The save keeps the item's bVisible but not its pool node's:
			// the load's AddItemToPool sets the node by AdjustItemPoolVisibility (INVISIBLE unless an item is VISIBLE),
			// while a closed container's SetItemPoolVisibilityHidden left HIDDEN_IN_OBJECT on the host.
			PutU32( bytes, VisValue( items[k] ) );
		}
		PutU32( bytes, (UINT32)corpses.size() );
		for ( size_t k = 0; k < corpses.size(); k++ )
		{
			PutU32( bytes, corpses[k] );
			PutU32( bytes, (UINT32)gRottingCorpse[ corpses[k] ].def.sGridNo );
			PutU32( bytes, gRottingCorpse[ corpses[k] ].def.ubBodyType );
		}
		UINT32 uiMapCount = 0;
		UINT64 uiMapHash = 0;
		MapChangesSyncValues( uiMapCount, uiMapHash );
		PutU32( bytes, uiMapCount );
		PutU32( bytes, (UINT32)uiMapHash );
		PutU32( bytes, (UINT32)( uiMapHash >> 32 ) );
		Log( "host: world index for the sync: %u items, %u corpses", (UINT32)items.size(), (UINT32)corpses.size() );
	}

	// Client: after loading the sync. FALSE: the tables do not pair (logged).
	BOOLEAN ItemsClientBuildMap( const std::vector<UINT8> &bytes )
	{
		size_t	uiPos = 0;
		UINT32	uiItems = 0, uiCorpses = 0;
		gItemMap.clear();
		gCorpseMap.clear();
		gfMapValid = FALSE;

		std::vector<UINT32> mine;
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
			if ( ItemExists( i ) )
				mine.push_back( i );
		if ( !GetU32( bytes, uiPos, uiItems ) || uiItems != mine.size() )
		{
			Log( "client: world items: %u on the host, %u here after the load", uiItems, (UINT32)mine.size() );
			return FALSE;
		}
		std::vector<UINT32> vis;
		for ( UINT32 k = 0; k < uiItems; k++ )
		{
			UINT32 uiHostIndex, uiGrid, uiItem, uiVis;
			if ( !GetU32( bytes, uiPos, uiHostIndex ) || !GetU32( bytes, uiPos, uiGrid ) || !GetU32( bytes, uiPos, uiItem ) ||
				!GetU32( bytes, uiPos, uiVis ) )
				return FALSE;
			vis.push_back( uiVis );
			WORLDITEM &item = gWorldItems[ mine[k] ];
			if ( (UINT32)item.sGridNo != uiGrid || item.object.usItem != uiItem )
			{
				Log( "client: world item %u (host %u) is item %u at %d here, item %u at %u on the host", mine[k], uiHostIndex,
					item.object.usItem, item.sGridNo, uiItem, uiGrid );
				return FALSE;
			}
			gItemMap[ uiHostIndex ] = mine[k];
		}
		// The host's visibility values (see ItemsHostIndex): the pool nodes' are not in the save. Not a repair: the load
		// rebuilds them by the engine's rule, which need not give the value the host's history left.
		UINT32 uiVisSet = 0;
		std::map< std::pair<INT32, UINT8>, BOOLEAN > visTiles;
		for ( UINT32 k = 0; k < uiItems; k++ )
		{
			WORLDITEM	&item = gWorldItems[ mine[k] ];
			ITEM_POOL	*pNode = PoolNode( mine[k] );
			INT8		bItem = (INT8)( vis[k] & 0xFF );
			UINT8		ubPool = (UINT8)( ( vis[k] >> 8 ) & 0xFF );
			if ( item.bVisible != bItem || ( pNode && ubPool != VIS_NO_POOL && (UINT8)pNode->bVisible != ubPool ) )
				uiVisSet++;
			item.bVisible = bItem;
			if ( pNode && ubPool != VIS_NO_POOL )
				pNode->bVisible = (INT8)ubPool;
			visTiles[ std::make_pair( item.sGridNo, item.ubLevel ) ] = TRUE;
		}
		for ( std::map< std::pair<INT32, UINT8>, BOOLEAN >::iterator it = visTiles.begin(); it != visTiles.end(); ++it )
			HandleItemObscuredFlag( it->first.first, it->first.second );
		if ( uiVisSet )
			Log( "client: world index: %u items' visibility values set to the host's (the load rebuilds the pool nodes' values)", uiVisSet );

		mine.clear();
		for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
			if ( CorpseExists( i ) )
				mine.push_back( i );
		if ( !GetU32( bytes, uiPos, uiCorpses ) || uiCorpses != mine.size() )
		{
			Log( "client: corpses: %u on the host, %u here after the load", uiCorpses, (UINT32)mine.size() );
			return FALSE;
		}
		for ( UINT32 k = 0; k < uiCorpses; k++ )
		{
			UINT32 uiHostIndex, uiGrid, uiBody;
			if ( !GetU32( bytes, uiPos, uiHostIndex ) || !GetU32( bytes, uiPos, uiGrid ) || !GetU32( bytes, uiPos, uiBody ) )
				return FALSE;
			ROTTING_CORPSE &corpse = gRottingCorpse[ mine[k] ];
			if ( (UINT32)corpse.def.sGridNo != uiGrid || corpse.def.ubBodyType != uiBody )
			{
				Log( "client: corpse %u (host %u) is body %u at %d here, body %u at %u on the host", mine[k], uiHostIndex,
					corpse.def.ubBodyType, corpse.def.sGridNo, uiBody, uiGrid );
				return FALSE;
			}
			gCorpseMap[ uiHostIndex ] = mine[k];
		}
		UINT32 uiMapCount = 0, uiMapLow = 0, uiMapHigh = 0;
		if ( !GetU32( bytes, uiPos, uiMapCount ) || !GetU32( bytes, uiPos, uiMapLow ) || !GetU32( bytes, uiPos, uiMapHigh ) )
			return FALSE;
		MapChangesSyncLoaded( uiMapCount, ( (UINT64)uiMapHigh << 32 ) | uiMapLow );
		gfMapValid = TRUE;
		Log( "client: world index paired: %u items, %u corpses", uiItems, uiCorpses );
		return TRUE;
	}

	static void Hash( UINT64 &uiHash, UINT32 uiValue )
	{
		for ( int b = 0; b < 4; b++ )
		{
			uiHash ^= (UINT8)( uiValue >> ( 8 * b ) );
			uiHash *= 1099511628211ULL;
		}
	}

	static void HashItem( UINT64 &uiHash, UINT32 i )
	{
		WORLDITEM &item = gWorldItems[i];
		Hash( uiHash, (UINT32)item.sGridNo );
		Hash( uiHash, item.ubLevel );
		Hash( uiHash, item.object.usItem );
		Hash( uiHash, item.object.ubNumberOfObjects );
		// the status of each object in the stack too (a damaged item on the ground, DamageItemOnGround).
		for ( UINT8 k = 0; k < item.object.ubNumberOfObjects; k++ )
			if ( item.object[k] != NULL )
				Hash( uiHash, (UINT32)(INT32)item.object[k]->data.objectStatus );
	}

	static void HashCorpse( UINT64 &uiHash, UINT32 i )
	{
		ROTTING_CORPSE &corpse = gRottingCorpse[i];
		Hash( uiHash, (UINT32)corpse.def.sGridNo );
		Hash( uiHash, (UINT32)(INT32)corpse.def.bLevel );
		Hash( uiHash, corpse.def.ubBodyType );
	}

	static UINT32 Fold( UINT64 uiHash )
	{
		return (UINT32)( uiHash ^ ( uiHash >> 32 ) );
	}

	// Both sides, in the host's index order: the host its existing entries, the client through the map. The count of
	// existing entries is hashed too, so an extra entry on the client shows. 0xFFFFFFFF on a client without a map.
	void ItemsCheckHashes( UINT32 &uiItems, UINT32 &uiCorpses )
	{
		UINT64 uiItemHash = 14695981039346656037ULL, uiCorpseHash = 14695981039346656037ULL;
		UINT32 uiItemCount = 0, uiCorpseCount = 0;

		if ( IsHost() )
		{
			for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
				if ( ItemExists( i ) ) { HashItem( uiItemHash, i ); uiItemCount++; }
			for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
				if ( CorpseExists( i ) ) { HashCorpse( uiCorpseHash, i ); uiCorpseCount++; }
		}
		else
		{
			if ( !gfMapValid )
			{
				uiItems = uiCorpses = 0xFFFFFFFF;
				return;
			}
			for ( std::map<UINT32, UINT32>::iterator it = gItemMap.begin(); it != gItemMap.end(); ++it )
			{
				if ( !ItemExists( it->second ) )
				{
					Hash( uiItemHash, 0xFFFFFFFF );
					continue;
				}
				HashItem( uiItemHash, it->second );
			}
			for ( std::map<UINT32, UINT32>::iterator it = gCorpseMap.begin(); it != gCorpseMap.end(); ++it )
			{
				if ( !CorpseExists( it->second ) )
				{
					Hash( uiCorpseHash, 0xFFFFFFFF );
					continue;
				}
				HashCorpse( uiCorpseHash, it->second );
			}
			for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
				if ( ItemExists( i ) )
					uiItemCount++;
			for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
				if ( CorpseExists( i ) )
					uiCorpseCount++;
		}
		Hash( uiItemHash, uiItemCount );
		Hash( uiCorpseHash, uiCorpseCount );
		uiItems = Fold( uiItemHash );
		uiCorpses = Fold( uiCorpseHash );
	}

	// Both sides: the visibility values in the host's index order (the client through the map), with the count.
	UINT32 ItemsVisHash()
	{
		UINT64 uiHash = 14695981039346656037ULL;
		UINT32 uiCount = 0;
		if ( IsHost() )
		{
			for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
				if ( ItemExists( i ) ) { Hash( uiHash, VisValue( i ) ); uiCount++; }
		}
		else
		{
			if ( !gfMapValid )
				return 0xFFFFFFFF;
			for ( std::map<UINT32, UINT32>::iterator it = gItemMap.begin(); it != gItemMap.end(); ++it )
				if ( ItemExists( it->second ) ) { Hash( uiHash, VisValue( it->second ) ); uiCount++; }
		}
		Hash( uiHash, uiCount );
		return Fold( uiHash );
	}

	UINT32 ItemsCountText( std::string &sText )
	{
		UINT32 uiItems = 0, uiCorpses = 0;
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
			if ( ItemExists( i ) )
				uiItems++;
		for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
			if ( CorpseExists( i ) )
				uiCorpses++;
		char zText[64];
		_snprintf( zText, sizeof(zText) - 1, "%u world items, %u corpses", uiItems, uiCorpses );
		zText[ sizeof(zText) - 1 ] = '\0';
		sText = zText;
		return uiItems;
	}

	// client: a world item's index on the other side, through the map. FALSE: not paired (or gone here).
	BOOLEAN ItemsHostIndexOf( UINT32 uiClient, UINT32 &uiHost )
	{
		if ( !gfMapValid || !ItemExists( uiClient ) )
			return FALSE;
		for ( std::map<UINT32, UINT32>::iterator it = gItemMap.begin(); it != gItemMap.end(); ++it )
		{
			if ( it->second == uiClient )
			{
				uiHost = it->first;
				return TRUE;
			}
		}
		return FALSE;
	}

	BOOLEAN ItemsClientIndexOf( UINT32 uiHost, UINT32 &uiClient )
	{
		std::map<UINT32, UINT32>::iterator it = gItemMap.find( uiHost );
		if ( !gfMapValid || it == gItemMap.end() || !ItemExists( it->second ) )
			return FALSE;
		uiClient = it->second;
		return TRUE;
	}

	void ItemsStop()
	{
		gVisSent.clear();
		gItemMap.clear();
		gCorpseMap.clear();
		gfMapValid = FALSE;
		gfApplying = FALSE;
		gPendingCorpses.clear();
		gPendingLocators.clear();
	}


	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// changes as events

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty() && gfWorldLoaded;
	}

	// Client: a change the host did not send (the engine made it here). Logged: it breaks the pairing.
	static void ClientLocalChange( const char *pWhat, INT32 iIndex )
	{
		if ( IsClient() && !gfApplying && gfWorldLoaded && ClientSkipsHostLogic() && !SyncClientBusy() )
			Log( "client: %s %d here, not from the host", pWhat, iIndex );
	}

	static void HostSendCorpse( INT32 iCorpseID )
	{
		if ( !CorpseExists( (UINT32)iCorpseID ) )
		{
			Log( "host: corpse %d went before it was sent", iCorpseID );
			return;
		}
		ROTTING_CORPSE	&corpse = gRottingCorpse[ iCorpseID ];
		UINT32			uiSeq = NextSeq();
		CoopWriter		msg( COOP_MSG_CORPSE, uiSeq );

		msg.U32( (UINT32)iCorpseID );
		msg.Bytes( (const UINT8 *)&corpse.def, sizeof(corpse.def) );
		msg.U8( corpse.fAttractCrowsOnlyWhenOnScreen ? 1 : 0 );
		SendToClients( msg );
		Log( "host: seq %u CORPSE %d body %u at %d level %d, visible %d", uiSeq, iCorpseID, corpse.def.ubBodyType,
			corpse.def.sGridNo, corpse.def.bLevel, corpse.def.bVisible );
	}

	// Host: send the corpses made since the last frame; before them the soldiers gone (TurnSoldierIntoCorpse removes
	// the soldier first) and the last group values.
	static void HostFlushCorpses()
	{
		if ( gPendingCorpses.empty() )
			return;
		std::vector<INT32> pending;
		pending.swap( gPendingCorpses );
		if ( !HostSends() )
			return;
		SoldiersFlush();
		GroupsFlush( "CORPSE" );
		for ( size_t i = 0; i < pending.size(); i++ )
			HostSendCorpse( pending[i] );
	}

	// Host: send the visibility values that changed since the last scan (every VIS_INTERVAL; fNow: at once). An item
	// the clients got by ITEM_ADD is not in gVisSent yet: its values go out at the next scan.
	static void HostScanVis( BOOLEAN fNow, const char *pWhy )
	{
		UINT32 uiNow = GetTickCount();
		if ( !HostSends() )
			return;
		if ( !fNow && uiNow - guiLastVisScan < VIS_INTERVAL )
			return;
		guiLastVisScan = uiNow;
		UINT8 ubRepair = gfVisRepair ? 1 : 0;
		gfVisRepair = FALSE;

		std::vector< std::pair<UINT32, UINT16> > changed;
		for ( std::map<UINT32, UINT16>::iterator it = gVisSent.begin(); it != gVisSent.end(); )
		{
			if ( !ItemExists( it->first ) )
				it = gVisSent.erase( it );		// removed without the hook (a sector change): the sync has it
			else
				++it;
		}
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
		{
			if ( !ItemExists( i ) )
				continue;
			UINT16 usValue = VisValue( i );
			std::map<UINT32, UINT16>::iterator it = gVisSent.find( i );
			if ( it != gVisSent.end() && it->second == usValue )
				continue;
			changed.push_back( std::make_pair( i, usValue ) );
			gVisSent[i] = usValue;
		}
		for ( size_t uiFirst = 0; uiFirst < changed.size(); uiFirst += VIS_MAX_ENTRIES )
		{
			size_t		uiEnd = (std::min)( changed.size(), uiFirst + VIS_MAX_ENTRIES );
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_ITEM_VIS, uiSeq );
			std::string	sList;

			msg.U8( ubRepair );		// 1 = a repair (the client logs each value it changes)
			msg.U16( (UINT16)( uiEnd - uiFirst ) );
			for ( size_t k = uiFirst; k < uiEnd; k++ )
			{
				msg.U32( changed[k].first );
				msg.U8( (UINT8)( changed[k].second & 0xFF ) );
				msg.U8( (UINT8)( changed[k].second >> 8 ) );
				if ( k - uiFirst < 12 )
				{
					char zEntry[48];
					_snprintf( zEntry, sizeof(zEntry), " %u:%d/%d", changed[k].first, (INT8)( changed[k].second & 0xFF ),
						(INT8)( changed[k].second >> 8 ) );
					zEntry[ sizeof(zEntry) - 1 ] = '\0';
					sList += zEntry;
				}
			}
			SendToClients( msg );
			Log( "host: seq %u ITEM_VIS %u items%s%s%s%s", uiSeq, (UINT32)( uiEnd - uiFirst ), ubRepair ? ", a repair" : "", pWhy ? " (" : "",
				pWhy ? pWhy : "", pWhy ? ")" : "" );
			Log( "host: seq %u ITEM_VIS index:item/pool%s%s", uiSeq, sList.c_str(), uiEnd - uiFirst > 12 ? " ..." : "" );
		}
	}

	// (Before, the found items' list showed only on the host.) SetItemPoolLocator flashes a pool and shows
	// its item list (RenderTopmostFlashingItems -> DrawItemPoolList). The client takes visibility from the host (ITEM_VIS)
	// and never runs the find itself, so the host sends each locator (ITEM_LOCATOR, after the visibility it goes with).
	void ItemPoolLocator( ITEM_POOL *pItemPool )
	{
		if ( !IsHost() || !HostSends() || pItemPool == NULL || !gfWorldLoaded )
			return;
		gPendingLocators.push_back( std::make_pair( pItemPool->sGridNo, pItemPool->ubLevel ) );
	}

	static void HostSendLocators()
	{
		if ( gPendingLocators.empty() )
			return;
		std::vector< std::pair<INT32, UINT8> > pending;
		pending.swap( gPendingLocators );
		if ( !HostSends() )
			return;
		HostScanVis( TRUE, "before a locator" );
		for ( size_t i = 0; i < pending.size(); i++ )
		{
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_ITEM_LOCATOR, uiSeq );
			msg.U32( (UINT32)pending[i].first );
			msg.U8( pending[i].second );
			SendToClients( msg );
			Log( "host: seq %u ITEM_LOCATOR at %d level %u", uiSeq, pending[i].first, (UINT32)pending[i].second );
		}
	}

	static void ClientApplyLocator( CoopReader &msg )
	{
		INT32	sGridNo = (INT32)msg.U32();
		UINT8	ubLevel = msg.U8();
		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) )
			return;
		ITEM_POOL *pPool = NULL;
		if ( GetItemPool( sGridNo, &pPool, ubLevel ) && pPool != NULL )
		{
			SetItemPoolLocator( pPool );
			Log( "client: seq %u ITEM_LOCATOR at %d level %u: shown", msg.Seq(), sGridNo, (UINT32)ubLevel );
		}
		else
			Log( "client: seq %u ITEM_LOCATOR at %d level %u: no item pool here", msg.Seq(), sGridNo, (UINT32)ubLevel );
	}

	void ItemsUpdate()
	{
		if ( IsHost() )
		{
			HostFlushCorpses();
			HostScanVis( FALSE, NULL );
			HostSendLocators();
		}
	}

	// Host: before a desync check.
	void ItemsVisFlush()
	{
		if ( IsHost() )
			HostScanVis( TRUE, NULL );
	}

	// Host: a desync check found a difference: every item's values again at the next scan.
	void ItemsVisResend( const char *pWhy )
	{
		if ( !IsHost() )
			return;
		gVisSent.clear();
		gfVisRepair = TRUE;
		Log( "host: item visibility sent again (%s)", pWhy );
	}

	void WorldItemAdded( INT32 iItemIndex )
	{
		ClientLocalChange( "world item added", iItemIndex );
		GroundAdded( iItemIndex );				// CoopInvKeys.cpp
		SectorInvWorldAdded( iItemIndex );		// an open shared list of the loaded sector
		if ( !HostSends() || !ItemExists( (UINT32)iItemIndex ) )
			return;
		HostFlushCorpses();
		GroupsFlush( "ITEM_ADD" );		// e.g. the slot it came from, first

		WORLDITEM			&item = gWorldItems[ iItemIndex ];
		std::vector<UINT8>	data;
		if ( !SyncObjectToBytes( item.object, data ) )
		{
			Log( "host: world item %d (item %u) could not be written; not sent", iItemIndex, item.object.usItem );
			return;
		}
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_ITEM_ADD, uiSeq );

		msg.U32( (UINT32)iItemIndex );
		msg.U32( (UINT32)item.sGridNo );
		msg.U8( item.ubLevel );
		msg.U16( item.usFlags );
		msg.U8( (UINT8)item.bRenderZHeightAboveLevel );
		msg.U8( (UINT8)item.bVisible );
		msg.U16( (UINT16)item.soldierID );
		msg.Bytes( data.data(), (UINT32)data.size() );
		SendToClients( msg );
		Log( "host: seq %u ITEM_ADD %d item %u x%u at %d level %u, visible %d", uiSeq, iItemIndex, item.object.usItem,
			item.object.ubNumberOfObjects, item.sGridNo, item.ubLevel, item.bVisible );
	}

	// An item that stays where it is but changed (DamageItemOnGround from an explosion: its status; seen:
	// a short throw damaged the tool kit next to Vinny, the client kept
	// it at 100 until a check repaired it). The client replaces its copy of the object in place.
	void WorldItemChanged( INT32 iItemIndex )
	{
		if ( !HostSends() || !ItemExists( (UINT32)iItemIndex ) )
			return;
		WORLDITEM			&item = gWorldItems[ iItemIndex ];
		std::vector<UINT8>	data;
		if ( !SyncObjectToBytes( item.object, data ) )
		{
			Log( "host: world item %d (item %u) could not be written; change not sent", iItemIndex, item.object.usItem );
			return;
		}
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_ITEM_DATA, uiSeq );
		msg.U32( (UINT32)iItemIndex );
		msg.Bytes( data.data(), (UINT32)data.size() );
		SendToClients( msg );
		Log( "host: seq %u ITEM_DATA %d item %u x%u at %d, status %d", uiSeq, iItemIndex, item.object.usItem,
			item.object.ubNumberOfObjects, item.sGridNo, item.object.exists() ? (INT32)item.object[0]->data.objectStatus : -1 );
	}

	void WorldItemRemoved( INT32 iItemIndex )
	{
		ClientLocalChange( "world item removed", iItemIndex );
		SectorInvWorldRemoved( iItemIndex );
		if ( !HostSends() )
			return;
		HostFlushCorpses();
		GroupsFlush( "ITEM_REMOVE" );

		gVisSent.erase( (UINT32)iItemIndex );
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_ITEM_REMOVE, uiSeq );

		msg.U32( (UINT32)iItemIndex );
		SendToClients( msg );
		Log( "host: seq %u ITEM_REMOVE %d (item %u at %d)", uiSeq, iItemIndex, gWorldItems[ iItemIndex ].object.usItem,
			gWorldItems[ iItemIndex ].sGridNo );
	}

	void CorpseAdded( INT32 iCorpseID )
	{
		ClientLocalChange( "corpse added", iCorpseID );
		if ( HostSends() && iCorpseID >= 0 )
			gPendingCorpses.push_back( iCorpseID );
	}

	void CorpseRemoved( INT32 iCorpseID )
	{
		ClientLocalChange( "corpse removed", iCorpseID );
		if ( !HostSends() )
			return;
		for ( size_t i = 0; i < gPendingCorpses.size(); i++ )
		{
			if ( gPendingCorpses[i] == iCorpseID )
			{
				gPendingCorpses.erase( gPendingCorpses.begin() + i );		// never sent: nothing to take back
				Log( "host: corpse %d removed before it was sent", iCorpseID );
				return;
			}
		}
		HostFlushCorpses();
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CORPSE_GONE, uiSeq );

		msg.U32( (UINT32)iCorpseID );
		SendToClients( msg );
		Log( "host: seq %u CORPSE_GONE %d", uiSeq, iCorpseID );
	}

	// Host: before another event, send the corpses made so far (keeps the host's order).
	void ItemsFlush()
	{
		if ( IsHost() )
			HostFlushCorpses();
	}

	static void ClientApplyItemAdd( CoopReader &msg )
	{
		UINT32			uiHost = msg.U32();
		INT32			sGridNo = (INT32)msg.U32();
		UINT8			ubLevel = msg.U8();
		UINT16			usFlags = msg.U16();
		INT8			bHeight = (INT8)msg.U8();
		INT8			bVisible = (INT8)msg.U8();
		UINT16			usSoldier = msg.U16();
		UINT32			uiLength = 0;
		const UINT8		*pData = msg.Bytes( uiLength, 1 << 20 );

		if ( !msg.OK() )
			return;
		if ( !gfMapValid )
		{
			Log( "client: seq %u ITEM_ADD %u: no world index (waiting for the game)", msg.Seq(), uiHost );
			return;
		}
		OBJECTTYPE obj;
		if ( !SyncObjectFromBytes( pData, uiLength, obj ) )
		{
			Log( "client: seq %u ITEM_ADD %u: the item could not be read", msg.Seq(), uiHost );
			return;
		}
		INT32 iIndex = -1;
		gfApplying = TRUE;
		AddItemToPoolAndGetIndex( sGridNo, &obj, bVisible, ubLevel, usFlags, bHeight, (SoldierID)usSoldier, &iIndex );
		gfApplying = FALSE;
		if ( iIndex < 0 || !ItemExists( (UINT32)iIndex ) )
		{
			Log( "client: seq %u ITEM_ADD %u: not added here (item %u at %d)", msg.Seq(), uiHost, obj.usItem, sGridNo );
			return;
		}
		if ( gItemMap.count( uiHost ) )
			Log( "client: seq %u ITEM_ADD %u: the host index was paired already (with %u)", msg.Seq(), uiHost, gItemMap[ uiHost ] );
		gItemMap[ uiHost ] = (UINT32)iIndex;
		if ( gWorldItems[ iIndex ].sGridNo != sGridNo )
			Log( "client: seq %u ITEM_ADD %u landed at %d, host %d", msg.Seq(), uiHost, gWorldItems[ iIndex ].sGridNo, sGridNo );
		Log( "client: seq %u ITEM_ADD %u -> %d, item %u x%u at %d", msg.Seq(), uiHost, iIndex, obj.usItem,
			obj.ubNumberOfObjects, gWorldItems[ iIndex ].sGridNo );
	}

	static void ClientApplyItemRemove( CoopReader &msg )
	{
		UINT32 uiHost = msg.U32();

		if ( !msg.OK() || !gfMapValid )
			return;
		std::map<UINT32, UINT32>::iterator it = gItemMap.find( uiHost );
		if ( it == gItemMap.end() || !ItemExists( it->second ) )
		{
			Log( "client: seq %u ITEM_REMOVE %u: not here", msg.Seq(), uiHost );
			if ( it != gItemMap.end() )
				gItemMap.erase( it );
			return;
		}
		INT32		iIndex = (INT32)it->second;
		WORLDITEM	&item = gWorldItems[ iIndex ];
		gItemMap.erase( it );
		gfApplying = TRUE;
		BOOLEAN fPool = RemoveItemFromPool( item.sGridNo, iIndex, item.ubLevel );
		if ( !fPool )
			RemoveItemFromWorld( iIndex );		// the host's item had no pool either (or this one lost it): logged
		gfApplying = FALSE;
		Log( "client: seq %u ITEM_REMOVE %u -> %d%s", msg.Seq(), uiHost, iIndex, fPool ? "" : " (not in a pool here)" );
	}

	static void ClientApplyItemData( CoopReader &msg )
	{
		UINT32			uiHost = msg.U32();
		UINT32			uiLength = 0;
		const UINT8		*pData = msg.Bytes( uiLength, 1 << 20 );

		if ( !msg.OK() || !gfMapValid )
			return;
		std::map<UINT32, UINT32>::iterator it = gItemMap.find( uiHost );
		if ( it == gItemMap.end() || !ItemExists( it->second ) )
		{
			Log( "client: seq %u ITEM_DATA %u: not here", msg.Seq(), uiHost );
			return;
		}
		OBJECTTYPE obj;
		if ( !SyncObjectFromBytes( pData, uiLength, obj ) )
		{
			Log( "client: seq %u ITEM_DATA %u: the item could not be read", msg.Seq(), uiHost );
			return;
		}
		WORLDITEM &item = gWorldItems[ it->second ];
		item.object = obj;
		Log( "client: seq %u ITEM_DATA %u -> %u item %u x%u at %d, status %d", msg.Seq(), uiHost, it->second, item.object.usItem,
			item.object.ubNumberOfObjects, item.sGridNo, item.object.exists() ? (INT32)item.object[0]->data.objectStatus : -1 );
		SetRenderFlags( RENDER_FLAG_FULL );
	}

	static void ClientApplyCorpse( CoopReader &msg )
	{
		UINT32			uiHost = msg.U32();
		UINT32			uiLength = 0;
		const UINT8		*pData = msg.Bytes( uiLength, 4096 );
		UINT8			ubCrows = msg.U8();

		if ( !msg.OK() || !gfMapValid )
			return;
		ROTTING_CORPSE_DEFINITION def;
		if ( uiLength != sizeof(def) )
		{
			Log( "client: seq %u CORPSE %u: %u bytes, expected %u", msg.Seq(), uiHost, uiLength, (UINT32)sizeof(def) );
			return;
		}
		memcpy( &def, pData, sizeof(def) );
		gfApplying = TRUE;
		INT32 iIndex = AddRottingCorpse( &def );
		gfApplying = FALSE;
		if ( iIndex < 0 )
		{
			Log( "client: seq %u CORPSE %u: not made here (body %u at %d)", msg.Seq(), uiHost, def.ubBodyType, def.sGridNo );
			return;
		}
		gRottingCorpse[ iIndex ].fAttractCrowsOnlyWhenOnScreen = ubCrows ? TRUE : FALSE;		// the host's roll
		gRottingCorpse[ iIndex ].def.bVisible = def.bVisible;
		if ( gCorpseMap.count( uiHost ) )
			Log( "client: seq %u CORPSE %u: the host index was paired already (with %u)", msg.Seq(), uiHost, gCorpseMap[ uiHost ] );
		gCorpseMap[ uiHost ] = (UINT32)iIndex;
		// A player merc's corpse: TurnSoldierIntoCorpse (Rotting Corpses.cpp ~1088-1102) took the merc off the map just
		// before (RemoveSoldierFromGridNo; other teams' soldiers go as SOLDIER_GONE). Nothing else sends it (before,
		// the dead merc kept standing here at its tile, the desync check found "place", its repair failed).
		if ( def.ubProfile != NO_PROFILE )
		{
			for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			{
				SOLDIERTYPE *pSoldier = id;
				if ( pSoldier->bActive && pSoldier->ubProfile == def.ubProfile && pSoldier->stats.bLife <= 0 &&
					pSoldier->sGridNo == def.sGridNo )
				{
					pSoldier->RemoveSoldierFromGridNo();
					Log( "client: seq %u CORPSE %u: dead merc %u taken off the map, as on the host", msg.Seq(), uiHost,
						(UINT16)pSoldier->ubID );
				}
			}
		}
		SetRenderFlags( RENDER_FLAG_FULL );
		Log( "client: seq %u CORPSE %u -> %d, body %u at %d level %d", msg.Seq(), uiHost, iIndex, def.ubBodyType, def.sGridNo,
			def.bLevel );
	}

	static void ClientApplyCorpseGone( CoopReader &msg )
	{
		UINT32 uiHost = msg.U32();

		if ( !msg.OK() || !gfMapValid )
			return;
		std::map<UINT32, UINT32>::iterator it = gCorpseMap.find( uiHost );
		if ( it == gCorpseMap.end() || !CorpseExists( it->second ) )
		{
			Log( "client: seq %u CORPSE_GONE %u: not here", msg.Seq(), uiHost );
			if ( it != gCorpseMap.end() )
				gCorpseMap.erase( it );
			return;
		}
		INT32 iIndex = (INT32)it->second;
		gCorpseMap.erase( it );
		gfApplying = TRUE;
		RemoveCorpse( iIndex );
		gfApplying = FALSE;
		SetRenderFlags( RENDER_FLAG_FULL );
		Log( "client: seq %u CORPSE_GONE %u -> %d", msg.Seq(), uiHost, iIndex );
	}

	// Client: the host's values, as SetItemPoolVisibilityOn ends (obscured flag, redraw; no locator).
	static void ClientApplyItemVis( CoopReader &msg )
	{
		UINT8	ubRepair = msg.U8();
		UINT16	usCount = msg.U16();
		UINT32	uiApplied = 0, uiMissing = 0, uiChanged = 0;
		std::map< std::pair<INT32, UINT8>, BOOLEAN > tiles;

		if ( !msg.OK() || !gfMapValid )
			return;
		for ( UINT16 n = 0; n < usCount; n++ )
		{
			UINT32	uiHost = msg.U32();
			INT8	bItem = (INT8)msg.U8();
			UINT8	ubPool = msg.U8();
			if ( !msg.OK() )
				break;
			std::map<UINT32, UINT32>::iterator it = gItemMap.find( uiHost );
			if ( it == gItemMap.end() || !ItemExists( it->second ) )
			{
				uiMissing++;
				continue;
			}
			WORLDITEM	&item = gWorldItems[ it->second ];
			ITEM_POOL	*pNode = PoolNode( it->second );
			if ( item.bVisible != bItem || ( pNode && (UINT8)pNode->bVisible != ubPool ) )
			{
				uiChanged++;
				if ( ubRepair )		// a repair says what it changed (a difference is a bug to find)
					Log( "client: seq %u REPAIR item visibility: host item %u (here %u, item %u at %d): item %d, pool %d here; %d, %d on the host",
						msg.Seq(), uiHost, it->second, item.object.usItem, item.sGridNo, item.bVisible, pNode ? pNode->bVisible : -1, bItem,
						ubPool == VIS_NO_POOL ? -1 : (INT8)ubPool );
			}
			item.bVisible = bItem;
			if ( pNode && ubPool != VIS_NO_POOL )
				pNode->bVisible = (INT8)ubPool;
			else if ( ( pNode != NULL ) != ( ubPool != VIS_NO_POOL ) )
				Log( "client: seq %u ITEM_VIS %u: in a pool %s, %s on the host", msg.Seq(), uiHost, pNode ? "here" : "not here",
					ubPool != VIS_NO_POOL ? "in one" : "in none" );
			tiles[ std::make_pair( item.sGridNo, item.ubLevel ) ] = TRUE;
			uiApplied++;
		}
		for ( std::map< std::pair<INT32, UINT8>, BOOLEAN >::iterator it = tiles.begin(); it != tiles.end(); ++it )
			HandleItemObscuredFlag( it->first.first, it->first.second );
		if ( uiChanged )
			SetRenderFlags( RENDER_FLAG_FULL );
		Log( "client: seq %u ITEM_VIS %u items, %u changed here%s%s", msg.Seq(), uiApplied, uiChanged,
			uiMissing ? " (some not here)" : "", ubRepair ? " (a repair)" : "" );
		if ( uiMissing )
			Log( "client: seq %u ITEM_VIS: %u items not here", msg.Seq(), uiMissing );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the targeted repair of world items and corpses
	//
	// The check carries one hash per table, so it says only that the tables differ, not which entries. The host then
	// sends that client its whole table (ITEMS_REPAIR, in parts: host index and the item's full data, or the corpse's
	// definition) at its present time; the client takes it at the same playback point (after every event before it),
	// compares entry by entry through its index map and changes only what differs: an entry missing here is added, one
	// that differs (tile, level, the item's data) is replaced, one the host has not (paired or never paired) is removed.
	// Each change is logged as REPAIR: a difference is a bug to find, the repair only a safety net.
	// The last part carries the host's hash of the table at that moment; the client compares its own after the repair.

#define REPAIR_PART_ENTRIES		128

	enum { REPAIR_ITEMS = 1, REPAIR_CORPSES = 2 };

	struct REPAIR_ITEM
	{
		UINT32				uiHost;
		INT32				sGridNo;
		UINT8				ubLevel;
		UINT16				usFlags;
		INT8				bHeight;
		INT8				bVisible;
		UINT16				usSoldier;
		UINT16				usVis;		// VisValue
		std::vector<UINT8>	data;
	};

	struct REPAIR_CORPSE
	{
		UINT32						uiHost;
		ROTTING_CORPSE_DEFINITION	def;
		UINT8						ubCrows;
	};

	static std::vector<REPAIR_ITEM>		gRepairItems;		// client: the parts so far
	static std::vector<REPAIR_CORPSE>	gRepairCorpses;
	static UINT16						gusRepairPartsGot[3] = { 0, 0, 0 };

	static void SendRepairPart( UINT8 ubPlayer, UINT8 ubKind, UINT16 usPart, UINT16 usParts, UINT32 uiTotal, UINT32 uiHash,
		const std::vector<UINT32> &indices, size_t uiFirst, size_t uiEnd )
	{
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_ITEMS_REPAIR, uiSeq );
		msg.U8( ubKind );
		msg.U16( usPart );
		msg.U16( usParts );
		msg.U32( uiTotal );
		msg.U32( uiHash );
		msg.U16( (UINT16)( uiEnd - uiFirst ) );
		for ( size_t k = uiFirst; k < uiEnd; k++ )
		{
			UINT32 i = indices[k];
			if ( ubKind == REPAIR_ITEMS )
			{
				WORLDITEM			&item = gWorldItems[i];
				std::vector<UINT8>	data;
				if ( !SyncObjectToBytes( item.object, data ) )
					Log( "host: world item %u (item %u) could not be written for the repair", i, item.object.usItem );
				msg.U32( i );
				msg.U32( (UINT32)item.sGridNo );
				msg.U8( item.ubLevel );
				msg.U16( item.usFlags );
				msg.U8( (UINT8)item.bRenderZHeightAboveLevel );
				msg.U8( (UINT8)item.bVisible );
				msg.U16( (UINT16)item.soldierID );
				msg.U16( VisValue( i ) );
				msg.Bytes( data.data(), (UINT32)data.size() );
			}
			else
			{
				ROTTING_CORPSE &corpse = gRottingCorpse[i];
				msg.U32( i );
				msg.Bytes( (const UINT8 *)&corpse.def, sizeof(corpse.def) );
				msg.U8( corpse.fAttractCrowsOnlyWhenOnScreen ? 1 : 0 );
			}
		}
		if ( SyncHostHoldsWorldEvent( msg ) )
		{
			Log( "host: ITEMS_REPAIR not sent (a sector change is under way; the sync after it has the tables)" );
			return;
		}
		SendToPlayer( ubPlayer, msg );
		Log( "host: seq %u ITEMS_REPAIR to %s: %s part %u of %u, %u entries (%u in all, hash %08x)", uiSeq, PlayerName( ubPlayer ).c_str(),
			ubKind == REPAIR_ITEMS ? "world items" : "corpses", usPart + 1, usParts, (UINT32)( uiEnd - uiFirst ), uiTotal, uiHash );
	}

	// Host: a check found the world items (fItems) or the corpses (fCorpses) of that client different.
	void ItemsSendRepair( UINT8 ubPlayer, BOOLEAN fItems, BOOLEAN fCorpses )
	{
		if ( !HostSends() )
			return;
		HostFlushCorpses();		// a corpse made this frame goes out first (else its CORPSE would come after the list: twice)
		UINT32 uiItemHash = 0, uiCorpseHash = 0;
		ItemsCheckHashes( uiItemHash, uiCorpseHash );
		for ( UINT8 ubKind = REPAIR_ITEMS; ubKind <= REPAIR_CORPSES; ubKind++ )
		{
			if ( ( ubKind == REPAIR_ITEMS && !fItems ) || ( ubKind == REPAIR_CORPSES && !fCorpses ) )
				continue;
			std::vector<UINT32> indices;
			if ( ubKind == REPAIR_ITEMS )
			{
				for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
					if ( ItemExists( i ) )
						indices.push_back( i );
			}
			else
			{
				for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
					if ( CorpseExists( i ) )
						indices.push_back( i );
			}
			UINT16 usParts = (UINT16)( ( indices.size() + REPAIR_PART_ENTRIES - 1 ) / REPAIR_PART_ENTRIES );
			if ( usParts == 0 )
				usParts = 1;
			for ( UINT16 usPart = 0; usPart < usParts; usPart++ )
			{
				size_t uiFirst = (size_t)usPart * REPAIR_PART_ENTRIES;
				size_t uiEnd = (std::min)( indices.size(), uiFirst + REPAIR_PART_ENTRIES );
				SendRepairPart( ubPlayer, ubKind, usPart, usParts, (UINT32)indices.size(), ubKind == REPAIR_ITEMS ? uiItemHash : uiCorpseHash,
					indices, uiFirst, uiEnd );
			}
		}
	}

	// Client: remove a world item here (the host's change or a repair; the hooks stay quiet).
	static BOOLEAN ClientRemoveWorldItem( INT32 iIndex )
	{
		WORLDITEM &item = gWorldItems[ iIndex ];
		gfApplying = TRUE;
		BOOLEAN fPool = RemoveItemFromPool( item.sGridNo, iIndex, item.ubLevel );
		if ( !fPool )
			RemoveItemFromWorld( iIndex );
		gfApplying = FALSE;
		return fPool;
	}

	static void ItemText( char *zText, size_t uiSize, UINT32 i )
	{
		WORLDITEM &item = gWorldItems[i];
		_snprintf( zText, uiSize, "item %u x%u status %d at %d level %u", item.object.usItem, item.object.ubNumberOfObjects,
			( item.object.ubNumberOfObjects > 0 && item.object[0] != NULL ) ? (INT32)item.object[0]->data.objectStatus : -1, item.sGridNo,
			item.ubLevel );
		zText[ uiSize - 1 ] = '\0';
	}

	static void ObjectText( char *zText, size_t uiSize, OBJECTTYPE &obj, INT32 sGridNo, UINT8 ubLevel )
	{
		_snprintf( zText, uiSize, "item %u x%u status %d at %d level %u", obj.usItem, obj.ubNumberOfObjects,
			( obj.ubNumberOfObjects > 0 && obj[0] != NULL ) ? (INT32)obj[0]->data.objectStatus : -1, sGridNo, ubLevel );
		zText[ uiSize - 1 ] = '\0';
	}

	static void ClientRepairItems( UINT32 uiSeq, UINT32 uiHostHash )
	{
		std::map<UINT32, const REPAIR_ITEM *> host;
		for ( size_t k = 0; k < gRepairItems.size(); k++ )
			host[ gRepairItems[k].uiHost ] = &gRepairItems[k];
		UINT32 uiSame = 0, uiAdded = 0, uiReplaced = 0, uiRemoved = 0, uiFailed = 0;
		char zHere[96], zHost[96];

		// Pairs the host has not.
		std::vector<UINT32> gone;
		for ( std::map<UINT32, UINT32>::iterator it = gItemMap.begin(); it != gItemMap.end(); ++it )
			if ( !host.count( it->first ) )
				gone.push_back( it->first );
		for ( size_t k = 0; k < gone.size(); k++ )
		{
			UINT32 uiHere = gItemMap[ gone[k] ];
			gItemMap.erase( gone[k] );
			if ( !ItemExists( uiHere ) )
				continue;		// gone here too: only the pair was left
			ItemText( zHere, sizeof(zHere), uiHere );
			Log( "client: seq %u REPAIR world item host %u (here %u, %s): not on the host; removed here", uiSeq, gone[k], uiHere, zHere );
			ClientRemoveWorldItem( (INT32)uiHere );
			uiRemoved++;
		}
		// Items here that no host index names.
		std::set<UINT32> paired;
		for ( std::map<UINT32, UINT32>::iterator it = gItemMap.begin(); it != gItemMap.end(); ++it )
			paired.insert( it->second );
		for ( UINT32 i = 0; i < guiNumWorldItems && i < gWorldItems.size(); i++ )
		{
			if ( !ItemExists( i ) || paired.count( i ) )
				continue;
			ItemText( zHere, sizeof(zHere), i );
			Log( "client: seq %u REPAIR world item %u here (%s): not paired with a host item; removed here", uiSeq, i, zHere );
			ClientRemoveWorldItem( (INT32)i );
			uiRemoved++;
		}
		// The host's items: the same, different or missing here.
		for ( std::map<UINT32, const REPAIR_ITEM *>::iterator it = host.begin(); it != host.end(); ++it )
		{
			const REPAIR_ITEM	&e = *it->second;
			OBJECTTYPE			obj;
			if ( !SyncObjectFromBytes( e.data.data(), (UINT32)e.data.size(), obj ) )
			{
				Log( "client: seq %u REPAIR world item host %u: the host's item could not be read", uiSeq, e.uiHost );
				uiFailed++;
				continue;
			}
			ObjectText( zHost, sizeof(zHost), obj, e.sGridNo, e.ubLevel );
			std::map<UINT32, UINT32>::iterator pair = gItemMap.find( e.uiHost );
			if ( pair != gItemMap.end() && ItemExists( pair->second ) )
			{
				WORLDITEM			&item = gWorldItems[ pair->second ];
				std::vector<UINT8>	mine;
				SyncObjectToBytes( item.object, mine );
				if ( item.sGridNo == e.sGridNo && item.ubLevel == e.ubLevel && mine == e.data )
				{
					uiSame++;
					continue;
				}
				ItemText( zHere, sizeof(zHere), pair->second );
				// a TNT in a closed container differed in data alone (same status); which bytes, to
				// find the field (offsets in OBJECTTYPE::Save's layout: the POD part, then per object ObjectData, ...).
				if ( mine != e.data )
				{
					std::string sBytes;
					UINT32 uiDiff = 0;
					size_t uiLen = (std::max)( mine.size(), e.data.size() );
					for ( size_t b = 0; b < uiLen; b++ )
					{
						INT32 iMine = b < mine.size() ? mine[b] : -1, iHost = b < e.data.size() ? e.data[b] : -1;
						if ( iMine == iHost )
							continue;
						if ( uiDiff++ < 8 )
						{
							char z[40];
							_snprintf( z, sizeof(z) - 1, "%s%u: %d/%d", sBytes.empty() ? "" : ", ", (UINT32)b, iMine, iHost );
							z[ sizeof(z) - 1 ] = '\0';
							sBytes += z;
						}
					}
					Log( "client: seq %u REPAIR world item host %u: %u of %u/%u bytes differ (offset: here/host) %s", uiSeq, e.uiHost, uiDiff,
						(UINT32)mine.size(), (UINT32)e.data.size(), sBytes.c_str() );
				}
				Log( "client: seq %u REPAIR world item host %u (here %u): %s here, %s on the host%s; replaced", uiSeq, e.uiHost, pair->second,
					zHere, zHost, ( item.sGridNo == e.sGridNo && item.ubLevel == e.ubLevel && item.object.usItem == obj.usItem &&
					item.object.ubNumberOfObjects == obj.ubNumberOfObjects ) ? " (the item's data differs)" : "" );
				ClientRemoveWorldItem( (INT32)pair->second );
				gItemMap.erase( pair );
				uiReplaced++;
			}
			else
			{
				Log( "client: seq %u REPAIR world item host %u (%s): missing here; added", uiSeq, e.uiHost, zHost );
				if ( pair != gItemMap.end() )
					gItemMap.erase( pair );
				uiAdded++;
			}
			INT32 iIndex = -1;
			gfApplying = TRUE;
			AddItemToPoolAndGetIndex( e.sGridNo, &obj, e.bVisible, e.ubLevel, e.usFlags, e.bHeight, (SoldierID)e.usSoldier, &iIndex );
			gfApplying = FALSE;
			if ( iIndex < 0 || !ItemExists( (UINT32)iIndex ) )
			{
				Log( "client: seq %u REPAIR world item host %u: not added here", uiSeq, e.uiHost );
				uiFailed++;
				continue;
			}
			gItemMap[ e.uiHost ] = (UINT32)iIndex;
			// The host's visibility values with it (as ITEM_VIS; the host's sent values stay right).
			WORLDITEM	&item = gWorldItems[ iIndex ];
			ITEM_POOL	*pNode = PoolNode( (UINT32)iIndex );
			item.bVisible = (INT8)( e.usVis & 0xFF );
			if ( pNode && ( e.usVis >> 8 ) != VIS_NO_POOL )
				pNode->bVisible = (INT8)( e.usVis >> 8 );
			HandleItemObscuredFlag( item.sGridNo, item.ubLevel );
		}
		SetRenderFlags( RENDER_FLAG_FULL );
		UINT32 uiItems = 0, uiCorpses = 0;
		ItemsCheckHashes( uiItems, uiCorpses );
		BOOLEAN fSame = ( uiItems == uiHostHash );
		DesyncCountRepair( fSame );
		Log( "client: seq %u ITEMS_REPAIR world items: %u on the host; %u the same, %u added, %u replaced, %u removed here%s; hash %08x, host %08x: %s",
			uiSeq, (UINT32)gRepairItems.size(), uiSame, uiAdded, uiReplaced, uiRemoved, uiFailed ? " (some failed)" : "", uiItems, uiHostHash,
			fSame ? "matches the host" : "STILL DIFFERS" );
	}

	static void ClientRepairCorpses( UINT32 uiSeq, UINT32 uiHostHash )
	{
		std::map<UINT32, const REPAIR_CORPSE *> host;
		for ( size_t k = 0; k < gRepairCorpses.size(); k++ )
			host[ gRepairCorpses[k].uiHost ] = &gRepairCorpses[k];
		UINT32 uiSame = 0, uiAdded = 0, uiReplaced = 0, uiRemoved = 0, uiFailed = 0;

		std::vector<UINT32> gone;
		for ( std::map<UINT32, UINT32>::iterator it = gCorpseMap.begin(); it != gCorpseMap.end(); ++it )
			if ( !host.count( it->first ) )
				gone.push_back( it->first );
		for ( size_t k = 0; k < gone.size(); k++ )
		{
			UINT32 uiHere = gCorpseMap[ gone[k] ];
			gCorpseMap.erase( gone[k] );
			if ( !CorpseExists( uiHere ) )
				continue;
			Log( "client: seq %u REPAIR corpse host %u (here %u, body %u at %d): not on the host; removed here", uiSeq, gone[k], uiHere,
				gRottingCorpse[ uiHere ].def.ubBodyType, gRottingCorpse[ uiHere ].def.sGridNo );
			gfApplying = TRUE;
			RemoveCorpse( (INT32)uiHere );
			gfApplying = FALSE;
			uiRemoved++;
		}
		std::set<UINT32> paired;
		for ( std::map<UINT32, UINT32>::iterator it = gCorpseMap.begin(); it != gCorpseMap.end(); ++it )
			paired.insert( it->second );
		for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
		{
			if ( !CorpseExists( i ) || paired.count( i ) )
				continue;
			Log( "client: seq %u REPAIR corpse %u here (body %u at %d): not paired with a host corpse; removed here", uiSeq, i,
				gRottingCorpse[i].def.ubBodyType, gRottingCorpse[i].def.sGridNo );
			gfApplying = TRUE;
			RemoveCorpse( (INT32)i );
			gfApplying = FALSE;
			uiRemoved++;
		}
		for ( std::map<UINT32, const REPAIR_CORPSE *>::iterator it = host.begin(); it != host.end(); ++it )
		{
			const REPAIR_CORPSE &e = *it->second;
			std::map<UINT32, UINT32>::iterator pair = gCorpseMap.find( e.uiHost );
			if ( pair != gCorpseMap.end() && CorpseExists( pair->second ) )
			{
				ROTTING_CORPSE_DEFINITION &def = gRottingCorpse[ pair->second ].def;
				if ( def.sGridNo == e.def.sGridNo && def.bLevel == e.def.bLevel && def.ubBodyType == e.def.ubBodyType )
				{
					uiSame++;
					continue;
				}
				Log( "client: seq %u REPAIR corpse host %u (here %u): body %u at %d level %d here, body %u at %d level %d on the host; replaced",
					uiSeq, e.uiHost, pair->second, def.ubBodyType, def.sGridNo, def.bLevel, e.def.ubBodyType, e.def.sGridNo, e.def.bLevel );
				gfApplying = TRUE;
				RemoveCorpse( (INT32)pair->second );
				gfApplying = FALSE;
				gCorpseMap.erase( pair );
				uiReplaced++;
			}
			else
			{
				Log( "client: seq %u REPAIR corpse host %u (body %u at %d level %d): missing here; added", uiSeq, e.uiHost, e.def.ubBodyType,
					e.def.sGridNo, e.def.bLevel );
				if ( pair != gCorpseMap.end() )
					gCorpseMap.erase( pair );
				uiAdded++;
			}
			ROTTING_CORPSE_DEFINITION def = e.def;
			gfApplying = TRUE;
			INT32 iIndex = AddRottingCorpse( &def );
			gfApplying = FALSE;
			if ( iIndex < 0 )
			{
				Log( "client: seq %u REPAIR corpse host %u: not made here", uiSeq, e.uiHost );
				uiFailed++;
				continue;
			}
			gRottingCorpse[ iIndex ].fAttractCrowsOnlyWhenOnScreen = e.ubCrows ? TRUE : FALSE;
			gRottingCorpse[ iIndex ].def.bVisible = e.def.bVisible;
			gCorpseMap[ e.uiHost ] = (UINT32)iIndex;
		}
		SetRenderFlags( RENDER_FLAG_FULL );
		UINT32 uiItems = 0, uiCorpses = 0;
		ItemsCheckHashes( uiItems, uiCorpses );
		BOOLEAN fSame = ( uiCorpses == uiHostHash );
		DesyncCountRepair( fSame );
		Log( "client: seq %u ITEMS_REPAIR corpses: %u on the host; %u the same, %u added, %u replaced, %u removed here%s; hash %08x, host %08x: %s",
			uiSeq, (UINT32)gRepairCorpses.size(), uiSame, uiAdded, uiReplaced, uiRemoved, uiFailed ? " (some failed)" : "", uiCorpses, uiHostHash,
			fSame ? "matches the host" : "STILL DIFFERS" );
	}

	static void ClientApplyItemsRepair( CoopReader &msg )
	{
		UINT8	ubKind = msg.U8();
		UINT16	usPart = msg.U16();
		UINT16	usParts = msg.U16();
		UINT32	uiTotal = msg.U32();
		UINT32	uiHash = msg.U32();
		UINT16	usCount = msg.U16();

		if ( !msg.OK() || ( ubKind != REPAIR_ITEMS && ubKind != REPAIR_CORPSES ) || usPart >= usParts )
		{
			Log( "client: bad ITEMS_REPAIR from the host" );
			return;
		}
		if ( !gfMapValid )
		{
			Log( "client: seq %u ITEMS_REPAIR: no world index (waiting for the game)", msg.Seq() );
			return;
		}
		if ( usPart == 0 )
		{
			if ( ubKind == REPAIR_ITEMS )
				gRepairItems.clear();
			else
				gRepairCorpses.clear();
			gusRepairPartsGot[ ubKind ] = 0;
		}
		if ( gusRepairPartsGot[ ubKind ] != usPart )
		{
			Log( "client: seq %u ITEMS_REPAIR part %u of %u: part %u expected; dropped", msg.Seq(), usPart + 1, usParts, gusRepairPartsGot[ ubKind ] + 1 );
			return;
		}
		for ( UINT16 n = 0; n < usCount; n++ )
		{
			if ( ubKind == REPAIR_ITEMS )
			{
				REPAIR_ITEM e;
				e.uiHost = msg.U32();
				e.sGridNo = (INT32)msg.U32();
				e.ubLevel = msg.U8();
				e.usFlags = msg.U16();
				e.bHeight = (INT8)msg.U8();
				e.bVisible = (INT8)msg.U8();
				e.usSoldier = msg.U16();
				e.usVis = msg.U16();
				UINT32		uiLength = 0;
				const UINT8	*pData = msg.Bytes( uiLength, 1 << 20 );
				if ( !msg.OK() )
					break;
				e.data.assign( pData, pData + uiLength );
				gRepairItems.push_back( e );
			}
			else
			{
				REPAIR_CORPSE	e;
				UINT32			uiLength = 0;
				e.uiHost = msg.U32();
				const UINT8		*pData = msg.Bytes( uiLength, 4096 );
				e.ubCrows = msg.U8();
				if ( !msg.OK() || uiLength != sizeof(e.def) )
					break;
				memcpy( &e.def, pData, sizeof(e.def) );
				gRepairCorpses.push_back( e );
			}
		}
		if ( !msg.OK() )
		{
			Log( "client: bad ITEMS_REPAIR from the host (an entry)" );
			gusRepairPartsGot[ ubKind ] = 0xFFFF;
			return;
		}
		gusRepairPartsGot[ ubKind ]++;
		if ( usPart + 1 < usParts )
			return;
		size_t uiHave = ubKind == REPAIR_ITEMS ? gRepairItems.size() : gRepairCorpses.size();
		if ( uiHave != uiTotal )
			Log( "client: seq %u ITEMS_REPAIR: %u entries came, %u sent", msg.Seq(), (UINT32)uiHave, uiTotal );
		if ( ubKind == REPAIR_ITEMS )
			ClientRepairItems( msg.Seq(), uiHash );
		else
			ClientRepairCorpses( msg.Seq(), uiHash );
		gRepairItems.clear();
		gRepairCorpses.clear();
	}

	// Client test aid ("/corrupt world ..."): break the world items here only, so the next check finds it.
	//   items: at the tile, the first item goes, the second one's status drops by 10, and a copy of the first is added
	//   unpaired (one entry missing, one different, one extra). vis: the first item's visibility flips. corpse: the
	//   first corpse goes.
	BOOLEAN ItemsCorrupt( const std::string &sKind, INT32 sGridNo )
	{
		if ( !gfMapValid )
		{
			ShowStatus( "/corrupt world: no world index here." );
			return FALSE;
		}
		std::vector<UINT32> here;
		for ( std::map<UINT32, UINT32>::iterator it = gItemMap.begin(); it != gItemMap.end(); ++it )
			if ( ItemExists( it->second ) && gWorldItems[ it->second ].sGridNo == sGridNo && gWorldItems[ it->second ].ubLevel == 0 )
				here.push_back( it->second );
		std::sort( here.begin(), here.end() );
		if ( sKind == "corpse" )
		{
			for ( UINT32 i = 0; (INT32)i < giNumRottingCorpse && i < gRottingCorpse.size(); i++ )
				if ( CorpseExists( i ) )
				{
					Log( "client: /corrupt world corpse: corpse %u (body %u at %d) removed here", i, gRottingCorpse[i].def.ubBodyType,
						gRottingCorpse[i].def.sGridNo );
					gfApplying = TRUE;
					RemoveCorpse( (INT32)i );
					gfApplying = FALSE;
					SetRenderFlags( RENDER_FLAG_FULL );
					return TRUE;
				}
			ShowStatus( "/corrupt world corpse: no corpse here." );
			return FALSE;
		}
		if ( here.empty() )
		{
			ShowStatus( "/corrupt world %s: no paired item at %d.", sKind.c_str(), sGridNo );
			return FALSE;
		}
		if ( sKind == "vis" )
		{
			WORLDITEM &item = gWorldItems[ here[0] ];
			INT8 bWas = item.bVisible;
			item.bVisible = ( item.bVisible == VISIBLE ) ? INVISIBLE : VISIBLE;
			Log( "client: /corrupt world vis at %d: item %u (item %u) visible %d -> %d", sGridNo, here[0], item.object.usItem, bWas,
				item.bVisible );
			return TRUE;
		}
		if ( sKind != "items" )
			return FALSE;
		char zText[96];
		OBJECTTYPE	copy = gWorldItems[ here[0] ].object;
		INT8		bVisible = gWorldItems[ here[0] ].bVisible;
		// The extra copy first: added after the removal it would take the freed index, which the pair still names.
		INT32 iExtra = -1;
		gfApplying = TRUE;
		AddItemToPoolAndGetIndex( sGridNo, &copy, bVisible, 0, 0, 0, NOBODY, &iExtra );
		gfApplying = FALSE;
		Log( "client: /corrupt world items at %d: an extra copy (item %u) added here as %d, not paired", sGridNo, copy.usItem, iExtra );
		ItemText( zText, sizeof(zText), here[0] );
		Log( "client: /corrupt world items at %d: item %u (%s) removed here", sGridNo, here[0], zText );
		ClientRemoveWorldItem( (INT32)here[0] );
		if ( here.size() > 1 && gWorldItems[ here[1] ].object.ubNumberOfObjects > 0 && gWorldItems[ here[1] ].object[0] != NULL )
		{
			StackedObjectData *pData = gWorldItems[ here[1] ].object[0];
			INT16 sWas = pData->data.objectStatus;
			pData->data.objectStatus = pData->data.objectStatus > 20 ? pData->data.objectStatus - 10 : 90;
			Log( "client: /corrupt world items at %d: item %u (item %u) status %d -> %d", sGridNo, here[1], gWorldItems[ here[1] ].object.usItem,
				sWas, pData->data.objectStatus );
		}
		SetRenderFlags( RENDER_FLAG_FULL );
		return TRUE;
	}

	BOOLEAN ItemsClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_ITEM_VIS: case COOP_MSG_ITEM_ADD: case COOP_MSG_ITEM_REMOVE: case COOP_MSG_ITEMS_REPAIR: case COOP_MSG_ITEM_DATA:
				ItemCmdsWorldItemsChanged();		// the client's sector inventory is a view of these
				break;
			default:
				break;
		}
		switch ( msg.Type() )
		{
			case COOP_MSG_ITEM_VIS:		ClientApplyItemVis( msg );		return TRUE;
			case COOP_MSG_ITEM_ADD:		ClientApplyItemAdd( msg );		return TRUE;
			case COOP_MSG_ITEM_REMOVE:	ClientApplyItemRemove( msg );	return TRUE;
			case COOP_MSG_ITEM_DATA:	ClientApplyItemData( msg );		return TRUE;
			case COOP_MSG_CORPSE:		ClientApplyCorpse( msg );		return TRUE;
			case COOP_MSG_CORPSE_GONE:	ClientApplyCorpseGone( msg );	return TRUE;
			case COOP_MSG_ITEMS_REPAIR:	ClientApplyItemsRepair( msg );	return TRUE;
			case COOP_MSG_ITEM_LOCATOR:	ClientApplyLocator( msg );		return TRUE;
			default:					return FALSE;
		}
	}
}
