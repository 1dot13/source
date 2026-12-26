#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <math.h>
#include <string.h>
#include <map>
#include <set>

#include "types.h"
#include "Animation Control.h"
#include "Handle UI.h"
#include "Isometric Utils.h"
#include "Map Information.h"
#include "Overhead.h"
#include "PATHAI.H"
#include "Soldier Ani.h"
#include "Soldier Control.h"
#include "soldier tile.h"
#include "random.h"
#include "Sound Control.h"
#include "Timer Control.h"
#include "Items.h"
#include "Weapons.h"
#include "worlddef.h"

extern void InternalLocateGridNo( INT32 sGridNo, BOOLEAN fForce );

// Mirrored animations and facing ("3c design check").
//
// Host: every real animation change (one hook in EVENT_InitNewSoldierAnim, after the state is set) goes to the
// clients as ANIM: soldier, animation, start code, facing, tile, level, exact x/y, path index and size. Every facing
// change (EVENT_SetSoldierDirection, so each step of a turn) goes as DIR. All teams. A change during a path call goes
// right after that call's MOVE (the MOVE carries only the path; clients never replay the call).
//
// Client: two modes per soldier.
// - Walking (its animation is a moving one): the local walk from MOVE runs as before, its script too. A DIR is only
//   noted; the newest one is applied when the local walk ends (a host soldier that turns right after stopping).
// - Mirroring (otherwise): ANIM and DIR are applied display-only. Applying an ANIM sets only the animation state
//   (profile, surface, old/new animation, start code, first frame, speed, timer, first script step, locator
//   offsets) and clears pending animation, stance and direction; none of the engine's checks or decision code runs.
//   The script gate (ScriptCode, from AdjustToNextAnimationFrame) then lets frames, display codes, sounds and loops
//   run; codes that only move the soldier run (or their movement part, below); every logic or flow code holds: the
//   soldier stays on the frame shown until the host's next ANIM. So a client never starts an animation of its own.
// An ANIM with a moving animation (a walk going on after a stance change or a door) is applied only while the
// soldier still has path left from a MOVE; else it is ignored (a walk without a path would slide the soldier). A
// non-moving ANIM also stops a local walk (the host's soldier paused); if the host's soldier has no path left the
// client's path goes too. It puts the soldier at the host's exact position and level when they differ.
//
// Script codes (Tactical/Soldier Ani.cpp) are classed by number; a code classed wrong shows as a hold, which is
// logged after HOLD_LOG_TIME of tactical time.

#define HOLD_LOG_TIME		3000	// ms of client tactical time
#define POSITION_EPSILON	0.5f	// world units
#define MAX_SPECIAL_STEPS	8		// path steps of a special move sent with ANIM (the engine sets 1 or 2)

// Engine data without a header (Tactical/Soldier Ani.cpp, Tactical/Soldier Control.cpp).
extern DOUBLE gClimbDownRoofStartDist[ NUMSOLDIERBODYTYPES ];
void SetSoldierLocatorOffsets( SOLDIERTYPE *pSoldier );
void SetSoldierAniSpeed( SOLDIERTYPE *pSoldier );

namespace coop
{
	struct CLIENT_SOLDIER
	{
		UINT32	uiUnique;
		BOOLEAN	fHaveDir;
		UINT8	ubHostDir;			// newest DIR
		BOOLEAN	fWalking;			// walking locally at the last update
		UINT32	uiHoldSince;		// client tactical time + 1; 0: not held
		UINT16	usHoldCode;
		UINT16	usHoldAnim;
		BOOLEAN	fHoldLogged;
		INT8	bLevel;				// at the last update (interface level of the selected merc)
		UINT16	usPathIndex;		// at the last update (diagnostic: a path that goes)
		UINT16	usPathSize;
		UINT8	ubRounds;			// the host's burst size at its ANIM (0: no burst)
		UINT8	ubFired;			// rounds this game's copy of the burst animation fired (code 430)
	};

	static std::map<UINT16, CLIENT_SOLDIER>	gClient;

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static const char *AnimName( UINT16 usAnim )
	{
		return usAnim < NUMANIMATIONSTATES ? gAnimControl[ usAnim ].zAnimStr : "?";
	}

	static BOOLEAN IsMoving( UINT16 usAnim )
	{
		return usAnim < NUMANIMATIONSTATES && ( gAnimControl[ usAnim ].uiFlags & ANIM_MOVING );
	}

	// Thrown back by a hit, a roll: moves along a path the engine sets by hand.
	static BOOLEAN IsSpecialMove( UINT16 usAnim )
	{
		return usAnim < NUMANIMATIONSTATES && ( gAnimControl[ usAnim ].uiFlags & ANIM_SPECIALMOVE );
	}

	static UINT32 FloatBits( FLOAT f )
	{
		UINT32 ui;
		memcpy( &ui, &f, sizeof(ui) );
		return ui;
	}

	static FLOAT BitsFloat( UINT32 ui )
	{
		FLOAT f;
		memcpy( &f, &ui, sizeof(f) );
		return f;
	}

	static BOOLEAN HostTracks( SOLDIERTYPE *pSoldier )
	{
		return HostSends() && pSoldier != NULL && gfWorldLoaded && pSoldier->bActive && pSoldier->bInSector &&
			pSoldier->ubID < TOTAL_SOLDIERS && !ControlHostInPath( pSoldier->ubID );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	// The rounds of the burst this animation starts, as the engine's burst codes count them (Soldier Ani.cpp 448 and 1101:
	// the attached launcher's burst size; else bDoAutofire or the gun's burst size, twice that for two guns). 0: no burst.
	static UINT8 BurstRounds( SOLDIERTYPE *pSoldier )
	{
		if ( !pSoldier->bDoBurst )
			return 0;
		UINT32 uiRounds;
		if ( pSoldier->bWeaponMode == WM_ATTACHED_GL_BURST )
			uiRounds = Weapon[ GetAttachedGrenadeLauncher( &pSoldier->inv[ HANDPOS ] ) ].ubShotsPerBurst;
		else
		{
			uiRounds = pSoldier->bDoAutofire ? pSoldier->bDoAutofire : GetShotsPerBurst( pSoldier->GetUsedWeapon( &pSoldier->inv[ HANDPOS ] ) );
			if ( pSoldier->IsValidSecondHandBurst() )
				uiRounds *= 2;
		}
		return (UINT8)min( uiRounds, (UINT32)255 );
	}

	void AnimChanged( SOLDIERTYPE *pSoldier )
	{
		if ( HostSends() && pSoldier != NULL && pSoldier->ubID < TOTAL_SOLDIERS && ControlHostInPath( pSoldier->ubID ) )
		{
			ControlAnimInPath( pSoldier->ubID );		// sent after the path call's MOVE (HostRunPath)
			return;
		}
		if ( !HostTracks( pSoldier ) )
			return;

		SoldiersHostAnnounce( pSoldier );		// a soldier made this frame: the clients need it first

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_ANIM, uiSeq );

		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U16( pSoldier->usAnimState );
		msg.U16( pSoldier->usAniCode );
		msg.U8( (UINT8)pSoldier->ubDirection );
		msg.U32( (UINT32)pSoldier->sGridNo );
		msg.U8( (UINT8)pSoldier->pathing.bLevel );
		msg.U32( FloatBits( pSoldier->dXPos ) );
		msg.U32( FloatBits( pSoldier->dYPos ) );
		msg.U16( pSoldier->pathing.usPathIndex );
		msg.U16( pSoldier->pathing.usPathDataSize );
		msg.U8( BurstRounds( pSoldier ) );
		if ( IsSpecialMove( pSoldier->usAnimState ) )
		{
			// The path the engine set by hand for it (ChangeToFlybackAnimation, ChangeToFallbackAnimation, rolls): no
			// path call, so no MOVE carries it.
			UINT8 ubSteps = (UINT8)min( pSoldier->pathing.usPathDataSize, (UINT16)MAX_SPECIAL_STEPS );
			msg.U32( (UINT32)pSoldier->pathing.sFinalDestination );
			msg.U8( ubSteps );
			for ( UINT8 i = 0; i < ubSteps; i++ )
				msg.U8( (UINT8)pSoldier->pathing.usPathingData[i] );
		}
		SendToClients( msg );
		Log( "host: seq %u ANIM soldier %u %s (%u) code %u, dir %u, at %d level %d, path %u/%u", uiSeq, (UINT16)pSoldier->ubID,
			AnimName( pSoldier->usAnimState ), pSoldier->usAnimState, pSoldier->usAniCode, pSoldier->ubDirection, pSoldier->sGridNo,
			pSoldier->pathing.bLevel, pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize );
	}

	void DirectionChanged( SOLDIERTYPE *pSoldier )
	{
		WorldLogWalk( "facing", pSoldier );		// test aid, both sides
		if ( !HostTracks( pSoldier ) )
			return;

		SoldiersHostAnnounce( pSoldier );

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_DIR, uiSeq );

		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( (UINT8)pSoldier->ubDirection );
		SendToClients( msg );
		Log( "host: seq %u DIR soldier %u dir %u", uiSeq, (UINT16)pSoldier->ubID, pSoldier->ubDirection );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: applying ANIM and DIR

	static CLIENT_SOLDIER &ClientRecord( SOLDIERTYPE *pSoldier )
	{
		CLIENT_SOLDIER &rec = gClient[ pSoldier->ubID ];

		if ( rec.uiUnique != pSoldier->uiUniqueSoldierIdValue )
		{
			memset( &rec, 0, sizeof(rec) );
			rec.uiUnique = pSoldier->uiUniqueSoldierIdValue;
			rec.bLevel = pSoldier->pathing.bLevel;
			rec.fWalking = IsMoving( pSoldier->usAnimState );
		}
		return rec;
	}

	// The state part of EVENT_InitNewSoldierAnim (Tactical/Soldier Control.cpp), nothing else.
	static BOOLEAN DisplayAnim( SOLDIERTYPE *pSoldier, UINT16 usAnim, UINT16 usCode )
	{
		pSoldier->usPendingAnimation = NO_PENDING_ANIMATION;
		pSoldier->ubPendingStanceChange = NO_PENDING_STANCE;
		pSoldier->ubPendingDirection = NO_PENDING_DIRECTION;
		pSoldier->flags.bTurningFromPronePosition = TURNING_FROM_PRONE_OFF;
		pSoldier->flags.fTurningUntilDone = FALSE;
		pSoldier->pathing.bDesiredDirection = pSoldier->ubDirection;

		pSoldier->HandleAnimationProfile( pSoldier->usAnimState, TRUE );
		if ( !SetSoldierAnimationSurface( pSoldier, usAnim ) )
		{
			pSoldier->HandleAnimationProfile( pSoldier->usAnimState, FALSE );
			return FALSE;
		}
		pSoldier->usOldAniState = pSoldier->usAnimState;
		pSoldier->sOldAniCode = pSoldier->usAniCode;
		pSoldier->usAnimState = usAnim;
		pSoldier->usAniCode = usCode;
		pSoldier->sZLevelOverride = -1;
		pSoldier->HandleAnimationProfile( usAnim, FALSE );
		pSoldier->flags.fForceShade = FALSE;
		pSoldier->ConvertAniCodeToAniFrame( 0 );
		SetSoldierAniSpeed( pSoldier );
		RESETTIMECOUNTER( pSoldier->timeCounters.UpdateCounter, pSoldier->sAniDelay );

		CLIENT_SOLDIER &rec = ClientRecord( pSoldier );
		rec.uiHoldSince = 0;
		rec.fHoldLogged = FALSE;

		AdjustToNextAnimationFrame( pSoldier );		// through the script gate
		SetSoldierLocatorOffsets( pSoldier );
		return TRUE;
	}

	// The display part of HandleGotoNewGridNo's last lines (Overhead.cpp): head for the current path step. Without it a
	// walk started by a mirrored ANIM counts the tile it stands on as reached and skips its first step.
	void AnimClientStartStep( SOLDIERTYPE *pSoldier, UINT16 usAnim )
	{
		pSoldier->flags.fPastXDest = 0;
		pSoldier->flags.fPastYDest = 0;
		if ( pSoldier->pathing.usPathIndex >= pSoldier->pathing.usPathDataSize )
			return;
		pSoldier->flags.fDontChargeTurningAPs = TRUE;
		pSoldier->EVENT_InternalSetSoldierDestination( pSoldier->pathing.usPathingData[ pSoldier->pathing.usPathIndex ], TRUE, usAnim );
		pSoldier->AdjustNoAPToFinishMove( FALSE );
	}

	// Step 3 of the movement plan: on a client a walk
	// makes none of the engine's decisions at a tile (HandleGotoNewGridNo, Overhead.cpp:2039): breath, doors, a blocked
	// tile, water, mines, points, gas, stumbles, forgetting, a creature's backward walk are the host's (its STOP, ANIM,
	// MOVE, DOOR come on the playback timeline, at the moment this soldier gets there). Kept: the camera (before the
	// hook), the fence hop without its point and tile checks (its second path step at the hop's end:
	// AnimFenceStepDone) and the step itself (Overhead.cpp:2612-2619).
	BOOLEAN ClientWalkStep( SOLDIERTYPE *pSoldier, BOOLEAN *pfKeepMoving, BOOLEAN fInitialMove, UINT16 usAnimState, BOOLEAN &fResult )
	{
		if ( !ClientSkipsHostLogic() )
			return FALSE;

		*pfKeepMoving = TRUE;
		if ( pSoldier->pathing.usPathIndex >= pSoldier->pathing.usPathDataSize )
		{
			// As the engine's "No Path" (Overhead.cpp:2331-2336).
			*pfKeepMoving = FALSE;
			fResult = FALSE;
			return TRUE;
		}

		UINT8	ubDir = (UINT8)pSoldier->pathing.usPathingData[ pSoldier->pathing.usPathIndex ];
		INT32	sNewGridNo = NewGridNo( pSoldier->sGridNo, DirectionInc( ubDir ) );
		if ( gubWorldMovementCosts[ sNewGridNo ][ ubDir ][ pSoldier->pathing.bLevel ] == TRAVELCOST_FENCE )
		{
			// The engine's fence branch (Overhead.cpp:2116-2135) without EnoughPoints and HandleNextTile, and without
			// BeginSoldierClimbFence: that turns first and starts HOPFENCE as a pending animation after the turn, at its
			// own time (the client hopped before the host had turned; a desync check found it). The
			// turn (DIR) and the hop (ANIM) come from the host. The stationary stance is what the host does in the same
			// frame (its ANIM comes as "same here"): it ends the walk here.
			Log( "client: soldier %u at the fence at %d (path %u/%u): the host's turn and hop follow", (UINT16)pSoldier->ubID,
				sNewGridNo, pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize );
			pSoldier->pathing.usPathIndex++;
			pSoldier->flags.uiStatusFlags |= SOLDIER_LOCKPENDINGACTIONCOUNTER;
			pSoldier->SoldierGotoStationaryStance();
			pSoldier->flags.fContinueMoveAfterStanceChange = 2;
			fResult = FALSE;
			return TRUE;
		}

		pSoldier->flags.fDontChargeTurningAPs = TRUE;
		pSoldier->EVENT_InternalSetSoldierDestination( ubDir, fInitialMove, usAnimState );
		pSoldier->AdjustNoAPToFinishMove( FALSE );
		fResult = TRUE;
		return TRUE;
	}

	// The path part of code 499 after a fence hop (Soldier Ani.cpp:2596-2606: fContinueMoveAfterStanceChange 2, the step
	// past the fence), whose logic part a client holds: done when the host's next animation replaces its hop (HOPFENCE). The host
	// counted it before that animation (its walk ANIM carries the index; a mismatch is logged at the walk start).
	static BOOLEAN AnimFenceStepDone( SOLDIERTYPE *pSoldier, UINT16 usAnim, UINT32 uiSeq )
	{
		if ( pSoldier->flags.fContinueMoveAfterStanceChange != 2 || pSoldier->usAnimState != HOPFENCE || usAnim == HOPFENCE )
			return FALSE;
		pSoldier->pathing.usPathIndex++;
		if ( pSoldier->pathing.usPathIndex > pSoldier->pathing.usPathDataSize )
			pSoldier->pathing.usPathIndex = pSoldier->pathing.usPathDataSize;
		pSoldier->flags.fContinueMoveAfterStanceChange = FALSE;
		pSoldier->flags.uiStatusFlags &= ~SOLDIER_LOCKPENDINGACTIONCOUNTER;
		Log( "client: seq %u soldier %u past the fence: path %u/%u (code 499's step)", uiSeq, (UINT16)pSoldier->ubID,
			pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize );
		return TRUE;
	}

	// The host's standing animation puts this soldier at the host's place: the step on the path belongs to the place. A
	// client a frame short of a fence when the host stood before it never ran its own fence step (the hook above), stayed at
	// frame 9 of 22 with the host at 12, and walked three steps twice after the hop (under load).
	// Counted as steps left: after a path swap the two arrays start at different steps. Not at a walk's start: a difference
	// there is a counting bug to see.
	static void AnimTakePathStep( SOLDIERTYPE *pSoldier, UINT16 usHostIndex, UINT16 usHostSize, UINT32 uiSeq )
	{
		if ( usHostIndex >= usHostSize || pSoldier->pathing.usPathIndex >= pSoldier->pathing.usPathDataSize )
			return;
		UINT16 usLeft = usHostSize - usHostIndex;
		if ( usLeft > pSoldier->pathing.usPathDataSize )
			return;
		UINT16 usIndex = pSoldier->pathing.usPathDataSize - usLeft;
		if ( usIndex == pSoldier->pathing.usPathIndex )
			return;
		Log( "client: seq %u soldier %u path step %u -> %u of %u with the host's place", uiSeq, (UINT16)pSoldier->ubID,
			pSoldier->pathing.usPathIndex, usIndex, pSoldier->pathing.usPathDataSize );
		pSoldier->pathing.usPathIndex = usIndex;
	}

	// A hop in the middle of a walk: the step past the fence is still to count (AnimFenceStepDone), also when this
	// client's own walk never reached the fence.
	static void AnimFenceHopStarts( SOLDIERTYPE *pSoldier, UINT16 usAnim, BOOLEAN fHostPath )
	{
		if ( usAnim == HOPFENCE && fHostPath && pSoldier->pathing.usPathIndex < pSoldier->pathing.usPathDataSize )
			pSoldier->flags.fContinueMoveAfterStanceChange = 2;
	}

	// Safety net (ClientApplyMove): the host's soldier walks, this one stands and no ANIM will come.
	BOOLEAN AnimClientWalk( SOLDIERTYPE *pSoldier, UINT16 usAnim )
	{
		if ( !DisplayAnim( pSoldier, usAnim, 0 ) )
			return FALSE;
		AnimClientStartStep( pSoldier, usAnim );
		return TRUE;
	}

	static void TakeDirection( SOLDIERTYPE *pSoldier, UINT8 ubDirection )
	{
		if ( pSoldier->ubDirection != ubDirection )
			pSoldier->EVENT_SetSoldierDirection( ubDirection );
		pSoldier->pathing.bDesiredDirection = ubDirection;
	}

	// A non-moving animation of the host's soldier, display-only: stops a local walk, takes the host's facing, exact
	// position (if more than POSITION_EPSILON off) and level. fHostPath: the host's soldier has path left (else the
	// client's path goes too). Also the partial resync's way to put a soldier where the host has it (CoopDesync.cpp).
	// Diagnostic (run anim-fix1: the path went while a stance-change ANIM was applied): the step that changed it.
	static void PathTrace( SOLDIERTYPE *pSoldier, UINT16 &usIndex, UINT16 &usSize, INT32 &sFinal, const char *pStep )
	{
		if ( pSoldier->pathing.usPathIndex == usIndex && pSoldier->pathing.usPathDataSize == usSize && pSoldier->pathing.sFinalDestination == sFinal )
			return;
		Log( "client: soldier %u path %u/%u final %d -> %u/%u final %d after %s", (UINT16)pSoldier->ubID, usIndex, usSize, sFinal,
			pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize, pSoldier->pathing.sFinalDestination, pStep );
		usIndex = pSoldier->pathing.usPathIndex;
		usSize = pSoldier->pathing.usPathDataSize;
		sFinal = pSoldier->pathing.sFinalDestination;
	}

	BOOLEAN AnimClientPlace( SOLDIERTYPE *pSoldier, UINT16 usAnim, UINT16 usCode, UINT8 ubDirection, INT32 sGridNo, INT8 bLevel,
		FLOAT dX, FLOAT dY, BOOLEAN fHostPath, UINT32 uiSeq )
	{
		UINT16	usTrIndex = pSoldier->pathing.usPathIndex, usTrSize = pSoldier->pathing.usPathDataSize;
		INT32	sTrFinal = pSoldier->pathing.sFinalDestination;
		UINT16			usID = pSoldier->ubID;
		BOOLEAN			fPathHere = pSoldier->pathing.usPathIndex < pSoldier->pathing.usPathDataSize;
		CLIENT_SOLDIER	&rec = ClientRecord( pSoldier );

		rec.ubHostDir = ubDirection;
		rec.fHaveDir = TRUE;
		if ( IsMoving( pSoldier->usAnimState ) )
			WorldResetPace( usID );
		if ( !fHostPath && fPathHere )
		{
			// The host's soldier has no path left: neither has this one.
			pSoldier->pathing.usPathIndex = pSoldier->pathing.usPathDataSize = 0;
		}
		PathTrace( pSoldier, usTrIndex, usTrSize, sTrFinal, "the path check" );
		TakeDirection( pSoldier, ubDirection );
		PathTrace( pSoldier, usTrIndex, usTrSize, sTrFinal, "TakeDirection" );
		BOOLEAN fResult = DisplayAnim( pSoldier, usAnim, usCode );
		PathTrace( pSoldier, usTrIndex, usTrSize, sTrFinal, "DisplayAnim" );

		FLOAT dDist = (FLOAT)sqrt( ( pSoldier->dXPos - dX ) * ( pSoldier->dXPos - dX ) + ( pSoldier->dYPos - dY ) * ( pSoldier->dYPos - dY ) );
		if ( dDist > POSITION_EPSILON )
		{
			Log( "client: seq %u soldier %u at %d here, put at the host's position %d (%.1f units off)", uiSeq, usID,
				pSoldier->sGridNo, sGridNo, dDist );
			INT32 sFrom = pSoldier->sGridNo;
			pSoldier->EVENT_InternalSetSoldierPosition( dX, dY, FALSE, FALSE, FALSE );
			SkillsDragFollows( pSoldier, sFrom );
			PathTrace( pSoldier, usTrIndex, usTrSize, sTrFinal, "the position" );
			if ( !fPathHere || !fHostPath )
			{
				pSoldier->pathing.sDestination = pSoldier->sGridNo;
				pSoldier->pathing.sDestXPos = (INT16)pSoldier->dXPos;
				pSoldier->pathing.sDestYPos = (INT16)pSoldier->dYPos;
			}
		}
		if ( pSoldier->pathing.bLevel != bLevel )
		{
			Log( "client: seq %u soldier %u level %d here, %d on the host: set", uiSeq, usID, pSoldier->pathing.bLevel, bLevel );
			pSoldier->SetSoldierHeight( bLevel ? (FLOAT)50 : (FLOAT)0 );
		}
		return fResult;
	}

	// Measured: how far this game's copy was from the host's when the host's
	// next ANIM came. A hold over MEASURE_HOLD_MS: the client waited that long for it. A stance transition replaced before
	// its end: the frames it had left (times its frame delay, an estimate of the ms it was behind). One log line each.
	#define MEASURE_HOLD_MS		100
	static void MeasureCut( SOLDIERTYPE *pSoldier, CLIENT_SOLDIER &rec, UINT16 usAnim, UINT16 usWasAnim, UINT16 usWasStep, BOOLEAN fWasHeld,
		UINT32 uiSeq )
	{
		if ( fWasHeld )
		{
			UINT32 uiHeld = PlaybackClientTac() - ( rec.uiHoldSince & ~1u );
			if ( uiHeld > MEASURE_HOLD_MS && uiHeld < 0x80000000u )
				Log( "client: measure: seq %u soldier %u held %u ms at code %u of %s before the host's %s", uiSeq, (UINT16)pSoldier->ubID,
					uiHeld, rec.usHoldCode, AnimName( usWasAnim ), AnimName( usAnim ) );
			return;
		}
		if ( usWasAnim == usAnim || !( gAnimControl[ usWasAnim ].uiFlags & ANIM_STANCECHANGEANIM ) )
			return;
		UINT32 uiFrames = 0;
		for ( UINT16 i = usWasStep; i < MAX_FRAMES_PER_ANIM; i++ )
		{
			UINT16 usCode = gusAnimInst[ usWasAnim ][ i ];
			if ( usCode == 499 || usCode == 999 || ( usCode > 599 && usCode <= 699 ) )
				break;
			if ( usCode < 399 )
				uiFrames++;
		}
		if ( uiFrames > 0 )
			Log( "client: measure: seq %u soldier %u %s cut by the host's %s with %u frames left (about %d ms)", uiSeq,
				(UINT16)pSoldier->ubID, AnimName( usWasAnim ), AnimName( usAnim ), uiFrames, (INT32)uiFrames * pSoldier->sAniDelay );
	}

	static void ClientApplyAnim( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT16	usAnim = msg.U16();
		UINT16	usCode = msg.U16();
		UINT8	ubDirection = msg.U8();
		INT32	sGridNo = (INT32)msg.U32();
		INT8	bLevel = (INT8)msg.U8();
		FLOAT	dX = BitsFloat( msg.U32() );
		FLOAT	dY = BitsFloat( msg.U32() );
		UINT16	usPathIndex = msg.U16();
		UINT16	usPathSize = msg.U16();
		UINT8	ubRounds = msg.U8();
		INT32	sFinal = NOWHERE;
		UINT8	ubSteps = 0;
		UINT8	ubStep[ MAX_SPECIAL_STEPS ];
		if ( usAnim < NUMANIMATIONSTATES && IsSpecialMove( usAnim ) )
		{
			sFinal = (INT32)msg.U32();
			ubSteps = msg.U8();
			for ( UINT8 i = 0; i < ubSteps && i < MAX_SPECIAL_STEPS; i++ )
				ubStep[i] = msg.U8();
			if ( ubSteps > MAX_SPECIAL_STEPS )
				ubSteps = 0;
		}

		if ( !msg.OK() || usAnim >= NUMANIMATIONSTATES || ubDirection >= NUM_WORLD_DIRECTIONS || TileIsOutOfBounds( sGridNo ) ||
			( bLevel != 0 && bLevel != 1 ) || !_finite( dX ) || !_finite( dY ) )
		{
			Log( "client: bad ANIM from the host" );
			return;
		}
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
		{
			Log( "client: seq %u ANIM for soldier %u: not here, skipped", msg.Seq(), usID );
			return;
		}

		CLIENT_SOLDIER	&rec = ClientRecord( pSoldier );
		BOOLEAN			fPathHere = pSoldier->pathing.usPathIndex < pSoldier->pathing.usPathDataSize;
		const char		*pWhat;
		// Diagnostic (a death "snapped" on the client): where this game's own animation was when the
		// host's next one replaced it (script step and the code there; a held code shows the hold).
		UINT16			usWasAnim = pSoldier->usAnimState, usWasStep = pSoldier->usAniCode;
		UINT16			usWasCode = usWasStep < MAX_FRAMES_PER_ANIM ? gusAnimInst[ usWasAnim ][ usWasStep ] : 0;
		BOOLEAN			fWasHeld = rec.uiHoldSince != 0 && rec.usHoldAnim == usWasAnim;
		UINT16			usWasPathIndex = pSoldier->pathing.usPathIndex, usWasPathSize = pSoldier->pathing.usPathDataSize;		// (a hold of an earlier animation is stale)

		rec.ubHostDir = ubDirection;
		rec.fHaveDir = TRUE;
		MeasureCut( pSoldier, rec, usAnim, usWasAnim, usWasStep, fWasHeld, msg.Seq() );
		// The host counts the step past the fence a moment after this animation starts: its index here is one less.
		const BOOLEAN	fFenceStep = AnimFenceStepDone( pSoldier, usAnim, msg.Seq() );
		fPathHere = pSoldier->pathing.usPathIndex < pSoldier->pathing.usPathDataSize;

		if ( pSoldier->usAnimState == usAnim && rec.uiHoldSince == 0 )
			pWhat = "same here";		// its burst count goes on
		else if ( IsMoving( usAnim ) )
		{
			if ( !fPathHere )
			{
				Log( "client: seq %u ANIM soldier %u %s (%u): ignored, no path left here (host path %u/%u; here %u/%u, at %d, final %d)",
					msg.Seq(), usID, AnimName( usAnim ), usAnim, usPathIndex, usPathSize, pSoldier->pathing.usPathIndex,
					pSoldier->pathing.usPathDataSize, pSoldier->sGridNo, pSoldier->pathing.sFinalDestination );
				return;
			}
			if ( pSoldier->pathing.usPathIndex != usPathIndex )
				Log( "client: seq %u soldier %u walks on at path step %u, host at %u (not corrected)", msg.Seq(), usID,
					pSoldier->pathing.usPathIndex, usPathIndex );
			// A walk that starts here (after a stance change, a ready animation or a door): head for the first step, as
			// the engine's animation start does (EVENT_InitNewSoldierAnim -> HandleGotoNewGridNo). A soldier already in a
			// moving animation keeps its step: the walk loop sets the next one (a soldier standing on a
			// tile middle in SWAT got its counted step again and went one tile too far).
			BOOLEAN fStarts = !IsMoving( pSoldier->usAnimState );
			if ( !DisplayAnim( pSoldier, usAnim, usCode ) )
				pWhat = "no surface";
			else if ( fStarts )
			{
				AnimClientStartStep( pSoldier, usAnim );
				pWhat = "walk starts";
			}
			else
				pWhat = "walks on";
		}
		else
		{
			// Before the animation starts: its first codes run at once (STANDING_BURST: 757 441 448 430 ...).
			rec.ubRounds = ubRounds;
			rec.ubFired = 0;
			pWhat = AnimClientPlace( pSoldier, usAnim, usCode, ubDirection, sGridNo, bLevel, dX, dY, usPathIndex < usPathSize, msg.Seq() ) ?
				"applied" : "no surface";
			if ( ubSteps == 0 )
			{
				AnimTakePathStep( pSoldier, fFenceStep ? usPathIndex + 1 : usPathIndex, usPathSize, msg.Seq() );
				AnimFenceHopStarts( pSoldier, usAnim, usPathIndex < usPathSize );
			}
			if ( ubSteps > 0 && usPathIndex < ubSteps && !TileIsOutOfBounds( sFinal ) )
			{
				// The engine's own set-up of the special move (ChangeToFallbackAnimation, Soldier Control.cpp), display
				// part: its ExecuteOverhead moves the soldier and stops it on the final tile.
				pSoldier->sPlotSrcGrid = pSoldier->sGridNo;
				pSoldier->flags.fPastXDest = 0;
				pSoldier->flags.fPastYDest = 0;
				for ( UINT8 i = 0; i < ubSteps; i++ )
					pSoldier->pathing.usPathingData[i] = ubStep[i];
				pSoldier->pathing.usPathDataSize = ubSteps;
				pSoldier->pathing.usPathIndex = usPathIndex;
				pSoldier->pathing.sFinalDestination = sFinal;
				pSoldier->EVENT_InternalSetSoldierDestination( ubStep[ usPathIndex ], FALSE, usAnim );
				ControlClientPathGone( usID );		// not a MOVE's path: a TILE snap must not use the old one
				Log( "client: seq %u soldier %u special move to %d (%u steps)", msg.Seq(), usID, sFinal, ubSteps );
			}
		}
		Log( "client: seq %u ANIM soldier %u %s (%u) code %u, dir %u%s: %s (was %s at step %u, code %u%s; path %u/%u)", msg.Seq(), usID,
			AnimName( usAnim ), usAnim, usCode, ubDirection, ubRounds ? ( ", burst of " + std::to_string( ubRounds ) ).c_str() : "", pWhat,
			AnimName( usWasAnim ), usWasStep, usWasCode, fWasHeld ? ", held" : "", usWasPathIndex, usWasPathSize );

		// code 499 ends a stance transition. Its host logic is held here, but for a player's merc
		// it also sets the UI's movement mode from the new stance (Soldier Ani.cpp:2411-2426), which a turn-based click
		// moves with: without it a merc that went prone or stood up moved crouched. That part is UI bookkeeping: done
		// here as the engine does when the hold ends.
		if ( fWasHeld && usWasCode == 499 && pSoldier->bTeam == gbPlayerNum && !pSoldier->flags.fContinueMoveAfterStanceChange &&
			( pSoldier->ubDesiredHeight == gAnimControl[ usWasAnim ].ubEndHeight || pSoldier->ubDesiredHeight == NO_DESIRED_HEIGHT ) )
		{
			UINT16 usMode = pSoldier->GetMoveStateBasedOnStance( gAnimControl[ usWasAnim ].ubEndHeight );
			if ( !( pSoldier->usUIMovementMode == RUNNING && usMode == WALKING ) && pSoldier->usUIMovementMode != usMode )
			{
				Log( "client: soldier %u movement mode %u -> %u (end of %s, as code 499)", usID, pSoldier->usUIMovementMode, usMode,
					AnimName( usWasAnim ) );
				pSoldier->usUIMovementMode = usMode;
			}
		}
	}

	static void ClientApplyDir( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubDirection = msg.U8();

		if ( !msg.OK() || ubDirection >= NUM_WORLD_DIRECTIONS )
		{
			Log( "client: bad DIR from the host" );
			return;
		}
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
		{
			Log( "client: seq %u DIR for soldier %u: not here, skipped", msg.Seq(), usID );
			return;
		}

		CLIENT_SOLDIER &rec = ClientRecord( pSoldier );
		rec.ubHostDir = ubDirection;
		rec.fHaveDir = TRUE;
		if ( IsMoving( pSoldier->usAnimState ) )
		{
			Log( "client: seq %u DIR soldier %u dir %u: walking here, later", msg.Seq(), usID, ubDirection );
			return;
		}
		Log( "client: seq %u DIR soldier %u dir %u: applied (was %u)", msg.Seq(), usID, ubDirection, pSoldier->ubDirection );
		TakeDirection( pSoldier, ubDirection );
	}

	// EVENT_StopMerc (Tactical/Soldier Control.cpp) without SoldierGotoStationaryStance and the attacker release: a
	// client must not start an animation of its own (a STOP for a halted walker started SWAT TO
	// CROUCH here, which the host never played, and the soldier held at its end for good).
	void AnimClientStop( SOLDIERTYPE *pSoldier, INT32 sGridNo, INT8 bDirection, BOOLEAN fHalted )
	{
		INT16 sX, sY;

		ConvertGridNoToCenterCellXY( sGridNo, &sX, &sY );
		if ( !pSoldier->flags.fDelayedMovement )
		{
			pSoldier->usPendingAnimation = NO_PENDING_ANIMATION;
			pSoldier->usPendingAnimation2 = NO_PENDING_ANIMATION;
			pSoldier->ubPendingDirection = NO_PENDING_DIRECTION;
			pSoldier->aiData.ubPendingAction = NO_PENDING_ACTION;
		}
		pSoldier->bEndDoorOpenCode = 0;
		pSoldier->flags.bTurningFromPronePosition = 0;
		pSoldier->pathing.usPathIndex = pSoldier->pathing.usPathDataSize = 0;
		ControlClientPathGone( pSoldier->ubID );
		pSoldier->flags.fDelayedMovement = FALSE;
		pSoldier->bReverse = FALSE;
		pSoldier->EVENT_SetSoldierPosition( (FLOAT)sX, (FLOAT)sY );
		pSoldier->pathing.sDestXPos = (INT16)pSoldier->dXPos;
		pSoldier->pathing.sDestYPos = (INT16)pSoldier->dYPos;
		TakeDirection( pSoldier, (UINT8)bDirection );
		if ( fHalted && IsMoving( pSoldier->usAnimState ) )
			pSoldier->AdjustNoAPToFinishMove( TRUE );
		if ( pSoldier->sGridNo == pSoldier->pathing.sFinalDestination )
			pSoldier->flags.fUseMoverrideMoveSpeed = FALSE;
		UnSetUIBusy( pSoldier->ubID );
		UnMarkMovementReserved( pSoldier );
	}

	// A halted walker (STOP, halted) shows the host's script step and frame. The engine freezes a moving soldier with
	// fNoAPToFinishMove on its current frame (ExecuteOverhead skips its animation update, Overhead.cpp ~1212). The
	// host's froze at its tile arrival; the client's copy may already be in the next step (Wolf on frame 27,
	// the host's on 17, and it kept that look). Only when the client plays the same walking animation: the host's
	// usAniFrame is already turned for its facing, which AnimClientStop has just taken. The walk resumes from the
	// host's step.
	void AnimClientHaltFrame( SOLDIERTYPE *pSoldier, UINT16 usAnim, UINT16 usCode, UINT16 usFrame, UINT32 uiSeq )
	{
		if ( !IsMoving( pSoldier->usAnimState ) || !pSoldier->flags.fNoAPToFinishMove )
			return;
		if ( pSoldier->usAnimState != usAnim )
		{
			Log( "client: seq %u halted soldier %u: host plays %u, here %u: frame not taken", uiSeq, (UINT16)pSoldier->ubID,
				usAnim, pSoldier->usAnimState );
			return;
		}
		if ( pSoldier->usAniCode != usCode || pSoldier->usAniFrame != usFrame )
			Log( "client: seq %u halted soldier %u: step %u frame %u (here step %u frame %u)", uiSeq, (UINT16)pSoldier->ubID,
				usCode, usFrame, pSoldier->usAniCode, pSoldier->usAniFrame );
		pSoldier->usAniCode = usCode;
		pSoldier->usAniFrame = usFrame;
	}

	// Camera. The engine moves the camera from host logic the client does not run: script
	// code 477 (Soldier Ani.cpp, an AI shooter's target), an enemy seen in its own turn (opplist.cpp), a hidden interrupt
	// (TeamTurns.cpp), Overhead.cpp's own. In another team's turn nobody gives orders, so every player follows the host's.
	static BOOLEAN	gfApplyingCamera = FALSE;

	// Diagnostic (the camera jumps in the players' own turn): moves in our turn or in real time that are not onto one's own merc,
	// with the engine's place that asked; the same place once a second.
	static void LogOwnTurnCamera( UINT8 ubKind, UINT16 usSoldier, INT32 sGridNo, void *pCaller )
	{
		static std::map<void *, UINT32>	last;
		BOOLEAN fSoldier = ( ubKind == CAM_LOCATE_SOLDIER || ubKind == CAM_SLIDE_SOLDIER ) && usSoldier < TOTAL_SOLDIERS;
		if ( !IsActive() || !SessionIsConnected() || !gfWorldLoaded || guiCurrentScreen == MAP_SCREEN || guiCurrentScreen == LAPTOP_SCREEN )		// (a box over tactical counts)
			return;
		if ( fSoldier && MercPtrs[ usSoldier ]->bTeam == OUR_TEAM && !AnothersMerc( MercPtrs[ usSoldier ] ) )
			return;
		std::map<void *, UINT32>::iterator it = last.find( pCaller );
		if ( it != last.end() && GetTickCount() - it->second < 1000 )
			return;
		last[ pCaller ] = GetTickCount();
		Log( "%s: own camera kind %u soldier %u%s tile %d, asked by +%08x", IsHost() ? "host" : "client", (UINT32)ubKind, (UINT32)usSoldier,
			fSoldier && AnothersMerc( MercPtrs[ usSoldier ] ) ? " (another player's merc)" : "", sGridNo,
			(UINT32)( (UINT8 *)pCaller - (UINT8 *)GetModuleHandle( NULL ) ) );
	}

	void *gpCameraCaller = NULL;

	void HostCamera( UINT8 ubKind, UINT16 usSoldier, INT32 sGridNo, UINT8 ubFlag, void *pCaller )
	{
		if ( gpCameraCaller != NULL )
			pCaller = gpCameraCaller;
		gpCameraCaller = NULL;
		if ( !gfApplyingCamera && ( !( gTacticalStatus.uiFlags & TURNBASED ) || !( gTacticalStatus.uiFlags & INCOMBAT ) || gTacticalStatus.ubCurrentTeam == OUR_TEAM ) )
			LogOwnTurnCamera( ubKind, usSoldier, sGridNo, pCaller );
		if ( !HostSends() || gfApplyingCamera || !gfWorldLoaded || guiCurrentScreen != GAME_SCREEN )
			return;
		if ( !( gTacticalStatus.uiFlags & TURNBASED ) || !( gTacticalStatus.uiFlags & INCOMBAT ) || gTacticalStatus.ubCurrentTeam == OUR_TEAM )
			return;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CAMERA, uiSeq );
		msg.U8( ubKind );
		msg.U16( usSoldier );
		msg.U32( (UINT32)sGridNo );
		msg.U8( ubFlag );
		SendToClients( msg );
		Log( "host: seq %u CAMERA kind %u soldier %u tile %d flag %u, team %u's turn", uiSeq, (UINT32)ubKind, (UINT32)usSoldier, sGridNo,
			(UINT32)ubFlag, (UINT32)gTacticalStatus.ubCurrentTeam );
	}

	// A camera move one merc's sight causes (it spots items: fov.cpp's quote event and the EPC's slide; it spots an enemy
	// in turn-based combat: opplist.cpp's SlideTo) is that merc's player's, as in single player where it is always the
	// player's own merc. The host's engine runs every player's mercs: the host's camera slid to each find of a client's
	// merc, and that player's did not ("disorienting"). Host: another player's merc's
	// move goes to that player (CAMERA) and not here. Client: only my own merc's moves here. In another team's turn of
	// turn-based combat everyone follows the host's camera (HostCamera): left to it. TRUE: the caller does not move.
	BOOLEAN MercCamera( SOLDIERTYPE *pMerc, UINT8 ubKind, UINT16 usSoldier, INT32 sGridNo, UINT8 ubFlag )
	{
		if ( !IsActive() || pMerc == NULL || pMerc->bTeam != OUR_TEAM )
			return FALSE;
		if ( ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT ) && gTacticalStatus.ubCurrentTeam != OUR_TEAM )
			return FALSE;
		UINT8 ubOwner = ControlOwnerOf( pMerc );
		if ( ubOwner == LocalPlayerID() )
			return FALSE;
		if ( IsHost() && HostSends() )
		{
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_CAMERA, uiSeq );
			msg.U8( ubKind );
			msg.U16( usSoldier );
			msg.U32( (UINT32)sGridNo );
			msg.U8( ubFlag );
			SendToPlayer( ubOwner, msg );
			Log( "host: seq %u CAMERA kind %u soldier %u tile %d to player %u only: soldier %u's sight, not moved here", uiSeq,
				(UINT32)ubKind, (UINT32)usSoldier, sGridNo, (UINT32)ubOwner, (UINT32)pMerc->ubID );
		}
		return TRUE;
	}

	BOOLEAN AnothersMerc( SOLDIERTYPE *pMerc )
	{
		return IsActive() && pMerc != NULL && pMerc->bTeam == OUR_TEAM && ControlOwnerOf( pMerc ) != LocalPlayerID();
	}

	// Both sides make their own explosions (the client from EXPLOSION, with the owner), so nothing is sent.
	BOOLEAN ExplosionCamera( SOLDIERTYPE *pOwner, INT32 sGridNo )
	{
		if ( !IsActive() || pOwner == NULL || pOwner->bTeam != OUR_TEAM )
			return FALSE;
		BOOLEAN fMine = !AnothersMerc( pOwner );
		Log( "%s: explosion at %d by soldier %u: camera %s", IsHost() ? "host" : "client", sGridNo, (UINT32)pOwner->ubID,
			fMine ? "moves (my merc's)" : "stays (another player's merc's)" );
		if ( fMine )
		{
			gfApplyingCamera = TRUE;		// not sent to everybody (HostCamera)
			LocateGridNo( sGridNo );
			gfApplyingCamera = FALSE;
		}
		return TRUE;
	}

	BOOLEAN SeerCamera( SOLDIERTYPE *pMerc, UINT8 ubFlag )
	{
		if ( !IsActive() || pMerc == NULL || pMerc->bTeam != OUR_TEAM )
			return FALSE;
		UINT8 ubOwner = ControlOwnerOf( pMerc );
		if ( ubOwner == LocalPlayerID() )
		{
			gfApplyingCamera = TRUE;		// not sent to everybody (HostCamera)
			LocateSoldier( pMerc->ubID, ubFlag );
			gfApplyingCamera = FALSE;
		}
		else if ( IsHost() && HostSends() )
		{
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( COOP_MSG_CAMERA, uiSeq );
			msg.U8( CAM_LOCATE_SOLDIER );
			msg.U16( (UINT16)pMerc->ubID );
			msg.U32( (UINT32)pMerc->sGridNo );
			msg.U8( ubFlag );
			SendToPlayer( ubOwner, msg );
			Log( "host: seq %u CAMERA onto soldier %u, who saw an enemy, to player %u only", uiSeq, (UINT32)pMerc->ubID, (UINT32)ubOwner );
		}
		return TRUE;
	}

	// The moves both sides make by themselves for a merc of our team: tracking mode centres on each walker (Overhead.cpp
	// HandleLocateToGuyAsHeWalks), "show misses" on the bullets. In co-op only on one's own mercs 
	// (the camera jumped to the other player's mercs). Another team's turn: as before.
	BOOLEAN OthersMercCamera( SOLDIERTYPE *pMerc )
	{
		if ( !IsActive() || pMerc == NULL || pMerc->bTeam != OUR_TEAM )
			return FALSE;
		if ( ( gTacticalStatus.uiFlags & TURNBASED ) && ( gTacticalStatus.uiFlags & INCOMBAT ) && gTacticalStatus.ubCurrentTeam != OUR_TEAM )
			return FALSE;
		return ControlOwnerOf( pMerc ) != LocalPlayerID();
	}

	static void ClientApplyCamera( CoopReader &msg )
	{
		UINT8	ubKind = msg.U8();
		UINT16	usSoldier = msg.U16();
		INT32	sGridNo = (INT32)msg.U32();
		UINT8	ubFlag = msg.U8();
		if ( !msg.OK() || !gfWorldLoaded || guiCurrentScreen != GAME_SCREEN )
			return;
		BOOLEAN fSoldier = ( ubKind == CAM_LOCATE_SOLDIER || ubKind == CAM_SLIDE_SOLDIER );
		if ( fSoldier && ( usSoldier >= TOTAL_SOLDIERS || MercPtrs[ usSoldier ] == NULL || !MercPtrs[ usSoldier ]->bActive ||
			!MercPtrs[ usSoldier ]->bInSector ) )
		{
			Log( "client: seq %u CAMERA kind %u soldier %u: not here", msg.Seq(), (UINT32)ubKind, (UINT32)usSoldier );
			return;
		}
		if ( !fSoldier && TileIsOutOfBounds( sGridNo ) )
			return;
		gfApplyingCamera = TRUE;
		switch ( ubKind )
		{
			case CAM_LOCATE_SOLDIER:	LocateSoldier( MercPtrs[ usSoldier ]->ubID, ubFlag );		break;
			case CAM_LOCATE_GRIDNO:		InternalLocateGridNo( sGridNo, ubFlag );	break;
			case CAM_SLIDE_SOLDIER:		SlideTo( MercPtrs[ usSoldier ]->ubID, ubFlag );break;
			case CAM_SLIDE_GRIDNO:		SlideToLocation( sGridNo );				break;
			default:					break;
		}
		gfApplyingCamera = FALSE;
		Log( "client: seq %u CAMERA kind %u soldier %u tile %d flag %u", msg.Seq(), (UINT32)ubKind, (UINT32)usSoldier, sGridNo, (UINT32)ubFlag );
	}

	BOOLEAN AnimClientApply( CoopReader &msg )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_ANIM:		ClientApplyAnim( msg );		return TRUE;
			case COOP_MSG_DIR:		ClientApplyDir( msg );		return TRUE;
			case COOP_MSG_CAMERA:	ClientApplyCamera( msg );	return TRUE;
			default:				return FALSE;
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the script gate

	enum ScriptClass
	{
		CODE_RUN = 0,		// the engine runs it (frame, display, sound, loop, pure movement)
		CODE_HOLD,			// logic or flow: stay on the frame shown until the host's next ANIM
		CODE_SKIP,			// host-only logic that does not change the animation: go past it
		CODE_PART,			// mixed: run only its client part here (movement, sound, display flag)
		CODE_LOOP,			// a jump to the animation itself: start it again here, without the engine's animation start
	};

	// SANDRO's overrides in the 600-699 jumps (AdjustToNextAnimationFrame, Tactical/Soldier Ani.cpp ~2690): from these
	// animations the jump may go to another one (AIM_ALTERNATIVE_STAND, RAISE_RIFLE), whatever its target says.
	static BOOLEAN JumpMayBeOverridden( UINT16 usAnim )
	{
		switch ( usAnim )
		{
			case READY_ALTERNATIVE_STAND: case SHOOT_ALTERNATIVE_STAND: case BURST_ALTERNATIVE_STAND:
			case LOW_SHOT_ALTERNATIVE_STAND: case LOW_BURST_ALTERNATIVE_STAND:
			case REG_SQUISH: case REG_PULL: case BIGBUY_FLEX: case BIGBUY_STRECH: case FEM_KICKSN: case FEM_WIPE:
				return TRUE;
			default:
				return FALSE;
		}
	}

	static ScriptClass ClassOf( SOLDIERTYPE *pSoldier, UINT16 usCode )
	{
		if ( usCode < 400 )
			return CODE_RUN;		// a frame
		if ( usCode < 500 )
		{
			switch ( usCode )
			{
				// Display, flags only the display uses, the engine's own hold (405), the return-jump hook (435), the end
				// of a burst (449: spread and burst flags).
				case 401: case 402: case 405: case 431: case 432: case 435: case 438: case 439: case 441:
				case 446: case 449: case 451: case 452: case 471:
				// Movement only (offsets along the facing, height).
				case 403: case 404: case 406: case 409: case 410: case 412: case 413: case 443: case 445: case 453:
				case 454: case 455: case 456: case 462: case 463:
					return CODE_RUN;
				// Host-only and inline: hit fence target (450, 444: the next ANIM has the position), life 0 (VITALS),
				// attacking hand, random idle choice (the host's choice comes as ANIM).
				case 444: case 450: case 458: case 459: case 465: case 491:
				// Empty in the engine (bodies commented out): holding them only stalled the animation.
				case 479: case 480: case 489: case 490:
				// Host logic whose results come as their own messages, or an ANIM when the animation
				// changes; when it does not change, the host plays the frames after the code, so the client does too.
				// 470 gun-OK check (a dry fire skips frames on the host only: not sent), 473 jam/empty end, 433 hit
				// (a fall comes as ANIM), 447 fall direction, 472 back to aim after a hit, 478 turn after a hit,
				// 457 up after doctoring, 460/461 throw, 466 crow height, 481 cut fence, 483 bomb, 484 remote, 485 steal,
				// 486 give, 487 drop, 492 dodge signal (the target's ANIM), 493 pickup, 494/495 doors, 477 the camera on
				// an AI shooter's target (the host's comes as CAMERA; here the target tile may be stale).
				case 470: case 473: case 433: case 447: case 472: case 478: case 457: case 460: case 461: case 466: case 477:
				case 481: case 483: case 484: case 485: case 486: case 487: case 492: case 493: case 494: case 495:
					return CODE_SKIP;
				// Movement part only; 442: only the end of the non-interruptible part (the engine also resolves an
				// after-action interrupt there: the host's).
				case 408: case 411: case 464: case 442:
					return CODE_PART;
				default:
					return CODE_HOLD;
			}
		}
		if ( usCode < 599 )
			return CODE_RUN;		// a jump inside the script
		if ( usCode == 999 )
			return CODE_RUN;		// back to the start
		if ( ( usCode >= 600 && usCode <= 699 ) || ( usCode >= 800 && usCode <= 1099 ) )
		{
			// Another animation is the host's (its ANIM comes). A jump to itself is a loop, unless an override may pick
			// another animation.
			UINT16 usTarget = usCode <= 699 ? usCode - 600 : usCode - 700;
			if ( usTarget != pSoldier->usAnimState || ( usCode <= 699 && JumpMayBeOverridden( pSoldier->usAnimState ) ) )
				return CODE_HOLD;
			return CODE_LOOP;
		}
		if ( usCode >= 700 && usCode <= 798 )
		{
			if ( ( usCode >= 702 && usCode <= 720 ) || ( usCode >= 723 && usCode <= 732 ) || ( usCode >= 773 && usCode <= 792 ) )
				return CODE_RUN;	// sounds
			switch ( usCode )
			{
				case 750: case 751:							// vehicle up / down
				case 764: case 766: case 767: case 770: case 771:	// sounds
				case 772:									// flag
					return CODE_RUN;
				case 721: case 722:							// fall sound (here) + fragile item damage (host)
					return CODE_PART;
				// 757: empty (its attack-busy count is commented out); the first code of 38 attack animations, so holding it
				// froze every attack on its first frame.
				case 757:
				case 765:									// blood (comes from the host)
				// As the 4xx above: 753 after-attack interrupt, 752 corpse box, 754 pit, 755 queen swipe,
				// 756 robot reload, 759 queen slap, 760 blood from a corpse, 761 eating, 762 panic bombs, 763 drop,
				// 768 end of first aid, 769 refuel.
				case 752: case 753: case 754: case 755: case 756: case 759: case 760: case 761: case 762: case 763:
				case 768: case 769:
					return CODE_SKIP;
				default:
					return CODE_HOLD;
			}
		}
		return CODE_HOLD;
	}

	// The client part of codes that mix it with logic (Tactical/Soldier Ani.cpp): movement, sound, a display flag.
	// Facing comes as DIR, the position after a climb with the next ANIM.
	static void ClientPart( SOLDIERTYPE *pSoldier, UINT16 usCode )
	{
		switch ( usCode )
		{
			case 408:		// up on the roof
				pSoldier->SetSoldierHeight( (FLOAT)50 );
				break;
			case 411:		// start of the climb down
				pSoldier->InternalSetSoldierHeight( (FLOAT)gClimbDownRoofStartDist[ pSoldier->ubBodyType ], FALSE );
				break;
			case 464:		// end of a cliff climb
				pSoldier->InternalSetSoldierHeight( (FLOAT)0, FALSE );
				break;
			case 442:		// end of the non-interruptible part; the cower start also frees the UI (a stance order)
				pSoldier->flags.fInNonintAnim = FALSE;
				if ( pSoldier->usAnimState == START_COWER || pSoldier->usAnimState == START_COWER_CROUCHED || pSoldier->usAnimState == START_COWER_PRONE )
					UnSetUIBusy( pSoldier->ubID );
				break;
			case 721:		// fall from the knees
				PlaySoldierJA2Sample( pSoldier->ubID, (UINT8)( FALL_TO_GROUND_1 + Random( 3 ) ), RATE_11025, SoundVolume( HIGHVOLUME, pSoldier->sGridNo ), 1,
					SoundDir( pSoldier->sGridNo ), FALSE );
				break;
			case 722:		// heavy fall
				PlaySoldierJA2Sample( pSoldier->ubID, (UINT8)HEAVY_FALL_1, RATE_11025, SoundVolume( HIGHVOLUME, pSoldier->sGridNo ), 1,
					SoundDir( pSoldier->sGridNo ), FALSE );
				break;
		}
	}

	static std::set<UINT16>	gLoopsLogged;		// client: animations whose loop was logged once

	// The burst codes (Soldier Ani.cpp 430, 448, 1101): the host sends nothing between the rounds of a burst,
	// only an ANIM when it ends (at the 448 after the last round, or earlier: a jam, no ammo). The client replays the
	// loop with the host's round count from the ANIM. -1: not a burst code.
	static INT32 BurstCode( SOLDIERTYPE *pSoldier, UINT16 usCode )
	{
		if ( usCode != 430 && usCode != 448 && usCode != 1101 )
			return -1;
		CLIENT_SOLDIER	&rec = ClientRecord( pSoldier );
		UINT16			usAnim = pSoldier->usAnimState;

		if ( usCode == 430 )
		{
			// Shoot (the shot itself comes as BULLET and SHOT_SOUND); the host's loop back (427-449: single hand only,
			// the engine sets the code and steps once after it, as SCRIPT_NEXT does here).
			if ( rec.ubFired < 255 )
				rec.ubFired++;
			if ( rec.ubRounds == 0 )
				return SCRIPT_NEXT;
			if ( usAnim == STANDING_BURST || usAnim == CROUCHED_BURST || usAnim == PRONE_BURST ||
				( usAnim == BURST_ALTERNATIVE_STAND && pSoldier->usAniCode == 33 ) )
				pSoldier->usAniCode = 3;
			else if ( usAnim == FIRE_BURST_LOW_STAND || ( usAnim == LOW_BURST_ALTERNATIVE_STAND && pSoldier->usAniCode == 37 ) )
				pSoldier->usAniCode = 14;
			else if ( usAnim == TANK_BURST || usAnim == ROBOT_BURST_SHOOT )
				pSoldier->usAniCode = rec.ubFired < rec.ubRounds ? 4 : 34;
			return SCRIPT_NEXT;
		}
		if ( usCode == 448 )
		{
			// The host stops at the 448 after the last round and sends the ANIM that ends the burst: wait for it there.
			// Before that it only sets the spread facing (DIR).
			if ( rec.ubRounds > 0 && rec.ubFired >= rec.ubRounds )
				return -1;		// held (ClassOf: CODE_HOLD)
			return SCRIPT_NEXT;
		}
		// 1101: the dual burst's loop back to its start while rounds are left (no step after the engine's jump).
		if ( rec.ubRounds > 0 && rec.ubFired < rec.ubRounds )
			pSoldier->usAniCode = usAnim == BURST_DUAL_PRONE ? 1 : 0;
		return SCRIPT_NEXT;
	}

	INT32 ScriptCode( SOLDIERTYPE *pSoldier, UINT16 usCode )
	{
		if ( !ClientSkipsHostLogic() || pSoldier == NULL || IsMoving( pSoldier->usAnimState ) )
			return SCRIPT_ENGINE;

		INT32 iBurst = BurstCode( pSoldier, usCode );
		if ( iBurst >= 0 )
			return iBurst;

		switch ( ClassOf( pSoldier, usCode ) )
		{
			case CODE_RUN:
				return SCRIPT_ENGINE;
			case CODE_SKIP:
				return SCRIPT_NEXT;
			case CODE_PART:
				ClientPart( pSoldier, usCode );
				return SCRIPT_NEXT;
			case CODE_LOOP:
				// The engine would call EVENT_InitNewSoldierAnim with the same animation: full of logic (points, attack
				// busy, pending action counts, CheckForFreeupFromHit). Here only what the display needs: back to the
				// first code (the hook adds one: 0xFFFF + 1 = 0; the first code is a frame, which sets the picture).
				// An ANIM_NORESTART animation is not started again by the engine: it stays on this code, so here too.
				if ( gAnimControl[ pSoldier->usAnimState ].uiFlags & ANIM_NORESTART )
					return SCRIPT_HOLD;
				if ( gLoopsLogged.insert( pSoldier->usAnimState ).second )		// diagnostic, once per animation
					Log( "client: animation %u loops (restarted here, code %u)", pSoldier->usAnimState, usCode );
				pSoldier->usAniCode = 0xFFFF;
				return SCRIPT_NEXT;
			default:
				break;
		}

		CLIENT_SOLDIER &rec = ClientRecord( pSoldier );
		if ( rec.uiHoldSince == 0 || rec.usHoldCode != usCode || rec.usHoldAnim != pSoldier->usAnimState )
		{
			rec.uiHoldSince = PlaybackClientTac() | 1;
			rec.usHoldCode = usCode;
			rec.usHoldAnim = pSoldier->usAnimState;
			rec.fHoldLogged = FALSE;
		}
		return SCRIPT_HOLD;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	static void ClientUpdate()
	{
		UINT32 uiTac = PlaybackClientTac();

		for ( std::map<UINT16, CLIENT_SOLDIER>::iterator it = gClient.begin(); it != gClient.end(); )
		{
			CLIENT_SOLDIER	&rec = it->second;
			SOLDIERTYPE		*pSoldier = WorldSoldier( it->first, rec.uiUnique );

			if ( pSoldier == NULL )
			{
				it = gClient.erase( it );
				continue;
			}

			BOOLEAN fWalking = IsMoving( pSoldier->usAnimState );
			if ( rec.fWalking && !fWalking && rec.fHaveDir && pSoldier->ubDirection != rec.ubHostDir )
			{
				// Its walk here ended: the host's newest facing, noted while it walked.
				Log( "client: soldier %u walk ended facing %u, host %u: turned", it->first, pSoldier->ubDirection, rec.ubHostDir );
				TakeDirection( pSoldier, rec.ubHostDir );
			}
			rec.fWalking = fWalking;

			// Diagnostic (after a stance change in a walk the host's next walking ANIMs were "ignored,
			// no path left here"): when and in which animation this game's path went.
			if ( GetSettings().fDebugTiles && ( rec.usPathIndex != pSoldier->pathing.usPathIndex || rec.usPathSize != pSoldier->pathing.usPathDataSize ) )
				Log( "client: soldier %u path %u/%u -> %u/%u in %s at %d, final %d, tac %u", it->first, rec.usPathIndex, rec.usPathSize,
					pSoldier->pathing.usPathIndex, pSoldier->pathing.usPathDataSize, AnimName( pSoldier->usAnimState ), pSoldier->sGridNo,
					pSoldier->pathing.sFinalDestination, uiTac );
			if ( rec.usPathSize > 0 && pSoldier->pathing.usPathDataSize == 0 )
				Log( "client: soldier %u path gone (was %u/%u) in %s (%u) at %d, final %d", it->first, rec.usPathIndex, rec.usPathSize,
					AnimName( pSoldier->usAnimState ), pSoldier->usAnimState, pSoldier->sGridNo, pSoldier->pathing.sFinalDestination );
			rec.usPathIndex = pSoldier->pathing.usPathIndex;
			rec.usPathSize = pSoldier->pathing.usPathDataSize;

			if ( rec.uiHoldSince != 0 && !rec.fHoldLogged && uiTac - ( rec.uiHoldSince & ~1u ) >= HOLD_LOG_TIME )
			{
				rec.fHoldLogged = TRUE;
				Log( "client: soldier %u held at code %u of %s (%u) for %u ms without a newer ANIM", it->first, rec.usHoldCode,
					AnimName( rec.usHoldAnim ), rec.usHoldAnim, uiTac - ( rec.uiHoldSince & ~1u ) );
			}

			// The engine changes the interface level when the selected merc climbs (code 408 and friends).
			if ( rec.bLevel != pSoldier->pathing.bLevel )
			{
				rec.bLevel = pSoldier->pathing.bLevel;
				if ( pSoldier->ubID == gusSelectedSoldier )
					ChangeInterfaceLevel( rec.bLevel );
			}
			++it;
		}

		// Every soldier gets a record, so a walk that ends is seen even before the first ANIM or DIR for it.
		if ( !gfWorldLoaded )
			return;
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[i];
			if ( pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && gClient.find( i ) == gClient.end() )
				ClientRecord( pSoldier );
		}
	}

	void AnimUpdate()
	{
		if ( IsClient() && ClientSkipsHostLogic() && !SyncClientBusy() )
			ClientUpdate();
	}

	void PathWatch( SOLDIERTYPE *pSoldier, const char *pWhere )
	{
		static UINT16	usIndex[ TOTAL_SOLDIERS ], usSize[ TOTAL_SOLDIERS ];

		if ( !IsClient() || !GetSettings().fDebugTiles || pSoldier == NULL || pSoldier->ubID >= TOTAL_SOLDIERS )
			return;
		UINT16 usID = pSoldier->ubID;
		if ( usSize[ usID ] > 0 && pSoldier->pathing.usPathDataSize == 0 )
			Log( "client: soldier %u path %u/%u -> 0/0 by %s (in %s, code %u, at %d, final %d)", usID, usIndex[ usID ], usSize[ usID ],
				pWhere, AnimName( pSoldier->usAnimState ), pSoldier->usAniCode, pSoldier->sGridNo, pSoldier->pathing.sFinalDestination );
		usIndex[ usID ] = pSoldier->pathing.usPathIndex;
		usSize[ usID ] = pSoldier->pathing.usPathDataSize;
	}

	void AnimSyncLoaded()
	{
		gClient.clear();
		// Saved in the middle of a turn: this game's engine would take the next step by itself (TurnSoldier). The host's DIR turns it.
		for ( UINT16 i = 0; i < TOTAL_SOLDIERS; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[ i ];
			if ( pSoldier != NULL && pSoldier->bActive && pSoldier->bInSector && !IsMoving( pSoldier->usAnimState ) )
				pSoldier->pathing.bDesiredDirection = pSoldier->ubDirection;
		}
	}

	void AnimStop()
	{
		gClient.clear();
	}
}
