#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Dialogue Control.h"
#include "jascreens.h"
#include "Map Information.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Tactical Placement GUI.h"
#include "worlddef.h"

// Merc quotes and battle sounds from the host.
//
// Quotes: every quote, held battle sound and special event goes through one queue: six functions of
// Tactical/Dialogue Control.cpp push on ghDialogueQ, and each calls DialogueQueued first.
// - Client: its own items are refused (the engine's quote logic is host logic: who says what, the "said once" flags,
//   the last quote said), except battle sounds held back while the merc talks (DoMercBattleSound queues them: they
//   come from a battle sound the client was allowed to play, below). Each refusal is logged; the first one from a
//   place with the queue function and the return addresses above it (offsets from the exe's start;
//   tools/coop_symbolize.sh names them), so a run lists every client path that tried.
// - Host: a plain speech item of the tactical UI (no special event) goes out as QUOTE: profile, quote, from-soldier,
//   delayed. A result of the moment in the playback queue at the host's time (not kept for a sync), sent at the end
//   of the frame after the sight changes and state groups (the quote may follow from who sees whom). Other items
//   stay on the host: special events (item gifts, NPC triggers, actions: their results reach the clients as SLOT,
//   ITEM_ADD, MOVE, ANIM), NPC talk-panel quotes (NPC dialogue for clients comes later), other screens' quotes.
//   Each kind not sent is logged once.
// - Client apply: CharacterDialogue with the client's face of that merc, allowed through the gate for that one push
//   (the Lua reactions it starts are refused quietly: the host sends the ones it queues). The client's queue then
//   shows, plays and times it as in single player.
// Not by replaying SaySeenQuote, which may pick another quote on the client.
//
// Battle sounds (grunts, screams, curses; any soldier, enemies too): every one goes through
// SOLDIERTYPE::DoMercBattleSound, which calls BattleSound first. Most come from host-only logic (combat results,
// items, doors, deaths, turns: ~145 call sites), so the host sends each as BATTLE_SOUND (soldier,
// sound), in order with the quotes. The client plays only those (DoMercBattleSound: it plays the sound, or holds it
// in the dialogue queue while the merc talks, as the host did) and refuses its own, logged like the quotes. Local
// on each side (engine call sites marked with coop::LocalSound): UI acknowledgements of the player who clicked, the
// animation sound codes a client runs itself (727, 732, 766 in AdjustToNextAnimationFrame; code 497, the death
// sound, is held on a client, so the host sends it), autoresolve. The UI's direct InternalDoMercBattleSound calls
// (Handle UI.cpp) and the held items HandleDialogue plays do not pass the gate.

// Engine function without a header (Tactical/Dialogue Control.cpp).
BOOLEAN IsMercSayingDialogue( UINT8 ubProfileID );

#define CALLER_FRAMES		5

namespace coop
{
	struct QUOTE			// or a battle sound (usType)
	{
		UINT16	usType;			// COOP_MSG_QUOTE or COOP_MSG_BATTLE_SOUND
		UINT8	ubProfile;		// QUOTE
		UINT16	usQuote;		// QUOTE: the quote; BATTLE_SOUND: the sound
		UINT8	ubFromSoldier;
		UINT8	ubDelayed;
		UINT8	ubOwnFace;		// the host's face index was the merc's own one
		UINT16	usID;			// BATTLE_SOUND: the soldier
		UINT32	uiUnique;
		UINT32	uiSoundBefore;	// BATTLE_SOUND: the soldier's battle sound handle before (did the host play it?)
		UINT8	ubKind;			// BATTLE_SOUND: 0 DoMercBattleSound; 1 a dialogue item with the sound (DO_BATTLE_SND)
		UINT32	uiDelay;		// BATTLE_SOUND kind 1: the item's delay (ms)
	};

	// Host.
	static std::vector<QUOTE>			gQuotes;
	static std::map<UINT64, UINT32>		gNotSent;		// (handler << 32 | special flag) -> count

	// Client.
	static UINT32						guiAllow = 0;		// 1: the next push is the host's quote; 2: applying it
	static std::map<std::string, UINT32>	gRefused;		// place -> count
	static UINT32						guiRefusedTotal = 0;
	static UINT32						guiQuietTotal = 0;
	static BOOLEAN						gfApplyingSound = FALSE;
	// applied quotes not yet seen playing (profile << 16 | quote), to log when each starts and on which
	// screen (the map screen shows the talking face in its character panel, HandleTacticalSpeechUI).
	static std::vector<UINT32>			gSpeaking;

	// Both.
	static UINT32						guiLocal = 0;		// inside a LocalSound

	static BOOLEAN HostSends()
	{
		return IsHost() && SessionIsConnected() && !ClientPlayerIDs().empty();
	}

	static __declspec(noinline) std::string Callers()
	{
		void	*frames[ CALLER_FRAMES ];
		UINT32	uiBase = (UINT32)(size_t)GetModuleHandle( NULL );
		// Skip this function, ClientRefused and the gate: the first frame is in the engine function that called the gate
		// (a queue function, DoMercBattleSound), the next in its caller.
		USHORT	usCount = CaptureStackBackTrace( 3, CALLER_FRAMES, frames, NULL );
		std::string sText;

		for ( USHORT i = 0; i < usCount; i++ )
		{
			char zFrame[16];
			_snprintf( zFrame, sizeof(zFrame), " +%08x", (UINT32)(size_t)frames[i] - uiBase );
			zFrame[ sizeof(zFrame) - 1 ] = '\0';
			sText += zFrame;
		}
		return sText;
	}

	// Client: a refused quote or battle sound; the first from a place (what, the engine function and its callers) with
	// the return addresses above the gate. Not inlined: Callers counts frames (Callers, this, the gate).
	static __declspec(noinline) void ClientRefused( const char *pKind, const char *pWhat, const char *pPlace )
	{
		std::string	sKey = std::string( pKind ) + ", " + pPlace + ", callers" + Callers();
		UINT32		&uiCount = gRefused[ sKey ];
		uiCount++;
		guiRefusedTotal++;
		if ( uiCount == 1 )
			Log( "client: %s refused (first from here): %s, %s", pKind, pWhat, sKey.c_str() + strlen( pKind ) + 2 );
		else
			Log( "client: %s refused: %s, %s (%u times from here)", pKind, pWhat, pPlace, uiCount );
	}

	// A host line applied by another module (CoopTalk.cpp's TALK LINE): the next push passes the gate, the Lua reactions
	// it starts are refused quietly, as for QUOTE.
	BOOLEAN QuotesAllowOne( BOOLEAN fStart )
	{
		if ( fStart )
		{
			guiAllow = 1;
			return TRUE;
		}
		BOOLEAN fPushed = guiAllow == 2;
		guiAllow = 0;
		return fPushed;
	}

	// The away host (on its map screen or laptop while others play the sector): its quotes
	// and battle sounds go to the clients as before, but are not queued or played here. Logged once per kind.
	static BOOLEAN HostAwayQuiet( const char *pWhat, UINT32 uiProfile, UINT32 uiNum )
	{
		if ( !StrategicHostBackground() )
			return FALSE;
		static std::map<std::string, UINT32> counts;
		if ( counts[ pWhat ]++ == 0 )
			Log( "host: away, %s not queued here (first of its kind; profile %u, %u)", pWhat, uiProfile, uiNum );
		return TRUE;
	}

	// Not inlined (the build links with whole-program optimisation): ClientRefused counts frames from here.
	__declspec(noinline) BOOLEAN DialogueQueued( const char *pFunction, UINT8 ubCharacterNum, UINT16 usQuoteNum, INT32 iFaceIndex,
		UINT8 bUIHandlerID, BOOLEAN fFromSoldier, BOOLEAN fDelayed, UINT32 uiSpecialEventFlag, UINT32 uiData1, UINT32 uiData2 )
	{
		if ( bUIHandlerID == DIALOGUE_SHOPKEEPER_UI )
			return TRUE;		// the dealer's words and boxes in this player's own shop
		if ( IsClient() )
		{
			if ( guiAllow == 1 )
			{
				guiAllow = 2;
				return TRUE;
			}
			if ( guiAllow == 2 )
			{
				guiQuietTotal++;		// pushed while the host's quote is applied (Lua reactions)
				return FALSE;
			}
			if ( uiSpecialEventFlag == DIALOGUE_SPECIAL_EVENT_DO_BATTLE_SND )
				return TRUE;
			// The laptop's talk is this player's own screen (laptop browsing is local; the host never sends these): a
			// merc in an A.I.M. call (DIALOGUE_CONTACTPAGE_UI) and Speck on M.E.R.C. (DIALOGUE_SPECK_CONTACT_PAGE_UI).
			// Refused, StartSpeckTalking asserted (mercs.cpp:1392; seen when the client opened M.E.R.C.)
			// and A.I.M. mercs stayed silent on a client.
			if ( uiSpecialEventFlag == 0 && ( bUIHandlerID == DIALOGUE_CONTACTPAGE_UI || bUIHandlerID == DIALOGUE_SPECK_CONTACT_PAGE_UI ) )
				return TRUE;

			// Skyrider's answers to this player's clicks on the map (no strategic event runs here), and the host's SKYRIDER_LINE.
			if ( uiSpecialEventFlag == 0 && bUIHandlerID == DIALOGUE_EXTERNAL_NPC_UI && ubCharacterNum == SKYRIDER && guiCurrentScreen == MAP_SCREEN )
				return TRUE;

			char zWhat[48];
			_snprintf( zWhat, sizeof(zWhat), "profile %u quote %u", (UINT32)ubCharacterNum, (UINT32)usQuoteNum );
			zWhat[ sizeof(zWhat) - 1 ] = '\0';
			char zPlace[64];
			_snprintf( zPlace, sizeof(zPlace), "%s, flag %08x, handler %u", pFunction, uiSpecialEventFlag, (UINT32)bUIHandlerID );
			zPlace[ sizeof(zPlace) - 1 ] = '\0';
			ClientRefused( "quote", zWhat, zPlace );
			return FALSE;
		}

		// a pre-battle quote or the map screen entry asked under the host's running laptop.
		if ( IsHost() && LaptopClockRuns() && ( uiSpecialEventFlag & ( DIALOGUE_SPECIAL_EVENT_BEGINPREBATTLEINTERFACE | DIALOGUE_SPECIAL_EVENT_ENTER_MAPSCREEN ) ) )
			LaptopMustLeave( ( uiSpecialEventFlag & DIALOGUE_SPECIAL_EVENT_BEGINPREBATTLEINTERFACE ) ? "the pre-battle panel" : "a map screen event" );
		if ( !HostSends() )
			return TRUE;
		// the pre-battle quote is one item with a special event that also speaks (HandleDialogue:
		// "if ( QItem.uiSpecialEventFlag & DIALOGUE_SPECIAL_EVENT_BEGINPREBATTLEINTERFACE ) { ... ExecuteCharacterDialogue(";
		// HandleImportantPBIQuote, Strategic Movement.cpp). Its quote goes out as a plain QUOTE; the event (the panel) stays here.
		BOOLEAN fBattleQuote = ( uiSpecialEventFlag == DIALOGUE_SPECIAL_EVENT_BEGINPREBATTLEINTERFACE );
		// The "I see something" line (fov.cpp, Overhead.cpp: items spotted) is one item with the locator's slide: the
		// line goes out as a plain QUOTE, the slide goes to the finder's player only (MercCamera, Dialogue Control.cpp).
		BOOLEAN fItemQuote = ( uiSpecialEventFlag == DIALOGUE_SPECIAL_EVENT_SIGNAL_ITEM_LOCATOR_START );
		if ( fBattleQuote )
			Log( "host: the pre-battle quote (profile %u quote %u) goes out as a QUOTE; its panel event stays here", (UINT32)ubCharacterNum, (UINT32)usQuoteNum );
		// (Before, the locker's "found items" sound played on the host only.) A battle sound
		// queued as a dialogue item (DO_BATTLE_SND: Interactive Tiles.cpp's container finds, the radio) plays when the
		// dialogue queue reaches it (InternalDoMercBattleSound, not the gated DoMercBattleSound). It goes to the clients
		// as that item (BATTLE_SOUND kind 1): they queue the same item. DoMercBattleSound's own queued item (the merc
		// talks) is sent by BattleSound already (LocalSound around it).
		if ( uiSpecialEventFlag == DIALOGUE_SPECIAL_EVENT_DO_BATTLE_SND && bUIHandlerID == DIALOGUE_TACTICAL_UI && guiLocal == 0 )
		{
			SOLDIERTYPE *pSound = FindSoldierByProfileID( ubCharacterNum, TRUE );
			if ( pSound != NULL && uiData1 < NUM_MERC_BATTLE_SOUNDS && gfWorldLoaded && pSound->bInSector && SoldiersClientsHave( pSound ) )
			{
				QUOTE q;
				q.usType = COOP_MSG_BATTLE_SOUND;
				q.ubProfile = ubCharacterNum;
				q.usQuote = (UINT16)uiData1;
				q.ubFromSoldier = 0;
				q.ubDelayed = 0;
				q.ubOwnFace = 0;
				q.usID = (UINT16)pSound->ubID;
				q.uiUnique = pSound->uiUniqueSoldierIdValue;
				q.uiSoundBefore = pSound->uiBattleSoundID;
				q.ubKind = 1;
				q.uiDelay = uiData2;
				gQuotes.push_back( q );
			}
			return !HostAwayQuiet( pFunction, ubCharacterNum, uiData1 );	// sent, not queued here
		}
		if ( uiSpecialEventFlag == 0 && bUIHandlerID == DIALOGUE_EXTERNAL_NPC_UI && ubCharacterNum == SKYRIDER )
		{
			SkyriderHostLine( usQuoteNum );
			return TRUE;
		}
		if ( bUIHandlerID != DIALOGUE_TACTICAL_UI || ( uiSpecialEventFlag != 0 && !fBattleQuote && !fItemQuote ) )
		{
			UINT32 &uiCount = gNotSent[ ( (UINT64)bUIHandlerID << 32 ) | uiSpecialEventFlag ];
			if ( uiCount++ == 0 )
				Log( "host: dialogue item not sent (first of its kind): %s, profile %u quote %u, handler %u, flag %08x",
					pFunction, (UINT32)ubCharacterNum, (UINT32)usQuoteNum, (UINT32)bUIHandlerID, uiSpecialEventFlag );
			return TRUE;
		}

		SOLDIERTYPE	*pSoldier = FindSoldierByProfileID( ubCharacterNum, TRUE );
		QUOTE		q;
		q.usType = COOP_MSG_QUOTE;
		q.usID = 0;
		q.uiUnique = 0;
		q.uiSoundBefore = 0;
		q.ubProfile = ubCharacterNum;
		q.usQuote = usQuoteNum;
		q.ubFromSoldier = fFromSoldier ? 1 : 0;
		q.ubDelayed = fDelayed ? 1 : 0;
		q.ubOwnFace = pSoldier != NULL && iFaceIndex >= 0 && pSoldier->iFaceIndex == iFaceIndex ? 1 : 0;
		gQuotes.push_back( q );
		// The away host: sent, not queued here. The locator's line stays queued: its event
		// clears fLockItemLocators (Dialogue Control.cpp), dropping it would lock every later locator.
		return fItemQuote || fBattleQuote || !HostAwayQuiet( pFunction, ubCharacterNum, usQuoteNum );
	}

	// Host and client: the battle-sound gate.
	__declspec(noinline) BOOLEAN BattleSound( SOLDIERTYPE *pSoldier, UINT8 ubBattleSoundID )
	{
		if ( pSoldier == NULL || guiLocal > 0 )
			return TRUE;
		if ( IsClient() )
		{
			if ( gfApplyingSound )
				return TRUE;
			char zWhat[48];
			_snprintf( zWhat, sizeof(zWhat), "soldier %u sound %u", (UINT32)(UINT16)pSoldier->ubID, (UINT32)ubBattleSoundID );
			zWhat[ sizeof(zWhat) - 1 ] = '\0';
			ClientRefused( "battle sound", zWhat, "DoMercBattleSound" );
			return FALSE;
		}
		if ( !HostSends() || !gfWorldLoaded || !pSoldier->bInSector || !SoldiersClientsHave( pSoldier ) )
			return TRUE;
		QUOTE q;
		q.usType = COOP_MSG_BATTLE_SOUND;
		q.ubProfile = 0;
		q.usQuote = ubBattleSoundID;
		q.ubFromSoldier = 0;
		q.ubDelayed = 0;
		q.ubOwnFace = 0;
		q.usID = (UINT16)pSoldier->ubID;
		q.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		q.uiSoundBefore = pSoldier->uiBattleSoundID;
		q.ubKind = 0;
		q.uiDelay = 0;
		gQuotes.push_back( q );
		return !HostAwayQuiet( "DoMercBattleSound", pSoldier->ubProfile, ubBattleSoundID );
	}

	LocalSound::LocalSound()	{ guiLocal++; }
	LocalSound::~LocalSound()	{ guiLocal--; }

	static void HostSendQuotes()
	{
		if ( gQuotes.empty() )
			return;
		if ( !HostSends() )
		{
			gQuotes.clear();
			return;
		}

		// Who sees whom first, and the state groups: send order = host order.
		WorldFlushSight();
		GroupsFlush( "QUOTE" );

		for ( size_t i = 0; i < gQuotes.size(); i++ )
		{
			const QUOTE	&q = gQuotes[i];
			UINT32		uiSeq = NextSeq();
			CoopWriter	msg( q.usType, uiSeq );

			if ( q.usType == COOP_MSG_BATTLE_SOUND )
			{
				msg.U16( q.usID );
				msg.U32( q.uiUnique );
				msg.U8( (UINT8)q.usQuote );
				msg.U8( q.ubKind );
				msg.U32( q.uiDelay );
				// Diagnostic: whether the host's engine started it (a new battle sound handle; it also skips some, held
				// ones start later). The test compares this with the client's line.
				SOLDIERTYPE	*pSoldier = WorldSoldier( q.usID, q.uiUnique );
				BOOLEAN		fPlayed = pSoldier != NULL && pSoldier->uiBattleSoundID != q.uiSoundBefore;
				BOOLEAN		fHeld = !fPlayed && pSoldier != NULL && pSoldier->ubProfile != NO_PROFILE && IsMercSayingDialogue( pSoldier->ubProfile );
				if ( q.ubKind == 1 )
					Log( "host: seq %u BATTLE_SOUND soldier %u sound %u: a dialogue item (delay %u ms), queued here", uiSeq, (UINT32)q.usID,
						(UINT32)q.usQuote, q.uiDelay );
				else
					Log( "host: seq %u BATTLE_SOUND soldier %u sound %u: %s here", uiSeq, (UINT32)q.usID, (UINT32)q.usQuote,
						fPlayed ? "played" : fHeld ? "held (merc talks)" : "not played" );
			}
			else
			{
				msg.U8( q.ubProfile );
				msg.U16( q.usQuote );
				msg.U8( q.ubFromSoldier );
				msg.U8( q.ubDelayed );
				msg.U8( q.ubOwnFace );
				Log( "host: seq %u QUOTE profile %u quote %u%s%s%s", uiSeq, (UINT32)q.ubProfile, (UINT32)q.usQuote,
					q.ubFromSoldier ? "" : ", not from soldier", q.ubDelayed ? ", delayed" : "", q.ubOwnFace ? "" : ", no own face" );
			}
			SendToClients( msg );
		}
		gQuotes.clear();
	}

	// Client: lines that came while my merc placement screen was open. The game screen runs no dialogue then, and the load
	// that ends the placement empties the queue: they are said after it.
	static std::vector< std::vector<UINT8> >	gHeldLines;

	void QuotesUpdate()
	{
		if ( IsClient() && !gHeldLines.empty() && !gfTacticalPlacementGUIActive && !SyncClientBusy() )
		{
			std::vector< std::vector<UINT8> > lines;
			lines.swap( gHeldLines );
			Log( "client: %u line(s) held during the placement: now", (UINT32)lines.size() );
			for ( size_t i = 0; i < lines.size(); i++ )
			{
				CoopReader msg( lines[i] );
				QuotesClientApply( msg );
			}
		}
		if ( IsHost() )
			HostSendQuotes();
		else if ( IsClient() && !gSpeaking.empty() )
		{
			UINT8 ubProfile = (UINT8)( gSpeaking.front() >> 16 );
			if ( IsMercSayingDialogue( ubProfile ) )
			{
				Log( "client: QUOTE profile %u quote %u speaking on screen %u", (UINT32)ubProfile, gSpeaking.front() & 0xFFFF, guiCurrentScreen );
				gSpeaking.erase( gSpeaking.begin() );
			}
			else if ( gSpeaking.size() > 8 )
			{
				Log( "client: QUOTE profile %u quote %u not seen speaking (8 newer ones wait)", (UINT32)ubProfile, gSpeaking.front() & 0xFFFF );
				gSpeaking.erase( gSpeaking.begin() );
			}
		}
	}

	void QuotesStop()
	{
		if ( IsClient() && guiRefusedTotal + guiQuietTotal > 0 )
			Log( "client: quotes and battle sounds refused: %u from %u places, %u quotes quietly while applying the host's",
				guiRefusedTotal, (UINT32)gRefused.size(), guiQuietTotal );
		gQuotes.clear();
		guiAllow = 0;
		gfApplyingSound = FALSE;
		gSpeaking.clear();
		gHeldLines.clear();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	static void ClientApplyQuote( CoopReader &msg )
	{
		UINT8	ubProfile = msg.U8();
		UINT16	usQuote = msg.U16();
		UINT8	ubFromSoldier = msg.U8();
		UINT8	ubDelayed = msg.U8();
		UINT8	ubOwnFace = msg.U8();

		if ( !msg.OK() || ubProfile >= NUM_PROFILES )
		{
			Log( "client: bad QUOTE from the host" );
			return;
		}

		SOLDIERTYPE	*pSoldier = FindSoldierByProfileID( ubProfile, TRUE );
		INT32		iFace = ubOwnFace && pSoldier != NULL ? pSoldier->iFaceIndex : -1;

		guiAllow = 1;
		BOOLEAN fQueued = CharacterDialogue( ubProfile, usQuote, iFace, DIALOGUE_TACTICAL_UI, ubFromSoldier ? TRUE : FALSE,
			ubDelayed ? TRUE : FALSE );
		BOOLEAN fPushed = guiAllow == 2;
		guiAllow = 0;
		Log( "client: seq %u QUOTE profile %u quote %u, face %d: %s", msg.Seq(), (UINT32)ubProfile, (UINT32)usQuote, iFace,
			fQueued && fPushed ? "queued" : "not queued" );
		if ( fQueued && fPushed )
			gSpeaking.push_back( ( (UINT32)ubProfile << 16 ) | usQuote );
	}

	void HeldSoundPlays( SOLDIERTYPE *pSoldier, UINT32 uiSound )
	{
		if ( IsActive() )
			Log( "%s: held battle sound %u of soldier %u plays now", IsHost() ? "host" : "client", uiSound, (UINT32)pSoldier->ubID );
	}

	// The engine's function, as the host called it: it plays the sound, or holds it while the merc talks.
	static void ClientApplyBattleSound( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubSound = msg.U8();
		UINT8	ubKind = msg.U8();
		UINT32	uiDelay = msg.U32();

		if ( !msg.OK() || ubSound >= NUM_MERC_BATTLE_SOUNDS )
		{
			Log( "client: bad BATTLE_SOUND from the host" );
			return;
		}
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		if ( pSoldier == NULL )
		{
			Log( "client: seq %u BATTLE_SOUND soldier %u sound %u: soldier not here", msg.Seq(), (UINT32)usID, (UINT32)ubSound );
			return;
		}
		if ( ubKind == 1 )
		{
			// The host's dialogue item, queued here the same way (the queue plays it after the delay, or after the merc talks).
			BOOLEAN fQueued = TacticalCharacterDialogueWithSpecialEvent( pSoldier, 0, DIALOGUE_SPECIAL_EVENT_DO_BATTLE_SND, ubSound, uiDelay );
			Log( "client: seq %u BATTLE_SOUND soldier %u sound %u: a dialogue item (delay %u ms), %s", msg.Seq(), (UINT32)usID, (UINT32)ubSound,
				uiDelay, fQueued ? "queued" : "NOT queued" );
			return;
		}
		UINT32 uiBefore = pSoldier->uiBattleSoundID;
		gfApplyingSound = TRUE;
		pSoldier->DoMercBattleSound( ubSound );
		gfApplyingSound = FALSE;
		BOOLEAN fPlayed = pSoldier->uiBattleSoundID != uiBefore;
		BOOLEAN fHeld = !fPlayed && pSoldier->ubProfile != NO_PROFILE && IsMercSayingDialogue( pSoldier->ubProfile );
		Log( "client: seq %u BATTLE_SOUND soldier %u sound %u: %s", msg.Seq(), (UINT32)usID, (UINT32)ubSound,
			fPlayed ? "played" : fHeld ? "held (merc talks)" : "not played" );
	}

	// A line, or a battle sound that is a dialogue item (kind 1), while my placement screen is open.
	static BOOLEAN ClientHoldsLine( CoopReader &msg )
	{
		if ( !gfTacticalPlacementGUIActive || ( msg.Type() != COOP_MSG_QUOTE && msg.Type() != COOP_MSG_BATTLE_SOUND ) )
			return FALSE;
		if ( msg.Type() == COOP_MSG_BATTLE_SOUND )
		{
			CoopReader peek( msg.Data() );
			peek.U16();
			peek.U32();
			peek.U8();
			if ( peek.U8() != 1 )
				return FALSE;
		}
		Log( "client: seq %u line held: my placement screen is open", msg.Seq() );
		gHeldLines.push_back( msg.Data() );
		return TRUE;
	}

	BOOLEAN QuotesClientApply( CoopReader &msg )
	{
		if ( ClientHoldsLine( msg ) )
			return TRUE;
		if ( msg.Type() == COOP_MSG_BATTLE_SOUND )
		{
			ClientApplyBattleSound( msg );
			return TRUE;
		}
		if ( msg.Type() != COOP_MSG_QUOTE )
			return FALSE;
		ClientApplyQuote( msg );
		return TRUE;
	}
}
