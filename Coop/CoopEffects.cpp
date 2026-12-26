#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Item Types.h"
#include "Items.h"
#include "Overhead.h"
#include "worlddef.h"
#include "structure.h"
#include "Structure Internals.h"
#include "physics.h"
#include "Explosion Control.h"
#include "SmokeEffects.h"
#include "LightEffects.h"
#include "lighting.h"
#include "Tile Animation.h"
#include "Sound Control.h"
#include "soundman.h"
#include "Isometric Utils.h"
#include "renderworld.h"
#include "LOS.h"
#include "Map Information.h"

// Throws, explosions, smoke and gas, lights and structure damage of the host on the clients .
//
// Throws. The flight of a physics object is decided by CreatePhysicalObject's arguments and the world (no random roll
// on the way; the throw's rolls are made before, in CalculateLaunchItemParamsForThrow). The host sends them as THROW
// for each real object; the client makes a display copy with the same arguments (made as a test object, so it counts
// no attack busy, then marked real so that it collides and makes its sounds and splash as the engine's). Gated for a
// copy: the soldier hit and the catch (CheckForObjectHittingMerc, CheckForCatcher, CheckForCatchObject) and the
// delayed water explosion; at its end (PhysicsUpdateLife) a copy only stops its sound and plays the landing sound, no
// impact, item, noise or attack busy. The host sends THROW_END where its object ends, before the impact (then come
// its results: EXPLOSION, ITEM_ADD, ...); the client removes the copy if it still flies (decision 4: the copy snaps to
// the host's end; the host's item appears through ITEM_ADD).
//
// Explosions. GenerateExplosion is where every explosion starts (IgniteExplosion and the queue's bombs); the host
// sends its parameters as EXPLOSION and the client runs the same function with EXPLOSION_FLAG_DISPLAYONLY (the engine's
// own flag: the animation without its damage keyframe): animation, sound, light flash. Everything else of it is host
// logic and reaches the client as results (HIT, DEATH, MAP_CHANGE, ITEM_REMOVE, MAP_MARK, the groups below); on a
// client InternalIgniteExplosion, SpreadEffect, NewSmokeEffect, NewLightEffect and the decays are gated.
//
// State groups (scanned by the host every EFFECTS_INTERVAL, changes sent, a full list after a sync or a repair; the
// desync check compares a hash of each; values from the world on both sides):
//   SMOKE: per tile and level, the smoke flags (ubExtFlags & ANY_SMOKE_EFFECT) and the smoke tile animation's type and
//          dissipation (SMOKE_ANIM_TAG in its uiUserData). The client makes the animation with the engine's code
//          (CreateSmokeEffectAnimation).
//   LIGHTS: per tile, the radius of the light effects (flares, fire; not the soldiers' flashlights). The client keeps
//          its own entry in gLightEffectData with the engine's light sprite.
//   STRUCT_STATE: per base structure (tile, type, wall side, level, as the save's records), the hit points and decal
//          flags of the damaged ones. The engine records them only at a save (SaveBloodSmellAndRevealedStatesFromMapToTempFile);
//          a damaged wall is drawn with a damage decal (renderworld.cpp ShowDecal).

#define EFFECTS_INTERVAL	250		// ms

void PhysicsDeleteObject( REAL_OBJECT *pObject );		// physics.cpp

namespace coop
{
	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty() && gfWorldLoaded;
	}

	static void PutFloat( CoopWriter &msg, float f )	{ UINT32 u; memcpy( &u, &f, sizeof(u) ); msg.U32( u ); }
	static float GetFloat( CoopReader &msg )			{ UINT32 u = msg.U32(); float f; memcpy( &f, &u, sizeof(f) ); return f; }

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Throws

	static std::set<INT32>			gThrowSent;		// host: objects sent as THROW, no THROW_END yet
	static std::set<INT32>			gCopies;		// client: object slots that are display copies
	static std::map<INT32, INT32>	gCopyOf;		// client: host object -> copy slot
	static std::map<INT32, INT32>	gCopyEnded;		// client: host object -> the tile where its copy ended

	void PhysicsObjectCreated( REAL_OBJECT *pObject, float xPos, float yPos, float zPos, float xForce, float yForce, float zForce )
	{
		if ( pObject == NULL || !IsActive() )
			return;
		if ( IsClient() )
		{
			if ( ClientSkipsHostLogic() )
				Log( "client: physics object %d (item %u) made here, not a copy of the host's", pObject->iID, pObject->Obj.usItem );
			return;
		}
		if ( !HostSends() )
			return;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_THROW, uiSeq );
		msg.U32( (UINT32)pObject->iID );
		msg.U16( pObject->Obj.usItem );
		msg.U16( (UINT16)pObject->ubOwner );
		msg.U8( pObject->ubActionCode );
		msg.U32( pObject->uiActionData );
		PutFloat( msg, pObject->dLifeLength );
		PutFloat( msg, xPos );
		PutFloat( msg, yPos );
		PutFloat( msg, zPos );
		PutFloat( msg, xForce );
		PutFloat( msg, yForce );
		PutFloat( msg, zForce );
		SendToClients( msg );
		gThrowSent.insert( pObject->iID );
		Log( "host: seq %u THROW %d item %u by %d from %d (%.1f,%.1f,%.1f) force (%.2f,%.2f,%.2f) action %u", uiSeq, pObject->iID,
			pObject->Obj.usItem, (int)(UINT16)pObject->ubOwner, pObject->sGridNo, xPos, yPos, zPos, xForce, yForce, zForce, pObject->ubActionCode );
	}

	static void HostSendThrowEnd( REAL_OBJECT *pObject, const char *pHow )
	{
		if ( !gThrowSent.erase( pObject->iID ) || !HostSends() )
			return;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_THROW_END, uiSeq );
		msg.U32( (UINT32)pObject->iID );
		msg.U32( (UINT32)pObject->sGridNo );
		PutFloat( msg, pObject->Position.x );
		PutFloat( msg, pObject->Position.y );
		PutFloat( msg, pObject->Position.z );
		msg.U8( (UINT8)pObject->iOldCollisionCode );
		msg.U8( pObject->fInWater ? 1 : 0 );
		SendToClients( msg );
		Log( "host: seq %u THROW_END %d at %d (%.1f,%.1f,%.1f), %s%s", uiSeq, pObject->iID, pObject->sGridNo, pObject->Position.x,
			pObject->Position.y, pObject->Position.z, pHow, pObject->fInWater ? ", in water" : "" );
	}

	BOOLEAN PhysicsDisplayCopy( REAL_OBJECT *pObject )
	{
		return IsClient() && pObject != NULL && gCopies.count( pObject->iID ) != 0;
	}

	static INT32 HostObjectOf( INT32 iCopy )
	{
		for ( std::map<INT32, INT32>::iterator it = gCopyOf.begin(); it != gCopyOf.end(); ++it )
			if ( it->second == iCopy )
				return it->first;
		return -1;
	}

	BOOLEAN PhysicsObjectEnds( REAL_OBJECT *pObject )
	{
		if ( pObject == NULL || !IsActive() )
			return FALSE;
		if ( IsHost() )
		{
			HostSendThrowEnd( pObject, "ended" );
			return FALSE;
		}
		if ( !PhysicsDisplayCopy( pObject ) )
			return FALSE;
		// The display part of the engine's end (PhysicsUpdateLife): the flight sound stops, the landing sound.
		if ( pObject->iSoundID != NO_SAMPLE )
			SoundStop( pObject->iSoundID );
		if ( pObject->iOldCollisionCode == COLLISION_GROUND )
			PlayJA2Sample( THROW_IMPACT_2, RATE_11025, SoundVolume( MIDVOLUME, pObject->sGridNo ), 1, SoundDir( pObject->sGridNo ) );
		INT32 iHost = HostObjectOf( pObject->iID );
		if ( iHost >= 0 )
			gCopyEnded[ iHost ] = pObject->sGridNo;
		Log( "client: throw copy %d (host %d) ended at %d", pObject->iID, iHost, pObject->sGridNo );
		return TRUE;
	}

	void PhysicsObjectDeleted( REAL_OBJECT *pObject )
	{
		if ( pObject == NULL || !IsActive() )
			return;
		if ( IsHost() )
		{
			HostSendThrowEnd( pObject, "deleted" );		// left the world, or removed with the sector
			return;
		}
		if ( !gCopies.erase( pObject->iID ) )
			return;
		INT32 iHost = HostObjectOf( pObject->iID );
		if ( iHost >= 0 )
			gCopyOf.erase( iHost );
	}

	static void ClientApplyThrow( CoopReader &msg )
	{
		INT32	iHost = (INT32)msg.U32();
		UINT16	usItem = msg.U16();
		UINT16	usOwner = msg.U16();
		UINT8	ubAction = msg.U8();
		UINT32	uiActionData = msg.U32();
		float	f[7];
		for ( int i = 0; i < 7; i++ )
			f[i] = GetFloat( msg );

		if ( !msg.OK() || !gfWorldLoaded )
			return;
		if ( usItem == NOTHING || usItem >= MAXITEMS )
		{
			Log( "client: seq %u THROW %d: item %u unknown", msg.Seq(), iHost, usItem );
			return;
		}
		if ( gCopyOf.count( iHost ) )
		{
			Log( "client: seq %u THROW %d: the host's object had a copy already (%d), replaced", msg.Seq(), iHost, gCopyOf[ iHost ] );
			PhysicsDeleteObject( &ObjectSlots[ gCopyOf[ iHost ] ] );
		}
		OBJECTTYPE obj;
		CreateItem( usItem, 100, &obj );
		// Made as a test object (no attack busy), then marked real so that it flies, collides and sounds as the host's.
		INT32 iCopy = CreatePhysicalObject( &obj, f[0], f[1], f[2], f[3], f[4], f[5], f[6], NOBODY, ubAction, uiActionData, TRUE );
		if ( iCopy < 0 )
		{
			Log( "client: seq %u THROW %d: no free object slot here", msg.Seq(), iHost );
			return;
		}
		ObjectSlots[ iCopy ].fTestObject = 0;		// NO_TEST_OBJECT (physics.cpp)
		gCopies.insert( iCopy );
		gCopyOf[ iHost ] = iCopy;
		gCopyEnded.erase( iHost );
		Log( "client: seq %u THROW %d -> copy %d, item %u by %u from %d", msg.Seq(), iHost, iCopy, usItem, usOwner, ObjectSlots[ iCopy ].sGridNo );
	}

	static void ClientApplyThrowEnd( CoopReader &msg )
	{
		INT32	iHost = (INT32)msg.U32();
		INT32	sHostGrid = (INT32)msg.U32();
		float	x = GetFloat( msg ), y = GetFloat( msg ), z = GetFloat( msg );
		UINT8	ubCollision = msg.U8();
		UINT8	ubWater = msg.U8();

		if ( !msg.OK() )
			return;
		std::map<INT32, INT32>::iterator it = gCopyOf.find( iHost );
		if ( it != gCopyOf.end() )
		{
			INT32		iCopy = it->second;
			REAL_OBJECT	*pCopy = &ObjectSlots[ iCopy ];
			INT32		sHere = pCopy->sGridNo;
			if ( pCopy->iSoundID != NO_SAMPLE )
				SoundStop( pCopy->iSoundID );
			PhysicsDeleteObject( pCopy );		// the copy goes; the host's results come next (EXPLOSION, ITEM_ADD)
			Log( "client: seq %u THROW_END %d -> copy %d still flying at %d, host ended at %d (%d tiles apart; %.1f,%.1f,%.1f, collision %u%s)",
				msg.Seq(), iHost, iCopy, sHere, sHostGrid, (int)PythSpacesAway( sHere, sHostGrid ), x, y, z, ubCollision, ubWater ? ", water" : "" );
			return;
		}
		std::map<INT32, INT32>::iterator ended = gCopyEnded.find( iHost );
		if ( ended != gCopyEnded.end() )
		{
			Log( "client: seq %u THROW_END %d: the copy ended at %d, host at %d (%d tiles apart; collision %u%s)", msg.Seq(), iHost,
				ended->second, sHostGrid, (int)PythSpacesAway( ended->second, sHostGrid ), ubCollision, ubWater ? ", water" : "" );
			gCopyEnded.erase( ended );
			return;
		}
		Log( "client: seq %u THROW_END %d at %d: no copy here", msg.Seq(), iHost, sHostGrid );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Explosions

	void ExplosionGenerated( INT32 iExplosion )
	{
		if ( !HostSends() || iExplosion < 0 || iExplosion >= NUM_EXPLOSION_SLOTS )
			return;
		const EXPLOSION_PARAMS &p = gExplosionData[ iExplosion ].Params;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_EXPLOSION, uiSeq );
		msg.U32( p.uiFlags );
		msg.U16( (UINT16)p.ubOwner );
		msg.U8( (UINT8)p.ubTypeID );
		msg.U16( p.usItem );
		msg.U16( (UINT16)p.sX );
		msg.U16( (UINT16)p.sY );
		msg.U16( (UINT16)p.sZ );
		msg.U32( (UINT32)p.sGridNo );
		msg.U8( p.fLocate ? 1 : 0 );
		msg.U8( (UINT8)p.bLevel );
		SendToClients( msg );
		Log( "host: seq %u EXPLOSION %d item %u type %d at %d level %d (%d,%d,%d) by %d", uiSeq, iExplosion, p.usItem, p.ubTypeID,
			p.sGridNo, p.bLevel, p.sX, p.sY, p.sZ, (int)(UINT16)p.ubOwner );
	}

	static void ClientApplyExplosion( CoopReader &msg )
	{
		EXPLOSION_PARAMS p;
		memset( &p, 0, sizeof(p) );
		p.uiFlags = msg.U32();
		UINT16 usOwner = msg.U16();
		p.ubTypeID = (INT8)msg.U8();
		p.usItem = msg.U16();
		p.sX = (INT16)msg.U16();
		p.sY = (INT16)msg.U16();
		p.sZ = (INT16)msg.U16();
		p.sGridNo = (INT32)msg.U32();
		p.fLocate = msg.U8() ? TRUE : FALSE;
		p.bLevel = (INT8)msg.U8();

		if ( !msg.OK() || !gfWorldLoaded || TileIsOutOfBounds( p.sGridNo ) )
			return;
		p.uiFlags |= EXPLOSION_FLAG_DISPLAYONLY;		// the animation without its damage keyframe
		p.ubOwner = NOBODY;
		// The owner is not kept here, so whose camera it moves is decided before.
		if ( p.fLocate && usOwner < TOTAL_SOLDIERS && MercPtrs[ usOwner ]->bActive && ExplosionCamera( MercPtrs[ usOwner ], p.sGridNo ) )
			p.fLocate = FALSE;
		GenerateExplosion( &p );
		Log( "client: seq %u EXPLOSION item %u type %d at %d level %d (by %u), display only", msg.Seq(), p.usItem, p.ubTypeID, p.sGridNo,
			p.bLevel, usOwner );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// State groups

	typedef std::map<UINT64, UINT32> STATE_MAP;		// key -> value (0: none)

	static UINT8 SmokeLevelID( INT8 bLevel )
	{
		return bLevel == 0 ? ANI_STRUCT_LEVEL : ANI_ONROOF_LEVEL;
	}

	static UINT32 SmokeAnimTag( INT32 sGridNo, INT8 bLevel )
	{
		ANITILE *pAni = GetCachedAniTileOfType( sGridNo, SmokeLevelID( bLevel ), ANITILE_SMOKE_EFFECT );
		return pAni ? ( pAni->uiUserData & 0x1FF ) : 0;
	}

	// Smoke: key tile * 2 + level; value the smoke flags (low 16 bits) and the animation's tag (high).
	static void CurrentSmoke( STATE_MAP &m )
	{
		m.clear();
		if ( !gfWorldLoaded || gpWorldLevelData == NULL )
			return;
		for ( INT32 sGridNo = 0; sGridNo < WORLD_MAX; sGridNo++ )
			for ( INT8 bLevel = 0; bLevel < 2; bLevel++ )
			{
				UINT16 usFlags = gpWorldLevelData[ sGridNo ].ubExtFlags[ bLevel ] & ANY_SMOKE_EFFECT;
				if ( usFlags )
					m[ (UINT64)sGridNo * 2 + bLevel ] = usFlags | ( SmokeAnimTag( sGridNo, bLevel ) << 16 );
			}
	}

	static BOOLEAN ApplySmoke( UINT64 uiKey, UINT32 uiValue )
	{
		INT32	sGridNo = (INT32)( uiKey / 2 );
		INT8	bLevel = (INT8)( uiKey % 2 );
		if ( TileIsOutOfBounds( sGridNo ) )
			return FALSE;
		UINT16	usFlags = gpWorldLevelData[ sGridNo ].ubExtFlags[ bLevel ];
		UINT32	uiTag = SmokeAnimTag( sGridNo, bLevel );
		UINT32	uiNewTag = uiValue >> 16;
		if ( ( usFlags & ANY_SMOKE_EFFECT ) == ( uiValue & ANY_SMOKE_EFFECT ) && uiTag == uiNewTag )
			return FALSE;
		if ( uiTag != uiNewTag )
		{
			ANITILE *pAni;
			for ( int iGuard = 0; iGuard < 16 && ( pAni = GetCachedAniTileOfType( sGridNo, SmokeLevelID( bLevel ), ANITILE_SMOKE_EFFECT ) ) != NULL; iGuard++ )
				DeleteAniTile( pAni );
			if ( uiNewTag )
				CreateSmokeEffectAnimation( (INT8)( uiNewTag & 0x7F ), sGridNo, bLevel, ( uiNewTag & 0x80 ) != 0 );
		}
		gpWorldLevelData[ sGridNo ].ubExtFlags[ bLevel ] = (UINT16)( ( usFlags & ~ANY_SMOKE_EFFECT ) | ( uiValue & ANY_SMOKE_EFFECT ) );
		return TRUE;
	}

	static BOOLEAN IsWorldLight( const LIGHTEFFECT &light )
	{
		return light.fAllocated && !( light.flags & LIGHTEFFECT_FLASHLIGHT );
	}

	// Lights: key tile; value the largest radius there.
	static void CurrentLights( STATE_MAP &m )
	{
		m.clear();
		if ( !gfWorldLoaded )
			return;
		for ( UINT32 i = 0; i < guiNumLightEffects; i++ )
		{
			const LIGHTEFFECT &light = gLightEffectData[i];
			if ( !IsWorldLight( light ) || light.bRadius == 0 )
				continue;
			UINT32 &uiValue = m[ (UINT64)(UINT32)light.sGridNo ];
			if ( light.bRadius > uiValue )
				uiValue = light.bRadius;
		}
	}

	static BOOLEAN ApplyLight( UINT64 uiKey, UINT32 uiValue )
	{
		INT32				sGridNo = (INT32)uiKey;
		std::vector<UINT32>	here;
		for ( UINT32 i = 0; i < guiNumLightEffects; i++ )
			if ( IsWorldLight( gLightEffectData[i] ) && gLightEffectData[i].sGridNo == sGridNo )
				here.push_back( i );
		if ( here.size() == ( uiValue ? 1u : 0u ) && ( !uiValue || gLightEffectData[ here[0] ].bRadius == uiValue ) )
			return FALSE;
		size_t uiKeep = 0;
		if ( uiValue )
		{
			if ( here.empty() )
				NewLightEffectInternal( sGridNo, 0, (UINT8)uiValue );		// its light sprite at once
			else if ( gLightEffectData[ here[0] ].bRadius != uiValue )
			{
				gLightEffectData[ here[0] ].bRadius = (UINT8)uiValue;
				UpdateLightingSprite( &gLightEffectData[ here[0] ] );
			}
			uiKeep = 1;
		}
		for ( size_t k = uiKeep; k < here.size(); k++ )
		{
			LIGHTEFFECT &light = gLightEffectData[ here[k] ];
			light.fAllocated = FALSE;
			if ( light.iLight != -1 )
				LightSpriteDestroy( light.iLight );
			light.iLight = -1;
		}
		return TRUE;
	}

	// Structures: key tile << 24 | type << 16 | wall side << 8 | level (the save's record key); value 0x10000 | decal
	// flags << 8 | hit points, for a base structure that is damaged or has a decal.
	static UINT64 StructKey( STRUCTURE *p )
	{
		return ( (UINT64)(UINT32)p->sGridNo << 24 ) | ( (UINT64)StructureFlagToType( p->fFlags ) << 16 ) |
			( (UINT64)p->ubWallOrientation << 8 ) | ( p->sCubeOffset != 0 ? 1 : 0 );
	}

	static UINT8 StructFullHP( STRUCTURE *p )
	{
		return ( p->pDBStructureRef && p->pDBStructureRef->pDBStructure ) ? p->pDBStructureRef->pDBStructure->ubHitPoints : p->ubHitPoints;
	}

	static void CurrentStructs( STATE_MAP &m )
	{
		m.clear();
		if ( !gfWorldLoaded || gpWorldLevelData == NULL )
			return;
		for ( INT32 sGridNo = 0; sGridNo < WORLD_MAX; sGridNo++ )
		{
			if ( !( gpWorldLevelData[ sGridNo ].uiFlags & MAPELEMENT_STRUCTURE_DAMAGED ) )
				continue;
			for ( STRUCTURE *p = FindStructure( sGridNo, STRUCTURE_BASE_TILE ); p; p = FindNextStructure( p, STRUCTURE_BASE_TILE ) )
				if ( p->ubHitPoints < StructFullHP( p ) || p->ubDecalFlag )
					m[ StructKey( p ) ] = 0x10000 | ( (UINT32)p->ubDecalFlag << 8 ) | p->ubHitPoints;
		}
	}

	static BOOLEAN ApplyStruct( UINT64 uiKey, UINT32 uiValue )
	{
		INT32		sGridNo = (INT32)( uiKey >> 24 );
		STRUCTURE	*pBase = NULL;
		if ( TileIsOutOfBounds( sGridNo ) )
			return FALSE;
		for ( STRUCTURE *p = FindStructure( sGridNo, STRUCTURE_BASE_TILE ); p; p = FindNextStructure( p, STRUCTURE_BASE_TILE ) )
			if ( StructKey( p ) == uiKey )
			{
				pBase = p;
				break;
			}
		if ( pBase == NULL )
		{
			if ( uiValue )
				Log( "client: structure %d type %u side %u level %u: not here", sGridNo, (UINT32)( ( uiKey >> 16 ) & 0xFF ),
					(UINT32)( ( uiKey >> 8 ) & 0xFF ), (UINT32)( uiKey & 0xFF ) );
			return FALSE;
		}
		UINT8 ubHP = uiValue ? (UINT8)( uiValue & 0xFF ) : StructFullHP( pBase );
		UINT8 ubDecal = uiValue ? (UINT8)( ( uiValue >> 8 ) & 0xFF ) : 0;
		if ( pBase->ubHitPoints == ubHP && pBase->ubDecalFlag == ubDecal )
			return FALSE;
		pBase->ubHitPoints = ubHP;
		pBase->ubDecalFlag = ubDecal;
		if ( ubHP < StructFullHP( pBase ) || ubDecal )
			gpWorldLevelData[ sGridNo ].uiFlags |= MAPELEMENT_STRUCTURE_DAMAGED;
		return TRUE;
	}

	struct GROUP
	{
		UINT16		usType;
		const char	*pName;
		void		(*pCurrent)( STATE_MAP & );
		BOOLEAN		(*pApply)( UINT64, UINT32 );
		STATE_MAP	sent;			// host: what the clients have
		BOOLEAN		fFull;			// host: send everything as a full list
		BOOLEAN		fRepair;		// host: that full list is a repair (the client logs each change)
	};

	static GROUP gGroups[] =
	{
		{ COOP_MSG_SMOKE, "SMOKE", CurrentSmoke, ApplySmoke, STATE_MAP(), TRUE, FALSE },
		{ COOP_MSG_LIGHTS, "LIGHTS", CurrentLights, ApplyLight, STATE_MAP(), TRUE, FALSE },
		{ COOP_MSG_STRUCT_STATE, "STRUCT_STATE", CurrentStructs, ApplyStruct, STATE_MAP(), TRUE, FALSE },
	};
	static const UINT8	NUM_GROUPS = sizeof( gGroups ) / sizeof( gGroups[0] );
	static UINT32		guiLastScan = 0;

	static void HostScan( GROUP &g, const char *pWhy )
	{
		STATE_MAP current;
		g.pCurrent( current );
		BOOLEAN fFull = g.fFull;
		BOOLEAN fRepair = fFull && g.fRepair;
		std::vector< std::pair<UINT64, UINT32> > entries;
		for ( STATE_MAP::iterator it = current.begin(); it != current.end(); ++it )
		{
			STATE_MAP::iterator sent = g.sent.find( it->first );
			if ( fFull || sent == g.sent.end() || sent->second != it->second )
				entries.push_back( *it );
		}
		if ( !fFull )
			for ( STATE_MAP::iterator it = g.sent.begin(); it != g.sent.end(); ++it )
				if ( !current.count( it->first ) )
					entries.push_back( std::make_pair( it->first, (UINT32)0 ) );
		g.sent.swap( current );
		g.fFull = FALSE;
		g.fRepair = FALSE;
		if ( entries.empty() && !fFull )
			return;

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( g.usType, uiSeq );
		msg.U8( fRepair ? 2 : fFull ? 1 : 0 );		// 2: a full list for a repair
		msg.U32( (UINT32)entries.size() );
		for ( size_t k = 0; k < entries.size(); k++ )
		{
			msg.U64( entries[k].first );
			msg.U32( entries[k].second );
		}
		SendToClients( msg );
		Log( "host: seq %u %s %u entries%s, %u now%s%s%s", uiSeq, g.pName, (UINT32)entries.size(), fRepair ? ", full list, a repair" : fFull ? ", full list" : "",
			(UINT32)g.sent.size(), pWhy ? " (" : "", pWhy ? pWhy : "", pWhy ? ")" : "" );
	}

	static void HostScanAll( BOOLEAN fNow, const char *pWhy )
	{
		UINT32 uiNow = GetTickCount();
		if ( !HostSends() )
			return;
		if ( !fNow && uiNow - guiLastScan < EFFECTS_INTERVAL )
			return;
		guiLastScan = uiNow;
		for ( UINT8 i = 0; i < NUM_GROUPS; i++ )
			HostScan( gGroups[i], pWhy );
	}

	static void ClientApplyGroup( GROUP &g, CoopReader &msg )
	{
		UINT8	ubFull = msg.U8();
		UINT32	uiCount = msg.U32();
		if ( !msg.OK() || uiCount > 1000000 )
			return;
		if ( !gfWorldLoaded )
		{
			Log( "client: seq %u %s: no world here", msg.Seq(), g.pName );
			return;
		}
		STATE_MAP	listed;
		UINT32		uiChanged = 0;
		STATE_MAP	before;
		if ( ubFull == 2 )
			g.pCurrent( before );		// a repair says what it changes (a difference is a bug to find)
		for ( UINT32 n = 0; n < uiCount; n++ )
		{
			UINT64 uiKey = msg.U64();
			UINT32 uiValue = msg.U32();
			if ( !msg.OK() )
				break;
			listed[ uiKey ] = uiValue;
			if ( g.pApply( uiKey, uiValue ) )
			{
				uiChanged++;
				if ( ubFull == 2 )
					Log( "client: seq %u REPAIR %s key %llu: %08x here, %08x on the host", msg.Seq(), g.pName, uiKey,
						before.count( uiKey ) ? before[ uiKey ] : 0, uiValue );
			}
		}
		if ( ubFull )
		{
			// A full list: what the host has not goes.
			STATE_MAP here;
			g.pCurrent( here );
			for ( STATE_MAP::iterator it = here.begin(); it != here.end(); ++it )
				if ( !listed.count( it->first ) && g.pApply( it->first, 0 ) )
				{
					uiChanged++;
					if ( ubFull == 2 )
						Log( "client: seq %u REPAIR %s key %llu: %08x here, not on the host; removed", msg.Seq(), g.pName, it->first, it->second );
				}
		}
		if ( uiChanged )
		{
			if ( g.usType == COOP_MSG_SMOKE || g.usType == COOP_MSG_STRUCT_STATE )
				InvalidateWorldRedundency();
			SetRenderFlags( RENDER_FLAG_FULL );
		}
		STATE_MAP now;
		g.pCurrent( now );
		Log( "client: seq %u %s %u entries%s, %u changed, %u now", msg.Seq(), g.pName, uiCount, ubFull == 2 ? ", full list, a repair" : ubFull ? ", full list" : "", uiChanged,
			(UINT32)now.size() );
	}

	static UINT32 GroupHash( GROUP &g )
	{
		STATE_MAP m;
		g.pCurrent( m );
		UINT64 uiHash = 14695981039346656037ULL;
		for ( STATE_MAP::iterator it = m.begin(); it != m.end(); ++it )
		{
			for ( int b = 0; b < 8; b++ ) { uiHash ^= (UINT8)( it->first >> ( 8 * b ) ); uiHash *= 1099511628211ULL; }
			for ( int b = 0; b < 4; b++ ) { uiHash ^= (UINT8)( it->second >> ( 8 * b ) ); uiHash *= 1099511628211ULL; }
		}
		return (UINT32)( uiHash ^ ( uiHash >> 32 ) ) ^ (UINT32)m.size();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Both

	void EffectsUpdate()
	{
		if ( IsHost() )
			HostScanAll( FALSE, NULL );
	}

	void EffectsFlush()
	{
		if ( IsHost() )
			HostScanAll( TRUE, NULL );
	}

	// Host, right after a sync's save: the next scan sends every group as a full list (newer than the snapshot: the
	// client that loads it gets it after the load; a client's load makes no smoke tiles itself, SpreadEffect is gated).
	void EffectsSyncTaken()
	{
		if ( !IsHost() )
			return;
		for ( UINT8 i = 0; i < NUM_GROUPS; i++ )
			gGroups[i].fFull = TRUE;
	}

	void EffectsResend( UINT8 ubGroup, const char *pWhy )
	{
		if ( !IsHost() || ubGroup >= NUM_GROUPS )
			return;
		gGroups[ ubGroup ].fFull = TRUE;
		gGroups[ ubGroup ].fRepair = TRUE;
		Log( "host: %s sent again as a full list (%s)", gGroups[ ubGroup ].pName, pWhy );
	}

	// Client test aid ("/corrupt world smoke|light|struct <x> <y>"): change that group here only.
	BOOLEAN EffectsCorrupt( const std::string &sKind, INT32 sGridNo )
	{
		if ( !gfWorldLoaded || TileIsOutOfBounds( sGridNo ) )
			return FALSE;
		if ( sKind == "smoke" )
		{
			// The smoke flag alone (no animation): the hash sees it, nothing is drawn.
			UINT16 usFlags = gpWorldLevelData[ sGridNo ].ubExtFlags[0];
			gpWorldLevelData[ sGridNo ].ubExtFlags[0] = (UINT16)( usFlags ^ MAPELEMENT_EXT_SMOKE );
			Log( "client: /corrupt world smoke at %d: flags %04x -> %04x here", sGridNo, usFlags, gpWorldLevelData[ sGridNo ].ubExtFlags[0] );
			return TRUE;
		}
		if ( sKind == "light" )
		{
			BOOLEAN fChanged = ApplyLight( (UINT64)(UINT32)sGridNo, 2 );
			Log( "client: /corrupt world light at %d: a light of radius 2 here%s", sGridNo, fChanged ? "" : " (there was one)" );
			return fChanged;
		}
		if ( sKind == "struct" )
		{
			for ( STRUCTURE *p = FindStructure( sGridNo, STRUCTURE_BASE_TILE ); p; p = FindNextStructure( p, STRUCTURE_BASE_TILE ) )
			{
				// Half its hit points (the aid took 10, but an H9 wall has 7: LoadStructureData sets
				// "filled profile positions * 100 / 255", not the .jsd's value; tools/ub_map_structs.py prints the game's).
				if ( p->ubHitPoints < 2 )
					continue;
				UINT8 ubWas = p->ubHitPoints;
				p->ubHitPoints -= ubWas / 2;
				gpWorldLevelData[ sGridNo ].uiFlags |= MAPELEMENT_STRUCTURE_DAMAGED;
				Log( "client: /corrupt world struct at %d: structure type %u hit points %u -> %u here", sGridNo,
					(UINT32)StructureFlagToType( p->fFlags ), (UINT32)ubWas, (UINT32)p->ubHitPoints );
				return TRUE;
			}
			ShowStatus( "/corrupt world struct: no base structure with hit points at %d.", sGridNo );
			return FALSE;
		}
		return FALSE;
	}

	UINT32 EffectsHash( UINT8 ubGroup )
	{
		return ubGroup < NUM_GROUPS ? GroupHash( gGroups[ ubGroup ] ) : 0;
	}

	std::string EffectsText()
	{
		std::string sText;
		for ( UINT8 i = 0; i < NUM_GROUPS; i++ )
		{
			STATE_MAP m;
			gGroups[i].pCurrent( m );
			char zPart[96];
			_snprintf( zPart, sizeof(zPart), "%s%s %u hash %08x", i ? ", " : "", gGroups[i].pName, (UINT32)m.size(), GroupHash( gGroups[i] ) );
			zPart[ sizeof(zPart) - 1 ] = '\0';
			sText += zPart;
		}
		char zCopies[64];
		_snprintf( zCopies, sizeof(zCopies), ", throws in flight %u", IsHost() ? (UINT32)gThrowSent.size() : (UINT32)gCopies.size() );
		zCopies[ sizeof(zCopies) - 1 ] = '\0';
		return sText + zCopies;
	}

	void EffectsStop()
	{
		// Copies still flying would become real objects (impact, items) without co-op: remove them.
		std::vector<INT32> copies( gCopies.begin(), gCopies.end() );
		for ( size_t i = 0; i < copies.size(); i++ )
			if ( ObjectSlots[ copies[i] ].fAllocated )
				PhysicsDeleteObject( &ObjectSlots[ copies[i] ] );
		gThrowSent.clear();
		gCopies.clear();
		gCopyOf.clear();
		gCopyEnded.clear();
		for ( UINT8 i = 0; i < NUM_GROUPS; i++ )
		{
			gGroups[i].sent.clear();
			gGroups[i].fFull = TRUE;
			gGroups[i].fRepair = FALSE;
		}
		guiLastScan = 0;
	}

	BOOLEAN EffectsClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_THROW:		ClientApplyThrow( msg );			return TRUE;
			case COOP_MSG_THROW_END:	ClientApplyThrowEnd( msg );			return TRUE;
			case COOP_MSG_EXPLOSION:	ClientApplyExplosion( msg );		return TRUE;
			case COOP_MSG_SMOKE:		ClientApplyGroup( gGroups[0], msg );	return TRUE;
			case COOP_MSG_LIGHTS:		ClientApplyGroup( gGroups[1], msg );	return TRUE;
			case COOP_MSG_STRUCT_STATE:	ClientApplyGroup( gGroups[2], msg );	return TRUE;
			default:					return FALSE;
		}
	}
}
