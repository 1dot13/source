#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string>

#include "types.h"
#include "Item Types.h"
#include "Items.h"
#include "World Items.h"
#include "Handle Items.h"
#include "Handle Doors.h"
#include "Interactive Tiles.h"
#include "Keys.h"
#include "Explosion Control.h"
#include "Interface.h"
#include "Isometric Utils.h"
#include "Map Information.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Weapons.h"
#include "LaptopSave.h"
#include "Game Clock.h"
#include "Queen Command.h"
#include "Strategic Movement.h"
#include "structure.h"
#include "Structure Internals.h"
#include "worlddef.h"

// Test aids (items and the world). Tiles are "x y" as
// in "/teleport". Host only, unless marked "both" (then each side logs its own view, for the test to compare):
//   /putitem <merc|id> <slot|hand> <item> [n] puts n new items (status 100) into the slot (replaces what was there);
//										<from>-<to>: each slot of that range that exists
//   /ground <x> <y> <item> [n] [hidden]		adds n new items to the pool on the ground (AddItemToPool)
//   /putkey <merc|id> <pos> <key> [n]	a key ring position set (n 0 empties it)
//   /keyring <merc|id>					both, the key ring's used positions and a hash; then
//										each used position's found day and sector (KeyTable)
//   /shots <merc|id> <slot|hand> <n>	Part A2 tests: the gun in that slot keeps n rounds (a reload test's start)
//   /gun <merc|id> <slot|hand>			both, Part A2 tests: the gun's rounds and its ammo item
//   /balance							both, Part A2 tests: the account balance
//   /stat <merc|id> mech|expl <n>		K tests: a skill set (the attach roll's outcome made certain)
//   /attachto <merc|id> <slot|hand> <item>	a new item (status 100) attached to the slot's item
//										(AttachObject, no soldier: no points, no roll)
//   /arm <merc|id> <slot|hand>			K tests: the bomb in that slot gets a detonator (no roll) and is armed
//										(ArmBomb, timed, 100 turns; owner as the inventory arming, Interface Items.cpp)
//   /items <x> <y>						both: the pool there, each item with id, count, status, visibility
//   /door <x> <y>							both: the door there (status flags, lock, the structure's open flag)
//   /door <x> <y> open|close|lock|unlock	the engine's door change (HandleDoorChangeFromGridNo, no soldier, as NPC
//										dialogue does it) or the DOOR table's lock flag
//   /throw <merc|id> <x> <y>				the soldier uses the throwable item in its hand on that tile as the UI's
//										click does (HandleItem: FireWeapon, the throw animation, the engine's roll)
//   /explode <x> <y> <item>				the engine's explosion of that item there (IgniteExplosion, no owner)
//   /open <merc|id> <x> <y>				the soldier opens or closes the container there, as its interaction's
//										script code does (HandleStructChangeFromGridNo; no walk, no AP)
//   /fx									both, smoke tiles, lights and damaged structures (count and hash, as the
//										desync check), throws in flight

extern int gLastLBEUniqueID;		// Item Types.cpp (/lbebump)

namespace coop
{
	static SOLDIERTYPE *AidSoldier( const char *zWho )
	{
		int iID = -1;
		if ( sscanf( zWho, "%d", &iID ) == 1 )
		{
			if ( iID < 0 || iID >= TOTAL_SOLDIERS )
				return NULL;
			SOLDIERTYPE *pSoldier = MercPtrs[ iID ];
			return pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector ? pSoldier : NULL;
		}
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->bInSector && pSoldier->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), zWho ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	static BOOLEAN AidTile( int iX, int iY, INT32 &sGridNo )
	{
		if ( iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS )
			return FALSE;
		sGridNo = iY * WORLD_COLS + iX;
		return TRUE;
	}

	static BOOLEAN AidItemOk( int iItem )
	{
		return iItem > 0 && iItem < MAXITEMS && Item[ iItem ].usItemClass != 0;
	}

	static void AidItem( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16];
		int		iItem = 0, iCount = 1, iStatus = 100;		// status: a dealer's repairs
		int		iArgs = sscanf( sArgs.c_str(), "%63s %15s %d %d %d", zWho, zSlot, &iItem, &iCount, &iStatus );
		if ( iStatus < 1 || iStatus > 100 )
			iStatus = 100;
		if ( iArgs < 3 || ( iItem != 0 && !AidItemOk( iItem ) ) || iCount < 1 || iCount > 20 )
			return ShowStatus( "Usage: /putitem <merc|id> <slot|hand> <item, 0: empty the slot> [n 1-20]" );
		SOLDIERTYPE *pSoldier = AidSoldier( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/putitem: no soldier '%s' here.", zWho );
		int iSlot = !_stricmp( zSlot, "hand" ) ? HANDPOS : atoi( zSlot ), iLast = -1;
		if ( sscanf( zSlot, "%d-%d", &iSlot, &iLast ) == 2 && iSlot >= 0 && iLast >= iSlot && iItem != MONEY )
		{
			int iDone = 0;
			for ( int i = iSlot; i <= iLast && i < (int)pSoldier->inv.size(); i++, iDone++ )
				if ( iItem == 0 )
					DeleteObj( &pSoldier->inv[ i ] );
				else
					CreateItems( (UINT16)iItem, 100, (UINT8)iCount, &pSoldier->inv[ i ] );
			ApplyEquipmentBonuses( pSoldier );
			DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
			Log( "host: /item soldier %u slots %d-%d: item %d x%d (%d slots)", (UINT16)pSoldier->ubID, iSlot, iLast, iItem, iCount, iDone );
			return ShowStatus( "/putitem: soldier %u slots %d-%d now item %d x%d (%d slots).", (UINT16)pSoldier->ubID, iSlot, iLast, iItem, iCount, iDone );
		}
		if ( iSlot < 0 || iSlot >= (int)pSoldier->inv.size() )
			return ShowStatus( "/putitem: no slot %s.", zSlot );
		OBJECTTYPE obj;
		if ( iItem == 0 )
			iCount = 0;		// a test block empties a slot so the next block's placement does not swap
		else if ( iItem == MONEY )
			CreateMoney( (UINT32)iCount * 1000, &obj );		// money: n x 1000
		else if ( !CreateItems( (UINT16)iItem, (INT16)iStatus, (UINT8)iCount, &obj ) )
			return ShowStatus( "/putitem: item %d could not be made.", iItem );
		UINT16 usOld = pSoldier->inv[ iSlot ].usItem;
		pSoldier->inv[ iSlot ] = obj;
		ApplyEquipmentBonuses( pSoldier );		// as the engine after an inventory change (worn camo; the client's SLOT does it)
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		Log( "host: /item soldier %u slot %d: item %d x%d (was %u)", (UINT16)pSoldier->ubID, iSlot, iItem, iCount, usOld );
		ShowStatus( "/putitem: soldier %u slot %d now item %d x%d.", (UINT16)pSoldier->ubID, iSlot, iItem, iCount );
	}

	// a key ring position set as the host's key pickup leaves it (pKeyRing: key id, count; 0 empties it).
	// The key ring group sends it to the clients.
	static void AidPutKey( const std::string &sArgs )
	{
		char	zWho[64];
		int		iPos = -1, iKey = -1, iCount = 1;
		if ( sscanf( sArgs.c_str(), "%63s %d %d %d", zWho, &iPos, &iKey, &iCount ) < 3 || iPos < 0 || iPos >= 28 ||
			iKey < 0 || iKey >= NUM_KEYS || iCount < 0 || iCount > 20 )
			return ShowStatus( "Usage: /putkey <merc|id> <ring position 0-27> <key id> [n 0-20, 0: empty]" );
		SOLDIERTYPE *pSoldier = AidSoldier( zWho );
		if ( pSoldier == NULL || pSoldier->pKeyRing == NULL )
			return ShowStatus( "/putkey: no soldier '%s' with a key ring here.", zWho );
		pSoldier->pKeyRing[ iPos ].ubKeyID = iCount == 0 ? INVALID_KEY_NUMBER : (UINT8)iKey;
		pSoldier->pKeyRing[ iPos ].ubNumber = (UINT8)iCount;
		// The found day and sector as AddKeysToSlot sets them (Items.cpp ~7786); a client gets them
		// only through the key ring group.
		if ( iCount > 0 && KeyTable[ iKey ].usDateFound == 0 )
		{
			KeyTable[ iKey ].usDateFound = (UINT16)GetWorldDay();
			KeyTable[ iKey ].usSectorFound = SECTOR( pSoldier->sSectorX, pSoldier->sSectorY );
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		Log( "host: /putkey soldier %u ring position %d: key %d x%d", (UINT16)pSoldier->ubID, iPos, iKey, iCount );
		ShowStatus( "/putkey: soldier %u ring position %d now key %d x%d.", (UINT16)pSoldier->ubID, iPos, iKey, iCount );
	}

	// Both, the key ring's used positions of the 28 the panel shows, and a hash of all 28.
	static void AidKeyRing( const std::string &sArgs )
	{
		char	zWho[64];
		SOLDIERTYPE *pSoldier = sscanf( sArgs.c_str(), "%63s", zWho ) == 1 ? AidSoldier( zWho ) : NULL;
		if ( pSoldier == NULL || pSoldier->pKeyRing == NULL )
			return ShowStatus( "Usage: /keyring <merc|id>" );
		std::string sText;
		UINT32 uiHash = 0;
		for ( int i = 0; i < 28; i++ )
		{
			UINT8 ubKey = pSoldier->pKeyRing[i].ubKeyID, ubNum = pSoldier->pKeyRing[i].ubNumber;
			UINT32 uiValue = ubNum == 0 ? 0 : ( ubKey | ( (UINT32)ubNum << 8 ) );
			uiHash = uiHash * 31 + uiValue;
			if ( ubNum != 0 )
			{
				char zOne[32];
				_snprintf( zOne, sizeof( zOne ) - 1, " %d=%ux%u", i, ubKey, ubNum );
				zOne[ sizeof( zOne ) - 1 ] = '\0';
				sText += zOne;
			}
		}
		std::string sFound;		// the keys' found day and sector, as the description box shows them
		for ( int i = 0; i < 28; i++ )
		{
			UINT8 ubKey = pSoldier->pKeyRing[i].ubKeyID;
			if ( pSoldier->pKeyRing[i].ubNumber == 0 || ubKey >= NUM_KEYS )
				continue;
			char zOne[40];
			_snprintf( zOne, sizeof( zOne ) - 1, " %d=day %u sector %u", i, KeyTable[ ubKey ].usDateFound, KeyTable[ ubKey ].usSectorFound );
			zOne[ sizeof( zOne ) - 1 ] = '\0';
			sFound += zOne;
		}
		Log( "%s: /keyring soldier %u: hash %08x;%s; found%s", IsHost() ? "host" : "client", (UINT16)pSoldier->ubID, uiHash,
			sText.empty() ? " empty" : sText.c_str(), sFound.empty() ? " none" : sFound.c_str() );
		ShowStatus( "/keyring: soldier %u hash %08x.", (UINT16)pSoldier->ubID, uiHash );
	}

	static void AidGround( const std::string &sArgs )
	{
		int		iX = -1, iY = -1, iItem = 0, iCount = 1;
		char	zHidden[16] = "";
		INT32	sGridNo;
		int		iArgs = sscanf( sArgs.c_str(), "%d %d %d %d %15s", &iX, &iY, &iItem, &iCount, zHidden );
		if ( iArgs < 3 || !AidTile( iX, iY, sGridNo ) || !AidItemOk( iItem ) || iCount < 1 || iCount > 20 ||
			( iArgs == 5 && strcmp( zHidden, "hidden" ) != 0 && strcmp( zHidden, "reachable" ) != 0 ) )
			return ShowStatus( "Usage: /ground <x> <y> <item> [n 1-20] [hidden|reachable]" );
		OBJECTTYPE obj;
		if ( !CreateItems( (UINT16)iItem, 100, (UINT8)iCount, &obj ) )
			return ShowStatus( "/ground: item %d could not be made.", iItem );
		INT8 bVisible = iArgs == 5 && !strcmp( zHidden, "hidden" ) ? INVISIBLE : VISIBLE;
		AddItemToPool( sGridNo, &obj, bVisible, 0, !strcmp( zHidden, "reachable" ) ? WORLD_ITEM_REACHABLE : 0, -1 );
		Log( "host: /ground %d,%d (tile %d): item %d x%d, visible %d", iX, iY, sGridNo, iItem, iCount, bVisible );
		ShowStatus( "/ground: item %d x%d at %d,%d.", iItem, iCount, iX, iY );
	}

	// Both: one line per item of the pool (ground level), the client's indices are its own.
	static void AidItems( const std::string &sArgs )
	{
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%d %d", &iX, &iY ) != 2 || !AidTile( iX, iY, sGridNo ) || !gfWorldLoaded )
			return ShowStatus( "Usage: /items <x> <y>" );
		const char	*pSide = IsHost() ? "host" : "client";
		ITEM_POOL	*pPool = NULL;
		int			iN = 0;
		if ( GetItemPool( sGridNo, &pPool, 0 ) )
		{
			for ( ; pPool != NULL; pPool = pPool->pNext, iN++ )
			{
				WORLDITEM &w = gWorldItems[ pPool->iItemIndex ];
				Log( "%s: /items %d,%d: index %d item %u x%u status %d visible %d (pool %d)", pSide, iX, iY, pPool->iItemIndex,
					w.object.usItem, w.object.ubNumberOfObjects, w.object.ubNumberOfObjects > 0 ? w.object[0]->data.objectStatus : 0,
					w.bVisible, pPool->bVisible );
			}
		}
		Log( "%s: /items %d,%d: %d items", pSide, iX, iY, iN );
		ShowStatus( "/items: %d at %d,%d.", iN, iX, iY );
	}

	// Both: the door's state as this side has it. "status" = DOOR_STATUS flags (none: never touched), "lock" = the DOOR
	// table entry (none: no lock data), "structure" = the door structure's own open flag (what is drawn and blocks).
	static void DoorLog( const char *pSide, int iX, int iY, INT32 sGridNo, const char *pWhen )
	{
		DOOR_STATUS	*pStatus = GetDoorStatus( sGridNo );
		DOOR		*pDoor = FindDoorInfoAtGridNo( sGridNo );
		STRUCTURE	*pStruct = FindStructure( sGridNo, STRUCTURE_ANYDOOR );
		char		zStatus[32] = "none", zLock[64] = "none", zStruct[32] = "none";
		if ( pStatus != NULL )
			sprintf( zStatus, "%02x", pStatus->ubFlags );
		if ( pDoor != NULL )
			sprintf( zLock, "locked %d lock %u trap %u perceived %d", pDoor->fLocked, pDoor->ubLockID, pDoor->ubTrapID,
				pDoor->bPerceivedLocked );
		if ( pStruct != NULL )
			sprintf( zStruct, "%s (base %d)", ( pStruct->fFlags & STRUCTURE_OPEN ) ? "open" : "closed",
				FindBaseStructure( pStruct ) ? FindBaseStructure( pStruct )->sGridNo : -1 );	// sBaseGridNo is a union with the hit points
		Log( "%s: /door %d,%d%s: status %s, %s, structure %s", pSide, iX, iY, pWhen, zStatus, zLock, zStruct );
	}

	static void AidDoor( const std::string &sArgs )
	{
		int		iX = -1, iY = -1;
		char	zWhat[16] = "";
		INT32	sGridNo;
		int		iArgs = sscanf( sArgs.c_str(), "%d %d %15s", &iX, &iY, zWhat );
		if ( iArgs < 2 || !AidTile( iX, iY, sGridNo ) || !gfWorldLoaded )
			return ShowStatus( "Usage: /door <x> <y> [open|close|lock|unlock]" );
		if ( iArgs == 2 )
		{
			DoorLog( IsHost() ? "host" : "client", iX, iY, sGridNo, "" );
			return ShowStatus( "/door %d,%d: logged.", iX, iY );
		}
		if ( !IsHost() )
			return ShowStatus( "/door %s: host only (test aid).", zWhat );
		if ( !strcmp( zWhat, "lock" ) || !strcmp( zWhat, "unlock" ) )
		{
			DOOR *pDoor = FindDoorInfoAtGridNo( sGridNo );
			if ( pDoor == NULL )
				return ShowStatus( "/door: no lock data at %d,%d.", iX, iY );
			pDoor->fLocked = !strcmp( zWhat, "lock" );
			DoorLog( "host", iX, iY, sGridNo, " after lock change" );
			return ShowStatus( "/door %d,%d: %s.", iX, iY, zWhat );
		}
		if ( strcmp( zWhat, "open" ) != 0 && strcmp( zWhat, "close" ) != 0 )
			return ShowStatus( "Usage: /door <x> <y> [open|close|lock|unlock]" );
		STRUCTURE *pStruct = FindStructure( sGridNo, STRUCTURE_ANYDOOR );
		if ( pStruct == NULL )
			return ShowStatus( "/door: no door at %d,%d.", iX, iY );
		BOOLEAN fOpen = ( pStruct->fFlags & STRUCTURE_OPEN ) != 0;
		if ( fOpen == !strcmp( zWhat, "open" ) )
			return ShowStatus( "/door %d,%d: already %s.", iX, iY, fOpen ? "open" : "closed" );
		STRUCTURE *pBase = FindBaseStructure( pStruct );
		HandleDoorChangeFromGridNo( NULL, pBase ? pBase->sGridNo : sGridNo, FALSE );
		DoorLog( "host", iX, iY, sGridNo, " after the change" );
		ShowStatus( "/door %d,%d: %s.", iX, iY, zWhat );
	}

	static void AidThrow( const std::string &sArgs )
	{
		char	zWho[64];
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%63s %d %d", zWho, &iX, &iY ) != 3 || !AidTile( iX, iY, sGridNo ) || !gfWorldLoaded )
			return ShowStatus( "Usage: /throw <merc|id> <x> <y>" );
		SOLDIERTYPE *pSoldier = AidSoldier( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/throw: no soldier '%s' here.", zWho );
		UINT16 usItem = pSoldier->inv[ HANDPOS ].usItem;
		if ( usItem == NOTHING || Item[ usItem ].ubCursor != TOSSCURS )
			return ShowStatus( "/throw: soldier %u holds no throwable item (%u).", (UINT16)pSoldier->ubID, usItem );
		INT32 iResult = HandleItem( pSoldier, sGridNo, 0, usItem, FALSE );
		Log( "host: /throw soldier %u (at %d) item %u to %d,%d (tile %d): result %d", (UINT16)pSoldier->ubID, pSoldier->sGridNo,
			usItem, iX, iY, sGridNo, iResult );
		ShowStatus( "/throw: soldier %u, result %d.", (UINT16)pSoldier->ubID, iResult );
	}

	static void AidExplode( const std::string &sArgs )
	{
		int		iX = -1, iY = -1, iItem = 0;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%d %d %d", &iX, &iY, &iItem ) != 3 || !AidTile( iX, iY, sGridNo ) || !AidItemOk( iItem ) ||
			!( Item[ iItem ].usItemClass & ( IC_GRENADE | IC_BOMB | IC_EXPLOSV ) ) || !gfWorldLoaded )
			return ShowStatus( "Usage: /explode <x> <y> <explosive item>" );
		INT16 sX, sY;
		ConvertGridNoToCenterCellXY( sGridNo, &sX, &sY );
		Log( "host: /explode item %d at %d,%d (tile %d)", iItem, iX, iY, sGridNo );
		IgniteExplosion( NOBODY, sX, sY, (INT16)gpWorldLevelData[ sGridNo ].sHeight, sGridNo, (UINT16)iItem, 0 );
		ShowStatus( "/explode: item %d at %d,%d.", iItem, iX, iY );
	}

	static void AidOpen( const std::string &sArgs )
	{
		char	zWho[64];
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%63s %d %d", zWho, &iX, &iY ) != 3 || !AidTile( iX, iY, sGridNo ) )
			return ShowStatus( "Usage: /open <merc|id> <x> <y>" );
		SOLDIERTYPE *pSoldier = AidSoldier( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/open: no soldier '%s' here.", zWho );
		STRUCTURE *pStruct = FindStructure( sGridNo, STRUCTURE_OPENABLE );
		if ( pStruct == NULL || ( pStruct->fFlags & STRUCTURE_ANYDOOR ) )
		{
			Log( "host: /open %d,%d: no container there (%s)", iX, iY, pStruct ? "a door" : "no openable structure" );
			return ShowStatus( "/open: no container at %d,%d.", iX, iY );
		}
		STRUCTURE	*pBase = FindBaseStructure( pStruct );
		INT32		sBase = pBase ? pBase->sGridNo : sGridNo;
		BOOLEAN		fWasOpen = ( pStruct->fFlags & STRUCTURE_OPEN ) != 0;
		HandleStructChangeFromGridNo( pSoldier, sBase );
		pStruct = FindStructure( sBase, STRUCTURE_OPENABLE );
		Log( "host: /open soldier %u container at %d,%d (base %d): was %s, now %s", (UINT16)pSoldier->ubID, iX, iY, sBase,
			fWasOpen ? "open" : "closed", pStruct ? ( ( pStruct->fFlags & STRUCTURE_OPEN ) ? "open" : "closed" ) : "gone" );
		ShowStatus( "/open: %d,%d %s.", iX, iY, fWasOpen ? "closed" : "opened" );
	}

	// Part A2 tests: the gun's rounds (host: set; both: read).
	static SOLDIERTYPE *AidGunSlot( const std::string &sArgs, int &iSlot, int *piShots, const char *pName )
	{
		char	zWho[64], zSlot[16];
		int		iShots = 0;
		int		iNeed = piShots != NULL ? 3 : 2;
		if ( sscanf( sArgs.c_str(), "%63s %15s %d", zWho, zSlot, &iShots ) < iNeed )
		{
			ShowStatus( "Usage: %s <merc|id> <slot|hand>%s", pName, piShots != NULL ? " <n>" : "" );
			return NULL;
		}
		SOLDIERTYPE *pSoldier = AidSoldier( zWho );
		iSlot = !_stricmp( zSlot, "hand" ) ? HANDPOS : atoi( zSlot );
		if ( pSoldier == NULL || iSlot < 0 || iSlot >= (int)pSoldier->inv.size() || !( Item[ pSoldier->inv[ iSlot ].usItem ].usItemClass & ( IC_GUN | IC_LAUNCHER ) ) )
		{
			ShowStatus( "%s: no gun in %s's slot %s.", pName, zWho, zSlot );
			return NULL;
		}
		if ( piShots != NULL )
			*piShots = iShots;
		return pSoldier;
	}

	static void AidShots( const std::string &sArgs )
	{
		int iSlot = 0, iShots = 0;
		SOLDIERTYPE *pSoldier = AidGunSlot( sArgs, iSlot, &iShots, "/shots" );
		if ( pSoldier == NULL )
			return;
		OBJECTTYPE *pGun = &pSoldier->inv[ iSlot ];
		UINT16 usMag = GetMagSize( pGun );
		if ( iShots == -1 )		// jammed
		{
			auto &bStatus = (*pGun)[0]->data.gun.bGunAmmoStatus;
			bStatus = bStatus > 0 ? -bStatus : bStatus;
			Log( "host: /shots soldier %u slot %d: jammed (%d)", (UINT16)pSoldier->ubID, iSlot, (INT32)bStatus );
			return ShowStatus( "/shots: soldier %u slot %d now jammed.", (UINT16)pSoldier->ubID, iSlot );
		}
		if ( iShots < 0 || iShots > usMag )
			return ShowStatus( "/shots: 0 to %u rounds.", usMag );
		(*pGun)[0]->data.gun.ubGunShotsLeft = (UINT16)iShots;
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		Log( "host: /shots soldier %u slot %d: %d of %u rounds", (UINT16)pSoldier->ubID, iSlot, iShots, usMag );
		ShowStatus( "/shots: soldier %u slot %d now %d rounds.", (UINT16)pSoldier->ubID, iSlot, iShots );
	}

	static void AidGun( const std::string &sArgs )
	{
		int iSlot = 0;
		SOLDIERTYPE *pSoldier = AidGunSlot( sArgs, iSlot, NULL, "/gun" );
		if ( pSoldier == NULL )
			return;
		OBJECTTYPE *pGun = &pSoldier->inv[ iSlot ];
		Log( "%s: /gun soldier %u slot %d: item %u, %u rounds, ammo item %u", IsHost() ? "host" : "client", (UINT16)pSoldier->ubID, iSlot,
			pGun->usItem, (UINT32)(*pGun)[0]->data.gun.ubGunShotsLeft, (*pGun)[0]->data.gun.usGunAmmoItem );
		ShowStatus( "/gun: soldier %u slot %d logged.", (UINT16)pSoldier->ubID, iSlot );
	}

	static void AidStat( const std::string &sArgs )
	{
		char	zWho[64], zStat[16];
		int		iValue = -1;
		SOLDIERTYPE *pSoldier = sscanf( sArgs.c_str(), "%63s %15s %d", zWho, zStat, &iValue ) == 3 ? AidSoldier( zWho ) : NULL;
		if ( pSoldier == NULL || iValue < 0 || iValue > 100 || ( _stricmp( zStat, "mech" ) && _stricmp( zStat, "expl" ) &&
			( _stricmp( zStat, "doctor" ) || iValue > 2 ) && _stricmp( zStat, "trait" ) && _stricmp( zStat, "turncoat" ) && _stricmp( zStat, "breathmax" ) ) )
			return ShowStatus( "Usage: /stat <merc|id> mech|expl <0-100>, doctor <0-2> or trait <number> (the first two trait slots), turncoat 1" );
		if ( !IsHost() && _stricmp( zStat, "trait" ) )		// a trait is not mirrored (a profile's, the same on every side): set it on both
			return ShowStatus( "/stat %s: host only (test aid).", zStat );
		if ( !_stricmp( zStat, "trait" ) )
		{
			pSoldier->stats.ubSkillTraits[ 0 ] = pSoldier->stats.ubSkillTraits[ 1 ] = (UINT8)iValue;		// soldier profile type.h, the new traits
			if ( iValue == SNITCH_NT && pSoldier->ubProfile < NUM_PROFILES )		// the one the engine asks the profile for
				gMercProfiles[ pSoldier->ubProfile ].bSkillTraits[ 0 ] = SNITCH_NT;
			return ShowStatus( "/stat: soldier %u trait now %d.", (UINT16)pSoldier->ubID, iValue );
		}
		if ( !_stricmp( zStat, "breathmax" ) )		// tired: may sleep
		{
			pSoldier->bBreathMax = (INT8)iValue;
			pSoldier->bBreath = min( pSoldier->bBreath, pSoldier->bBreathMax );
			return ShowStatus( "/stat: soldier %u breathmax now %d.", (UINT16)pSoldier->ubID, iValue );
		}
		if ( !_stricmp( zStat, "turncoat" ) )
		{
			// The turn itself hangs on the soldier's stats (TurnCoatAttemptMessageBoxCallBack); its result:
			pSoldier->usSoldierFlagMask2 |= SOLDIER_TURNCOAT;
			AddOneTurncoat( pSoldier->sSectorX, pSoldier->sSectorY, pSoldier->ubSoldierClass );
			return ShowStatus( "/stat: soldier %u turncoat now 1.", (UINT16)pSoldier->ubID );
		}
		if ( !_stricmp( zStat, "doctor" ) )
		{
			for ( int i = 0; i < 2; i++ )
				if ( i < iValue )
					pSoldier->stats.ubSkillTraits[ i ] = DOCTOR_NT;
				else if ( pSoldier->stats.ubSkillTraits[ i ] == DOCTOR_NT )
					pSoldier->stats.ubSkillTraits[ i ] = NO_SKILLTRAIT_NT;
			Log( "host: /stat soldier %u doctor %d: %d doctor traits (new trait system %d)", (UINT16)pSoldier->ubID, iValue,
				(int)NUM_SKILL_TRAITS( pSoldier, DOCTOR_NT ), gGameOptions.fNewTraitSystem ? 1 : 0 );
			return ShowStatus( "/stat: soldier %u doctor traits now %d.", (UINT16)pSoldier->ubID, iValue );
		}
		if ( !_stricmp( zStat, "mech" ) )
			pSoldier->stats.bMechanical = (INT8)iValue;
		else
			pSoldier->stats.bExplosive = (INT8)iValue;
		Log( "host: /stat soldier %u %s %d", (UINT16)pSoldier->ubID, zStat, iValue );
		ShowStatus( "/stat: soldier %u %s now %d.", (UINT16)pSoldier->ubID, zStat, iValue );
	}

	static void AidArm( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16];
		SOLDIERTYPE *pSoldier = sscanf( sArgs.c_str(), "%63s %15s", zWho, zSlot ) == 2 ? AidSoldier( zWho ) : NULL;
		if ( pSoldier == NULL )
			return ShowStatus( "Usage: /arm <merc|id> <slot|hand>" );
		int iSlot = !_stricmp( zSlot, "hand" ) ? HANDPOS : atoi( zSlot );
		if ( iSlot < 0 || iSlot >= (int)pSoldier->inv.size() || !( Item[ pSoldier->inv[ iSlot ].usItem ].usItemClass & IC_BOMB ) )
			return ShowStatus( "/arm: no bomb in slot %s.", zSlot );
		OBJECTTYPE *pBomb = &pSoldier->inv[ iSlot ];
		OBJECTTYPE det;
		CreateItem( DETONATOR, 100, &det );
		BOOLEAN fAttached = pBomb->AttachObject( NULL, &det, FALSE );
		BOOLEAN fArmed = fAttached && ArmBomb( pBomb, 100 );
		if ( fArmed )
			(*pBomb)[0]->data.misc.ubBombOwner = pSoldier->ubID + 2;
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		Log( "host: /arm soldier %u slot %d: detonator %s, %s (type %d)", (UINT16)pSoldier->ubID, iSlot, fAttached ? "attached" : "NOT attached",
			fArmed ? "armed" : "NOT armed", (*pBomb)[0]->data.misc.bDetonatorType );
		ShowStatus( "/arm: soldier %u slot %d %s.", (UINT16)pSoldier->ubID, iSlot, fArmed ? "armed" : "NOT armed" );
	}

	static void AidAttachTo( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16];
		int		iItem = 0;
		SOLDIERTYPE *pSoldier = sscanf( sArgs.c_str(), "%63s %15s %d", zWho, zSlot, &iItem ) == 3 && AidItemOk( iItem ) ? AidSoldier( zWho ) : NULL;
		if ( pSoldier == NULL )
			return ShowStatus( "Usage: /attachto <merc|id> <slot|hand> <item>" );
		int iSlot = !_stricmp( zSlot, "hand" ) ? HANDPOS : atoi( zSlot );
		if ( iSlot < 0 || iSlot >= (int)pSoldier->inv.size() || !pSoldier->inv[ iSlot ].exists() )
			return ShowStatus( "/attachto: no item in slot %s.", zSlot );
		OBJECTTYPE att;
		CreateItem( (UINT16)iItem, 100, &att );
		BOOLEAN fAttached = pSoldier->inv[ iSlot ].AttachObject( NULL, &att, FALSE );
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		Log( "host: /attachto soldier %u slot %d: item %d %s", (UINT16)pSoldier->ubID, iSlot, iItem, fAttached ? "attached" : "NOT attached" );
		ShowStatus( "/attachto: soldier %u slot %d item %d %s.", (UINT16)pSoldier->ubID, iSlot, iItem, fAttached ? "attached" : "NOT attached" );
	}

	static void AidBalance( const std::string & )
	{
		Log( "%s: /balance %d", IsHost() ? "host" : "client", LaptopSaveInfo.iCurrentBalance );
		ShowStatus( "/balance: %d.", LaptopSaveInfo.iCurrentBalance );
	}

	static void AidFx( const std::string & )
	{
		Log( "%s: /fx: %s", IsHost() ? "host" : "client", EffectsText().c_str() );
		ShowStatus( "/fx: %s", EffectsText().c_str() );
	}

	// The LBE node counter (Item Types.cpp, CreateLBE) is each game's own: a long game or a sync load leaves the host's
	// ahead of a client's. The aid moves this side's on, so a block can take carrying gear with the counters apart.
	static void AidLbeBump( const std::string &sArgs )
	{
		int iBy = 0;
		if ( sscanf( sArgs.c_str(), "%d", &iBy ) != 1 || iBy < 1 || iBy > 1000 )
			return ShowStatus( "Usage: /lbebump <n 1-1000>" );
		gLastLBEUniqueID += iBy;
		Log( "%s: /lbebump: next LBE node id %d", IsHost() ? "host" : "client", gLastLBEUniqueID );
		ShowStatus( "/lbebump: next LBE node id %d.", gLastLBEUniqueID );
	}

	BOOLEAN WorldAidsChatCommand( const std::string &sText )
	{
		static const struct { const char *pName; void (*pFunc)( const std::string & ); BOOLEAN fBoth; } aAids[] =
		{
			{ "/putitem ", AidItem, FALSE }, { "/ground ", AidGround, FALSE }, { "/items ", AidItems, TRUE },
			{ "/door ", AidDoor, TRUE }, { "/throw ", AidThrow, FALSE }, { "/explode ", AidExplode, FALSE },
			{ "/open ", AidOpen, FALSE }, { "/fx", AidFx, TRUE },
			{ "/putkey ", AidPutKey, FALSE }, { "/keyring ", AidKeyRing, TRUE },
			{ "/shots ", AidShots, FALSE }, { "/gun ", AidGun, TRUE }, { "/balance", AidBalance, TRUE },
			{ "/stat ", AidStat, TRUE }, { "/arm ", AidArm, FALSE }, { "/attachto ", AidAttachTo, FALSE },
			{ "/lbebump ", AidLbeBump, FALSE },
		};
		for ( size_t i = 0; i < sizeof( aAids ) / sizeof( aAids[0] ); i++ )
		{
			size_t uiLen = strlen( aAids[i].pName );
			if ( sText.compare( 0, uiLen, aAids[i].pName ) != 0 )
				continue;
			if ( !aAids[i].fBoth && !IsHost() )
				ShowStatus( "%s: host only (test aid).", sText.c_str() );
			else if ( !gfWorldLoaded )
				ShowStatus( "%s: no sector loaded.", aAids[i].pName );
			else
				aAids[i].pFunc( sText.substr( uiLen ) );
			return TRUE;
		}
		return FALSE;
	}
}
