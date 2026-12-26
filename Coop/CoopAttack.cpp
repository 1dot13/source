#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string>

#include "types.h"
#include <map>
#include <set>
#include <vector>

#include "Animation Control.h"
#include "Bullets.h"
#include "GameSettings.h"
#include "LOS.h"
#include "structure.h"
#include "Structure Internals.h"
#include "Timer Control.h"
#include "Weapons.h"
#include "Animation Data.h"
#include "Interface.h"
#include "Item Types.h"
#include "jascreens.h"
#include "random.h"
#include "renderworld.h"
#include "screenids.h"
#include "Smell.h"
#include "Soldier Profile.h"
#include "Sound Control.h"
#include "Isometric Utils.h"
#include "lighting.h"
#include "Map Information.h"
#include "Overhead.h"
#include "Overhead Types.h"
#include "Soldier Control.h"
#include "worlddef.h"
#include "PATHAI.H"
#include "soldier tile.h"
#include "Queen Command.h"
#include "Campaign Types.h"
#include "strategicmap.h"
UINT16 NumCapableEnemyInSector( );
void ObliterateSector( );		// Turn Based Input.cpp: the "kill all enemies" cheat		// Overhead.cpp (its declaration in Overhead.h is UB only)

extern BOOLEAN gfKillingGuysForLosingBattle;
void UIHandleMercAttack( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTargetSoldier, INT32 usMapPos );		// Handle UI.cpp
void GetSoldierScreenRect( SOLDIERTYPE *pSoldier, SGPRect *pRect );		// Soldier Find.cpp
void PlayWeaponSound( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObjHand, OBJECTTYPE *pObjAttHand, UINT16 usUBItem );	// Weapons.cpp

// Attack results on the clients.
//
// deaths. The host runs the whole death chain (HandleSoldierDeath: credit, quotes, militia, the corpse and
// its drops); a client's soldier only holds at the death codes (440, 497; CoopAnim.cpp). The host sends DEATH from the
// start of HandleSoldierDeath, before the corpse; the client does the display part of it (lights off, the panel and
// the dead flags of a player merc). Then come ITEM_ADD for the drops, SOLDIER_GONE and CORPSE (CoopItems.cpp). Life
// is the vitals group's, sent just before.
//
// the display part of a hit. HIT is sent from EVENT_SoldierGotHit where it plays its sounds (the damage is
// applied by then): the client plays the same sounds (the impact sound variant and the battle sound are cosmetic
// rolls) and shows the host's damage number. MAP_MARK: floor blood, InternalDropBlood with the host's arguments (every
// blood path ends there); a client drops no blood of its own. Its engine's own calls are gated where they start
// (HandleBloodForNewGridNo: a bleeding soldier's trail, which ExecuteOverhead runs before the tile gate); one that still
// arrives here is skipped and logged (a gap to close). Life and the hit animation come as STATE and ANIM.
//
// what a shot shows. BULLET: each real bullet once FireBullet set it up (start, step, speed); the client makes
// a copy in its own bullet table, so the engine draws it (tracer, trail), but moves it itself (ClientMoveBullet: the
// same steps and drop, no hit tests) and never counts attack busy (the host's value since R4); BULLET_END removes it
// where the host's ended. The host's bullet moves one tile per host frame (its ticks per tile are shorter than a
// frame), so its speed is the host's frame rate: BULLET_STEPS, sent once per host frame while bullets fly, carries each
// bullet's step count, and the copy steps up to it, never further (copies paced by the client's own frames
// ran up to 23 tiles ahead in the enemy's turn). SHOT_SOUND: PlayWeaponSound's inputs (hand, burst, autofire, weapon mode). WINDOW_HIT:
// WindowHit's arguments; MAP_MARK kind 2: blood on a wall. Structures are found by tile, type, wall side and level
// (as the engine's saved map changes; structure ids differ between the two games).
//
// Aid "/shoot <merc> <soldier id|enemy|nearest>": the click's attack (UIHandleMercAttack) at that soldier, from
// tactical's frame (the chat box is a screen of its own). On a client it runs the same path as a click, so the
// client's attack hook answers (UIAttack).
//
// Host aid "/kill <soldier> [<damage>|down]" ("/kill enemy": the first enemy alive here): the engine's own cheat (a
// 400-point hit, as the "kill all enemies" key in Turn Based Input.cpp), for one soldier, so a test gets a death on
// demand. A smaller damage gives a plain hit; "down" leaves OKLIFE - 2 life: below OKLIFE the soldier collapses, and a
// standing soldier at a roof edge falls off (CheckSoldierHitRoof); an enemy left below OKLIFE - 3 dies at once
// (SoldierTakeDamage, "allow enemies to die quicker": 5 life left killed it).

namespace coop
{
	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty() && gfWorldLoaded;
	}

	void SoldierDied( SOLDIERTYPE *pSoldier )
	{
		if ( !HostSends() || pSoldier == NULL || pSoldier->ubID >= TOTAL_SOLDIERS || !SoldiersClientsHave( pSoldier ) )
			return;
		ItemsFlush();
		GroupsFlush( "DEATH" );		// life 0 first

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_DEATH, uiSeq );

		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( gfKillingGuysForLosingBattle ? 1 : 0 );
		SendToClients( msg );
		Log( "host: seq %u DEATH soldier %u (team %d) at %d, anim %u", uiSeq, (UINT16)pSoldier->ubID, pSoldier->bTeam,
			pSoldier->sGridNo, pSoldier->usAnimState );
	}

	// The display part of HandleSoldierDeath (Soldier Ani.cpp), nothing that decides.
	static void ClientApplyDeath( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubLosingBattle = msg.U8();

		if ( !msg.OK() )
			return;
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
		{
			Log( "client: seq %u DEATH %u: not here", msg.Seq(), usID );
			return;
		}
		if ( pSoldier->iMuzFlash != -1 )
		{
			LightSpriteDestroy( pSoldier->iMuzFlash );
			pSoldier->iMuzFlash = -1;
		}
		if ( pSoldier->iLight != -1 )
			LightSpriteDestroy( pSoldier->iLight );
		pSoldier->flags.fGettingHit = FALSE;
		if ( pSoldier->bTeam == gbPlayerNum )
		{
			if ( IsMercPortraitVisible( pSoldier->ubID ) )
				fInterfacePanelDirty = DIRTYLEVEL2;
			pSoldier->flags.fUIdeadMerc = TRUE;
			if ( !ubLosingBattle )
				pSoldier->flags.uiStatusFlags |= SOLDIER_DEAD;
		}
		Log( "client: seq %u DEATH %u (team %d), life %d, anim %u", msg.Seq(), usID, pSoldier->bTeam, pSoldier->stats.bLife,
			pSoldier->usAnimState );
	}

	enum
	{
		HIT_BLADE = 0x01,			// knife impact sound, else a bullet's
		HIT_UNUSED_02 = 0x02,		// was the victim's getting-hit sound: BATTLE_SOUND sends every battle sound now
		HIT_CROW = 0x04,			// an exploding crow instead
		HIT_DAMAGE_SHOWN = 0x08,	// the damage number is shown
		HIT_HEAL = 0x10,			// a heal's number only (HealShown): no impact sound
	};

	void HitShown( SOLDIERTYPE *pSoldier, UINT16 usWeaponIndex )
	{
		if ( !HostSends() || pSoldier == NULL || pSoldier->ubID >= TOTAL_SOLDIERS || !SoldiersClientsHave( pSoldier ) )
			return;
		ItemsFlush();
		GroupsFlush( "HIT" );		// life after the hit first

		UINT8 ubFlags = 0;
		if ( Item[ usWeaponIndex ].usItemClass & IC_BLADE )
			ubFlags |= HIT_BLADE;
		if ( pSoldier->stats.bLife >= CONSCIOUSNESS )
		{
			if ( pSoldier->ubBodyType == CROW )
				ubFlags |= HIT_CROW;
		}
		if ( pSoldier->flags.fDisplayDamage )
			ubFlags |= HIT_DAMAGE_SHOWN;

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_HIT, uiSeq );

		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ubFlags );
		msg.U16( (UINT16)pSoldier->sDamage );
		SendToClients( msg );
		Log( "host: seq %u HIT soldier %u, life %d, damage shown %d, flags %u", uiSeq, (UINT16)pSoldier->ubID,
			pSoldier->stats.bLife, ( ubFlags & HIT_DAMAGE_SHOWN ) ? pSoldier->sDamage : 0, ubFlags );
	}

	// A heal's number over the soldier (surgery, an enemy medic: Soldier Control.cpp sets fDisplayDamage with sDamage below
	// zero; before, "+2" only on the host). The HIT message with HIT_HEAL: the number, no sound.
	void HealShown( SOLDIERTYPE *pSoldier )
	{
		if ( !HostSends() || pSoldier == NULL || pSoldier->ubID >= TOTAL_SOLDIERS || !SoldiersClientsHave( pSoldier ) ||
			!pSoldier->flags.fDisplayDamage )
			return;
		GroupsFlush( "HEAL" );		// life after the heal first
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_HIT, uiSeq );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( HIT_DAMAGE_SHOWN | HIT_HEAL );
		msg.U16( (UINT16)pSoldier->sDamage );
		SendToClients( msg );
		Log( "host: seq %u HIT soldier %u, life %d, heal shown %d", uiSeq, (UINT16)pSoldier->ubID, pSoldier->stats.bLife, -pSoldier->sDamage );
	}

	// The sounds and damage number of EVENT_SoldierGotHit (Soldier Control.cpp), nothing that decides.
	static void ClientApplyHit( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubFlags = msg.U8();
		INT16	sDamage = (INT16)msg.U16();

		if ( !msg.OK() )
			return;
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
		{
			Log( "client: seq %u HIT %u: not here", msg.Seq(), usID );
			return;
		}
		if ( ubFlags & HIT_HEAL )
			;
		else if ( ubFlags & HIT_BLADE )
			PlayJA2Sample( (UINT32)KNIFE_IMPACT, RATE_11025, SoundVolume( MIDVOLUME, pSoldier->sGridNo ), 1, SoundDir( pSoldier->sGridNo ) );
		else
			PlayJA2Sample( (UINT32)( BULLET_IMPACT_1 + Random( 3 ) ), RATE_11025, SoundVolume( MIDVOLUME, pSoldier->sGridNo ), 1,
				SoundDir( pSoldier->sGridNo ) );
		if ( ubFlags & HIT_CROW )
			PlayJA2Sample( CROW_EXPLODE_1, RATE_11025, SoundVolume( HIGHVOLUME, pSoldier->sGridNo ), 1, SoundDir( pSoldier->sGridNo ) );
		if ( ( ubFlags & HIT_DAMAGE_SHOWN ) && pSoldier->bInSector && pSoldier->bVisible != -1 )
		{
			pSoldier->sDamage = sDamage;
			SetDamageDisplayCounter( pSoldier );
		}
		Log( "client: seq %u HIT %u, life %d, damage shown %d, flags %u", msg.Seq(), usID, pSoldier->stats.bLife,
			( ubFlags & HIT_DAMAGE_SHOWN ) ? sDamage : 0, ubFlags );
	}

	static BOOLEAN	gfApplyingBlood = FALSE;
	static UINT32	guiLocalBlood = 0;		// client: blood the engine dropped here (skipped)

	BOOLEAN BloodDropped( INT32 sGridNo, INT8 bLevel, UINT8 ubType, UINT8 ubStrength, INT8 bVisible )
	{
		if ( IsClient() )
		{
			if ( gfApplyingBlood || !ClientSkipsHostLogic() )
				return FALSE;
			guiLocalBlood++;
			Log( "client: blood at %d dropped here, skipped (the host's comes as MAP_MARK; %u so far)", sGridNo, guiLocalBlood );
			return TRUE;
		}
		if ( !HostSends() )
			return FALSE;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_MAP_MARK, uiSeq );

		msg.U8( 1 );			// kind: floor blood
		msg.U32( (UINT32)sGridNo );
		msg.U8( (UINT8)bLevel );
		msg.U8( ubType );
		msg.U8( ubStrength );
		msg.U8( (UINT8)bVisible );
		SendToClients( msg );
		Log( "host: seq %u MAP_MARK blood at %d level %d, type %u, strength %u, visible %d", uiSeq, sGridNo, bLevel, ubType,
			ubStrength, bVisible );
		return FALSE;
	}

	static void ClientApplyWallBlood( CoopReader &msg );		// below
	static void ClientApplyBullet( CoopReader &msg );
	static void ClientApplyBulletEnd( CoopReader &msg );
	static void ClientApplyShotSound( CoopReader &msg );
	static void ClientApplyWindowHit( CoopReader &msg );
	static void ClientApplyBulletSteps( CoopReader &msg );

	static void ClientApplyMapMark( CoopReader &msg )
	{
		UINT8	ubKind = msg.U8();
		if ( ubKind == 2 )
		{
			ClientApplyWallBlood( msg );
			return;
		}
		INT32	sGridNo = (INT32)msg.U32();
		INT8	bLevel = (INT8)msg.U8();
		UINT8	ubType = msg.U8();
		UINT8	ubStrength = msg.U8();
		INT8	bVisible = (INT8)msg.U8();

		if ( !msg.OK() || ubKind != 1 || !gfWorldLoaded || TileIsOutOfBounds( sGridNo ) )
			return;
		gfApplyingBlood = TRUE;
		InternalDropBlood( sGridNo, bLevel, ubType, ubStrength, bVisible );
		gfApplyingBlood = FALSE;
		Log( "client: seq %u MAP_MARK blood at %d level %d, strength %u", msg.Seq(), sGridNo, bLevel, ubStrength );
	}

	BOOLEAN AttackClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_DEATH:	ClientApplyDeath( msg );	return TRUE;
			case COOP_MSG_HIT:		ClientApplyHit( msg );		return TRUE;
			case COOP_MSG_MAP_MARK:	ClientApplyMapMark( msg );	return TRUE;
			case COOP_MSG_BULLET:		ClientApplyBullet( msg );		return TRUE;
			case COOP_MSG_BULLET_END:	ClientApplyBulletEnd( msg );	return TRUE;
			case COOP_MSG_BULLET_STEPS:	ClientApplyBulletSteps( msg );	return TRUE;
			case COOP_MSG_SHOT_SOUND:	ClientApplyShotSound( msg );	return TRUE;
			case COOP_MSG_WINDOW_HIT:	ClientApplyWindowHit( msg );	return TRUE;
			default:				return FALSE;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// bullets, shot sound, windows, wall blood

	static std::set<INT32>			gSentBullets;		// host: bullets the clients know
	static std::map<INT32, INT32>	gCopyOf;			// client: host bullet -> its copy here
	static std::set<INT32>			gCopies;			// client: copies in the bullet table
	static std::map<INT32, INT32>	gStepsSent;			// host: bullet -> step count last sent
	static std::map<INT32, INT32>	gCopyTarget;		// client: copy -> the host's step count to reach

	static void PutFixed( CoopWriter &msg, FIXEDPT q )	{ msg.U64( (UINT64)q ); }
	static FIXEDPT GetFixed( CoopReader &msg )			{ return (FIXEDPT)msg.U64(); }

	void BulletFired( INT32 iBullet )
	{
		if ( !HostSends() )
			return;
		BULLET *pBullet = GetBulletPtr( iBullet );
		if ( pBullet == NULL || !pBullet->fReal )
			return;
		BOOLEAN		fFirer = pBullet->ubFirerID != NOBODY;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_BULLET, uiSeq );

		msg.U32( (UINT32)iBullet );
		msg.U8( fFirer ? 1 : 0 );
		msg.U16( fFirer ? (UINT16)pBullet->ubFirerID : 0 );
		msg.U32( fFirer ? pBullet->pFirer->uiUniqueSoldierIdValue : 0 );
		msg.U16( pBullet->usFlags );
		msg.U16( pBullet->fromItem );
		PutFixed( msg, pBullet->qCurrX );
		PutFixed( msg, pBullet->qCurrY );
		PutFixed( msg, pBullet->qCurrZ );
		PutFixed( msg, pBullet->qIncrX );
		PutFixed( msg, pBullet->qIncrY );
		PutFixed( msg, pBullet->qIncrZ );
		msg.U32( (UINT32)pBullet->iRange );
		msg.U16( pBullet->usClockTicksPerUpdate );
		msg.U8( pBullet->ubTilesPerUpdate );
		msg.U8( pBullet->fTracer ? 1 : 0 );
		msg.U8( pBullet->fFragment ? 1 : 0 );
		SendToClients( msg );
		gSentBullets.insert( iBullet );
		gStepsSent[ iBullet ] = pBullet->iLoop;
		Log( "host: seq %u BULLET %d from %d at %d, %u ticks per tile", uiSeq, iBullet, fFirer ? (int)(UINT16)pBullet->ubFirerID : -1,
			pBullet->sGridNo, pBullet->usClockTicksPerUpdate );
	}

	void BulletRemoved( INT32 iBullet )
	{
		if ( !IsHost() || !gSentBullets.erase( iBullet ) )
			return;
		gStepsSent.erase( iBullet );
		if ( !HostSends() )
			return;
		BULLET		*pBullet = GetBulletPtr( iBullet );
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_BULLET_END, uiSeq );

		msg.U32( (UINT32)iBullet );
		msg.U32( (UINT32)pBullet->sGridNo );
		SendToClients( msg );
		Log( "host: seq %u BULLET_END %d at %d after %d steps", uiSeq, iBullet, pBullet->sGridNo, pBullet->iLoop );
	}

	BOOLEAN BulletIsDisplayOnly( INT32 iBullet )
	{
		return IsClient() && gCopies.count( iBullet ) != 0;
	}

	// Client: remove a copy (the engine deletes it at its next update).
	static void RemoveCopy( INT32 iCopy )
	{
		RemoveBullet( iCopy );
		gCopies.erase( iCopy );
		gCopyTarget.erase( iCopy );
		for ( std::map<INT32, INT32>::iterator it = gCopyOf.begin(); it != gCopyOf.end(); ++it )
		{
			if ( it->second == iCopy )
			{
				gCopyOf.erase( it );
				break;
			}
		}
	}

	// Host, once per frame: the step counts of the bullets in flight that moved.
	static void HostSendBulletSteps()
	{
		if ( gSentBullets.empty() || !HostSends() )
			return;
		std::vector< std::pair<INT32, INT32> > steps;
		for ( std::set<INT32>::iterator it = gSentBullets.begin(); it != gSentBullets.end(); ++it )
		{
			BULLET *pBullet = GetBulletPtr( *it );
			if ( pBullet != NULL && pBullet->fAllocated && pBullet->iLoop != gStepsSent[ *it ] )
			{
				steps.push_back( std::make_pair( *it, pBullet->iLoop ) );
				gStepsSent[ *it ] = pBullet->iLoop;
			}
		}
		if ( steps.empty() )
			return;
		CoopWriter msg( COOP_MSG_BULLET_STEPS, NextSeq() );
		msg.U8( (UINT8)min( steps.size(), (size_t)255 ) );
		for ( size_t i = 0; i < steps.size() && i < 255; i++ )
		{
			msg.U32( (UINT32)steps[i].first );
			msg.U32( (UINT32)steps[i].second );
		}
		SendToClients( msg );
	}

	static void ClientApplyBulletSteps( CoopReader &msg )
	{
		UINT8 ubCount = msg.U8();
		for ( UINT32 i = 0; i < ubCount; i++ )
		{
			INT32 iHost = (INT32)msg.U32();
			INT32 iSteps = (INT32)msg.U32();
			if ( !msg.OK() )
				return;
			std::map<INT32, INT32>::iterator it = gCopyOf.find( iHost );
			if ( it != gCopyOf.end() )
				gCopyTarget[ it->second ] = iSteps;
		}
	}

	// MoveBullet's flight without its hit tests: steps of qIncr, the same drop at each new tile (LOS.cpp, end of
	// MoveBullet), up to the host's step count.
	BOOLEAN ClientMoveBullet( INT32 iBullet )
	{
		if ( !BulletIsDisplayOnly( iBullet ) )
			return FALSE;
		BULLET	*pBullet = GetBulletPtr( iBullet );
		INT32	iTarget = gCopyTarget.count( iBullet ) ? gCopyTarget[ iBullet ] : pBullet->iLoop;

		for ( int iGuard = 0; pBullet->iLoop < iTarget && iGuard < 4000; iGuard++ )
		{
			INT32 iOldX = pBullet->iCurrTileX, iOldY = pBullet->iCurrTileY;
			pBullet->qCurrX += pBullet->qIncrX;
			pBullet->qCurrY += pBullet->qIncrY;
			pBullet->qCurrZ += pBullet->qIncrZ;
			pBullet->iLoop++;
			pBullet->iCurrTileX = FIXEDPT_TO_INT32( pBullet->qCurrX ) / CELL_X_SIZE;
			pBullet->iCurrTileY = FIXEDPT_TO_INT32( pBullet->qCurrY ) / CELL_Y_SIZE;
			if ( pBullet->iCurrTileX == iOldX && pBullet->iCurrTileY == iOldY )
				continue;
			pBullet->bLOSIndexX = FIXEDPT_TO_LOS_INDEX( pBullet->qCurrX );
			pBullet->bLOSIndexY = FIXEDPT_TO_LOS_INDEX( pBullet->qCurrY );
			pBullet->iCurrCubesZ = CONVERT_HEIGHTUNITS_TO_INDEX( FIXEDPT_TO_INT32( pBullet->qCurrZ ) );
			INT32 sGridNo = MAPROWCOLTOPOS( pBullet->iCurrTileY, pBullet->iCurrTileX );
			if ( TileIsOutOfBounds( sGridNo ) || !GridNoOnVisibleWorldTile( sGridNo ) )		// else the host's BULLET_END ends it
			{
				Log( "client: bullet copy %d left the world at step %d before the host's end", iBullet, pBullet->iLoop );
				RemoveCopy( iBullet );
				return TRUE;
			}
			pBullet->sGridNo = sGridNo;
			if ( UsingNewCTHSystem() && !pBullet->fFragment && pBullet->pFirer != NULL )
			{
				FLOAT dDistanceMoved = PythSpacesAway( pBullet->pFirer->sGridNo, pBullet->sGridNo ) * 10.0f;
				if ( dDistanceMoved > (FLOAT)pBullet->iRange * gGameCTHConstants.RANGE_COEFFICIENT )
					pBullet->qIncrZ -= INT32_TO_FIXEDPT( 100 ) / ( pBullet->iRange * gGameCTHConstants.GRAVITY_COEFFICIENT );
			}
			else if ( !UsingNewCTHSystem() && pBullet->iLoop > pBullet->iRange * 2 )
				pBullet->qIncrZ -= INT32_TO_FIXEDPT( 100 ) / ( pBullet->iRange * 2 );
		}
		return TRUE;
	}

	static void ClientApplyBullet( CoopReader &msg )
	{
		INT32	iHost = (INT32)msg.U32();
		UINT8	ubFirer = msg.U8();
		UINT16	usFirer = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT16	usFlags = msg.U16();
		UINT16	usItem = msg.U16();
		FIXEDPT	q[6];
		for ( int i = 0; i < 6; i++ )
			q[i] = GetFixed( msg );
		INT32	iRange = (INT32)msg.U32();
		UINT16	usTicks = msg.U16();
		UINT8	ubTiles = msg.U8();
		UINT8	ubTracer = msg.U8();
		UINT8	ubFragment = msg.U8();

		if ( !msg.OK() || !gfWorldLoaded )
			return;
		SOLDIERTYPE *pFirer = ubFirer ? WorldSoldier( usFirer, uiUnique ) : NULL;
		if ( ubFirer && pFirer == NULL )
		{
			Log( "client: seq %u BULLET %d: firer %u not here", msg.Seq(), iHost, usFirer );
			return;
		}
		// Made as a fake (counts no attack busy), then marked real so that UpdateBullets moves and draws it.
		INT32 iCopy = CreateBullet( pFirer ? pFirer->ubID : NOBODY, TRUE, usFlags, usItem );
		if ( iCopy < 0 )
		{
			Log( "client: seq %u BULLET %d: no free bullet here", msg.Seq(), iHost );
			return;
		}
		BULLET *pBullet = GetBulletPtr( iCopy );
		pBullet->fReal = TRUE;
		pBullet->qCurrX = q[0];  pBullet->qCurrY = q[1];  pBullet->qCurrZ = q[2];
		pBullet->qIncrX = q[3];  pBullet->qIncrY = q[4];  pBullet->qIncrZ = q[5];
		pBullet->iRange = iRange > 0 ? iRange : 1;
		pBullet->usClockTicksPerUpdate = usTicks;
		pBullet->ubTilesPerUpdate = ubTiles ? ubTiles : 1;
		pBullet->fTracer = ubTracer ? TRUE : FALSE;
		pBullet->fFragment = ubFragment ? TRUE : FALSE;
		pBullet->pFirer = pFirer;
		pBullet->ubTargetID = NOBODY;
		pBullet->iCurrTileX = FIXEDPT_TO_INT32( pBullet->qCurrX ) / CELL_X_SIZE;
		pBullet->iCurrTileY = FIXEDPT_TO_INT32( pBullet->qCurrY ) / CELL_Y_SIZE;
		pBullet->bLOSIndexX = CONVERT_WITHINTILE_TO_INDEX( FIXEDPT_TO_INT32( pBullet->qCurrX ) % CELL_X_SIZE );
		pBullet->bLOSIndexY = CONVERT_WITHINTILE_TO_INDEX( FIXEDPT_TO_INT32( pBullet->qCurrY ) % CELL_Y_SIZE );
		pBullet->iCurrCubesZ = CONVERT_HEIGHTUNITS_TO_INDEX( FIXEDPT_TO_INT32( pBullet->qCurrZ ) );
		pBullet->iLoop = 1;
		pBullet->sGridNo = MAPROWCOLTOPOS( pBullet->iCurrTileY, pBullet->iCurrTileX );
		pBullet->uiLastUpdate = 0;
		gCopies.insert( iCopy );
		if ( gCopyOf.count( iHost ) )
			Log( "client: seq %u BULLET %d: the host's bullet had a copy already (%d)", msg.Seq(), iHost, gCopyOf[ iHost ] );
		gCopyOf[ iHost ] = iCopy;
		gCopyTarget[ iCopy ] = pBullet->iLoop;		// steps come with BULLET_STEPS
		HandleBulletSpecialFlags( iCopy );		// display only (knife and spit tiles)
		Log( "client: seq %u BULLET %d -> %d at %d", msg.Seq(), iHost, iCopy, pBullet->sGridNo );
	}

	static void ClientApplyBulletEnd( CoopReader &msg )
	{
		INT32 iHost = (INT32)msg.U32();
		INT32 sHostGrid = (INT32)msg.U32();

		if ( !msg.OK() )
			return;
		std::map<INT32, INT32>::iterator it = gCopyOf.find( iHost );
		if ( it == gCopyOf.end() )
		{
			Log( "client: seq %u BULLET_END %d: no copy here (ended already?)", msg.Seq(), iHost );
			return;
		}
		INT32 iCopy = it->second;
		INT32 sHere = GetBulletPtr( iCopy )->sGridNo;
		RemoveCopy( iCopy );
		Log( "client: seq %u BULLET_END %d -> %d at %d, host %d (%d tiles apart)", msg.Seq(), iHost, iCopy, sHere, sHostGrid,
			(int)PythSpacesAway( sHere, sHostGrid ) );
	}

	void WeaponSound( SOLDIERTYPE *pSoldier, UINT16 usUBItem )
	{
		if ( !HostSends() || pSoldier == NULL || pSoldier->ubID >= TOTAL_SOLDIERS || !SoldiersClientsHave( pSoldier ) )
			return;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_SHOT_SOUND, uiSeq );

		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( pSoldier->ubAttackingHand );
		msg.U8( (UINT8)pSoldier->bDoBurst );
		msg.U8( pSoldier->bDoAutofire );
		msg.U8( (UINT8)pSoldier->bWeaponMode );
		msg.U16( usUBItem );
		SendToClients( msg );
		Log( "host: seq %u SHOT_SOUND soldier %u, item %u, burst %d", uiSeq, (UINT16)pSoldier->ubID, usUBItem, pSoldier->bDoBurst );
	}

	static void ClientApplyShotSound( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubHand = msg.U8();
		INT8	bBurst = (INT8)msg.U8();
		UINT8	ubAuto = msg.U8();
		INT8	bMode = (INT8)msg.U8();
		UINT16	usUBItem = msg.U16();

		if ( !msg.OK() )
			return;
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL || ubHand >= NUM_INV_SLOTS )
		{
			Log( "client: seq %u SHOT_SOUND %u: not here", msg.Seq(), usID );
			return;
		}
		// The host's values for the call only (none of them is replicated); the client's own come back after it.
		UINT8	ubOldHand = pSoldier->ubAttackingHand;
		INT8	bOldBurst = pSoldier->bDoBurst;
		UINT8	ubOldAuto = pSoldier->bDoAutofire;
		INT8	bOldMode = pSoldier->bWeaponMode;
		pSoldier->ubAttackingHand = ubHand;
		pSoldier->bDoBurst = bBurst;
		pSoldier->bDoAutofire = ubAuto;
		pSoldier->bWeaponMode = bMode;
		PlayWeaponSound( pSoldier, pSoldier->GetUsedWeapon( &pSoldier->inv[ HANDPOS ] ), pSoldier->GetUsedWeapon( &pSoldier->inv[ ubHand ] ),
			usUBItem );
		pSoldier->ubAttackingHand = ubOldHand;
		pSoldier->bDoBurst = bOldBurst;
		pSoldier->bDoAutofire = ubOldAuto;
		pSoldier->bWeaponMode = bOldMode;
		Log( "client: seq %u SHOT_SOUND %u, item %u, burst %d", msg.Seq(), usID, usUBItem, bBurst );
	}

	// A structure as both games can find it: tile, type, wall side, level (FindStructureBySavedInfo).
	static void PutStructure( CoopWriter &msg, STRUCTURE *pStructure )
	{
		msg.U32( (UINT32)pStructure->sGridNo );
		msg.U8( StructureFlagToType( pStructure->fFlags ) );
		msg.U8( pStructure->ubWallOrientation );
		msg.U8( pStructure->sCubeOffset > 0 ? 1 : 0 );
	}

	static STRUCTURE *GetStructure( CoopReader &msg, INT32 &sGridNo )
	{
		sGridNo = (INT32)msg.U32();
		UINT8 ubType = msg.U8();
		UINT8 ubSide = msg.U8();
		INT8 bLevel = (INT8)msg.U8();
		if ( !msg.OK() || !gfWorldLoaded || TileIsOutOfBounds( sGridNo ) )
			return NULL;
		return FindStructureBySavedInfo( sGridNo, ubType, ubSide, bLevel );
	}

	static BOOLEAN gfApplyingWindow = FALSE;

	BOOLEAN WindowHitHook( INT32 sGridNo, UINT16 usStructureID, BOOLEAN fBlowWindowSouth, BOOLEAN fLargeForce )
	{
		if ( IsClient() )
		{
			if ( gfApplyingWindow || !ClientSkipsHostLogic() )
				return FALSE;
			Log( "client: window hit at %d here, skipped (the host's comes as WINDOW_HIT)", sGridNo );
			return TRUE;
		}
		if ( !HostSends() )
			return FALSE;
		STRUCTURE *pWindow = FindStructureByID( sGridNo, usStructureID );
		if ( pWindow == NULL )
			return FALSE;		// the engine returns at once too
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_WINDOW_HIT, uiSeq );

		msg.U32( (UINT32)sGridNo );
		PutStructure( msg, pWindow );
		msg.U8( fBlowWindowSouth ? 1 : 0 );
		msg.U8( fLargeForce ? 1 : 0 );
		SendToClients( msg );
		Log( "host: seq %u WINDOW_HIT at %d (structure at %d)", uiSeq, sGridNo, pWindow->sGridNo );
		return FALSE;
	}

	static void ClientApplyWindowHit( CoopReader &msg )
	{
		INT32		sGridNo = (INT32)msg.U32();
		INT32		sStructGrid;
		STRUCTURE	*pWindow = GetStructure( msg, sStructGrid );
		UINT8		ubSouth = msg.U8();
		UINT8		ubLarge = msg.U8();

		if ( !msg.OK() )
			return;
		if ( pWindow == NULL )
		{
			Log( "client: seq %u WINDOW_HIT at %d: no such window here", msg.Seq(), sGridNo );
			return;
		}
		gfApplyingWindow = TRUE;
		WindowHit( sGridNo, pWindow->usStructureID, ubSouth, ubLarge );
		gfApplyingWindow = FALSE;
		Log( "client: seq %u WINDOW_HIT at %d", msg.Seq(), sGridNo );
	}

	void WallBlood( STRUCTURE *pStructure )
	{
		if ( !HostSends() || pStructure == NULL )
			return;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_MAP_MARK, uiSeq );

		msg.U8( 2 );			// kind: blood on a wall
		PutStructure( msg, pStructure );
		SendToClients( msg );
		Log( "host: seq %u MAP_MARK wall blood at %d (orientation %u, height %d, base %d)", uiSeq, pStructure->sGridNo,
			pStructure->ubWallOrientation, StructureHeight( pStructure ), ( pStructure->fFlags & STRUCTURE_BASE_TILE ) ? 1 : 0 );
	}

	static void ClientApplyWallBlood( CoopReader &msg )
	{
		INT32		sGridNo;
		STRUCTURE	*pWall = GetStructure( msg, sGridNo );

		if ( !msg.OK() )
			return;
		if ( pWall == NULL )
		{
			Log( "client: seq %u MAP_MARK wall blood at %d: no such wall here", msg.Seq(), sGridNo );
			return;
		}
		pWall->ubDecalFlag |= STRUCTURE_DECALFLAG_BLOOD;
		gpWorldLevelData[ pWall->sGridNo ].uiFlags |= MAPELEMENT_STRUCTURE_DAMAGED;
		SetRenderFlags( RENDER_FLAG_FULL );
		Log( "client: seq %u MAP_MARK wall blood at %d", msg.Seq(), sGridNo );
	}

	// "/shoot": run from tactical's frame.
	static INT32 giShooter = -1, giShootTarget = -1;
	static INT8 gbShootMode = -1;		// "/shoot ... burst|auto|single": the weapon mode set first; -1: as it is

	void AttackUpdate()
	{
		if ( IsHost() )
			HostSendBulletSteps();
		if ( giShooter < 0 || ( guiCurrentScreen != GAME_SCREEN && !( guiCurrentScreen == MAP_SCREEN && StrategicHostBackground() ) ) )
			return;
		SOLDIERTYPE *pShooter = MercPtrs[ giShooter ];
		SOLDIERTYPE *pTarget = MercPtrs[ giShootTarget ];
		giShooter = giShootTarget = -1;
		if ( !gfWorldLoaded || !pShooter->bActive || !pShooter->bInSector || !pTarget->bActive || !pTarget->bInSector )
		{
			ShowStatus( "/shoot: shooter or target is gone." );
			return;
		}
		if ( gbShootMode >= 0 )
		{
			// As ChangeWeaponMode's end (Weapons.cpp ~10608): the burst flags a UI mode change sets (run anim-fix1: the
			// mode alone fired a single shot).
			pShooter->bWeaponMode = gbShootMode;
			pShooter->bDoBurst = gbShootMode == WM_NORMAL ? 0 : 1;
			pShooter->bDoAutofire = gbShootMode == WM_AUTOFIRE ? 1 : 0;
		}
		gbShootMode = -1;
		Log( "%s: /shoot %u at %u (at %d), ap %d, item %u, mode %d", IsHost() ? "host" : "client", (UINT16)pShooter->ubID, (UINT16)pTarget->ubID, pTarget->sGridNo,
			pShooter->bActionPoints, pShooter->inv[ HANDPOS ].usItem, pShooter->bWeaponMode );
		UIHandleMercAttack( pShooter, pTarget, pTarget->sGridNo );
	}

	static int FirstEnemyAlive()
	{
		for ( SoldierID id = gTacticalStatus.Team[ ENEMY_TEAM ].bFirstID; id <= gTacticalStatus.Team[ ENEMY_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pEnemy = id;
			if ( pEnemy->bActive && pEnemy->bInSector && pEnemy->stats.bLife > 0 )
				return (int)pEnemy->ubID;
		}
		return -1;
	}

	static int NearestEnemyAlive( SOLDIERTYPE *pFrom )
	{
		int iBest = -1, iBestDist = 0;
		for ( SoldierID id = gTacticalStatus.Team[ ENEMY_TEAM ].bFirstID; id <= gTacticalStatus.Team[ ENEMY_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pEnemy = id;
			if ( !pEnemy->bActive || !pEnemy->bInSector || pEnemy->stats.bLife <= 0 )
				continue;
			int iDist = PythSpacesAway( pFrom->sGridNo, pEnemy->sGridNo );
			if ( iBest < 0 || iDist < iBestDist )
			{
				iBest = (int)pEnemy->ubID;
				iBestDist = iDist;
			}
		}
		return iBest;
	}

	// Test aids "/windowhit", "/wallblood": the structure nearest the first merc. pFound: an intact window (the engine's
	// own check, script code 430), or a full-height wall without blood (BulletHitMerc's).
	static STRUCTURE *NearestStructure( BOOLEAN fWindow )
	{
		SOLDIERTYPE *pMerc = MercPtrs[ gTacticalStatus.Team[ OUR_TEAM ].bFirstID ];
		INT32		sFrom = ( pMerc != NULL && pMerc->bActive && pMerc->bInSector ) ? pMerc->sGridNo : WORLD_MAX / 2;
		STRUCTURE	*pBest = NULL;
		INT32		iBest = 0;

		for ( INT32 sGridNo = 0; sGridNo < WORLD_MAX; sGridNo++ )
		{
			for ( STRUCTURE *p = gpWorldLevelData[ sGridNo ].pStructureHead; p != NULL; p = p->pNext )
			{
				BOOLEAN fFits = fWindow ? ( ( p->fFlags & STRUCTURE_WALLNWINDOW ) && !( p->fFlags & STRUCTURE_OPEN ) )
					: ( ( p->fFlags & STRUCTURE_WALL ) && StructureHeight( p ) == 4 && !( p->ubDecalFlag & STRUCTURE_DECALFLAG_BLOOD ) );
				if ( !fFits || !( p->fFlags & STRUCTURE_BASE_TILE ) )
					continue;
				INT32 iDist = PythSpacesAway( sFrom, p->sGridNo );
				if ( pBest == NULL || iDist < iBest )
				{
					pBest = p;
					iBest = iDist;
				}
			}
		}
		return pBest;
	}

	// fFind: only name the tile (a test centers the views there first, to see it happen).
	static void ChatStructureAid( BOOLEAN fWindow, BOOLEAN fFind )
	{
		STRUCTURE *p = gfWorldLoaded ? NearestStructure( fWindow ) : NULL;
		if ( p == NULL )
		{
			ShowStatus( "%s: none in this sector.", fWindow ? "/windowhit" : "/wallblood" );
			return;
		}
		INT32 sGridNo = p->sGridNo;
		if ( fFind )
		{
			Log( "host: %s found at %d,%d (tile %d, orientation %u)", fWindow ? "/windowhit" : "/wallblood", sGridNo % WORLD_COLS,
				sGridNo / WORLD_COLS, sGridNo, p->ubWallOrientation );
			ShowStatus( "%s: at %d,%d.", fWindow ? "/windowhit" : "/wallblood", sGridNo % WORLD_COLS, sGridNo / WORLD_COLS );
			return;
		}
		Log( "host: %s at %d,%d (tile %d)", fWindow ? "/windowhit" : "/wallblood", sGridNo % WORLD_COLS, sGridNo / WORLD_COLS, sGridNo );
		if ( fWindow )
			WindowHit( sGridNo, p->usStructureID, FALSE, TRUE );		// as BulletHitWindow does
		else
		{
			// BulletHitMerc's three lines (LOS.cpp)
			p->ubDecalFlag |= STRUCTURE_DECALFLAG_BLOOD;
			WallBlood( p );
			gpWorldLevelData[ sGridNo ].uiFlags |= MAPELEMENT_STRUCTURE_DAMAGED;
			SetRenderFlags( RENDER_FLAG_FULL );
		}
		ShowStatus( "%s at %d,%d.", fWindow ? "/windowhit" : "/wallblood", sGridNo % WORLD_COLS, sGridNo / WORLD_COLS );
	}

	static SOLDIERTYPE *MercByName( const char *zMerc )
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && pSoldier->bInSector && pSoldier->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), zMerc ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	// Host aid "/wallshot find": a spot for the engine's own wall blood (Tactical/LOS.cpp, after a bullet hits a soldier):
	// the target's tile T, the next tile in the bullet's direction blocked by a full wall of the orientation the engine
	// takes for it (NORTH: *_TOP_LEFT, WEST: *_TOP_RIGHT; bullets away from the camera, so the face is in view), and a
	// shooter's tile 4 tiles back with nothing blocking in between. Outside a building first (no roof hides it), then
	// nearest the first merc. A test teleports the shooter there, places an enemy on T and shoots it.
	static BOOLEAN WallShotSpot( INT32 &sTarget, INT32 &sShooter, INT32 &sWall, UINT8 &ubDir, UINT8 &ubOrientation )
	{
		SOLDIERTYPE *pMerc = MercPtrs[ gTacticalStatus.Team[ OUR_TEAM ].bFirstID ];
		if ( pMerc == NULL || !pMerc->bActive || !pMerc->bInSector )
			return FALSE;
		static const UINT8 ubDirs[2] = { NORTH, WEST };
		INT32 iBest = -1;

		for ( INT32 sT = 0; sT < WORLD_MAX; sT++ )
		{
			if ( !NewOKDestination( pMerc, sT, TRUE, 0 ) )
				continue;
			for ( int d = 0; d < 2; d++ )
			{
				UINT8	ubD = ubDirs[d], ubBack = gOppositeDirection[ ubD ];
				INT32	sN = NewGridNo( sT, DirectionInc( ubD ) );
				if ( sN == sT || gubWorldMovementCosts[ sN ][ ubD ][ 0 ] < TRAVELCOST_BLOCKED )
					continue;
				STRUCTURE *pWall = NULL;
				for ( STRUCTURE *p = FindStructure( sN, STRUCTURE_WALL ); p != NULL; p = FindNextStructure( p, STRUCTURE_WALL ) )
				{
					BOOLEAN fSide = ubD == NORTH ? ( p->ubWallOrientation == OUTSIDE_TOP_LEFT || p->ubWallOrientation == INSIDE_TOP_LEFT )
						: ( p->ubWallOrientation == OUTSIDE_TOP_RIGHT || p->ubWallOrientation == INSIDE_TOP_RIGHT );
					if ( fSide && StructureHeight( p ) == 4 && !( p->ubDecalFlag & STRUCTURE_DECALFLAG_BLOOD ) )
						pWall = p;
				}
				if ( pWall == NULL )
					continue;
				INT32	sS = sT;
				BOOLEAN	fClear = TRUE;
				for ( int k = 0; k < 4 && fClear; k++ )
				{
					INT32 sNext = NewGridNo( sS, DirectionInc( ubBack ) );
					fClear = sNext != sS && gubWorldMovementCosts[ sNext ][ ubBack ][ 0 ] < TRAVELCOST_BLOCKED;
					sS = sNext;
				}
				if ( !fClear || !NewOKDestination( pMerc, sS, TRUE, 0 ) )
					continue;
				INT32 iScore = PythSpacesAway( pMerc->sGridNo, sT ) + ( FindStructure( sT, STRUCTURE_ROOF ) != NULL ? 1000 : 0 );
				if ( iBest < 0 || iScore < iBest )
				{
					iBest = iScore;
					sTarget = sT;
					sShooter = sS;
					sWall = sN;
					ubDir = ubD;
					ubOrientation = pWall->ubWallOrientation;
				}
			}
		}
		return iBest >= 0;
	}

	static void ChatWallShot()
	{
		INT32	sT, sS, sW;
		UINT8	ubD, ubO;
		if ( !gfWorldLoaded || !WallShotSpot( sT, sS, sW, ubD, ubO ) )
			return ShowStatus( "/wallshot: no spot in this sector." );
		Log( "host: /wallshot target %d,%d shooter %d,%d wall %d,%d (tile %d, orientation %u), direction %u, roof over target %d",
			sT % WORLD_COLS, sT / WORLD_COLS, sS % WORLD_COLS, sS / WORLD_COLS, sW % WORLD_COLS, sW / WORLD_COLS, sW, ubO, ubD,
			FindStructure( sT, STRUCTURE_ROOF ) != NULL ? 1 : 0 );
		ShowStatus( "/wallshot: target %d,%d, shooter %d,%d.", sT % WORLD_COLS, sT / WORLD_COLS, sS % WORLD_COLS, sS / WORLD_COLS );
	}

	// Host aid "/teleport <merc> <x> <y>": the engine's TeleportSoldier (as the teleport cheat), then the client is told
	// as for a soldier that stops on a tile (STOP puts it there). A TILE alone was taken as a walk step when
	// near (1 tile), so the client's copy stayed until the desync repair.
	static void ChatTeleport( const std::string &sArgs )
	{
		char	zMerc[64];
		int		iX = -1, iY = -1;
		if ( sscanf( sArgs.c_str(), "%63s %d %d", zMerc, &iX, &iY ) != 3 || iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS || !gfWorldLoaded )
			return ShowStatus( "Usage: /teleport <merc> <x> <y>" );
		SOLDIERTYPE *pSoldier = MercByName( zMerc );
		if ( pSoldier == NULL )
			return ShowStatus( "/teleport: no merc called '%s' here.", zMerc );
		INT32 sGridNo = iY * WORLD_COLS + iX;
		if ( !TeleportSoldier( pSoldier, sGridNo, FALSE ) )
			return ShowStatus( "/teleport: no room at %d,%d.", iX, iY );
		Log( "host: /teleport %u to %d,%d (tile %d), now at %d", (UINT16)pSoldier->ubID, iX, iY, sGridNo, pSoldier->sGridNo );
		StopMerc( pSoldier, pSoldier->sGridNo, (INT8)pSoldier->ubDirection, NULL );
		ShowStatus( "/teleport: %s at %d,%d.", zMerc, iX, iY );
	}

	// "/shoot" and "/where": <merc> <soldier id|enemy|nearest>. FALSE: not found (said why).
	static BOOLEAN ChatMercAndTarget( const char *pAid, const std::string &sArgs, SOLDIERTYPE *&pMerc, int &iTarget )
	{
		char	zMerc[64], zTarget[16];
		if ( sscanf( sArgs.c_str(), "%63s %15s", zMerc, zTarget ) != 2 || !gfWorldLoaded )
			return ShowStatus( "Usage: %s <merc> <soldier id|enemy|nearest>", pAid ), FALSE;

		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( !pSoldier->bActive || !pSoldier->bInSector || pSoldier->ubProfile == NO_PROFILE ||
				_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), zMerc ) != 0 )
				continue;
			iTarget = !strcmp( zTarget, "enemy" ) ? FirstEnemyAlive() : !strcmp( zTarget, "nearest" ) ? NearestEnemyAlive( pSoldier ) :
				atoi( zTarget );
			if ( iTarget < 0 || iTarget >= TOTAL_SOLDIERS || !MercPtrs[ iTarget ]->bActive || !MercPtrs[ iTarget ]->bInSector )
				return ShowStatus( "%s: no such target here.", pAid ), FALSE;
			pMerc = pSoldier;
			return TRUE;
		}
		ShowStatus( "%s: no merc called '%s' here.", pAid, zMerc );
		return FALSE;
	}

	static BOOLEAN ChatShoot( const std::string &sArgs )
	{
		SOLDIERTYPE	*pMerc = NULL;
		int			iTarget = -1;
		if ( !ChatMercAndTarget( "/shoot", sArgs, pMerc, iTarget ) )
			return TRUE;
		char zMerc[64], zTarget[16], zMode[16] = "";
		gbShootMode = -1;
		if ( sscanf( sArgs.c_str(), "%63s %15s %15s", zMerc, zTarget, zMode ) == 3 )
		{
			gbShootMode = !_stricmp( zMode, "burst" ) ? WM_BURST : !_stricmp( zMode, "auto" ) ? WM_AUTOFIRE : !_stricmp( zMode, "single" ) ? WM_NORMAL : -1;
			if ( gbShootMode < 0 )
				return ShowStatus( "Usage: /shoot <merc> <soldier id|enemy|nearest> [single|burst|auto]" ), TRUE;
		}
		giShooter = (INT32)pMerc->ubID;
		giShootTarget = iTarget;
		ShowStatus( "/shoot: %s at soldier %d.", WideToUtf8( gMercProfiles[ pMerc->ubProfile ].zNickname ).c_str(), iTarget );
		return TRUE;
	}

	// Aid "/where <merc> <soldier id|enemy|nearest>" (both sides): where that soldier is drawn on this side's screen
	// (GetSoldierScreenRect, the rect FindSoldier tests the mouse against), so a test can click it with the real mouse.
	// Game screen points (800x600); "on screen" when the center is inside the tactical viewport.
	static void ChatWhere( const std::string &sArgs )
	{
		SOLDIERTYPE	*pMerc = NULL;
		int			iTarget = -1;
		if ( !ChatMercAndTarget( "/where", sArgs, pMerc, iTarget ) )
			return;
		SOLDIERTYPE	*pTarget = MercPtrs[ iTarget ];
		SGPRect		rect;
		GetSoldierScreenRect( pTarget, &rect );
		INT32 iX = ( rect.iLeft + rect.iRight ) / 2, iY = ( rect.iTop + rect.iBottom ) / 2;
		BOOLEAN fOnScreen = iX >= gsVIEWPORT_START_X && iX < gsVIEWPORT_END_X && iY >= gsVIEWPORT_WINDOW_START_Y &&
			iY < gsVIEWPORT_WINDOW_END_Y;
		Log( "%s: /where soldier %d (at %d) for %s (ap %d): rect %d,%d-%d,%d, %s, center %d,%d", IsHost() ? "host" : "client",
			iTarget, pTarget->sGridNo, WideToUtf8( gMercProfiles[ pMerc->ubProfile ].zNickname ).c_str(), pMerc->bActionPoints, rect.iLeft, rect.iTop, rect.iRight,
			rect.iBottom, fOnScreen ? "on screen" : "off screen", iX, iY );
		ShowStatus( "/where: soldier %d at %d,%d (%s).", iTarget, iX, iY, fOnScreen ? "on screen" : "off screen" );
	}

	BOOLEAN AttackChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 7, "/shoot " ) == 0 )
			return ChatShoot( sText.substr( 7 ) );
		if ( sText.compare( 0, 7, "/where " ) == 0 )
			return ChatWhere( sText.substr( 7 ) ), TRUE;
		if ( sText == "/wallshot find" || sText.compare( 0, 10, "/teleport " ) == 0 )
		{
			if ( !IsHost() )
				ShowStatus( "%s: host only (test aid).", sText.c_str() );
			else if ( sText[1] == 'w' )
				ChatWallShot();
			else
				ChatTeleport( sText.substr( 10 ) );
			return TRUE;
		}
		if ( sText == "/windowhit" || sText == "/wallblood" || sText == "/windowhit find" || sText == "/wallblood find" )
		{
			if ( IsHost() )
				ChatStructureAid( sText.compare( 0, 10, "/windowhit" ) == 0, sText.size() > 10 && sText.find( " find" ) != std::string::npos );
			else
				ShowStatus( "%s: host only (test aid).", sText.c_str() );
			return TRUE;
		}
		if ( sText == "/battle" )
		{
			// Aid (all enemies killed in real time, the sector stayed hostile): every
			// input of CheckForEndOfBattle (Overhead.cpp) and the soldiers NumCapableEnemyInSector counts.
			if ( !gfWorldLoaded )
				return ShowStatus( "/battle: no sector loaded." ), TRUE;
			Log( "%s: /battle sector %d,%d,%d: incombat %d, turnbased %d, enemy in sector %d, attack busy %u, zombies %d, capable enemies %u, "
				"pending enemy team %d, enemies in the sector (strategic) %u, boxing %d", IsHost() ? "host" : "client", gWorldSectorX, gWorldSectorY,
				gbWorldSectorZ, ( gTacticalStatus.uiFlags & INCOMBAT ) ? 1 : 0, ( gTacticalStatus.uiFlags & TURNBASED ) ? 1 : 0,
				gTacticalStatus.fEnemyInSector ? 1 : 0, gTacticalStatus.ubAttackBusyCount, HostileZombiesPresent() ? 1 : 0, NumCapableEnemyInSector(),
				gfPendingNonPlayerTeam[ ENEMY_TEAM ] ? 1 : 0, NumEnemiesInAnySector( gWorldSectorX, gWorldSectorY, gbWorldSectorZ ),
				gTacticalStatus.bBoxingState );
			if ( gbWorldSectorZ == 0 )
			{
				SECTORINFO *pSector = &SectorInfo[ SECTOR( gWorldSectorX, gWorldSectorY ) ];
				Log( "%s: /battle sector info: admins %u, troops %u, elites %u, creatures %u; in battle %u, %u, %u, %u", IsHost() ? "host" : "client",
					pSector->ubNumAdmins, pSector->ubNumTroops, pSector->ubNumElites, pSector->ubNumCreatures, pSector->ubAdminsInBattle,
					pSector->ubTroopsInBattle, pSector->ubElitesInBattle, pSector->ubCreaturesInBattle );
			}
			for ( INT32 i = 0; i < TOTAL_SOLDIERS; i++ )
			{
				SOLDIERTYPE *p = MercPtrs[ i ];
				if ( p == NULL || !p->bActive || !p->bInSector || p->aiData.bNeutral || p->bSide == 0 )
					continue;
				Log( "%s: /battle soldier %d: team %d, side %d, life %d, dead flag %d, pow %d, at %d, animation %u", IsHost() ? "host" : "client", i,
					p->bTeam, p->bSide, p->stats.bLife, ( p->flags.uiStatusFlags & SOLDIER_DEAD ) ? 1 : 0, ( p->usSoldierFlagMask & SOLDIER_POW ) ? 1 : 0,
					p->sGridNo, p->usAnimState );
			}
			ShowStatus( "/battle: logged." );
			return TRUE;
		}
		if ( sText == "/surrender" )
		{
			// Aid (a surrender: the client kept the captured mercs until a desync repair): the
			// "Yes" of the enemy's surrender offer (SurrenderMessageBoxCallBack, Civ Quotes.cpp).
			if ( !IsHost() || !gfWorldLoaded )
				return ShowStatus( "/surrender: host only, in a loaded sector." ), TRUE;
			Log( "host: /surrender: AttemptToCapturePlayerSoldiers, offered before %d, militia %u",
				( gTacticalStatus.fEnemyFlags & ENEMY_OFFERED_SURRENDER ) ? 1 : 0, (UINT32)gTacticalStatus.Team[ MILITIA_TEAM ].bMenInSector );
			AttemptToCapturePlayerSoldiers();
			gTacticalStatus.fEnemyFlags |= ENEMY_OFFERED_SURRENDER;
			ShowStatus( "/surrender: done." );
			return TRUE;
		}
		if ( sText.compare( 0, 6, "/kill " ) != 0 && sText != "/kill" )
			return FALSE;
		if ( sText == "/kill all" )
		{
			// The engine's cheat itself (every hostile soldier hit in the same frame).
			if ( !IsHost() || !gfWorldLoaded )
				return ShowStatus( "/kill all: host only, in a loaded sector." ), TRUE;
			Log( "host: /kill all: ObliterateSector, %u capable enemies, attack busy %u", NumCapableEnemyInSector(), gTacticalStatus.ubAttackBusyCount );
			ObliterateSector();
			ShowStatus( "/kill all: done." );
			return TRUE;
		}

		int		iID = -1, iDamage = 400;
		char	zID[ 16 ] = "", zDamage[ 16 ] = "";
		int		iArgs = sscanf( sText.c_str() + 5, "%15s %15s", zID, zDamage );
		BOOLEAN	fDown = iArgs == 2 && !strcmp( zDamage, "down" );
		BOOLEAN	fBadDamage = iArgs == 2 && !fDown && ( sscanf( zDamage, "%d", &iDamage ) != 1 || iDamage < 1 || iDamage > 400 );
		if ( !strcmp( zID, "enemy" ) && gfWorldLoaded )
			iID = FirstEnemyAlive();
		else
			sscanf( zID, "%d", &iID );
		if ( !IsHost() )
			ShowStatus( "/kill: host only (test aid)." );
		else if ( iID < 0 || iID >= TOTAL_SOLDIERS || !gfWorldLoaded || fBadDamage )
			ShowStatus( "Usage: /kill <soldier id>|enemy [<damage 1-400>|down] (no enemy alive here?)" );
		else
		{
			SOLDIERTYPE *pSoldier = MercPtrs[ iID ];
			if ( pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector || pSoldier->stats.bLife == 0 )
				ShowStatus( "/kill: soldier %d is not alive in this sector.", iID );
			else
			{
				if ( fDown )
					iDamage = pSoldier->stats.bLife > OKLIFE - 2 ? pSoldier->stats.bLife - ( OKLIFE - 2 ) : 1;
				Log( "host: /kill %d (team %d, life %d, at %d, level %d, damage %d)", iID, pSoldier->bTeam, pSoldier->stats.bLife,
					pSoldier->sGridNo, pSoldier->pathing.bLevel, iDamage );
				pSoldier->EVENT_SoldierGotHit( 1, (INT16)iDamage, 0, pSoldier->ubDirection, 320, NOBODY, FIRE_WEAPON_NO_SPECIAL,
					pSoldier->bAimShotLocation, 0, NOWHERE );
				ShowStatus( "/kill: soldier %d hit for %d.", iID, iDamage );
			}
		}
		return TRUE;
	}
}
