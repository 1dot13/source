#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <map>
#include <string>
#include <utility>
#include <vector>

#include "types.h"
#include "Interface.h"
#include "Item Types.h"
#include "Items.h"		// ApplyEquipmentBonuses
#include "Keys.h"
#include "Map Information.h"
#include "Isometric Utils.h"
#include "Overhead.h"
#include "faces.h"
#include "GameSettings.h"
#include "Soldier Control.h"
#include "Animation Data.h"
#include "Animation Control.h"
#include "strategicmap.h"
#include "worlddef.h"

// State groups: the plain
// values of an entity go to the clients as named field groups, sent when the group's hash changes; events with side
// effects stay messages of their own. The desync check compares the same groups.
//
// A group is one function that lists named values. That one list is the payload, the hash, the desync check's fields
// and the log line, so they can not drift apart. Fields marked FIELD_NOHASH travel with the group but are not
// compared (the animation frame and exact position of a standing soldier).
//
// Live groups: every GROUP_INTERVAL (and before events that depend on the values: GroupsFlush) the host hashes each
// live group of each soldier the clients have and sends the entries whose hash changed as STATE. A soldier the
// clients get as SOLDIER_NEW (the whole soldier) has its groups taken as sent. Client: STATE is applied at the host's
// time (playback) like other results, and kept for re-queueing after a sync load.
//
// Check-only groups are compared at desync checks and repaired when they differ: by STATE (marked as repair, with
// the host's hash so the client can tell whether it matches now), by the sight changes of that soldier (SIGHT), by
// the differing inventory slots (SLOT), or by the full resync.
//
// Inventory slots (R3): live like a group, but per slot: every scan hashes each slot of each soldier the clients have
// (HashObject); a changed slot goes as SLOT with the item as the savegame stores it (OBJECTTYPE::Save; empty: no
// bytes). The client reads it (SyncObjectFromBytes, which also keeps LBE nodes single) and replaces the slot.
//
// Groups: vitals (live), stats (live), sight, place (compared only while the host's
// soldier stands: the client walks it locally), inventory, identity.

#define GROUP_INTERVAL			100		// ms
#define MAX_STATE_ENTRIES		256		// per message
#define MAX_ENTRY_BYTES			1024
#define MAX_SLOT_BYTES			65536	// one item with its attachments
#define STATE_REPAIR			1		// STATE flags: a repair after a desync check (with the host's hash per entry)
#define GROUP_STATS_INTERVAL	60000	// ms: diagnostic log of sizes and scan time

namespace coop
{
	// The field type is shared with the strategic groups (CoopInternal.h).
	static const UINT8 FIELD_NOHASH = GROUP_FIELD_NOHASH;
	typedef GROUP_FIELD FIELD;
	typedef GROUP_FIELDS FIELDS;

	enum
	{
		GROUP_LIVE = 1,			// sent whenever it changes
		GROUP_STANDING = 2,		// compared only while the host's soldier stands
		GROUP_INFO = 4,			// compared as information only; its check "hash" is the first field's value
	};

	struct GROUP
	{
		UINT8		ubID;
		const char	*pName;
		UINT8		ubFlags;
		UINT8		ubRepair;	// REPAIR_*
		void		(*pfnFields)( SOLDIERTYPE *pSoldier, FIELDS &fields );
		// Client: the host's values, in list order (NULL: never sent as STATE).
		void		(*pfnApply)( SOLDIERTYPE *pSoldier, const FIELDS &fields, UINT32 uiSeq );
	};

	static void Add( FIELDS &f, const char *pName, INT32 iValue, UINT8 ubSize, UINT8 ubFlags = 0 )
	{
		FIELD field = { pName, iValue, ubSize, ubFlags };
		f.push_back( field );
	}

	static INT32 Fold( UINT64 uiHash )
	{
		return (INT32)( uiHash ^ ( uiHash >> 32 ) );
	}

	static void HashBytes( UINT64 &uiHash, const void *pData, size_t uiSize )
	{
		const UINT8 *pBytes = (const UINT8 *)pData;
		for ( size_t i = 0; i < uiSize; i++ )
		{
			uiHash ^= pBytes[i];
			uiHash *= 1099511628211ULL;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The groups

	static void VitalsFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "life", pSoldier->stats.bLife, 1 );
		Add( f, "lifemax", pSoldier->stats.bLifeMax, 1 );
		Add( f, "bleeding", pSoldier->bBleeding, 1 );
		Add( f, "breath", pSoldier->bBreath, 1 );
		Add( f, "breathmax", pSoldier->bBreathMax, 1 );
		Add( f, "red", pSoldier->sBreathRed, 2 );
		Add( f, "ap", pSoldier->bActionPoints, 2 );
		// Lying collapsed (out of breath, a hit, UB's crash landing: Soldier Add.cpp:1687). Only the host gets a soldier up
		// (BeginSoldierGetup from its real-time turn or a move order); the client's UI checks it (IsValidStance, the cursor,
		// the stance key), so it must not stay set here after the host's soldier got up.
		Add( f, "collapsed", pSoldier->bCollapsed, 1 );
		// The new trait system's healable hit points (hundredths; the host's damage and doctor code): the client's surgery
		// box asks only when the patient has 100 or more here (Handle UI.cpp UIHandleCAMercShoot).
		Add( f, "healable", pSoldier->iHealableInjury, 4 );
	}

	static void VitalsApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 /*uiSeq*/ )
	{
		pSoldier->stats.bLife = (INT8)f[0].iValue;
		pSoldier->stats.bLifeMax = (INT8)f[1].iValue;
		pSoldier->bBleeding = (INT8)f[2].iValue;
		pSoldier->bBreath = (INT8)f[3].iValue;
		pSoldier->bBreathMax = (INT8)f[4].iValue;
		pSoldier->sBreathRed = (INT16)f[5].iValue;
		pSoldier->bActionPoints = (INT16)f[6].iValue;
		pSoldier->bCollapsed = f[7].iValue ? TRUE : FALSE;
		pSoldier->iHealableInjury = f[8].iValue;
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL1 );
	}

	// The skills (STRUCT_Statistics without life, which is in vitals). Skill traits: not yet (no client reads them).
	static void StatsFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "explevel", pSoldier->stats.bExpLevel, 1 );
		Add( f, "strength", pSoldier->stats.bStrength, 1 );
		Add( f, "agility", pSoldier->stats.bAgility, 1 );
		Add( f, "dexterity", pSoldier->stats.bDexterity, 1 );
		Add( f, "wisdom", pSoldier->stats.bWisdom, 1 );
		Add( f, "leadership", pSoldier->stats.bLeadership, 1 );
		Add( f, "marksmanship", pSoldier->stats.bMarksmanship, 1 );
		Add( f, "mechanical", pSoldier->stats.bMechanical, 1 );
		Add( f, "explosives", pSoldier->stats.bExplosive, 1 );
		Add( f, "medical", pSoldier->stats.bMedical, 1 );
	}

	static void StatsApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 /*uiSeq*/ )
	{
		pSoldier->stats.bExpLevel = (INT8)f[0].iValue;
		pSoldier->stats.bStrength = (INT8)f[1].iValue;
		pSoldier->stats.bAgility = (INT8)f[2].iValue;
		pSoldier->stats.bDexterity = (INT8)f[3].iValue;
		pSoldier->stats.bWisdom = (INT8)f[4].iValue;
		pSoldier->stats.bLeadership = (INT8)f[5].iValue;
		pSoldier->stats.bMarksmanship = (INT8)f[6].iValue;
		pSoldier->stats.bMechanical = (INT8)f[7].iValue;
		pSoldier->stats.bExplosive = (INT8)f[8].iValue;
		pSoldier->stats.bMedical = (INT8)f[9].iValue;
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL1 );
	}

	// Who sees whom: sent live as SIGHT changes (CoopWorld.cpp); compared here, repaired by that soldier's SIGHT row.
	static void SightFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "visible", pSoldier->bVisible, 1 );
		if ( pSoldier->bTeam == OUR_TEAM )
		{
			UINT64 uiOpp = 14695981039346656037ULL;
			for ( UINT32 i = 0; i < MAX_NUM_SOLDIERS; i++ )
			{
				uiOpp ^= (UINT8)pSoldier->aiData.bOppList[i];
				uiOpp *= 1099511628211ULL;
			}
			Add( f, "oppcount", pSoldier->aiData.bOppCnt, 1 );
			Add( f, "opplist", Fold( uiOpp ), 4 );
		}
	}

	// Where a standing soldier is. Frame and exact position travel along for the repair, not compared (they change with
	// idle animations).
	static void PlaceFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "level", pSoldier->pathing.bLevel, 1 );
		Add( f, "tile", pSoldier->sGridNo, 4 );
		Add( f, "facing", pSoldier->ubDirection, 1 );
		Add( f, "anim", pSoldier->usAnimState, 2 );
		Add( f, "code", pSoldier->usAniCode, 2, FIELD_NOHASH );
		Add( f, "x100", (INT32)( pSoldier->dXPos * 100.0f ), 4, FIELD_NOHASH );
		Add( f, "y100", (INT32)( pSoldier->dYPos * 100.0f ), 4, FIELD_NOHASH );
		Add( f, "path", pSoldier->pathing.usPathIndex < pSoldier->pathing.usPathDataSize ? 1 : 0, 1, FIELD_NOHASH );
	}

	static void PlaceApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 uiSeq )
	{
		AnimClientPlace( pSoldier, (UINT16)f[3].iValue, (UINT16)f[4].iValue, (UINT8)f[2].iValue, f[1].iValue, (INT8)f[0].iValue,
			(FLOAT)f[5].iValue / 100.0f, (FLOAT)f[6].iValue / 100.0f, f[7].iValue ? TRUE : FALSE, uiSeq );
		if ( TileIsOutOfBounds( f[1].iValue ) )
			pSoldier->RemoveSoldierFromGridNo();		// on no tile on the host
	}

	// One item, as far as the game uses it: item and count, the plain data of each stacked object (status, ammo, trap,
	// flags: ObjectData up to endOfPOD) and the fields after it, attachments too. Gun temperature (also food freshness)
	// in 5 % steps of its maximum, so a cooling gun is not resent every frame.
	static void HashObject( UINT64 &uiHash, OBJECTTYPE &obj )
	{
		HashBytes( uiHash, &obj.usItem, sizeof(obj.usItem) );
		HashBytes( uiHash, &obj.ubNumberOfObjects, sizeof(obj.ubNumberOfObjects) );
		for ( UINT32 j = 0; j < obj.ubNumberOfObjects; j++ )
		{
			StackedObjectData *pStacked = obj[j];
			if ( pStacked == NULL )
				continue;
			ObjectData &data = pStacked->data;
			INT32 iTemperature = (INT32)( data.bTemperature * 20.0f / OVERHEATING_MAX_TEMPERATURE );
			// Carrying gear: the id of its LBE node (data.lbe.uniqueID) is each game's own counter (CreateLBE, Item
			// Types.cpp: gLastLBEUniqueID++), so it is left out and an active node's contents are hashed instead (the
			// every take of a vest with contents was refused on the host, the hashes differed).
			BOOLEAN fLBE = Item[ obj.usItem ].usItemClass == IC_LBEGEAR;
			UINT8 aPod[ SIZEOF_OBJECTDATA_POD ];
			memcpy( aPod, &data, SIZEOF_OBJECTDATA_POD );
			size_t uiIDAt = (size_t)( (UINT8 *)&data.lbe.uniqueID - (UINT8 *)&data );
			if ( fLBE && uiIDAt + sizeof(data.lbe.uniqueID) <= SIZEOF_OBJECTDATA_POD )
				memset( aPod + uiIDAt, 0, sizeof(data.lbe.uniqueID) );
			HashBytes( uiHash, aPod, SIZEOF_OBJECTDATA_POD );
			HashBytes( uiHash, &iTemperature, sizeof(iTemperature) );
			HashBytes( uiHash, &data.ubDirection, sizeof(data.ubDirection) );
			HashBytes( uiHash, &data.ubWireNetworkFlag, sizeof(data.ubWireNetworkFlag) );
			HashBytes( uiHash, &data.bDefuseFrequency, sizeof(data.bDefuseFrequency) );
			HashBytes( uiHash, &data.sRepairThreshold, sizeof(data.sRepairThreshold) );
			HashBytes( uiHash, &data.sObjectFlag, sizeof(data.sObjectFlag) );
			UINT32 uiAttachments = (UINT32)pStacked->attachments.size();
			HashBytes( uiHash, &uiAttachments, sizeof(uiAttachments) );
			for ( attachmentList::iterator it = pStacked->attachments.begin(); it != pStacked->attachments.end(); ++it )
				HashObject( uiHash, *it );
			LBENODE *pLBE = fLBE && obj.IsActiveLBE( j ) ? obj.GetLBEPointer( j ) : NULL;
			UINT32 uiPockets = pLBE != NULL ? (UINT32)pLBE->inv.size() : 0;
			HashBytes( uiHash, &uiPockets, sizeof(uiPockets) );
			for ( UINT32 k = 0; k < uiPockets; k++ )
				HashObject( uiHash, pLBE->inv[ k ] );
		}
	}

	static UINT32 SlotHash( OBJECTTYPE &obj )
	{
		UINT64 uiHash = 14695981039346656037ULL;
		HashObject( uiHash, obj );
		return (UINT32)Fold( uiHash );
	}

	static BOOLEAN SlotEmpty( OBJECTTYPE &obj )
	{
		return obj.usItem == NOTHING && obj.ubNumberOfObjects == 0;
	}

	// the slot hash of any object (a client's command names the slot's item by it; CoopItemCmds.cpp).
	UINT32 GroupsObjectHash( OBJECTTYPE &obj )
	{
		return SlotEmpty( obj ) ? 0 : SlotHash( obj );
	}

	// Each non-empty slot: item (with the slot number, so a slot emptied on one side shifts nothing), count and the
	// slot's hash. Repaired by the differing slots (SLOT). On a client the slot its player drags an item from
	// counts as it was before the drag (the drag is local until the drop's command; ItemCmdsDragOriginal).
	static char		gzSlotNames[ 256 ][ 8 ];

	static void InventoryFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		for ( UINT32 i = 0; i < pSoldier->inv.size() && i < 256; i++ )
		{
			OBJECTTYPE *pDragged = ItemCmdsDragOriginal( pSoldier, i );
			OBJECTTYPE &obj = pDragged != NULL ? *pDragged : pSoldier->inv[i];
			if ( SlotEmpty( obj ) )
				continue;
			if ( gzSlotNames[i][0] == '\0' )
				_snprintf( gzSlotNames[i], sizeof(gzSlotNames[0]) - 1, "inv%u", i );
			Add( f, gzSlotNames[i], (INT32)( i << 16 | obj.usItem ), 4 );
			Add( f, "  count", obj.ubNumberOfObjects, 1 );
			Add( f, "  hash", (INT32)SlotHash( obj ), 4 );
		}
	}

	// Who the soldier is: a difference means another soldier on that id, the full resync.
	static void IdentityFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "team", pSoldier->bTeam, 1 );
		Add( f, "profile", pSoldier->ubProfile, 2 );
	}

	// Whose side the soldier is on: a neutral turned hostile (MakeCivHostile, NPCFirstDraw's draw, a shot) or calmed
	// down. The client's shade, cursor and "attack a neutral?" box read these. A team change is a new id (identity).
	static void SideFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "neutral", pSoldier->aiData.bNeutral, 1 );
		Add( f, "side", pSoldier->bSide, 1 );
	}

	static void SideApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 uiSeq )
	{
		if ( pSoldier->aiData.bNeutral != (INT8)f[0].iValue || pSoldier->bSide != (UINT8)f[1].iValue )
			Log( "client: seq %u side of soldier %u: neutral %d -> %d, side %d -> %d", uiSeq, (UINT16)pSoldier->ubID,
				pSoldier->aiData.bNeutral, f[0].iValue, pSoldier->bSide, f[1].iValue );
		pSoldier->aiData.bNeutral = (INT8)f[0].iValue;
		pSoldier->bSide = (UINT8)f[1].iValue;
	}

	// what an item used on a merc changes (ApplyConsumable, Soldier Control.cpp: ApplyCamo, ApplyCanteen's breath
	// is in vitals, ApplyElixir, ApplyFood, ApplyDrugs_New). Clothes (disguise) are refused on a client for now.
	// the multi-turn action runs on the host (UpdateMultiTurnAction, its turn loops); a client shows
	// it (Faces.cpp: the work or hack icon).
	static void WorkFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "mta", pSoldier->usMultiTurnAction, 1 );
		Add( f, "mtatile", pSoldier->sMTActionGridNo, 4 );
		Add( f, "mtaaps", pSoldier->bOverTurnAPS, 2 );
	}

	static void WorkApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 uiSeq )
	{
		if ( pSoldier->usMultiTurnAction != (UINT8)f[0].iValue )
			Log( "client: seq %u multi-turn action of soldier %u: %u -> %d at %d", uiSeq, (UINT16)pSoldier->ubID,
				pSoldier->usMultiTurnAction, f[0].iValue, f[1].iValue );
		pSoldier->usMultiTurnAction = (UINT8)f[0].iValue;
		pSoldier->sMTActionGridNo = (INT32)f[1].iValue;
		pSoldier->bOverTurnAPS = (INT16)f[2].iValue;
	}

	static void CareFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "camo", pSoldier->bCamo, 1 );
		Add( f, "urbancamo", pSoldier->urbanCamo, 1 );
		Add( f, "desertcamo", pSoldier->desertCamo, 1 );
		Add( f, "snowcamo", pSoldier->snowCamo, 1 );
		Add( f, "worncamo", pSoldier->wornCamo, 1 );
		Add( f, "wornurban", pSoldier->wornUrbanCamo, 1 );
		Add( f, "worndesert", pSoldier->wornDesertCamo, 1 );
		Add( f, "wornsnow", pSoldier->wornSnowCamo, 1 );
		Add( f, "smell", pSoldier->aiData.bMonsterSmell, 1 );
		Add( f, "food", pSoldier->bFoodLevel, 4 );
		Add( f, "drink", pSoldier->bDrinkLevel, 4 );
		for ( int i = 0; i < DRUG_EFFECT_MAX; i++ )
		{
			Add( f, "drugtime", pSoldier->newdrugs.duration[i], 2 );
			Add( f, "drugsize", pSoldier->newdrugs.size[i], 2 );
		}
		Add( f, "drugperson", pSoldier->newdrugs.drugpersonality, 1 );
		Add( f, "drugpersontime", pSoldier->newdrugs.drugpersonality_duration, 2 );
		Add( f, "drugdisab", pSoldier->newdrugs.drugdisability, 1 );
		Add( f, "drugdisabtime", pSoldier->newdrugs.drugdisability_duration, 2 );
		// Rounded, not truncated (the repair writes k / 100.0f, and truncating that again gave k - 1: 0.26f -> 25,
		// so a client never matched the host after a beer).
		Add( f, "drinks100", (INT32)floorf( pSoldier->newdrugs.drinkstaken * 100.0f + 0.5f ), 4 );
	}

	static void CareApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 uiSeq )
	{
		BOOLEAN fCamo = pSoldier->bCamo != (INT8)f[0].iValue || pSoldier->urbanCamo != (INT8)f[1].iValue ||
			pSoldier->desertCamo != (INT8)f[2].iValue || pSoldier->snowCamo != (INT8)f[3].iValue ||
			pSoldier->wornCamo != (INT8)f[4].iValue || pSoldier->wornUrbanCamo != (INT8)f[5].iValue ||
			pSoldier->wornDesertCamo != (INT8)f[6].iValue || pSoldier->wornSnowCamo != (INT8)f[7].iValue;
		pSoldier->bCamo = (INT8)f[0].iValue;
		pSoldier->urbanCamo = (INT8)f[1].iValue;
		pSoldier->desertCamo = (INT8)f[2].iValue;
		pSoldier->snowCamo = (INT8)f[3].iValue;
		pSoldier->wornCamo = (INT8)f[4].iValue;
		pSoldier->wornUrbanCamo = (INT8)f[5].iValue;
		pSoldier->wornDesertCamo = (INT8)f[6].iValue;
		pSoldier->wornSnowCamo = (INT8)f[7].iValue;
		pSoldier->aiData.bMonsterSmell = (INT8)f[8].iValue;
		pSoldier->bFoodLevel = f[9].iValue;
		pSoldier->bDrinkLevel = f[10].iValue;
		size_t n = 11;
		for ( int i = 0; i < DRUG_EFFECT_MAX; i++ )
		{
			pSoldier->newdrugs.duration[i] = (UINT16)f[n++].iValue;
			pSoldier->newdrugs.size[i] = (INT16)f[n++].iValue;
		}
		pSoldier->newdrugs.drugpersonality = (UINT8)f[n++].iValue;
		pSoldier->newdrugs.drugpersonality_duration = (UINT16)f[n++].iValue;
		pSoldier->newdrugs.drugdisability = (UINT8)f[n++].iValue;
		pSoldier->newdrugs.drugdisability_duration = (UINT16)f[n++].iValue;
		pSoldier->newdrugs.drinkstaken = (FLOAT)f[n++].iValue / 100.0f;
		if ( fCamo )
		{
			// As ApplyCamo and ApplyConsumable show a camouflage change: the palettes, the face.
			Log( "client: seq %u camouflage of soldier %u: %d/%d/%d/%d", uiSeq, (UINT16)pSoldier->ubID, pSoldier->bCamo, pSoldier->urbanCamo,
				pSoldier->desertCamo, pSoldier->snowCamo );
			if ( pSoldier->bInSector )
				pSoldier->CreateSoldierPalettes();
			if ( gGameExternalOptions.fShowCamouflageFaces )
			{
				SetCamoFace( pSoldier );
				DeleteSoldierFace( pSoldier );
				pSoldier->iFaceIndex = InitSoldierFace( pSoldier );
			}
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
	}

	// the key ring. The panel shows the first KEYRING_POSITIONS positions (Interface Items.cpp
	// NUMBER_KEYS_ON_KEYRING 28) and the UI's moves use only those (KeyRingSlotInvClickCallback, BeginKeyRingItemPointer).
	// Per position: key id | count << 8. On a client a position its player drags a key from counts as before the drag.
	// then per position the key's found day and sector (the global KeyTable, set by
	// PlaceObject / AddKeysToSlot the first time a merc gets the key; the description box shows them): day | sector << 16,
	// 0 for an empty position.
#define KEYRING_POSITIONS		28
	static char		gzKeyNames[ KEYRING_POSITIONS ][ 8 ];
	static char		gzKeyFoundNames[ KEYRING_POSITIONS ][ 12 ];

	static void KeyRingFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		for ( UINT32 i = 0; i < KEYRING_POSITIONS; i++ )
		{
			UINT8 ubKeyID = 0, ubNumber = 0;
			if ( !ItemCmdsKeyRingOriginal( pSoldier, i, ubKeyID, ubNumber ) && pSoldier->pKeyRing != NULL )
			{
				ubKeyID = pSoldier->pKeyRing[i].ubKeyID;
				ubNumber = pSoldier->pKeyRing[i].ubNumber;
			}
			if ( gzKeyNames[i][0] == '\0' )
				_snprintf( gzKeyNames[i], sizeof(gzKeyNames[0]) - 1, "key%u", i );
			Add( f, gzKeyNames[i], ubNumber == 0 ? 0 : (INT32)( ubKeyID | ( (UINT32)ubNumber << 8 ) ), 2 );
		}
		for ( UINT32 i = 0; i < KEYRING_POSITIONS; i++ )
		{
			UINT8 ubKeyID = 0, ubNumber = 0;
			if ( !ItemCmdsKeyRingOriginal( pSoldier, i, ubKeyID, ubNumber ) && pSoldier->pKeyRing != NULL )
			{
				ubKeyID = pSoldier->pKeyRing[i].ubKeyID;
				ubNumber = pSoldier->pKeyRing[i].ubNumber;
			}
			if ( gzKeyFoundNames[i][0] == '\0' )
				_snprintf( gzKeyFoundNames[i], sizeof(gzKeyFoundNames[0]) - 1, "key%ufound", i );
			INT32 iFound = 0;
			if ( ubNumber != 0 && ubKeyID < NUM_KEYS )
				iFound = (INT32)( KeyTable[ ubKeyID ].usDateFound | ( (UINT32)KeyTable[ ubKeyID ].usSectorFound << 16 ) );
			Add( f, gzKeyFoundNames[i], iFound, 4 );
		}
	}

	static void KeyRingApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 /*uiSeq*/ )
	{
		if ( pSoldier->pKeyRing == NULL )
			return;
		for ( UINT32 i = 0; i < KEYRING_POSITIONS && i < f.size(); i++ )
		{
			UINT16 usValue = (UINT16)f[i].iValue;
			pSoldier->pKeyRing[i].ubNumber = (UINT8)( usValue >> 8 );
			pSoldier->pKeyRing[i].ubKeyID = pSoldier->pKeyRing[i].ubNumber == 0 ? INVALID_KEY_NUMBER : (UINT8)( usValue & 0xFF );
		}
		for ( UINT32 i = 0; i < KEYRING_POSITIONS && KEYRING_POSITIONS + i < f.size(); i++ )
		{
			// the key's found day and sector as the host has them.
			UINT32 uiFound = (UINT32)f[ KEYRING_POSITIONS + i ].iValue;
			UINT8 ubKeyID = pSoldier->pKeyRing[i].ubKeyID;
			if ( pSoldier->pKeyRing[i].ubNumber == 0 || ubKeyID >= NUM_KEYS || uiFound == 0 )
				continue;
			KeyTable[ ubKeyID ].usDateFound = (UINT16)( uiFound & 0xFFFF );
			KeyTable[ ubKeyID ].usSectorFound = (UINT16)( uiFound >> 16 );
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
	}

	// what ApplyClothes (Items.cpp) and the disguise code change: the vest and pants palettes and their flags
	// (SOLDIER_NEW_VEST/PANTS, DAMAGED_VEST/PANTS, COVERT_CIV/SOLDIER; ApplyCovert), the "no redisguise" marker.
#define CLOTHES_FLAGS			( SOLDIER_COVERT_CIV | SOLDIER_COVERT_SOLDIER | SOLDIER_DAMAGED_VEST | SOLDIER_NEW_VEST | SOLDIER_NEW_PANTS | SOLDIER_DAMAGED_PANTS )

	static void PaletteFields( FIELDS &f, const char *pName, const PaletteRepID pal )
	{
		for ( int i = 0; i < 8; i++ )
		{
			UINT32 uiValue = 0;
			for ( int b = 0; b < 4; b++ )
				if ( i * 4 + b < (int)sizeof(PaletteRepID) )
					uiValue |= (UINT32)(UINT8)pal[ i * 4 + b ] << ( 8 * b );
			Add( f, i == 0 ? pName : "", (INT32)uiValue, 4 );
		}
	}

	static void ClothesFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		PaletteFields( f, "vest", pSoldier->VestPal );
		PaletteFields( f, "pants", pSoldier->PantsPal );
		Add( f, "flags", (INT32)( pSoldier->usSoldierFlagMask & CLOTHES_FLAGS ), 4 );
		Add( f, "noredisguise", ( pSoldier->usSoldierFlagMask2 & SOLDIER_COVERT_NOREDISGUISE ) ? 1 : 0, 1 );
	}

	static void ClothesApply( SOLDIERTYPE *pSoldier, const FIELDS &f, UINT32 uiSeq )
	{
		PaletteRepID vest, pants;
		for ( int i = 0; i < 8; i++ )
			for ( int b = 0; b < 4; b++ )
				if ( i * 4 + b < (int)sizeof(PaletteRepID) )
				{
					vest[ i * 4 + b ] = (CHAR8)( (UINT32)f[i].iValue >> ( 8 * b ) );
					pants[ i * 4 + b ] = (CHAR8)( (UINT32)f[ 8 + i ].iValue >> ( 8 * b ) );
				}
		vest[ sizeof(PaletteRepID) - 1 ] = pants[ sizeof(PaletteRepID) - 1 ] = '\0';
		BOOLEAN fPalette = memcmp( vest, pSoldier->VestPal, sizeof(PaletteRepID) ) != 0 || memcmp( pants, pSoldier->PantsPal, sizeof(PaletteRepID) ) != 0;
		memcpy( pSoldier->VestPal, vest, sizeof(PaletteRepID) );
		memcpy( pSoldier->PantsPal, pants, sizeof(PaletteRepID) );
		pSoldier->usSoldierFlagMask = ( pSoldier->usSoldierFlagMask & ~(UINT32)CLOTHES_FLAGS ) | ( (UINT32)f[16].iValue & CLOTHES_FLAGS );
		if ( f[17].iValue )
			pSoldier->usSoldierFlagMask2 |= SOLDIER_COVERT_NOREDISGUISE;
		else
			pSoldier->usSoldierFlagMask2 &= ~SOLDIER_COVERT_NOREDISGUISE;
		if ( fPalette && pSoldier->bInSector )
		{
			// As ApplyClothes shows new clothes: the animation surface's palette with the replacements, then the soldier's palettes.
			UINT16 usSurface = LoadSoldierAnimationSurface( pSoldier, pSoldier->usAnimState );
			if ( usSurface != INVALID_ANIMATION_SURFACE )
			{
				memcpy( pSoldier->p8BPPPalette, gAnimSurfaceDatabase[ usSurface ].hVideoObject->pPaletteEntry, sizeof( pSoldier->p8BPPPalette ) * 256 );
				SetPaletteReplacement( pSoldier->p8BPPPalette, pSoldier->HeadPal );
				SetPaletteReplacement( pSoldier->p8BPPPalette, pSoldier->VestPal );
				SetPaletteReplacement( pSoldier->p8BPPPalette, pSoldier->PantsPal );
				SetPaletteReplacement( pSoldier->p8BPPPalette, pSoldier->SkinPal );
				pSoldier->CreateSoldierPalettes();
			}
			Log( "client: seq %u clothes of soldier %u: vest %s, pants %s", uiSeq, (UINT16)pSoldier->ubID, pSoldier->VestPal, pSoldier->PantsPal );
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
	}

	// morale is computed on each side; the check compares it as information only (logged, no
	// repair) to see whether it drifts. GROUP_INFO: its check "hash" is the value itself.
	static void MoraleFields( SOLDIERTYPE *pSoldier, FIELDS &f )
	{
		Add( f, "morale", pSoldier->aiData.bMorale, 1 );
	}

	static const GROUP gGroups[] = {
		{ GROUP_VITALS,		"vitals",		GROUP_LIVE,		REPAIR_STATE,		VitalsFields,		VitalsApply },
		{ GROUP_STATS,		"stats",		GROUP_LIVE,		REPAIR_STATE,		StatsFields,		StatsApply },
		{ GROUP_SIGHT,		"sight",		0,				REPAIR_SIGHT,		SightFields,		NULL },
		{ GROUP_PLACE,		"place",		GROUP_STANDING,	REPAIR_STATE,		PlaceFields,		PlaceApply },
		{ GROUP_INVENTORY,	"inventory",	0,				REPAIR_INVENTORY,	InventoryFields,	NULL },
		{ GROUP_IDENTITY,	"identity",		0,				REPAIR_FULL,		IdentityFields,		NULL },
		{ GROUP_SIDE,		"side",			GROUP_LIVE,		REPAIR_STATE,		SideFields,			SideApply },
		{ GROUP_CARE,		"care",			GROUP_LIVE,		REPAIR_STATE,		CareFields,			CareApply },
		{ GROUP_KEYRING,	"keyring",		GROUP_LIVE,		REPAIR_STATE,		KeyRingFields,		KeyRingApply },
		{ GROUP_CLOTHES,	"clothes",		GROUP_LIVE,		REPAIR_STATE,		ClothesFields,		ClothesApply },
		{ GROUP_MORALE,		"morale",		GROUP_INFO,		REPAIR_STATE,		MoraleFields,		NULL },
		{ GROUP_WORK,		"work",			GROUP_LIVE,		REPAIR_STATE,		WorkFields,			WorkApply },
		{ GROUP_MODES,		"modes",		GROUP_LIVE,		REPAIR_STATE,		ModesFields,		ModesApply },
		{ GROUP_MARKS,		"marks",		GROUP_LIVE,		REPAIR_STATE,		MarksFields,		MarksApply },
		{ GROUP_SKILLS,		"skills",		GROUP_LIVE,		REPAIR_STATE,		SkillsFields,		SkillsApply },
		{ GROUP_PACK,		"pack",			GROUP_LIVE,		REPAIR_STATE,		PackFields,			PackApply },
	};
	static const size_t NUM_GROUPS = sizeof(gGroups) / sizeof(gGroups[0]);

	static const GROUP *FindGroup( UINT8 ubID )
	{
		for ( size_t g = 0; g < NUM_GROUPS; g++ )
		{
			if ( gGroups[g].ubID == ubID )
				return &gGroups[g];
		}
		return NULL;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Fields: wire format, hash, log text

	static UINT64 HashFields( const FIELDS &f )
	{
		UINT64 uiHash = 14695981039346656037ULL;		// FNV-1a 64
		for ( size_t i = 0; i < f.size(); i++ )
		{
			if ( f[i].ubFlags & FIELD_NOHASH )
				continue;
			UINT32 uiValue = (UINT32)f[i].iValue;
			for ( int b = 0; b < 4; b++ )
			{
				uiHash ^= (UINT8)( uiValue >> ( 8 * b ) );
				uiHash *= 1099511628211ULL;
			}
		}
		return uiHash ^ f.size();
	}

	static void WriteFields( const FIELDS &f, std::vector<UINT8> &bytes )
	{
		for ( size_t i = 0; i < f.size(); i++ )
		{
			for ( UINT8 b = 0; b < f[i].ubSize; b++ )
				bytes.push_back( (UINT8)( (UINT32)f[i].iValue >> ( 8 * b ) ) );
		}
	}

	// Reads the values into the template (names and sizes from this side's list). FALSE: the sizes do not match.
	static BOOLEAN ReadFields( FIELDS &f, const UINT8 *pData, UINT32 uiLength )
	{
		UINT32 uiPos = 0;
		for ( size_t i = 0; i < f.size(); i++ )
		{
			if ( uiPos + f[i].ubSize > uiLength )
				return FALSE;
			UINT32 uiValue = 0;
			for ( UINT8 b = 0; b < f[i].ubSize; b++ )
				uiValue |= (UINT32)pData[ uiPos + b ] << ( 8 * b );
			uiPos += f[i].ubSize;
			if ( f[i].ubSize == 1 )
				f[i].iValue = (INT8)uiValue;
			else if ( f[i].ubSize == 2 )
				f[i].iValue = (INT16)uiValue;
			else
				f[i].iValue = (INT32)uiValue;
		}
		return uiPos == uiLength;
	}

	static std::string FieldsText( const FIELDS &f )
	{
		std::string sText;
		char		zPart[64];
		for ( size_t i = 0; i < f.size(); i++ )
		{
			sprintf( zPart, "%s%s %d", i == 0 ? "" : ", ", f[i].pName, f[i].iValue );
			sText += zPart;
		}
		return sText;
	}

	// The same for the strategic groups (CoopStratGroups.cpp).
	void GroupFieldAdd( GROUP_FIELDS &f, const char *pName, INT32 iValue, UINT8 ubSize, UINT8 ubFlags )
	{
		Add( f, pName, iValue, ubSize, ubFlags );
	}

	UINT64 GroupFieldsHash( const GROUP_FIELDS &f )
	{
		return HashFields( f );
	}

	void GroupFieldsWrite( const GROUP_FIELDS &f, std::vector<UINT8> &bytes )
	{
		WriteFields( f, bytes );
	}

	BOOLEAN GroupFieldsRead( GROUP_FIELDS &f, const UINT8 *pData, UINT32 uiLength )
	{
		return ReadFields( f, pData, uiLength );
	}

	std::string GroupFieldsText( const GROUP_FIELDS &f )
	{
		return FieldsText( f );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	struct SHADOW
	{
		UINT64	uiHash = 0;
		UINT32	uiUnique = 0;
		BOOLEAN	fValid = FALSE;
	};

	static std::vector<SHADOW>	gShadow[ NUM_GROUPS ];		// [group][soldier] what the clients have
	static std::vector< std::vector<UINT32> >	gSlotShadow;	// [soldier][slot] hash the clients have (with gShadow's unique and valid of inventory)
	static BOOLEAN				gfShadowValid = FALSE;
	static INT16				gsShadowSectorX = -1, gsShadowSectorY = -1;
	static INT8					gbShadowSectorZ = -1;
	static UINT32				guiLastScan = 0;
	// Diagnostic (measure sizes and scan time).
	static UINT32				guiStatsSince = 0;
	static UINT32				guiStatEntries[ NUM_GROUPS ] = {};
	static UINT32				guiStatBytes[ NUM_GROUPS ] = {};
	static double				gdStatScanMaxUs = 0;
	static UINT32				guiStatScans = 0;
	static UINT32				guiStatSlots = 0;
	static UINT32				guiStatSlotBytes = 0;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static BOOLEAN SoldierHere( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier != NULL && pSoldier->bTeam == OUR_TEAM )
			return MercInLoadedSector( pSoldier );
		return pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector;
	}

	// Our mercs outside the loaded sector (or with none loaded): their items, key ring and care change too, by the map
	// screen's orders and by the hourly work, and the players' map screens show them. What the clients have of them:
	struct AWAY_MERC
	{
		UINT32				uiUnique = 0;
		std::vector<UINT32>	slots;			// hash per slot
		UINT64				uiCare = 0, uiKeyRing = 0;
	};
	static std::map<UINT16, AWAY_MERC>	gAway;

	static void SendEntries( const GROUP &group, const std::vector<UINT16> &ids, const std::vector< std::vector<UINT8> > &values,
		const std::vector<std::string> &texts, const char *pWhy )
	{
		// Live changes to every client.
		for ( size_t uiStart = 0; uiStart < ids.size(); uiStart += MAX_STATE_ENTRIES )
		{
			size_t		uiCount = ids.size() - uiStart < MAX_STATE_ENTRIES ? ids.size() - uiStart : MAX_STATE_ENTRIES;
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_STATE, uiSeq );

			msg.U8( group.ubID );
			msg.U8( 0 );				// flags: live
			msg.U16( (UINT16)uiCount );
			for ( size_t j = uiStart; j < uiStart + uiCount; j++ )
			{
				msg.U16( ids[j] );
				msg.U32( MercPtrs[ ids[j] ]->uiUniqueSoldierIdValue );
				msg.Bytes( values[j].data(), (UINT32)values[j].size() );
				Log( "host: seq %u STATE %s soldier %u: %s%s", uiSeq, group.pName, ids[j], texts[j].c_str(), pWhy );
			}
			SendToClients( msg );
			guiStatBytes[ &group - gGroups ] += (UINT32)msg.Data().size();
		}
		guiStatEntries[ &group - gGroups ] += (UINT32)ids.size();
	}

	// SLOT: some slots of one soldier, as the savegame stores the item (empty: no bytes). uiFlags: STATE_REPAIR (with the
	// host's inventory hash; the client then compares). iPlayer: only to that player, -1: to every client. uiAnswers: the
	// player's command this answers (its seq; 0: none), which ends the client's in-flight marks (CoopItemCmds.cpp).
	static void SendSlots( SOLDIERTYPE *pSoldier, const std::vector<UINT8> &slots, UINT8 ubFlags, INT32 iPlayer, const char *pWhy,
		UINT32 uiAnswers = 0 )
	{
		// The worn bonuses (camo kinds) are a cache the engine refreshes when the inventory panel draws the merc it shows
		// (Interface Panels.cpp ~2835) and in its placement functions. Single player changes only the shown merc's
		// slots; the host also changes other players' mercs (their commands), whose panel it does not show, so it
		// refreshes them with every slot change it sends (a dropped vest's worn camo stayed 15).
		ApplyEquipmentBonuses( pSoldier );
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_SLOT, uiSeq );
		std::string	sSlots;

		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ubFlags );
		msg.U32( GroupsHashOf( pSoldier, GROUP_INVENTORY ) );
		msg.U32( uiAnswers );
		msg.U8( (UINT8)slots.size() );
		for ( size_t i = 0; i < slots.size(); i++ )
		{
			OBJECTTYPE			&obj = pSoldier->inv[ slots[i] ];
			std::vector<UINT8>	bytes;
			if ( !SlotEmpty( obj ) && !SyncObjectToBytes( obj, bytes ) )
				Log( "host: soldier %u slot %u could not be written, sent as empty", (UINT16)pSoldier->ubID, slots[i] );
			msg.U8( slots[i] );
			msg.Bytes( bytes.data(), (UINT32)bytes.size() );
			char zSlot[48];
			_snprintf( zSlot, sizeof(zSlot) - 1, "%s%u: item %u x%u (%u bytes)", i == 0 ? "" : ", ", slots[i], obj.usItem,
				obj.ubNumberOfObjects, (UINT32)bytes.size() );
			zSlot[ sizeof(zSlot) - 1 ] = '\0';
			sSlots += zSlot;
		}
		if ( iPlayer >= 0 )
			SendToPlayer( (UINT8)iPlayer, msg );
		else
			SendToClients( msg );
		guiStatSlots += (UINT32)slots.size();
		guiStatSlotBytes += (UINT32)msg.Data().size();
		if ( uiAnswers != 0 )
			Log( "host: seq %u SLOT soldier %u slots %s%s, answers %u", uiSeq, (UINT16)pSoldier->ubID, sSlots.c_str(), pWhy, uiAnswers );
		else
			Log( "host: seq %u SLOT soldier %u slots %s%s", uiSeq, (UINT16)pSoldier->ubID, sSlots.c_str(), pWhy );
	}

	// Live slots: every slot of every soldier the clients have, against what they have (gSlotShadow).
	static void HostScanSlots( BOOLEAN fSend, const char *pWhy )
	{
		SHADOW *pInventory = &gShadow[ GROUP_INVENTORY - 1 ][0];		// gGroups is in id order
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE	*pSoldier = MercPtrs[i];
			SHADOW		&shadow = pInventory[i];

			if ( !SoldierHere( pSoldier ) || !SoldiersClientsHave( pSoldier ) )
			{
				shadow.fValid = FALSE;
				continue;
			}
			std::vector<UINT32>	&slots = gSlotShadow[i];
			BOOLEAN				fKnown = shadow.fValid && shadow.uiUnique == pSoldier->uiUniqueSoldierIdValue && slots.size() == pSoldier->inv.size();
			std::vector<UINT8>	changed;

			if ( !fKnown )
				slots.assign( pSoldier->inv.size(), 0 );
			for ( UINT32 s = 0; s < pSoldier->inv.size() && s < 256; s++ )
			{
				UINT32 uiHash = SlotHash( pSoldier->inv[s] );
				if ( fKnown && slots[s] == uiHash )
					continue;
				slots[s] = uiHash;
				if ( fKnown )
					changed.push_back( (UINT8)s );
			}
			shadow.fValid = TRUE;
			shadow.uiUnique = pSoldier->uiUniqueSoldierIdValue;
			if ( fSend && !changed.empty() )
				SendSlots( pSoldier, changed, 0, -1, pWhy );
		}
	}

	static void SendAwayGroup( UINT8 ubGroup, UINT16 usID, UINT64 &uiKnown, BOOLEAN fSend, const char *pWhy )
	{
		const GROUP	*pGroup = FindGroup( ubGroup );
		FIELDS		fields;
		pGroup->pfnFields( MercPtrs[ usID ], fields );
		UINT64		uiHash = HashFields( fields );
		if ( uiKnown == uiHash )
			return;
		uiKnown = uiHash;
		if ( !fSend )
			return;
		std::vector< std::vector<UINT8> >	values( 1 );
		WriteFields( fields, values[0] );
		SendEntries( *pGroup, std::vector<UINT16>( 1, usID ), values, std::vector<std::string>( 1, FieldsText( fields ) ), pWhy );
	}

	// Before the loaded sector's scan: a merc that has just left it starts from what the clients have (gSlotShadow), one that
	// came into it is compared once more here.
	static void HostScanAway( const char *pWhy )
	{
		if ( !HostSends() )
		{
			gAway.clear();		// the next player's join brings everything
			return;
		}
		std::string sWhy = std::string( " (another sector)" ) + pWhy;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			UINT16		usID = (UINT16)id;
			SOLDIERTYPE	*pSoldier = MercPtrs[ usID ];
			if ( pSoldier == NULL || !pSoldier->bActive )
			{
				gAway.erase( usID );
				continue;
			}
			std::map<UINT16, AWAY_MERC>::iterator it = gAway.find( usID );
			BOOLEAN fKnown = it != gAway.end() && it->second.uiUnique == pSoldier->uiUniqueSoldierIdValue && it->second.slots.size() == pSoldier->inv.size();
			BOOLEAN fHere = SoldierHere( pSoldier );
			if ( fHere && !fKnown )
				continue;
			AWAY_MERC &away = gAway[ usID ];
			BOOLEAN fSlotsKnown = fKnown;
			if ( !fKnown )
			{
				away = AWAY_MERC();
				away.uiUnique = pSoldier->uiUniqueSoldierIdValue;
				if ( gfShadowValid && usID < gShadow[ GROUP_INVENTORY - 1 ].size() && gShadow[ GROUP_INVENTORY - 1 ][ usID ].fValid &&
					gShadow[ GROUP_INVENTORY - 1 ][ usID ].uiUnique == away.uiUnique && gSlotShadow[ usID ].size() == pSoldier->inv.size() )
				{
					away.slots = gSlotShadow[ usID ];
					fSlotsKnown = TRUE;
				}
				else
					away.slots.assign( pSoldier->inv.size(), 0 );
			}
			std::vector<UINT8> changed;
			for ( UINT32 s = 0; s < pSoldier->inv.size() && s < 255; s++ )
			{
				UINT32 uiHash = SlotHash( pSoldier->inv[s] );
				if ( fSlotsKnown && away.slots[s] != uiHash )
					changed.push_back( (UINT8)s );
				away.slots[s] = uiHash;
			}
			if ( !changed.empty() )
				SendSlots( pSoldier, changed, 0, -1, sWhy.c_str() );
			SendAwayGroup( GROUP_CARE, usID, away.uiCare, fKnown, sWhy.c_str() );
			SendAwayGroup( GROUP_KEYRING, usID, away.uiKeyRing, fKnown, sWhy.c_str() );
			if ( fHere )
				gAway.erase( usID );
		}
	}

	static void HostScan( const char *pWhy )
	{
		HostScanAway( pWhy );
		LARGE_INTEGER liStart, liEnd, liFreq;
		QueryPerformanceCounter( &liStart );

		if ( !gfWorldLoaded || gsShadowSectorX != gWorldSectorX || gsShadowSectorY != gWorldSectorY || gbShadowSectorZ != gbWorldSectorZ )
		{
			gfShadowValid = FALSE;
			gsShadowSectorX = gWorldSectorX;
			gsShadowSectorY = gWorldSectorY;
			gbShadowSectorZ = gbWorldSectorZ;
		}
		if ( !gfWorldLoaded )
			return;

		// First look at this sector: take what is there without sending (the clients load the same sector).
		BOOLEAN fSend = HostSends() && gfShadowValid;
		if ( !gfShadowValid )
		{
			for ( size_t g = 0; g < NUM_GROUPS; g++ )
				gShadow[g].assign( TOTAL_SOLDIERS, SHADOW() );
			gSlotShadow.assign( TOTAL_SOLDIERS, std::vector<UINT32>() );
			gfShadowValid = TRUE;
		}

		FIELDS fields;
		for ( size_t g = 0; g < NUM_GROUPS; g++ )
		{
			const GROUP						&group = gGroups[g];
			if ( !( group.ubFlags & GROUP_LIVE ) )
				continue;
			std::vector<UINT16>				ids;
			std::vector< std::vector<UINT8> >	values;
			std::vector<std::string>		texts;

			for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
			{
				SOLDIERTYPE	*pSoldier = MercPtrs[i];
				SHADOW		&shadow = gShadow[g][i];

				if ( !SoldierHere( pSoldier ) || !SoldiersClientsHave( pSoldier ) )
				{
					shadow.fValid = FALSE;
					continue;
				}
				fields.clear();
				group.pfnFields( pSoldier, fields );
				UINT64 uiHash = HashFields( fields );
				if ( shadow.fValid && shadow.uiUnique == pSoldier->uiUniqueSoldierIdValue && shadow.uiHash == uiHash )
					continue;
				shadow.uiHash = uiHash;
				shadow.uiUnique = pSoldier->uiUniqueSoldierIdValue;
				shadow.fValid = TRUE;
				if ( !fSend )
					continue;
				ids.push_back( i );
				values.push_back( std::vector<UINT8>() );
				WriteFields( fields, values.back() );
				texts.push_back( FieldsText( fields ) );
			}
			if ( !ids.empty() )
				SendEntries( group, ids, values, texts, pWhy );
		}
		HostScanSlots( fSend, pWhy );

		QueryPerformanceCounter( &liEnd );
		QueryPerformanceFrequency( &liFreq );
		double dUs = (double)( liEnd.QuadPart - liStart.QuadPart ) * 1000000.0 / (double)liFreq.QuadPart;
		if ( dUs > gdStatScanMaxUs )
			gdStatScanMaxUs = dUs;
		guiStatScans++;
	}

	static void LogStats()
	{
		UINT32 uiNow = GetTickCount();
		if ( guiStatsSince == 0 )
			guiStatsSince = uiNow;
		if ( uiNow - guiStatsSince < GROUP_STATS_INTERVAL )
			return;
		for ( size_t g = 0; g < NUM_GROUPS; g++ )
		{
			if ( gGroups[g].ubFlags & GROUP_LIVE )
				Log( "host: groups, last %u s: %s %u entries, %u bytes", ( uiNow - guiStatsSince ) / 1000, gGroups[g].pName,
					guiStatEntries[g], guiStatBytes[g] );
		}
		Log( "host: groups, last %u s: slots %u, %u bytes", ( uiNow - guiStatsSince ) / 1000, guiStatSlots, guiStatSlotBytes );
		Log( "host: groups, last %u s: %u scans, longest %.0f us", ( uiNow - guiStatsSince ) / 1000, guiStatScans, gdStatScanMaxUs );
		guiStatsSince = uiNow;
		memset( guiStatEntries, 0, sizeof(guiStatEntries) );
		memset( guiStatBytes, 0, sizeof(guiStatBytes) );
		gdStatScanMaxUs = 0;
		guiStatScans = 0;
		guiStatSlots = 0;
		guiStatSlotBytes = 0;
	}

	void GroupsUpdate()
	{
		if ( !IsHost() )
			return;
		if ( GetTickCount() - guiLastScan >= GROUP_INTERVAL )
		{
			guiLastScan = GetTickCount();
			HostScan( "" );
		}
		if ( HostSends() )
			LogStats();
	}

	void GroupsFlush( const char *pBefore )
	{
		if ( !IsHost() )
			return;
		guiLastScan = GetTickCount();
		std::string sWhy = std::string( " (before " ) + pBefore + ")";
		HostScan( sWhy.c_str() );
	}

	void GroupsTakeAsSent( SOLDIERTYPE *pSoldier )
	{
		if ( !IsHost() || !gfShadowValid || !SoldierHere( pSoldier ) || (UINT16)pSoldier->ubID >= TOTAL_SOLDIERS )
			return;
		FIELDS fields;
		for ( size_t g = 0; g < NUM_GROUPS; g++ )
		{
			if ( !( gGroups[g].ubFlags & GROUP_LIVE ) )
				continue;
			SHADOW &shadow = gShadow[g][ (UINT16)pSoldier->ubID ];
			fields.clear();
			gGroups[g].pfnFields( pSoldier, fields );
			shadow.uiHash = HashFields( fields );
			shadow.uiUnique = pSoldier->uiUniqueSoldierIdValue;
			shadow.fValid = TRUE;
		}
		std::vector<UINT32> &slots = gSlotShadow[ (UINT16)pSoldier->ubID ];
		slots.assign( pSoldier->inv.size(), 0 );
		for ( UINT32 s = 0; s < pSoldier->inv.size(); s++ )
			slots[s] = SlotHash( pSoldier->inv[s] );
		SHADOW &inventory = gShadow[ GROUP_INVENTORY - 1 ][ (UINT16)pSoldier->ubID ];
		inventory.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		inventory.fValid = TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Desync check (CoopDesync.cpp) and repair

	static UINT32 GroupHash( const GROUP &group, SOLDIERTYPE *pSoldier )
	{
		FIELDS f;
		group.pfnFields( pSoldier, f );
		if ( ( group.ubFlags & GROUP_INFO ) && !f.empty() )
			return (UINT32)f[0].iValue;
		return (UINT32)Fold( HashFields( f ) );
	}

	BOOLEAN GroupsIsInfo( UINT8 ubGroup )
	{
		const GROUP *pGroup = FindGroup( ubGroup );
		return pGroup != NULL && ( pGroup->ubFlags & GROUP_INFO ) != 0;
	}

	void GroupsCheckHashes( SOLDIERTYPE *pSoldier, BOOLEAN fMoving, std::vector< std::pair<UINT8, UINT32> > &hashes )
	{
		hashes.clear();
		for ( size_t g = 0; g < NUM_GROUPS; g++ )
		{
			// A seated merc is where its vehicle is, and that is compared.
			BOOLEAN fSeated = ( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) != 0;
			if ( ( fMoving || fSeated ) && ( gGroups[g].ubFlags & GROUP_STANDING ) )
				continue;
			hashes.push_back( std::make_pair( gGroups[g].ubID, GroupHash( gGroups[g], pSoldier ) ) );
		}
	}

	UINT32 GroupsHashOf( SOLDIERTYPE *pSoldier, UINT8 ubGroup )
	{
		const GROUP *pGroup = FindGroup( ubGroup );
		return pGroup != NULL ? GroupHash( *pGroup, pSoldier ) : 0;
	}

	void GroupsCheckValues( SOLDIERTYPE *pSoldier, UINT8 ubGroup, std::vector<INT32> &values, std::vector<std::string> *pNames )
	{
		values.clear();
		if ( pNames != NULL )
			pNames->clear();
		const GROUP *pGroup = FindGroup( ubGroup );
		if ( pGroup == NULL )
			return;
		FIELDS f;
		pGroup->pfnFields( pSoldier, f );
		for ( size_t i = 0; i < f.size(); i++ )
		{
			if ( f[i].ubFlags & FIELD_NOHASH )
				continue;
			values.push_back( f[i].iValue );
			if ( pNames != NULL )
				pNames->push_back( f[i].pName );
		}
	}

	const char *GroupsName( UINT8 ubGroup )
	{
		const GROUP *pGroup = FindGroup( ubGroup );
		return pGroup != NULL ? pGroup->pName : "?";
	}

	UINT8 GroupsRepairKind( UINT8 ubGroup )
	{
		const GROUP *pGroup = FindGroup( ubGroup );
		return pGroup != NULL ? pGroup->ubRepair : REPAIR_FULL;
	}

	// Host: a STATE repair of one group of one soldier, to that player, with the host's hash. For a group without an
	// apply function (sight: its values came just before as a SIGHT row) the client only compares.
	void GroupsSendRepair( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, UINT8 ubGroup )
	{
		const GROUP *pGroup = FindGroup( ubGroup );
		if ( pGroup == NULL )
			return;

		FIELDS				f;
		std::vector<UINT8>	bytes;
		pGroup->pfnFields( pSoldier, f );
		WriteFields( f, bytes );

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_STATE, uiSeq );
		msg.U8( pGroup->ubID );
		msg.U8( STATE_REPAIR );
		msg.U16( 1 );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.Bytes( bytes.data(), (UINT32)bytes.size() );
		msg.U32( (UINT32)Fold( HashFields( f ) ) );
		SendToPlayer( ubPlayer, msg );
		Log( "host: seq %u STATE %s soldier %u: %s (repair for %s)", uiSeq, pGroup->pName, (UINT16)pSoldier->ubID,
			FieldsText( f ).c_str(), PlayerName( ubPlayer ).c_str() );
	}

	// Host: one slot as the host has it, to one player (a refused item command gives the player's drag back).
	void GroupsSendSlotTo( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, UINT8 ubSlot, const char *pWhy, UINT32 uiAnswers )
	{
		if ( ubSlot >= pSoldier->inv.size() )
			return;
		std::vector<UINT8> slots( 1, ubSlot );
		SendSlots( pSoldier, slots, 0, ubPlayer, pWhy, uiAnswers );
	}

	void GroupsSendAllSlotsTo( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, const char *pWhy )
	{
		std::vector<UINT8> slots;
		for ( UINT32 s = 0; s < pSoldier->inv.size() && s < 255; s++ )
			slots.push_back( (UINT8)s );
		SendSlots( pSoldier, slots, 0, ubPlayer, pWhy );
	}

	// Host: every slot of one soldier as the host has it, to every client (a merc taken prisoner: the engine moved its
	// items to the prison sector while the live scan no longer covers it, as it left the sector at once).
	void GroupsSendAllSlots( SOLDIERTYPE *pSoldier, const char *pWhy )
	{
		if ( !HostSends() || pSoldier == NULL )
			return;
		std::vector<UINT8> slots;
		for ( UINT32 s = 0; s < pSoldier->inv.size() && s < 256; s++ )
			slots.push_back( (UINT8)s );
		SendSlots( pSoldier, slots, 0, -1, pWhy );
	}

	// Host: the inventory group's repair: the slots whose item, count or hash differ from the client's report (its
	// values in InventoryFields' order: slot << 16 | item, count, hash), or that only one side has.
	void GroupsSendInventoryRepair( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, const std::vector<INT32> &clientValues )
	{
		std::map<UINT32, std::pair<INT32, INT32> > client;		// slot -> (item | count << 16, hash)
		for ( size_t i = 0; i + 2 < clientValues.size(); i += 3 )
			client[ (UINT32)clientValues[i] >> 16 ] = std::make_pair( ( clientValues[i] & 0xFFFF ) | ( clientValues[i + 1] << 16 ),
				clientValues[i + 2] );

		std::vector<UINT8> slots;
		for ( UINT32 s = 0; s < pSoldier->inv.size() && s < 256; s++ )
		{
			OBJECTTYPE &obj = pSoldier->inv[s];
			std::map<UINT32, std::pair<INT32, INT32> >::iterator it = client.find( s );
			if ( SlotEmpty( obj ) )
			{
				if ( it != client.end() )
					slots.push_back( (UINT8)s );		// the client has an item there
				continue;
			}
			if ( it == client.end() || it->second.first != ( obj.usItem | obj.ubNumberOfObjects << 16 ) ||
				it->second.second != (INT32)SlotHash( obj ) )
				slots.push_back( (UINT8)s );
		}
		if ( slots.empty() )
		{
			Log( "host: inventory of soldier %u: no slot differs now, nothing to repair", (UINT16)pSoldier->ubID );
			return;
		}
		std::string sWhy = " (repair for " + PlayerName( ubPlayer ) + ")";
		SendSlots( pSoldier, slots, STATE_REPAIR, ubPlayer, sWhy.c_str() );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientApplyState( CoopReader &msg )
	{
		UINT8			ubGroup = msg.U8();
		UINT8			ubFlags = msg.U8();
		UINT16			usCount = msg.U16();
		const GROUP		*pGroup = FindGroup( ubGroup );

		if ( !msg.OK() || pGroup == NULL )
		{
			Log( "client: seq %u bad STATE (group %u)", msg.Seq(), ubGroup );
			return;
		}
		FIELDS fields, before;
		for ( UINT32 i = 0; i < usCount; i++ )
		{
			UINT16			usID = msg.U16();
			UINT32			uiUnique = msg.U32();
			UINT32			uiLength = 0;
			const UINT8		*pData = msg.Bytes( uiLength, MAX_ENTRY_BYTES );
			UINT32			uiHostHash = ( ubFlags & STATE_REPAIR ) ? msg.U32() : 0;

			if ( !msg.OK() )
			{
				Log( "client: seq %u bad STATE %s entry", msg.Seq(), pGroup->pName );
				return;
			}
			SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
			if ( pSoldier == NULL && ( ubGroup == GROUP_CARE || ubGroup == GROUP_KEYRING ) )
				pSoldier = TeamMerc( usID, uiUnique );		// HostScanAway
			if ( pSoldier == NULL )
			{
				Log( "client: seq %u STATE %s for soldier %u: not here, skipped", msg.Seq(), pGroup->pName, usID );
				continue;
			}
			before.clear();
			pGroup->pfnFields( pSoldier, before );
			fields = before;
			if ( !ReadFields( fields, pData, uiLength ) )
			{
				Log( "client: seq %u STATE %s soldier %u: %u bytes do not fit this group", msg.Seq(), pGroup->pName, usID, uiLength );
				continue;
			}
			Log( "client: seq %u STATE %s soldier %u: %s (here: %s)", msg.Seq(), pGroup->pName, usID, FieldsText( fields ).c_str(),
				FieldsText( before ).c_str() );
			if ( pGroup->pfnApply != NULL )
				pGroup->pfnApply( pSoldier, fields, msg.Seq() );
			if ( ubFlags & STATE_REPAIR )
			{
				BOOLEAN fSame = GroupHash( *pGroup, pSoldier ) == uiHostHash;
				DesyncCountRepair( fSame );
				Log( "client: seq %u repair soldier %u (%s) %s: %s", msg.Seq(), usID, WideToUtf8( pSoldier->GetName() ).c_str(),
					pGroup->pName, fSame ? "now the same as the host" : "STILL DIFFERS from the host" );
				ShowStatus( "Desync check: %s %s repaired from the host.", WideToUtf8( pSoldier->GetName() ).c_str(), pGroup->pName );
			}
		}
	}

	static void ClientApplySlots( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubFlags = msg.U8();
		UINT32	uiHostHash = msg.U32();
		UINT32	uiAnswers = msg.U32();
		UINT8	ubCount = msg.U8();

		if ( !msg.OK() )
		{
			Log( "client: seq %u bad SLOT", msg.Seq() );
			return;
		}
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
			pSoldier = TeamMerc( usID, uiUnique );		// a merc in another sector (HostScanAway, an answer to my map screen order)
		if ( pSoldier == NULL )
		{
			Log( "client: seq %u SLOT for soldier %u: not here, skipped", msg.Seq(), usID );
			return;
		}
		std::string sSlots;
		BOOLEAN		fHeld = FALSE;
		for ( UINT8 n = 0; n < ubCount; n++ )
		{
			UINT8		ubSlot = msg.U8();
			UINT32		uiLength = 0;
			const UINT8	*pData = msg.Bytes( uiLength, MAX_SLOT_BYTES );

			if ( !msg.OK() || ubSlot >= pSoldier->inv.size() )
			{
				Log( "client: seq %u bad SLOT entry for soldier %u", msg.Seq(), usID );
				return;
			}
			OBJECTTYPE obj;
			if ( uiLength > 0 && !SyncObjectFromBytes( pData, uiLength, obj ) )
			{
				Log( "client: seq %u SLOT soldier %u slot %u: item data unreadable, skipped", msg.Seq(), usID, ubSlot );
				continue;
			}
			if ( ShopKeepsSlot( pSoldier, ubSlot, obj ) )
			{
				Log( "client: seq %u SLOT soldier %u slot %u not applied: I changed it in my shop", msg.Seq(), usID, ubSlot );
				fHeld = TRUE;
				continue;
			}
			// my drag from that slot ends ("item changed"). FALSE: a command of mine still on its way touches the slot.
			if ( !ItemCmdsSlotChanged( pSoldier, ubSlot, msg.Seq(), uiAnswers ) )
			{
				fHeld = TRUE;
				continue;
			}
			UINT16 usBefore = pSoldier->inv[ ubSlot ].usItem;
			if ( uiLength == 0 )
				pSoldier->inv[ ubSlot ].initialize();
			else
				pSoldier->inv[ ubSlot ] = obj;
			char zSlot[48];
			_snprintf( zSlot, sizeof(zSlot) - 1, "%s%u: item %u x%u (here item %u)", n == 0 ? "" : ", ", ubSlot,
				pSoldier->inv[ ubSlot ].usItem, pSoldier->inv[ ubSlot ].ubNumberOfObjects, usBefore );
			zSlot[ sizeof(zSlot) - 1 ] = '\0';
			sSlots += zSlot;
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		Log( "client: seq %u SLOT soldier %u slots %s", msg.Seq(), usID, sSlots.c_str() );
		if ( ( ubFlags & STATE_REPAIR ) && fHeld )
			Log( "client: seq %u repair soldier %u (%s) inventory: deferred, a command of mine on its way touches it", msg.Seq(), usID,
				WideToUtf8( pSoldier->GetName() ).c_str() );
		else if ( ubFlags & STATE_REPAIR )
		{
			BOOLEAN fSame = GroupsHashOf( pSoldier, GROUP_INVENTORY ) == uiHostHash;
			DesyncCountRepair( fSame );
			Log( "client: seq %u repair soldier %u (%s) inventory: %s", msg.Seq(), usID, WideToUtf8( pSoldier->GetName() ).c_str(),
				fSame ? "now the same as the host" : "STILL DIFFERS from the host" );
			ShowStatus( "Desync check: %s inventory repaired from the host.", WideToUtf8( pSoldier->GetName() ).c_str() );
		}
	}

	BOOLEAN GroupsClientApply( CoopReader &msg )
	{
		if ( msg.Type() == COOP_MSG_STATE )
			ClientApplyState( msg );
		else if ( msg.Type() == COOP_MSG_SLOT )
			ClientApplySlots( msg );
		else
			return FALSE;
		return TRUE;
	}

	void GroupsVitalsAgain( UINT16 usID )
	{
		if ( gfShadowValid && usID < gShadow[ GROUP_VITALS - 1 ].size() )		// gGroups is in id order
			gShadow[ GROUP_VITALS - 1 ][ usID ].fValid = FALSE;
	}

	void GroupsHostGameLoads()
	{
		gAway.clear();
	}

	void GroupsStop()
	{
		gfShadowValid = FALSE;
		gAway.clear();
		guiStatsSince = 0;
	}
}
