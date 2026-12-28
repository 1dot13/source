#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <algorithm>
#include <deque>
#include <vector>

#include "types.h"

// Host time and the client's playback point.
//
// Tactical time: on each ExecuteOverhead call it grows by the time since the last call, at most the step cap (the
// engine moves a soldier at most one animation frame per call, Overhead.cpp:1189, so a pause or a long hitch is
// worth one frame). Step cap = 2 x the median of this side's last STEP_SAMPLES call intervals, within
// STEP_CAP_MIN..FRAME_CAP. Before, with a fixed 100 ms cap the host's first call after its chat
// box added 100 ms while its soldiers gained one frame; the client played those 100 ms as walking and ran ~100 ms
// ahead (a path swap found it past the host's tile; holds of ~145 ms before the host's next ANIM).
// While the client waits (Tc >= P) its soldiers' animation timers stand still (AnimTimersFrozen, read by the timer
// thread), as in the engine's pause: before, they ran down meanwhile and the first frame after a wait came at once.
// Host: Th, in the header of every message it sends. Client: Tc, which grows only while the client may run.
//
// Client: every host message gives a pair (Rh = the host's GetTickCount when sent, Th) and an arrival sample
// (local time at arrival - Rh). Over SAMPLE_WINDOW: offset O = the smallest sample (clock difference + the fastest
// one-way trip), jitter J = 90th percentile above it, delay D = TICK_INTERVAL + J + DELAY_MARGIN (clamped). The
// host time being played now is r = now - O - D; the playback point P is Th at r, linear between the pairs around
// it. If no pair after r has arrived yet: while the host's last pairs show its tactical running, P goes on past the
// last pair for up to EXTRAPOLATE_MAX (a late packet should not stop the client); else (the host stands still) P
// stays at the last pair's Th. D moves towards its target by at most DELAY_SLEW per update (a jump back of P makes
// the client wait). ExecuteOverhead runs on the client only while Tc < P. The host's results are queued
// (CoopControl.cpp) and applied once Tc reaches their Th.
//
// Tc counts only frames the client ran: the engine moves a soldier at most one animation frame per ExecuteOverhead
// call, so time spent waiting must not be counted (it was, and after each short wait Tc ran ahead
// of the soldiers; walks came out 1/3 slower than the host's). A client that is behind P (a wait for a late packet,
// its own hitch) catches up: more than CATCHUP_START behind, Tc and every animation run CATCHUP_RATE % fast
// (AniDelay) until it is less than CATCHUP_STOP behind. More than JUMP_TIME behind it jumps there.
//
// TICK (host -> clients, header only): every TICK_INTERVAL while Th grows, so the client has pairs to play to; and
// once when Th stopped growing for STOP_TIME (no ExecuteOverhead call: a pause, another screen, the chat box). That
// pair (later Rh, same Th) shows the client that the host stopped, so P does not go on past the host's time. Found
// Without it the client went up to EXTRAPOLATE_MAX past the host's time at each host
// pause; the host's next ANIM, stamped with the paused time, then started up to 100 ms late in Tc.
//
// Overhead runs: in turn-based combat a soldier the players do not see animates with
// delay 0 (SetSoldierAniSpeed), one frame per ExecuteOverhead run. Runs follow the clock (TOVERHEAD, one per 10 ms
// tick) except in fast forward, where the clock runs ~20x and a run comes every frame: such a soldier then walks at
// the machine's frame rate (host ~250-400 runs/s, the client faster). So the header also carries the host's
// run count Nh. The client keeps (Th, Nh) knots and reads the host's count at Tc, N(Tc), linear between knots and
// past the last one as Tc is (EXTRAPOLATE_MAX). A client run is a host step when its own count Nc is below N(Tc)
// (then Nc grows by one); a delay-0 soldier in a moving animation takes a frame only in such runs
// (PlaybackStepDue). In a run after one with no such soldier, Nc is set to N(Tc): a lag (a hitch here) is kept
// only while someone walks, and caught up only at a higher run rate (fast forward, mirrored from the host).

#define TICK_INTERVAL			50		// ms
#define FRAME_CAP				100		// ms of tactical time per ExecuteOverhead call at most
#define STEP_CAP_MIN			20		// ms: the step cap at a normal frame rate
#define STEP_SAMPLES			15		// call intervals for the step cap's median
#define SAMPLE_WINDOW			10000	// ms
#define DELAY_UPDATE_INTERVAL	250		// ms
#define DELAY_MARGIN			20		// ms
#define DELAY_MIN				80		// ms
#define DELAY_MAX				600		// ms
#define DELAY_LOG_STEP			20		// ms
#define JUMP_TIME				1000	// ms behind the playback point
#define WAIT_LOG_TIME			300		// ms: log a wait for the host this long
#define FRAME_STALL				250		// ms between two client frames: arrivals in the second are not timed
#define EXTRAPOLATE_MAX			100		// ms past the last pair, while the host runs
#define STOP_TIME				30		// ms without an ExecuteOverhead call: the host sends a stop TICK (runs come every 10 ms)
#define DELAY_SLEW				10		// ms per delay update at most
#define CATCHUP_START			100		// ms behind P
#define CATCHUP_STOP			30		// ms
#define CATCHUP_RATE			125		// %
#define SAMPLE_LOG_TIME			5000	// ms after a sync load: every arrival logged (finding the join jitter)

namespace coop
{
	struct TIME_PAIR
	{
		UINT32	uiReal;		// Rh
		UINT32	uiTac;		// Th
	};

	struct STEP_KNOT
	{
		UINT32	uiTac;		// Th
		UINT32	uiSteps;	// Nh
	};

	struct ARRIVAL
	{
		UINT32	uiLocal;	// local GetTickCount at arrival
		INT32	iSample;	// (local - Rh) - guiSampleBase
	};

	// Host.
	static UINT32					guiHostTac = 0;
	static UINT32					guiHostLastOverhead = 0;
	static BOOLEAN					gfHostOverheadSeen = FALSE;
	static UINT32					guiLastTickTac = 0;
	static UINT32					guiLastTickTime = 0;
	static BOOLEAN					gfTickSent = FALSE;
	static UINT32					guiHostSteps = 0;		// Nh
	static BOOLEAN					gfHostStopSent = FALSE;	// the stop TICK for this stop went out

	// Client.
	static std::deque<TIME_PAIR>	gPairs;
	static TIME_PAIR				gLastPair = { 0, 0 };	// the two newest pairs received
	static TIME_PAIR				gPrevPair = { 0, 0 };
	static UINT32					guiPairCount = 0;
	static BOOLEAN					gfCatchingUp = FALSE;
	static std::deque<ARRIVAL>		gArrivals;
	static BOOLEAN					gfHaveBase = FALSE;
	static UINT32					guiSampleBase = 0;		// the first sample: the others are relative to it
	static UINT32					guiOffset = 0;			// O
	static UINT32					guiDelay = DELAY_MIN;	// D
	static UINT32					guiLoggedDelay = 0;
	static UINT32					guiJitter = 0;
	static UINT32					guiLastDelayUpdate = 0;
	static UINT32					guiClientTac = 0;		// Tc
	static UINT32					guiClientLastRun = 0;
	static BOOLEAN					gfClientRanOnce = FALSE;
	static UINT32					guiWaitingSince = 0;	// 0: not waiting
	static BOOLEAN					gfWaitLogged = FALSE;
	static UINT32					guiWaitStartTac = 0;
	static UINT32					guiFrameTime = 0;		// this frame's start
	static BOOLEAN					gfFrameStalled = TRUE;	// the frame before took longer than FRAME_STALL
	static UINT32					guiResumeTime = 0;		// local time this client read the network again after its last stall
	static BOOLEAN					gfResumeValid = FALSE;
	static UINT32					guiStalledSamples = 0;
	static UINT32					guiSampleLogUntil = 0;	// local time; 0: off
	static std::deque<STEP_KNOT>	gSteps;					// (Th, Nh), in order
	static UINT32					guiClientSteps = 0;		// Nc
	static BOOLEAN					gfStepDue = TRUE;		// this run is a host step
	static BOOLEAN					gfWalkerSeen = FALSE;	// a delay-0 soldier walked in this run
	static BOOLEAN					gfWalkerLastRun = FALSE;
	// Diagnostic, per pace line (Coop.cpp): runs with a delay-0 walker, of them host steps, the largest lag.
	static UINT32					guiWalkerRuns = 0;
	static UINT32					guiWalkerSteps = 0;
	static UINT32					guiMaxStepLag = 0;

	// Both: the step cap (header comment).
	static UINT32					gauiStepSamples[ STEP_SAMPLES ];
	static UINT32					guiStepSampleCount = 0;
	static UINT32					guiStepSampleNext = 0;
	// Client: waiting for the host, the soldiers' animation timers stand still. Read by the timer thread.
	static volatile BOOLEAN			gfAnimTimersFrozen = FALSE;

	BOOLEAN AnimTimersFrozen()
	{
		return gfAnimTimersFrozen;
	}

	// uiStep: ms since the last counted call. Returns the tactical time it is worth.
	static UINT32 CappedStep( UINT32 uiStep )
	{
		UINT32 uiCap = FRAME_CAP;
		if ( guiStepSampleCount > 0 )
		{
			UINT32 auiSorted[ STEP_SAMPLES ];
			memcpy( auiSorted, gauiStepSamples, guiStepSampleCount * sizeof( UINT32 ) );
			std::sort( auiSorted, auiSorted + guiStepSampleCount );
			uiCap = 2 * auiSorted[ guiStepSampleCount / 2 ];
			uiCap = uiCap < STEP_CAP_MIN ? STEP_CAP_MIN : ( uiCap > FRAME_CAP ? FRAME_CAP : uiCap );
		}
		gauiStepSamples[ guiStepSampleNext ] = uiStep < FRAME_CAP ? uiStep : FRAME_CAP;
		guiStepSampleNext = ( guiStepSampleNext + 1 ) % STEP_SAMPLES;
		if ( guiStepSampleCount < STEP_SAMPLES )
			guiStepSampleCount++;
		return uiStep < uiCap ? uiStep : uiCap;
	}

	static BOOLEAN HostSendsTicks()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	UINT32 PlaybackLocalTac()
	{
		return IsHost() ? guiHostTac : guiClientTac;
	}

	UINT32 PlaybackLocalSteps()
	{
		return IsHost() ? guiHostSteps : guiClientSteps;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: offset, delay, playback point

	static void UpdateDelay( UINT32 uiNow )
	{
		while ( gArrivals.size() > 1 && uiNow - gArrivals.front().uiLocal > SAMPLE_WINDOW )
			gArrivals.pop_front();
		if ( gArrivals.empty() )
			return;

		std::vector<INT32> samples;
		samples.reserve( gArrivals.size() );
		for ( size_t i = 0; i < gArrivals.size(); i++ )
			samples.push_back( gArrivals[i].iSample );
		INT32 iMin = *std::min_element( samples.begin(), samples.end() );
		size_t uiP90 = ( samples.size() * 9 ) / 10;
		if ( uiP90 >= samples.size() )
			uiP90 = samples.size() - 1;
		std::nth_element( samples.begin(), samples.begin() + uiP90, samples.end() );

		guiOffset = guiSampleBase + (UINT32)iMin;
		guiJitter = (UINT32)( samples[ uiP90 ] - iMin );
		UINT32 uiTarget = TICK_INTERVAL + guiJitter + DELAY_MARGIN;
		uiTarget = uiTarget < DELAY_MIN ? DELAY_MIN : uiTarget > DELAY_MAX ? DELAY_MAX : uiTarget;
		if ( uiTarget > guiDelay + DELAY_SLEW )
			guiDelay += DELAY_SLEW;
		else if ( uiTarget + DELAY_SLEW < guiDelay )
			guiDelay -= DELAY_SLEW;
		else
			guiDelay = uiTarget;

		INT32 iChange = (INT32)guiDelay - (INT32)guiLoggedDelay;
		if ( guiLoggedDelay == 0 || iChange > DELAY_LOG_STEP || iChange < -DELAY_LOG_STEP )
		{
			Log( "client: playback delay %u ms (jitter %u ms, %u samples, %u not timed: held back by a stall here)", guiDelay, guiJitter,
				(UINT32)gArrivals.size(), guiStalledSamples );
			guiLoggedDelay = guiDelay;
		}
	}

	// Once per frame, before the network is read: a message is timed when this client reads it, so after a long
	// frame of its own (a load, a save, a hitch) the time of the messages read now says nothing about the network
	// (after a join the jitter came out at 2127 ms and the delay stayed at its maximum).
	// Nor does the time of messages the host sent while this client stood still, even when they arrive later: the
	// host's ENet holds reliable messages back while the client sends no acks, and releases them once its acks come
	// again, a frame or more after the stall (seen in the arrival log after a sync load: ~50 messages sent
	// during the 2.4 s load arrived together 23 ms after it, in a normal frame, samples 25-2389 ms). So a message is
	// not timed if it could have reached this client (sent at Rh, earliest arrival Rh + O) before it read again.
	void PlaybackFrame()
	{
		UINT32 uiNow = GetTickCount();
		gfFrameStalled = guiFrameTime == 0 || uiNow - guiFrameTime > FRAME_STALL;
		guiFrameTime = uiNow;
		if ( gfFrameStalled )
		{
			guiResumeTime = uiNow;
			gfResumeValid = TRUE;
		}
	}

	// Sent before this client could read again after its last stall (above).
	static BOOLEAN HeldBackByStall( const CoopReader &msg )
	{
		return gfFrameStalled || ( gfHaveBase && gfResumeValid && (INT32)( msg.RealTime() + guiOffset - guiResumeTime ) < 0 );
	}

	void PlaybackHostSample( const CoopReader &msg )
	{
		UINT32 uiNow = GetTickCount();
		UINT32 uiSample = uiNow - msg.RealTime();

		if ( guiSampleLogUntil != 0 )
		{
			if ( (INT32)( guiSampleLogUntil - uiNow ) > 0 )
				Log( "client: arrival seq %u %s, sent at host %u (tac %u), arrived %u, sample %d, frame %u ms in%s", msg.Seq(),
					MsgTypeName( msg.Type() ), msg.RealTime(), msg.TacTime(), uiNow, gfHaveBase ? (INT32)( uiSample - guiSampleBase ) : 0,
					uiNow - guiFrameTime, HeldBackByStall( msg ) ? ", held back by a stall here (not timed)" : "" );
			else
				guiSampleLogUntil = 0;
		}
		if ( HeldBackByStall( msg ) )
			guiStalledSamples++;
		else
		{
			if ( !gfHaveBase )
			{
				gfHaveBase = TRUE;
				guiSampleBase = uiSample;
				guiOffset = uiSample;
			}
			ARRIVAL arrival = { uiNow, (INT32)( uiSample - guiSampleBase ) };
			gArrivals.push_back( arrival );
		}

		// In order (one reliable channel); a pair that goes back is ignored.
		if ( gPairs.empty() || ( (INT32)( msg.RealTime() - gPairs.back().uiReal ) >= 0 && (INT32)( msg.TacTime() - gPairs.back().uiTac ) >= 0 ) )
		{
			TIME_PAIR pair = { msg.RealTime(), msg.TacTime() };
			gPairs.push_back( pair );
			if ( pair.uiReal != gLastPair.uiReal )
			{
				gPrevPair = gLastPair;
				gLastPair = pair;
				guiPairCount++;
			}
		}
		if ( gSteps.empty() || (INT32)( msg.TacTime() - gSteps.back().uiTac ) > 0 )
		{
			STEP_KNOT knot = { msg.TacTime(), msg.Steps() };
			gSteps.push_back( knot );
		}
		else if ( msg.TacTime() == gSteps.back().uiTac && (INT32)( msg.Steps() - gSteps.back().uiSteps ) > 0 )
			gSteps.back().uiSteps = msg.Steps();

		if ( uiNow - guiLastDelayUpdate >= DELAY_UPDATE_INTERVAL || guiLoggedDelay == 0 )
		{
			guiLastDelayUpdate = uiNow;
			UpdateDelay( uiNow );
		}
	}

	// P: the host's tactical time to be shown now. No pair due yet: Tc (nothing to play).
	static UINT32 PlaybackPoint( UINT32 uiNow )
	{
		if ( !gfHaveBase || gPairs.empty() )
			return guiClientTac;

		UINT32 uiR = uiNow - guiOffset - guiDelay;

		while ( gPairs.size() > 1 && (INT32)( gPairs[1].uiReal - uiR ) <= 0 )
			gPairs.pop_front();
		const TIME_PAIR &k = gPairs.front();
		if ( (INT32)( k.uiReal - uiR ) > 0 )
			return guiClientTac;
		if ( gPairs.size() == 1 )
		{
			// Past the newest pair: go on while the host ran between its last two pairs (tactical time grew at least
			// half as fast as real time).
			UINT32 uiRealStep = gLastPair.uiReal - gPrevPair.uiReal;
			BOOLEAN fRunning = guiPairCount >= 2 && uiRealStep > 0 && ( gLastPair.uiTac - gPrevPair.uiTac ) * 2 >= uiRealStep;
			if ( !fRunning )
				return k.uiTac;
			UINT32 uiPast = uiR - k.uiReal;
			return k.uiTac + ( uiPast < EXTRAPOLATE_MAX ? uiPast : EXTRAPOLATE_MAX );
		}

		const TIME_PAIR &n = gPairs[1];
		UINT32 uiSpan = n.uiReal - k.uiReal;
		if ( uiSpan == 0 )
			return k.uiTac;
		return k.uiTac + (UINT32)( (UINT64)( n.uiTac - k.uiTac ) * ( uiR - k.uiReal ) / uiSpan );
	}

	// N(Tc): the host's run count at the client's tactical time. FALSE: no knot yet. Two knots are kept at least, for
	// the rate past the newest one.
	static BOOLEAN HostStepsAt( UINT32 uiTac, UINT32 &uiSteps )
	{
		while ( gSteps.size() > 2 && (INT32)( gSteps[1].uiTac - uiTac ) <= 0 )
			gSteps.pop_front();
		if ( gSteps.empty() )
			return FALSE;

		const STEP_KNOT &a = gSteps[0];
		if ( gSteps.size() == 1 || (INT32)( uiTac - a.uiTac ) <= 0 )
		{
			uiSteps = a.uiSteps;
			return TRUE;
		}
		const STEP_KNOT &b = gSteps[1];
		UINT32 uiSpan = b.uiTac - a.uiTac;		// > 0: knots grow in Th
		UINT32 uiPast = uiTac - a.uiTac;
		if ( (INT32)( uiTac - b.uiTac ) > 0 )	// past the newest knot (only two are left)
			uiPast = uiSpan + ( uiTac - b.uiTac < EXTRAPOLATE_MAX ? uiTac - b.uiTac : EXTRAPOLATE_MAX );
		uiSteps = a.uiSteps + (UINT32)( (UINT64)( b.uiSteps - a.uiSteps ) * uiPast / uiSpan );
		return TRUE;
	}

	// Client, once per run after Tc moved: is this run a host step?
	static void ClientStepRun()
	{
		UINT32 uiHost = 0;
		if ( !HostStepsAt( guiClientTac, uiHost ) )
		{
			gfStepDue = TRUE;
			gfWalkerLastRun = gfWalkerSeen = FALSE;
			return;
		}
		if ( !gfWalkerSeen )
			guiClientSteps = uiHost;		// nobody to keep in step: in step
		gfWalkerLastRun = gfWalkerSeen;
		gfWalkerSeen = FALSE;

		INT32 iLag = (INT32)( uiHost - guiClientSteps );
		gfStepDue = iLag > 0;
		if ( gfStepDue )
			guiClientSteps++;
		if ( gfWalkerLastRun && iLag > (INT32)guiMaxStepLag )
			guiMaxStepLag = (UINT32)iLag;
	}

	BOOLEAN PlaybackStepDue()
	{
		if ( !ClientSkipsHostLogic() )
			return TRUE;
		if ( !gfWalkerSeen )
		{
			gfWalkerSeen = TRUE;
			guiWalkerRuns++;
			if ( gfStepDue )
				guiWalkerSteps++;
		}
		return gfStepDue;
	}

	std::string PlaybackStepStatus()
	{
		if ( guiWalkerRuns == 0 )
			return "";
		char sText[ 128 ];
		_snprintf( sText, sizeof( sText ), "unseen walkers: %u runs, %u host steps, lag up to %u", guiWalkerRuns, guiWalkerSteps,
			guiMaxStepLag );
		sText[ sizeof( sText ) - 1 ] = 0;
		guiWalkerRuns = guiWalkerSteps = guiMaxStepLag = 0;
		return sText;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Both: the gate in ExecuteOverhead

	BOOLEAN PlaybackOverhead()
	{
		UINT32 uiNow = GetTickCount();

		if ( IsHost() )
		{
			if ( SyncHostHolding() )
			{
				// A client loads (CoopSync.cpp, the load hold): the host's tactical stands still, as a client's waits: no
				// step counted, the animation timers frozen; the first step after it is not the hold's length.
				gfAnimTimersFrozen = TRUE;
				gfHostOverheadSeen = FALSE;
				return FALSE;
			}
			gfAnimTimersFrozen = FALSE;
			if ( gfHostOverheadSeen )
			{
				guiHostTac += CappedStep( uiNow - guiHostLastOverhead );
			}
			gfHostOverheadSeen = TRUE;
			guiHostLastOverhead = uiNow;
			gfHostStopSent = FALSE;
			guiHostSteps++;
			return TRUE;
		}
		if ( !ClientSkipsHostLogic() )
		{
			gfAnimTimersFrozen = FALSE;
			return TRUE;
		}

		UINT32 uiPoint = PlaybackPoint( uiNow );
		if ( (INT32)( guiClientTac - uiPoint ) >= 0 )
		{
			// Not counted in Tc: the soldiers do not move meanwhile, their animation timers stand still.
			gfAnimTimersFrozen = TRUE;
			guiClientLastRun = uiNow;
			gfClientRanOnce = TRUE;
			if ( guiWaitingSince == 0 )
			{
				guiWaitingSince = uiNow != 0 ? uiNow : 1;		// 0: not waiting
				guiWaitStartTac = guiClientTac;
				gfWaitLogged = FALSE;
			}
			else if ( !gfWaitLogged && uiNow - guiWaitingSince >= WAIT_LOG_TIME )
			{
				Log( "client: waiting for the host at tactical time %u", guiClientTac );
				gfWaitLogged = TRUE;
			}
			return FALSE;
		}
		if ( guiWaitingSince != 0 && gfWaitLogged )
			Log( "client: the host's tactical runs again after %u ms", uiNow - guiWaitingSince );
		guiWaitingSince = 0;
		gfAnimTimersFrozen = FALSE;

		INT32 iBehind = (INT32)( uiPoint - guiClientTac );
		if ( !gfCatchingUp && iBehind > CATCHUP_START )
		{
			gfCatchingUp = TRUE;
			Log( "client: %d ms behind the playback point, catching up", iBehind );
		}
		else if ( gfCatchingUp && iBehind < CATCHUP_STOP )
		{
			gfCatchingUp = FALSE;
			Log( "client: caught up" );
		}

		UINT32 uiStep = gfClientRanOnce ? CappedStep( uiNow - guiClientLastRun ) : 0;
		guiClientTac += gfCatchingUp ? ( uiStep * CATCHUP_RATE ) / 100 : uiStep;
		guiClientLastRun = uiNow;
		gfClientRanOnce = TRUE;
		ClientStepRun();
		return TRUE;
	}

	UINT32 PlaybackRate()
	{
		return ClientSkipsHostLogic() && gfCatchingUp ? CATCHUP_RATE : 100;
	}

	BOOLEAN PlaybackClientWaiting( UINT32 uiForMs )
	{
		return ClientSkipsHostLogic() && guiWaitingSince != 0 && GetTickCount() - guiWaitingSince >= uiForMs;
	}

	UINT32 PlaybackClientTac()
	{
		return guiClientTac;
	}

	void PlaybackSetClientTac( UINT32 uiTac )
	{
		Log( "client: tactical time set to %u (was %u)", uiTac, guiClientTac );
		guiClientTac = uiTac;
		gfClientRanOnce = FALSE;
		guiWaitingSince = 0;
		gfAnimTimersFrozen = FALSE;
		gfCatchingUp = FALSE;
		gfWalkerSeen = FALSE;		// Nc is set to N(Tc) on the next run

		// Before the load the reliable channel carried the savegame: messages queued behind it measure the transfer,
		// not the network (jitter ~1600 ms, the delay climbed to 350 ms after a join).
		gArrivals.clear();
		guiLoggedDelay = 0;
		guiSampleLogUntil = GetTickCount() + SAMPLE_LOG_TIME;
	}

	// Back in tactical after being away: the host's state was applied on arrival, so Tc
	// jumps to the playback point; the catch-up's fast play would replay the whole time away.
	void PlaybackJumpToPoint()
	{
		if ( !ClientSkipsHostLogic() )
			return;
		UINT32 uiPoint = PlaybackPoint( GetTickCount() );
		if ( (INT32)( uiPoint - guiClientTac ) > 0 )
		{
			Log( "client: tactical time jumps to the playback point %u (was %u, %u ms behind)", uiPoint, guiClientTac, uiPoint - guiClientTac );
			guiClientTac = uiPoint;
		}
		gfClientRanOnce = FALSE;
		guiWaitingSince = 0;
		gfAnimTimersFrozen = FALSE;
		gfCatchingUp = FALSE;
		gfWalkerSeen = FALSE;		// Nc is set to N(Tc) on the next run
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	void PlaybackUpdate()
	{
		UINT32 uiNow = GetTickCount();

		if ( IsHost() )
		{
			BOOLEAN fStopped = gfHostOverheadSeen && !gfHostStopSent && uiNow - guiHostLastOverhead >= STOP_TIME;
			if ( HostSendsTicks() && ( !gfTickSent || fStopped || ( guiHostTac != guiLastTickTac && uiNow - guiLastTickTime >= TICK_INTERVAL ) ) )
			{
				if ( fStopped )
					gfHostStopSent = TRUE;
				CoopWriter msg( COOP_MSG_TICK, NextSeq() );
				SendToClients( msg );
				guiLastTickTac = guiHostTac;
				guiLastTickTime = uiNow;
				gfTickSent = TRUE;
			}
			return;
		}

		if ( !ClientSkipsHostLogic() || SyncClientBusy() )
			return;
		UINT32 uiPoint = PlaybackPoint( uiNow );
		if ( (INT32)( uiPoint - guiClientTac ) > JUMP_TIME )
		{
			Log( "client: %u ms behind the host's playback point, jumping to tactical time %u", uiPoint - guiClientTac, uiPoint );
			guiClientTac = uiPoint;
			gfClientRanOnce = FALSE;
			gfCatchingUp = FALSE;
			gfWalkerSeen = FALSE;
		}
	}

	std::string PlaybackStatus()
	{
		char sText[ 128 ];
		if ( IsHost() )
			_snprintf( sText, sizeof( sText ), "tactical time %u", guiHostTac );
		else
			_snprintf( sText, sizeof( sText ), "tactical time %u, playback point %u, delay %u ms, jitter %u ms", guiClientTac,
				PlaybackPoint( GetTickCount() ), guiDelay, guiJitter );
		sText[ sizeof( sText ) - 1 ] = 0;
		return sText;
	}

	void PlaybackStop()
	{
		gfTickSent = FALSE;
		gfHostStopSent = FALSE;
		gPairs.clear();
		gArrivals.clear();
		gfHaveBase = FALSE;
		guiLoggedDelay = 0;
		guiFrameTime = 0;
		gfFrameStalled = TRUE;
		guiStalledSamples = 0;
		gfResumeValid = FALSE;
		guiPairCount = 0;
		gfCatchingUp = FALSE;
		guiDelay = DELAY_MIN;
		gfClientRanOnce = FALSE;
		guiWaitingSince = 0;
		gfAnimTimersFrozen = FALSE;
		guiStepSampleCount = guiStepSampleNext = 0;
		gSteps.clear();
		guiHostSteps = 0;
		guiClientSteps = 0;
		gfStepDue = TRUE;
		gfWalkerSeen = gfWalkerLastRun = FALSE;
		guiWalkerRuns = guiWalkerSteps = guiMaxStepLag = 0;
	}
}
