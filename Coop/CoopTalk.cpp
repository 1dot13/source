#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <deque>
#include <map>
#include <string>

#include "types.h"
#include "Dialogue Control.h"
#ifdef JA2UB
#include "Ja25_Tactical.h"
#endif
#include "faces.h"
#include "Handle UI.h"
#include "Interface.h"
#include "interface Dialogue.h"
#include "Interface Panels.h"
#include "NPC.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Isometric Utils.h"
#include "opplist.h"
#include "Map Information.h"
#include "strategic.h"
#include "screenids.h"
#include "Soldier Create.h"
#include "strategicmap.h"

// Step 4 of "co-op does not pause": NPC talk.
//
// One conversation game-wide, run by the host with the unchanged engine code (Converse, the dialogue queue, every
// event and action). Its talker is the owner of the talking merc (gpSrcSoldier):
// - The host talks: its panel as in single player; the clients listen.
// - A client talks: its talk click is CMD_TALK START; the host walks the merc up or starts at once (HandleTalkInitFor),
//   builds the panel struct and face but does not draw it, its regions and button off, its UI free (TalkPanelHidden).
//   TALK OPEN: the client builds its own panel; its buttons and Done go as CMD_TALK APPROACH / END.
// - Each NPC line the host's queue starts goes out as TALK LINE: the talker shows it in its panel, everyone else
//   (the host too when a client talks) as an outside NPC (DIALOGUE_EXTERNAL_NPC_UI: head, subtitle, message log, voice).
// - A client's talk goes at that client's pace: the host's queue holds each line (gusHeldLine) until the
//   talker's player is done with it, heard out or cut (CMD_TALK LINE_OVER with the line's number). The host hears the lines
//   from a queue of its own (gHeard), each to its end unless the host clicks it away.
// - TALK CLOSE when the host's panel is deleted; TALK OVER when the conversation flag falls (scripted scenes go on
//   without a panel: their UI lock goes to the talker only, TALK LOCK).
// - Ends: combat starting, the merc or the NPC hurt, or the talker leaving: the host ends the talk.
// - ENGAGED_IN_CONV stays the host's game-wide flag for the logic; the UI checks ask UIInConversation; no pause in
//   co-op (ConversationPauses); during a talk only neutral soldiers stop deciding (AIStopsForConversation).
// Civilian quotes (BeginCivQuote) go to all as TALK CIV.

// Engine functions without a header.
BOOLEAN CoopOpenTalkPanel( SOLDIERTYPE *pDest, SOLDIERTYPE *pSrc );		// Tactical/Interface Dialogue.cpp
void	TalkPanelBaseRegionClickCallback( MOUSE_REGION *pRegion, INT32 iReason );	// the same
INT32	CoopRunTalkApproach( UINT8 ubApproach );						// the same
BOOLEAN	HandleTalkInitFor( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTSoldier, INT32 usMapPos );	// Tactical/Handle UI.cpp
void	BeginCivQuote( SOLDIERTYPE *pCiv, UINT16 ubCivQuoteID, UINT16 ubEntryID, INT16 sX, INT16 sY );	// Tactical/Civ Quotes.cpp
void	GetSoldierScreenPos( SOLDIERTYPE *pSoldier, INT16 *psScreenX, INT16 *psScreenY );
void	CoopTalkLineLogic( UINT8 ubProfile, UINT16 usQuote );			// Tactical/Dialogue Control.cpp
extern FACETYPE		*gpCurrentTalkingFace;		// Tactical/Dialogue Control.cpp
extern SOLDIERTYPE	*gpSrcSoldier;				// Tactical/Interface Dialogue.cpp
extern SOLDIERTYPE	*gpDestSoldier;
extern BOOLEAN		gfInMeanwhile;
extern SOLDIERTYPE	*pTMilitiaSoldier;			// Tactical/Soldier Control.cpp

namespace coop
{
	enum
	{
		TALK_OPEN = 1,		// host -> clients: a conversation's panel is up (talker, merc, NPC, profile)
		TALK_LINE,			// an NPC line starts (profile, quote, its number; 0: the host's own talk, nobody answers)
		TALK_CLOSE,			// the panel is gone
		TALK_OVER,			// the conversation is over (the flag fell)
		TALK_LOCK,			// to the talker: a scripted scene's UI lock on or off
		TALK_GIVE_PANEL,	// to the talker: open the inventory of this merc for a give (the panel's give approach)
		TALK_CIV,			// a civilian quote (soldier, unique, quote kind, entry)
		TALK_JERRY,			// UB: a line of Jerry Milo on the map screen (quote)
		TALK_MENU,			// to the talker: open that menu for the merc and the soldier talked to (TalkMenu)
	};

	enum
	{
		TALKCMD_START = 1,	// client -> host: talk to that soldier (NPC, unique)
		TALKCMD_APPROACH,	// a panel button (approach)
		TALKCMD_END,		// Done / Esc
		TALKCMD_LINE_OVER,	// the talker is done with a line (its number; 1: cut by a click or Esc)
	};

	static const UINT8	NO_TALKER = 0xFF;

	// Host
	static UINT8	gubTalker = NO_TALKER;		// the player whose conversation is on
	static BOOLEAN	gfHidden = FALSE;			// the host's panel is not drawn (the talker is a client)
	static UINT16	gusTalkMerc = NOBODY;
	static UINT16	gusTalkNPC = NOBODY;
	static INT8		gbMercLife = 0;
	static INT8		gbNPCLife = 0;
	static BOOLEAN	gfStartedInCombat = FALSE;
	static BOOLEAN	gfOpenSent = FALSE;
	static BOOLEAN	gfLockSent = FALSE;
	static UINT32	guiMapPress = 0;			// the host's first map screen press during another's talk
	struct HEARD_LINE
	{
		UINT8	ubProfile;
		UINT16	usQuote;
	};
	static std::deque<HEARD_LINE>	gHeard;		// a client's talk: lines the host has still to hear
	static UINT16	gusLineCount = 0;			// numbers for TALK LINE
	static UINT16	gusHeldLine = 0;			// the line the conversation waits for (0: none)
	static HEARD_LINE	gHeldLine;
	static UINT32	guiHeldSince = 0;

	// Both: the face that plays the lines outside the panel (a listener)
	static INT32	giListenFace = -1;
	static std::map<UINT8, INT32>	gListenFaces;	// profile -> face; giListenFace: the newest line's

	// Client
	static BOOLEAN	gfLocalTalk = FALSE;		// my panel is open
	static UINT16	gusMyLine = 0;				// my talk: the line the host waits for (0: none, or answered)
	static UINT8	gubMyLineProfile = 0;
	static UINT16	gusMyLineQuote = 0;
	static BOOLEAN	gfMyLineStarted = FALSE;
	static INT32	giMyLineFace = -1;
	static UINT32	guiMyLineSince = 0;
	static UINT16	gusMyTalkMerc = NOBODY;		// my talking merc (TALK OPEN)
	static UINT32	guiMyTalkMercUnique = 0;
	static BOOLEAN	gfLocalLock = FALSE;		// a scripted scene of my talk locks my UI
	static std::deque<std::vector<UINT8> >	gHeldTalk;	// TALK messages waiting for my panel's last lines
	static BOOLEAN	gfClosePending = FALSE;		// TALK CLOSE came while lines still play
	static UINT32	guiClosePendingSince = 0;
	static UINT8	gubKnownTalker = NO_TALKER;	// from TALK OPEN to TALK OVER
	static std::string	gsKnownTalk;			// "Ann is talking to Jerry."

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL && pSoldier->ubProfile != NO_PROFILE ? WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ) : "?";
	}

	static SOLDIERTYPE *SoldierOf( UINT16 usID, UINT32 uiUnique )
	{
		if ( usID >= TOTAL_SOLDIERS )
			return NULL;
		SOLDIERTYPE *p = MercPtrs[ usID ];
		return p != NULL && p->bActive && p->uiUniqueSoldierIdValue == uiUnique ? p : NULL;
	}

	static std::string TalkText( UINT8 ubTalker, SOLDIERTYPE *pMerc, SOLDIERTYPE *pNPC )
	{
		return PlayerName( ubTalker ) + " is talking to " + Name( pNPC ) + " (" + Name( pMerc ) + ").";
	}

	static BOOLEAN FaceTalking( INT32 iFace )
	{
		return iFace >= 0 && gFacesData[ iFace ].fAllocated && gFacesData[ iFace ].fTalking;
	}

	// The listener face of that NPC (made on its first line, deleted when the talk is over and all is quiet). One for each
	// NPC: a client's lines queue behind each other, so the previous NPC's may still play.
	static INT32 ListenFace( UINT8 ubProfile )
	{
		std::map<UINT8, INT32>::iterator it = gListenFaces.find( ubProfile );
		if ( it != gListenFaces.end() )
			return giListenFace = it->second;
		// The small face, as the engine's own outside NPC faces (FACE_FORCE_SMALL); many NPCs have only the talk panel's big
		// face (base JA2's Fatima, profile 101: no FACES\\101.sti; before, no head on the host, the line
		// dropped on the client), so then the big one (it falls back to the placeholder).
		BOOLEAN fBig = FALSE;
		INT32 iFace = InitFace( ubProfile, NOBODY, FACE_FORCE_SMALL );
		if ( iFace < 0 )
		{
			iFace = InitFace( ubProfile, NOBODY, FACE_BIGFACE );
			fBig = TRUE;
		}
		Log( "%s: talk: listener face %d for profile %u%s", IsHost() ? "host" : "client", iFace, (UINT32)ubProfile, fBig ? " (big face)" : "" );
		if ( iFace < 0 )
			return -1;
		gListenFaces[ ubProfile ] = iFace;
		return giListenFace = iFace;
	}

	static void FreeListenFace( BOOLEAN fForce )
	{
		if ( gListenFaces.empty() )
			return;
		for ( std::map<UINT8, INT32>::iterator it = gListenFaces.begin(); it != gListenFaces.end(); ++it )
		{
			if ( !FaceTalking( it->second ) )
				continue;
			if ( !fForce )
				return;
			ShutupaYoFace( it->second );
		}
		if ( !fForce && ( !DialogueQueueIsEmpty() || !gHeard.empty() ) )
			return;
		for ( std::map<UINT8, INT32>::iterator it = gListenFaces.begin(); it != gListenFaces.end(); ++it )
			DeleteFace( it->second );
		gListenFaces.clear();
		giListenFace = -1;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Engine hooks: both sides

	BOOLEAN UIInConversation()
	{
		BOOLEAN fFlag = ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) != 0;
		if ( !IsActive() )
			return fFlag;
		if ( IsHost() )
			return fFlag && ( gubTalker == NO_TALKER || gubTalker == LocalPlayerID() );
		return gfLocalTalk || gfLocalLock || fFlag;		// a client keeps the flag only for a meanwhile scene
	}

	BOOLEAN TalkPanelHidden()
	{
		return IsHost() && gfHidden && gubTalker != NO_TALKER && gubTalker != LocalPlayerID();
	}

	BOOLEAN TalkPanelShown()
	{
		return gfInTalkPanel && !TalkPanelHidden();
	}

	BOOLEAN ConversationPauses()
	{
		return !IsActive() || gfInMeanwhile;
	}

	BOOLEAN TalkListenFace( const void *pFace )
	{
		if ( !IsActive() || pFace == NULL )
			return FALSE;
		for ( std::map<UINT8, INT32>::iterator it = gListenFaces.begin(); it != gListenFaces.end(); ++it )
			if ( pFace == &gFacesData[ it->second ] )
				return TRUE;
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: a client's talk, its lines held for the talker and heard here (Dialogue Control.cpp HandleDialogue)

	BOOLEAN TalkHostLineHeld()
	{
		return gusHeldLine != 0;
	}

	BOOLEAN TalkHostHears()
	{
		return IsHost() && gpCurrentTalkingFace != NULL && TalkListenFace( gpCurrentTalkingFace );
	}

	BOOLEAN TalkHostHearsMore()
	{
		return TalkHostHears() || !gHeard.empty();
	}

	BOOLEAN TalkHostNextHeard( UINT8 *pubProfile, UINT16 *pusQuote, INT32 *piFace )
	{
		while ( !gHeard.empty() )
		{
			HEARD_LINE line = gHeard.front();
			gHeard.pop_front();
			INT32 iFace = ListenFace( line.ubProfile );
			Log( "host: talk: line profile %u quote %u heard here as a listener (%u more)%s", (UINT32)line.ubProfile, (UINT32)line.usQuote,
				(UINT32)gHeard.size(), iFace < 0 ? ": no face" : "" );
			if ( iFace < 0 )
				continue;
			*pubProfile = line.ubProfile;
			*pusQuote = line.usQuote;
			*piFace = iFace;
			return TRUE;
		}
		return FALSE;
	}

	void TalkHostLinesDropped()
	{
		if ( gusHeldLine != 0 || !gHeard.empty() )
			Log( "host: talk: the dialogue queue was emptied: held line %u, %u to hear, dropped", (UINT32)gusHeldLine, (UINT32)gHeard.size() );
		gusHeldLine = 0;
		gHeard.clear();
	}

	static void HostLineOver( const char *pWhy )
	{
		if ( gusHeldLine == 0 )
			return;
		Log( "host: talk: line %u over (%s): the conversation goes on", (UINT32)gusHeldLine, pWhy );
		gusHeldLine = 0;
		CoopTalkLineLogic( gHeldLine.ubProfile, gHeldLine.usQuote );
	}

	BOOLEAN AIStopsForConversation( SOLDIERTYPE *pSoldier )
	{
		if ( ShopHoldsDealer( pSoldier ) )
			return TRUE;
		if ( !( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) )
			return FALSE;
		if ( !IsActive() )
			return TRUE;
		return pSoldier != NULL && pSoldier->aiData.bNeutral;	// enemies and creatures go on
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	static void HostSendOpen( INT32 iPlayer )		// -1: all clients
	{
		SOLDIERTYPE *pMerc = gusTalkMerc < TOTAL_SOLDIERS ? MercPtrs[ gusTalkMerc ] : NULL;
		SOLDIERTYPE *pNPC = gusTalkNPC < TOTAL_SOLDIERS ? MercPtrs[ gusTalkNPC ] : NULL;
		if ( pMerc == NULL || pNPC == NULL )
			return;
		CoopWriter msg( COOP_MSG_TALK, NextSeq() );
		msg.U8( TALK_OPEN );
		msg.U8( gubTalker );
		msg.U16( pMerc->ubID );
		msg.U32( pMerc->uiUniqueSoldierIdValue );
		msg.U16( pNPC->ubID );
		msg.U32( pNPC->uiUniqueSoldierIdValue );
		msg.U8( pNPC->ubProfile );
		if ( iPlayer < 0 )
			SendToClients( msg );
		else
			SendToPlayer( (UINT8)iPlayer, msg );
	}

	static void HostSendOp( UINT8 ubOp, INT32 iPlayer )
	{
		CoopWriter msg( COOP_MSG_TALK, NextSeq() );
		msg.U8( ubOp );
		if ( iPlayer < 0 )
			SendToClients( msg );
		else
			SendToPlayer( (UINT8)iPlayer, msg );
	}

	// InitiateConversation, first: a talk that would start for the merc of a
	// player away from tactical (map screen or laptop; the host too) is refused. Logged once per merc and NPC.
	BOOLEAN TalkRefusedAway( SOLDIERTYPE *pSrc, SOLDIERTYPE *pDest )
	{
		if ( !IsHost() || !IsActive() || pSrc == NULL || pSrc->bTeam != OUR_TEAM )
			return FALSE;
		UINT8 ubTalker = ControlOwnerOf( pSrc );
		BOOLEAN fAway = ubTalker == LocalPlayerID() ? StrategicHostBackground() : !TimePlayerAwayText( ubTalker ).empty();	// "": in tactical or not known
		static UINT32 uiLast = 0;
		if ( !fAway )
			return FALSE;
		UINT32 uiPair = ( (UINT32)(UINT16)pSrc->ubID << 16 ) | ( pDest != NULL ? (UINT16)pDest->ubID : 0xFFFF );
		if ( uiPair != uiLast )
		{
			uiLast = uiPair;
			Log( "host: talk refused: %s (merc %d) is away from tactical; NPC %d (%s)", PlayerName( ubTalker ).c_str(), (INT32)pSrc->ubID,
				pDest != NULL ? (INT32)pDest->ubID : -1, Name( pDest ).c_str() );
		}
		return TRUE;
	}

	// Client: its own talk keeps it in tactical: the map screen and laptop entry are refused meanwhile.
	BOOLEAN TalkKeepsInTactical()
	{
		return IsClient() && ( gfLocalTalk || gfLocalLock );
	}

	// InitiateConversation and InternalInitiateConversation (Interface Dialogue.cpp), before anything else.
	void TalkStarting( SOLDIERTYPE *pSrc, SOLDIERTYPE *pDest )
	{
		if ( !IsHost() )
			return;
		UINT8 ubTalker = pSrc != NULL && pSrc->bTeam == OUR_TEAM ? ControlOwnerOf( pSrc ) : LocalPlayerID();
		if ( gubTalker == ubTalker && gusTalkMerc == ( pSrc != NULL ? (UINT16)pSrc->ubID : (UINT16)NOBODY ) &&
			gusTalkNPC == ( pDest != NULL ? (UINT16)pDest->ubID : (UINT16)NOBODY ) )
			return;		// the pending start's second call
		gubTalker = ubTalker;
		gfHidden = ubTalker != LocalPlayerID();
		gusTalkMerc = pSrc != NULL ? (UINT16)pSrc->ubID : (UINT16)NOBODY;
		gusTalkNPC = pDest != NULL ? (UINT16)pDest->ubID : (UINT16)NOBODY;
		gbMercLife = pSrc != NULL ? pSrc->stats.bLife : 0;
		gbNPCLife = pDest != NULL ? pDest->stats.bLife : 0;
		gfStartedInCombat = ( gTacticalStatus.uiFlags & INCOMBAT ) != 0;
		gfOpenSent = FALSE;
		guiMapPress = 0;
		Log( "host: talk: %s starts: merc %d (%s), NPC %d (%s)%s", PlayerName( ubTalker ).c_str(), pSrc != NULL ? (INT32)pSrc->ubID : -1,
			Name( pSrc ).c_str(), pDest != NULL ? (INT32)pDest->ubID : -1, Name( pDest ).c_str(), gfHidden ? ", the host's panel hidden" : "" );
	}

	// InternalInitiateConversation, once the panel is up and Converse ran (its lines play from the next frame on).
	void TalkOpened()
	{
		if ( !IsHost() || gubTalker == NO_TALKER || !gfInTalkPanel )
			return;
		HostSendOpen( -1 );
		gfOpenSent = TRUE;
	}

	// HandleDialogue, a plain line about to start (Dialogue Control.cpp).
	BOOLEAN TalkLineStarts( UINT8 ubProfile, UINT16 usQuote, INT32 *piFace, INT8 *pbHandler )
	{
		if ( IsClient() && gusMyLine != 0 && !gfMyLineStarted && gubMyLineProfile == ubProfile && gusMyLineQuote == usQuote )
		{
			gfMyLineStarted = TRUE;
			giMyLineFace = *piFace;
		}
		if ( IsClient() && ( *pbHandler == DIALOGUE_NPC_UI || *pbHandler == DIALOGUE_EXTERNAL_NPC_UI ) )
			Log( "client: talk: line profile %u quote %u starts", (UINT32)ubProfile, (UINT32)usQuote );
		if ( !IsHost() || *pbHandler != DIALOGUE_NPC_UI || !gfInTalkPanel || *piFace != gTalkPanel.iFaceIndex )
			return FALSE;
		BOOLEAN fHeld = TalkPanelHidden();
		if ( fHeld && ++gusLineCount == 0 )
			gusLineCount = 1;
		CoopWriter msg( COOP_MSG_TALK, NextSeq() );
		msg.U8( TALK_LINE );
		msg.U8( ubProfile );
		msg.U16( usQuote );
		msg.U16( fHeld ? gusLineCount : 0 );
		SendToClients( msg );
		if ( !fHeld )
		{
			Log( "host: talk: line profile %u quote %u", (UINT32)ubProfile, (UINT32)usQuote );
			return FALSE;
		}
		gHeldLine.ubProfile = ubProfile;
		gHeldLine.usQuote = usQuote;
		gusHeldLine = gusLineCount;
		guiHeldSince = GetTickCount();
		gHeard.push_back( gHeldLine );
		Log( "host: talk: line profile %u quote %u: line %u, held for %s", (UINT32)ubProfile, (UINT32)usQuote, (UINT32)gusHeldLine,
			PlayerName( gubTalker ).c_str() );
		return TRUE;
	}

	// DeleteTalkingMenu, at its end (both sides).
	void TalkPanelDeleted()
	{
		if ( IsClient() )
		{
			if ( gfLocalTalk )
				Log( "client: talk: my panel closed" );
			gfLocalTalk = FALSE;
			gfClosePending = FALSE;
			return;
		}
		if ( !IsHost() || gubTalker == NO_TALKER )
			return;
		Log( "host: talk: panel closed (conversation flag %s)", ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) ? "still on" : "off" );
		if ( gfOpenSent )
			HostSendOp( TALK_CLOSE, -1 );
		gfOpenSent = FALSE;
	}

	static void HostEndTalk( const char *pWhy )
	{
		if ( !gfInTalkPanel )
			return;
		Log( "host: talk: ended: %s", pWhy );
		std::string sLine = std::string( "The talk ended: " ) + pWhy + ".";
		ShowStatus( "%s", sLine.c_str() );
		if ( gubTalker != NO_TALKER && gubTalker != LocalPlayerID() )
			SendNotice( gubTalker, "%s", sLine.c_str() );
		FreeListenFace( TRUE );
		if ( FaceTalking( gTalkPanel.iFaceIndex ) )
			ShutupaYoFace( gTalkPanel.iFaceIndex );
		EmptyDialogueQueue();
		UINT8 ubNPC = gTalkPanel.ubCharNum;
		DeleteTalkingMenu();
		ResetOncePerConvoRecordsForNPC( ubNPC );
	}

	BOOLEAN TalkRefusesMapScreen()
	{
		if ( !IsHost() || gubTalker == NO_TALKER || gubTalker == LocalPlayerID() || !( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) )
			return FALSE;
		SOLDIERTYPE *pMerc = gusTalkMerc < TOTAL_SOLDIERS ? MercPtrs[ gusTalkMerc ] : NULL;
		SOLDIERTYPE *pNPC = gusTalkNPC < TOTAL_SOLDIERS ? MercPtrs[ gusTalkNPC ] : NULL;
		if ( gfInTalkPanel && guiMapPress != 0 && GetTickCount() - guiMapPress < 10000 )
		{
			guiMapPress = 0;
			HostEndTalk( "the host went to the map screen" );
			return FALSE;
		}
		guiMapPress = GetTickCount();
		std::string sLine = TalkText( gubTalker, pMerc, pNPC ) + ( gfInTalkPanel ? " Press again to end the talk and go." : "" );
		ShowStatus( "%s", sLine.c_str() );
		return TRUE;
	}

	static void HostUpdate()
	{
		if ( gubTalker == NO_TALKER )
		{
			FreeListenFace( FALSE );
			return;
		}
		// The talker's client answers every line; no answer for this long is a fault (logged), and the talk must not hang.
		if ( gusHeldLine != 0 && GetTickCount() - guiHeldSince > 120000 )
			HostLineOver( "NO ANSWER from the talker for 120 s" );

		BOOLEAN fFlag = ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) != 0;
		SOLDIERTYPE *pMerc = gusTalkMerc < TOTAL_SOLDIERS ? MercPtrs[ gusTalkMerc ] : NULL;
		SOLDIERTYPE *pNPC = gusTalkNPC < TOTAL_SOLDIERS ? MercPtrs[ gusTalkNPC ] : NULL;

		if ( gfInTalkPanel )
		{
			// Combat starting, or the NPC or the talking merc hurt, ends the conversation.
			if ( !gfStartedInCombat && ( gTacticalStatus.uiFlags & INCOMBAT ) )
				HostEndTalk( "combat started" );
			else if ( pMerc == NULL || !pMerc->bActive || pMerc->stats.bLife < gbMercLife )
				HostEndTalk( ( Name( pMerc ) + " was hurt" ).c_str() );
			else if ( pNPC == NULL || !pNPC->bActive || pNPC->stats.bLife < gbNPCLife )
				HostEndTalk( ( Name( pNPC ) + " was hurt" ).c_str() );
		}

		// A scripted scene without the panel locks the talker's UI only (Dialogue Control.cpp's lock asks
		// UIInConversation: off on the host for another player's talk).
		BOOLEAN fWantLock = fFlag && !gfInTalkPanel && !gfInMeanwhile && gubTalker != LocalPlayerID();
		if ( fWantLock != gfLockSent )
		{
			CoopWriter msg( COOP_MSG_TALK, NextSeq() );
			msg.U8( TALK_LOCK );
			msg.U8( fWantLock ? 1 : 0 );
			SendToPlayer( gubTalker, msg );
			gfLockSent = fWantLock;
			Log( "host: talk: %s's UI lock %s (scripted scene)", PlayerName( gubTalker ).c_str(), fWantLock ? "on" : "off" );
		}

		if ( !fFlag && !gfInTalkPanel )
		{
			Log( "host: talk: over (%s)", PlayerName( gubTalker ).c_str() );
			HostSendOp( TALK_OVER, -1 );
			gubTalker = NO_TALKER;
			gfHidden = FALSE;
			gusTalkMerc = gusTalkNPC = NOBODY;
		}
	}

	// The dialogue queue does not run under the host's laptop, so a client's talk would hang there: refused
	// (open for a better way).
	static std::string HostLaptopRefusal()
	{
		std::string sShop = ShopBusyText();		// one talk or shop at a time
		if ( !sShop.empty() )
			return sShop;
		return guiCurrentScreen == LAPTOP_SCREEN ? PlayerName( LocalPlayerID() ) + " is on the laptop: talk when they are back." : std::string();
	}

	// A client's talk commands (CMD_TALK; every command starts with its merc).
	// Host: the merc of the conversation that runs, or that opened a shop just now.
	UINT16 TalkMerc()
	{
		return gubTalker != NO_TALKER ? gusTalkMerc : (UINT16)NOBODY;
	}

	// Client: I am done with that line of my talk (heard out, cut or not played): the host's conversation goes on.
	static void ClientSendLineOver( UINT16 usLine, BOOLEAN fCut )
	{
		if ( usLine == 0 )
			return;
		CoopWriter msg( COOP_MSG_CMD_TALK, NextSeq() );
		msg.U16( gusMyTalkMerc );
		msg.U32( guiMyTalkMercUnique );
		msg.U8( TALKCMD_LINE_OVER );
		msg.U16( usLine );
		msg.U8( fCut ? 1 : 0 );
		SendToHost( msg );
		Log( "client: CMD_TALK line %u over%s", (UINT32)usLine, fCut ? " (cut)" : "" );
		if ( gusMyLine == usLine )
			gusMyLine = 0;
	}

	// Client away from tactical: a talk's lines are dropped, its state (open, close, over, lock) is not.
	BOOLEAN TalkAwayDrops( const std::vector<UINT8> &data )
	{
		CoopReader msg( data );
		UINT8 ubOp = msg.U8();
		if ( ubOp == TALK_LINE && gubKnownTalker == LocalPlayerID() )
		{
			msg.U8();
			msg.U16();
			ClientSendLineOver( msg.U16(), FALSE );		// my own talk's line: not heard, but the host waits for it
		}
		return ubOp == TALK_LINE || ubOp == TALK_CIV || ubOp == TALK_JERRY || ubOp == TALK_MENU;
	}

	// Host: the engine is about to open a menu for a client's merc after its talk click (perhaps after a walk).
	BOOLEAN TalkMenuToPlayer( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, UINT8 ubMenu )
	{
		if ( !TrapMercIsClients( pSoldier ) || pTarget == NULL )
			return FALSE;
		CoopWriter msg( COOP_MSG_TALK, NextSeq() );
		msg.U8( TALK_MENU );
		msg.U8( ubMenu );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U16( pTarget->ubID );
		msg.U32( pTarget->uiUniqueSoldierIdValue );
		SendToPlayer( ControlOwnerOf( pSoldier ), msg );
		Log( "host: TALK MENU %u for soldier %u and soldier %u to player %u", ubMenu, (UINT16)pSoldier->ubID, (UINT16)pTarget->ubID,
			ControlOwnerOf( pSoldier ) );
		return TRUE;
	}

	static void ClientTalkMenu( CoopReader &msg )
	{
		UINT8	ubMenu = msg.U8();
		UINT16	usMerc = msg.U16();
		UINT32	uiMerc = msg.U32();
		UINT16	usTarget = msg.U16();
		UINT32	uiTarget = msg.U32();
		if ( !msg.OK() )
			return;
		SOLDIERTYPE *pMerc = SoldierOf( usMerc, uiMerc );
		SOLDIERTYPE *pTarget = SoldierOf( usTarget, uiTarget );
		Log( "client: seq %u TALK MENU %u for soldier %u and soldier %u%s", msg.Seq(), ubMenu, usMerc, usTarget,
			pMerc == NULL || pTarget == NULL ? ": not here" : "" );
		if ( pMerc == NULL || pTarget == NULL || guiCurrentScreen != GAME_SCREEN )
			return;
		if ( (UINT16)gusSelectedSoldier != usMerc )
			SelectSoldier( pMerc->ubID, FALSE, FALSE );		// the menu acts for the selected merc
		if ( ubMenu == TALKMENU_MILITIA )
		{
			pTMilitiaSoldier = pTarget;
			PopupMilitiaControlMenu( pTarget );
		}
		else if ( ubMenu == TALKMENU_TURNCOAT )
			pMerc->UseSkill( SKILLS_CREATE_TURNCOAT, pTarget->sGridNo, pTarget->ubID );		// its box (UISkill)
	}

	BOOLEAN TalkIsCommand( UINT16 usCmd )
	{
		return usCmd == COOP_MSG_CMD_TALK;
	}

	BOOLEAN TalkHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubOp = msg.U8();
		if ( !msg.OK() )
		{
			sWhy = "The host could not read the talk order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_TALK", sWhy );
		if ( pSoldier == NULL )
			return FALSE;

		if ( ubOp == TALKCMD_START )
		{
			UINT16 usNPC = msg.U16();
			UINT32 uiNPCUnique = msg.U32();
			SOLDIERTYPE *pNPC = msg.OK() ? SoldierOf( usNPC, uiNPCUnique ) : NULL;
			if ( pNPC == NULL )
			{
				sWhy = "That person is not there on the host any more.";
				return FALSE;
			}
			Log( "host: CMD_TALK seq %u from player %u: %s talks to %s", msg.Seq(), ubPlayer, Name( pSoldier ).c_str(), Name( pNPC ).c_str() );
			// Orders to militia are no conversation: they go on beside one.
			if ( pNPC->bTeam != MILITIA_TEAM && ( ( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) || gfInTalkPanel ) )
			{
				SOLDIERTYPE *pMerc = gusTalkMerc < TOTAL_SOLDIERS ? MercPtrs[ gusTalkMerc ] : NULL;
				SOLDIERTYPE *pOther = gusTalkNPC < TOTAL_SOLDIERS ? MercPtrs[ gusTalkNPC ] : NULL;
				sWhy = gubTalker != NO_TALKER ? TalkText( gubTalker, pMerc, pOther ) : "A conversation is on.";
				return FALSE;
			}
			sWhy = ControlTurnRefusal( pSoldier );
			if ( sWhy.empty() )
				sWhy = HostLaptopRefusal();
			if ( !sWhy.empty() )
				return FALSE;
			ControlApplying( +1 );
			HandleTalkInitFor( pSoldier, pNPC, pNPC->sGridNo );
			ControlApplying( -1 );
			return TRUE;		// its lines (no sight, too far, no AP) come with the result
		}

		if ( ubOp == TALKCMD_LINE_OVER )
		{
			UINT16 usLine = msg.U16();
			BOOLEAN fCut = msg.U8() != 0;
			if ( msg.OK() && gubTalker == ubPlayer && usLine == gusHeldLine )
				HostLineOver( fCut ? "cut by the talker" : "heard by the talker" );
			else
				Log( "host: CMD_TALK seq %u from player %u: line %u is over here already", msg.Seq(), ubPlayer, (UINT32)usLine );
			return TRUE;
		}
		if ( gubTalker != ubPlayer || !gfInTalkPanel || gusTalkMerc != usID )
		{
			sWhy = "That talk is over on the host.";
			return FALSE;
		}
		if ( ubOp == TALKCMD_APPROACH )
		{
			UINT8 ubApproach = msg.U8();
			if ( !msg.OK() )
			{
				sWhy = "The host could not read the talk order.";
				return FALSE;
			}
			if ( gusHeldLine != 0 )
			{
				sWhy = "Wait for the line to end.";
				return FALSE;
			}
			INT32 iResult = CoopRunTalkApproach( ubApproach );
			Log( "host: CMD_TALK seq %u from player %u: approach %u: result %d", msg.Seq(), ubPlayer, (UINT32)ubApproach, iResult );
			switch ( iResult )
			{
				case 0:		return TRUE;
				case 1:		sWhy = "Wait for the line to end."; return FALSE;
				case 3:		sWhy = "The host could not open the shop."; return FALSE;
				case 4:
				{
					CoopWriter give( COOP_MSG_TALK, NextSeq() );
					give.U8( TALK_GIVE_PANEL );
					give.U16( usID );
					SendToPlayer( ubPlayer, give );
					return TRUE;
				}
				default:	sWhy = "The host could not run that answer."; return FALSE;
			}
		}
		if ( ubOp == TALKCMD_END )
		{
			if ( gusHeldLine != 0 )
			{
				HostLineOver( "Done" );
				return TRUE;
			}
			if ( !DialogueQueueIsEmpty() )
			{
				sWhy = "Wait for the line to end.";
				return FALSE;
			}
			Log( "host: CMD_TALK seq %u from player %u: done", msg.Seq(), ubPlayer );
			gTalkPanel.fHandled = FALSE;
			HandleTalkingMenuEscape( TRUE, FALSE );
			return TRUE;
		}
		sWhy = "The host could not read the talk order.";
		return FALSE;
	}

	// A client's give to an NPC (CoopItemCmds.cpp HostGive). The engine's cursor give sets the conversation flag from the
	// give's start to the end of its animation (SetEngagedInConvFromPCAction; the NPC's answer opens the talk from there).
	// Here the talker is the giver's owner first, so the flag locks that client's UI (TALK LOCK) and not the host's.
	BOOLEAN TalkHostGiveAllowed( std::string &sWhy )
	{
		sWhy = HostLaptopRefusal();
		if ( !sWhy.empty() )
			return FALSE;
		if ( !( gTacticalStatus.uiFlags & ENGAGED_IN_CONV ) && !gfInTalkPanel )
			return TRUE;
		SOLDIERTYPE *pMerc = gusTalkMerc < TOTAL_SOLDIERS ? MercPtrs[ gusTalkMerc ] : NULL;
		SOLDIERTYPE *pNPC = gusTalkNPC < TOTAL_SOLDIERS ? MercPtrs[ gusTalkNPC ] : NULL;
		sWhy = gubTalker != NO_TALKER ? TalkText( gubTalker, pMerc, pNPC ) : "A conversation is on.";
		return FALSE;
	}

	void TalkHostGiveStarts( SOLDIERTYPE *pMerc, SOLDIERTYPE *pNPC )
	{
		if ( !IsHost() || pMerc == NULL || pNPC == NULL )
			return;
		TalkStarting( pMerc, pNPC );
		SetEngagedInConvFromPCAction( pMerc );
		Log( "host: talk: %s gives %s an item: the conversation flag is on until the give ends", Name( pMerc ).c_str(), Name( pNPC ).c_str() );
	}

	void TalkPlayerLeft( UINT8 ubPlayer )
	{
		if ( !IsHost() || gubTalker != ubPlayer )
			return;
		if ( gfInTalkPanel )
			HostEndTalk( ( PlayerName( ubPlayer ) + " left the game" ).c_str() );
		HostLineOver( "the talker left" );
		gubTalker = LocalPlayerID();		// a scripted scene goes on with the host's UI lock
		gfHidden = FALSE;
		gfLockSent = FALSE;
	}

	void TalkHostPlayerSynced( UINT8 ubPlayer )
	{
		if ( IsHost() && gubTalker == ubPlayer )
			HostLineOver( "the talker loaded a sync" );		// its load emptied its queue
		if ( IsHost() && gubTalker != NO_TALKER && gfInTalkPanel && gfOpenSent )
		{
			Log( "host: talk: OPEN again to player %u after its sync", ubPlayer );
			HostSendOpen( ubPlayer );
			if ( gfLockSent && gubTalker == ubPlayer )
				gfLockSent = FALSE;		// sent again by the update
		}
	}

	// BeginCivQuote (Civ Quotes.cpp), host: the same quote on every client.
	void CivQuoteBegins( SOLDIERTYPE *pCiv, UINT16 usQuoteID, UINT16 usEntry )
	{
		if ( !IsHost() || pCiv == NULL )
			return;
		CoopWriter msg( COOP_MSG_TALK, NextSeq() );
		msg.U8( TALK_CIV );
		msg.U16( pCiv->ubID );
		msg.U32( pCiv->uiUniqueSoldierIdValue );
		msg.U16( usQuoteID );
		msg.U16( usEntry );
		SendToClients( msg );
		Log( "host: talk: civilian quote %u/%u of soldier %u", (UINT32)usQuoteID, (UINT32)usEntry, (UINT32)(UINT16)pCiv->ubID );
	}

	// UB, Internal_JerryMeloCharacterDialogue (Strategic/MapScreen Quotes.cpp), host: Jerry's map screen line on every
	// client too (the lines and their "said" flags are host logic; clients skip the calls: mapscreen.cpp).
	void JerryQuoteSaid( UINT16 usQuote )
	{
		if ( !IsHost() )
			return;
		CoopWriter msg( COOP_MSG_TALK, NextSeq() );
		msg.U8( TALK_JERRY );
		msg.U16( usQuote );
		SendToClients( msg );
		Log( "host: talk: Jerry's line %u to the clients", (UINT32)usQuote );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client

	// HandleTalkInit (Handle UI.cpp), after its target checks: TRUE: handled here (a client's command, or refused).
	BOOLEAN UITalk( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget )
	{
		if ( !IsActive() || pSoldier == NULL || pTarget == NULL || ControlIsApplying() )
			return FALSE;
		if ( IsHost() )
		{
			std::string sShop = ShopBusyText();
			if ( !sShop.empty() )
			{
				ShowStatus( "%s", sShop.c_str() );
				return TRUE;
			}
			if ( pTarget->bTeam != MILITIA_TEAM && gubTalker != NO_TALKER && gubTalker != LocalPlayerID() )
			{
				SOLDIERTYPE *pMerc = gusTalkMerc < TOTAL_SOLDIERS ? MercPtrs[ gusTalkMerc ] : NULL;
				SOLDIERTYPE *pNPC = gusTalkNPC < TOTAL_SOLDIERS ? MercPtrs[ gusTalkNPC ] : NULL;
				std::string sLine = TalkText( gubTalker, pMerc, pNPC );
				ShowStatus( "%s", sLine.c_str() );
				return TRUE;
			}
			return FALSE;
		}
		if ( !ControlHooksOn() )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		if ( pTarget->bTeam != MILITIA_TEAM && gubKnownTalker != NO_TALKER )
		{
			ShowStatus( "%s", gsKnownTalk.c_str() );
			return TRUE;
		}
		if ( SyncHoldsCommand( "CMD_TALK" ) )
			return TRUE;
		CoopWriter msg( COOP_MSG_CMD_TALK, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( TALKCMD_START );
		msg.U16( pTarget->ubID );
		msg.U32( pTarget->uiUniqueSoldierIdValue );
		SendToHost( msg );
		Log( "client: CMD_TALK %s talks to %s", Name( pSoldier ).c_str(), Name( pTarget ).c_str() );
		return TRUE;
	}

	static void ClientSendTalkCmd( UINT8 ubOp, INT32 iApproach )
	{
		SOLDIERTYPE *pMerc = gpSrcSoldier;
		if ( pMerc == NULL )
			return;
		CoopWriter msg( COOP_MSG_CMD_TALK, NextSeq() );
		msg.U16( pMerc->ubID );
		msg.U32( pMerc->uiUniqueSoldierIdValue );
		msg.U8( ubOp );
		if ( ubOp == TALKCMD_APPROACH )
			msg.U8( (UINT8)iApproach );
		SendToHost( msg );
		Log( "client: CMD_TALK %s%s", ubOp == TALKCMD_APPROACH ? "approach " : "done",
			ubOp == TALKCMD_APPROACH ? std::to_string( iApproach ).c_str() : "" );
	}

	// The panel's approach buttons and its name (TalkPanelClickCallback, TalkPanelNameRegionClickCallback).
	BOOLEAN UITalkApproach( UINT8 ubApproach )
	{
		if ( !IsClient() || !gfLocalTalk )
			return FALSE;
		ClientSendTalkCmd( TALKCMD_APPROACH, ubApproach );
		return TRUE;
	}

	// Client: my line is cut here (a click on the panel or its text, Done, Esc): the host's conversation goes on at once, or
	// it refuses my next answer. ClientUpdate would see it too, but only 300 ms later: the
	// engine lets the face "talk" on for that long.
	void TalkClientLineCut()
	{
		if ( IsClient() && gfLocalTalk && gfMyLineStarted && FaceTalking( gTalkPanel.iFaceIndex ) )
			ClientSendLineOver( gusMyLine, TRUE );
	}

	// HandleTalkingMenuEscape (Done, Esc): TRUE: handled here.
	BOOLEAN TalkClientEscape()
	{
		if ( !IsClient() || !gfLocalTalk )
			return FALSE;
		gTalkPanel.fHandled = FALSE;
		if ( FaceTalking( gTalkPanel.iFaceIndex ) )
		{
			TalkClientLineCut();
			ShutupaYoFace( gTalkPanel.iFaceIndex );
		}
		else
			ClientSendTalkCmd( TALKCMD_END, 0 );
		return TRUE;
	}

	static void ClientClosePanel( const char *pWhy )
	{
		Log( "client: talk: closing my panel (%s)", pWhy );
		if ( FaceTalking( gTalkPanel.iFaceIndex ) )
			ShutupaYoFace( gTalkPanel.iFaceIndex );
		gfClosePending = FALSE;
		DeleteTalkingMenu();
		gfLocalTalk = FALSE;
	}

	// A sync was loaded: the host sends OPEN again if the talk goes on.
	void TalkClientSyncLoaded()
	{
		if ( !IsClient() )
			return;
		if ( gfLocalTalk && gfInTalkPanel )
		{
			EmptyDialogueQueue();
			ClientClosePanel( "a sync was loaded" );
		}
		gfLocalTalk = FALSE;
		gfLocalLock = FALSE;
		gusMyLine = 0;		// the host lets its line go when this load is done (TalkHostPlayerSynced)
		gHeldTalk.clear();
		FreeListenFace( TRUE );
	}

	static void ClientApplyTalk( CoopReader &msg )
	{
		UINT8 ubOp = msg.U8();
		switch ( ubOp )
		{
			case TALK_OPEN:
			{
				UINT8	ubTalker = msg.U8();
				UINT16	usMerc = msg.U16();
				UINT32	uiMerc = msg.U32();
				UINT16	usNPC = msg.U16();
				UINT32	uiNPC = msg.U32();
				UINT8	ubProfile = msg.U8();
				if ( !msg.OK() )
					break;
				SOLDIERTYPE *pMerc = SoldierOf( usMerc, uiMerc );
				SOLDIERTYPE *pNPC = SoldierOf( usNPC, uiNPC );
				gubKnownTalker = ubTalker;
				gsKnownTalk = TalkText( ubTalker, pMerc, pNPC );
				if ( ubTalker != LocalPlayerID() )
				{
					Log( "client: seq %u TALK OPEN: %s (listening)", msg.Seq(), gsKnownTalk.c_str() );
					break;
				}
				gusMyTalkMerc = usMerc;
				guiMyTalkMercUnique = uiMerc;
				if ( pMerc == NULL || pNPC == NULL )
				{
					Log( "client: seq %u TALK OPEN: merc %u or NPC %u not here", msg.Seq(), usMerc, usNPC );
					break;
				}
				if ( gfLocalTalk && gfInTalkPanel )
					ClientClosePanel( "a new OPEN" );
				gfLocalTalk = CoopOpenTalkPanel( pNPC, pMerc );
				Log( "client: seq %u TALK OPEN: my talk, %s to %s (profile %u): panel %s", msg.Seq(), Name( pMerc ).c_str(),
					Name( pNPC ).c_str(), (UINT32)ubProfile, gfLocalTalk ? "open" : "NOT opened" );
				break;
			}
			case TALK_LINE:
			{
				UINT8	ubProfile = msg.U8();
				UINT16	usQuote = msg.U16();
				UINT16	usLine = msg.U16();
				if ( !msg.OK() || ubProfile >= NUM_PROFILES )
					break;
				BOOLEAN	fMine = usLine != 0 && gubKnownTalker == LocalPlayerID();		// the host waits for my LINE_OVER
				BOOLEAN fPanel = gfLocalTalk && gfInTalkPanel && gTalkPanel.ubCharNum == ubProfile;
				INT32	iFace = fPanel ? gTalkPanel.iFaceIndex : ListenFace( ubProfile );
				if ( iFace < 0 )
				{
					Log( "client: seq %u TALK LINE profile %u quote %u: no face", msg.Seq(), (UINT32)ubProfile, (UINT32)usQuote );
					if ( fMine )
						ClientSendLineOver( usLine, FALSE );
					break;
				}
				// Queued behind a line still playing here: the talker's skip is its own, everyone else hears and reads every
				// line to its end (before, a new line ended the old one).
				QuotesAllowOne( TRUE );
				BOOLEAN fQueued = CharacterDialogue( ubProfile, usQuote, iFace, fPanel ? DIALOGUE_NPC_UI : DIALOGUE_EXTERNAL_NPC_UI, FALSE, FALSE );
				BOOLEAN fPushed = QuotesAllowOne( FALSE );
				Log( "client: seq %u TALK LINE profile %u quote %u, %s: %s", msg.Seq(), (UINT32)ubProfile, (UINT32)usQuote,
					fPanel ? "my panel" : "listening", fQueued && fPushed ? "queued" : "not queued" );
				if ( fMine && fQueued && fPushed )
				{
					gusMyLine = usLine;
					gubMyLineProfile = ubProfile;
					gusMyLineQuote = usQuote;
					gfMyLineStarted = FALSE;
					giMyLineFace = -1;
					guiMyLineSince = GetTickCount();
				}
				else if ( fMine )
					ClientSendLineOver( usLine, FALSE );
				break;
			}
			case TALK_CLOSE:
				Log( "client: seq %u TALK CLOSE", msg.Seq() );
				if ( gfLocalTalk && gfInTalkPanel )
				{
					gfClosePending = TRUE;		// after the lines still in my queue (they use the panel's face)
					guiClosePendingSince = GetTickCount();
				}
				break;
			case TALK_OVER:
				Log( "client: seq %u TALK OVER", msg.Seq() );
				gubKnownTalker = NO_TALKER;
				gsKnownTalk.clear();
				if ( gfLocalLock )
				{
					gfLocalLock = FALSE;
					guiPendingOverrideEvent = LU_ENDUILOCK;
					HandleTacticalUI();
				}
				break;
			case TALK_LOCK:
			{
				UINT8 ubOn = msg.U8();
				if ( !msg.OK() )
					break;
				Log( "client: seq %u TALK LOCK %u", msg.Seq(), (UINT32)ubOn );
				gfLocalLock = ubOn != 0;
				if ( !gfLocalLock )
				{
					guiPendingOverrideEvent = LU_ENDUILOCK;
					HandleTacticalUI();
				}
				break;
			}
			case TALK_GIVE_PANEL:
			{
				UINT16 usMerc = msg.U16();
				if ( !msg.OK() || usMerc >= TOTAL_SOLDIERS )
					break;
				Log( "client: seq %u TALK GIVE_PANEL soldier %u", msg.Seq(), usMerc );
				gfSwitchPanel = TRUE;
				gbNewPanel = SM_PANEL;
				gubNewPanelParam = (UINT16)usMerc;
				break;
			}
			case TALK_MENU:
				ClientTalkMenu( msg );
				break;
			case TALK_JERRY:
			{
				UINT16 usQuote = msg.U16();
				if ( !msg.OK() )
					break;
#ifdef JA2UB
				QuotesAllowOne( TRUE );
				BOOLEAN fQueued = CharacterDialogue( JERRY_MILO_UB, usQuote, uiExternalStaticNPCFacesUB[ JERRY_MELO_FACE ], DIALOGUE_EXTERNAL_NPC_UI, FALSE, FALSE );
				BOOLEAN fPushed = QuotesAllowOne( FALSE );
				Log( "client: seq %u TALK JERRY quote %u (screen %u): %s", msg.Seq(), (UINT32)usQuote, guiCurrentScreen,
					fQueued && fPushed ? "queued" : "not queued" );
#else
				Log( "client: seq %u TALK JERRY quote %u: not a UB build", msg.Seq(), (UINT32)usQuote );
#endif
				break;
			}
			case TALK_CIV:
			{
				UINT16	usCiv = msg.U16();
				UINT32	uiCiv = msg.U32();
				UINT16	usQuoteID = msg.U16();
				UINT16	usEntry = msg.U16();
				SOLDIERTYPE *pCiv = msg.OK() ? SoldierOf( usCiv, uiCiv ) : NULL;
				if ( pCiv == NULL || guiCurrentScreen != GAME_SCREEN )
				{
					Log( "client: seq %u TALK CIV soldier %u: not shown", msg.Seq(), usCiv );
					break;
				}
				INT16 sX = 0, sY = 0;
				GetSoldierScreenPos( pCiv, &sX, &sY );
				BeginCivQuote( pCiv, usQuoteID, usEntry, sX, sY );
				Log( "client: seq %u TALK CIV soldier %u quote %u/%u", msg.Seq(), usCiv, (UINT32)usQuoteID, (UINT32)usEntry );
				break;
			}
			default:
				Log( "client: seq %u TALK: unknown op %u", msg.Seq(), (UINT32)ubOp );
				break;
		}
	}

	// A new OPEN of my own talk (a scene's next NPC) while the last panel's lines still play: it and all after it wait.
	static BOOLEAN ClientTalkHeld( const std::vector<UINT8> &data )
	{
		CoopReader msg( data );
		return msg.U8() == TALK_OPEN && msg.U8() == LocalPlayerID() && gfLocalTalk && gfInTalkPanel && gfClosePending;
	}

	BOOLEAN TalkClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_TALK )
			return FALSE;
		if ( !gHeldTalk.empty() || ClientTalkHeld( msg.Data() ) )
		{
			Log( "client: seq %u TALK held: my panel's lines still play", msg.Seq() );
			gHeldTalk.push_back( msg.Data() );
		}
		else
			ClientApplyTalk( msg );
		return TRUE;
	}

	// Client: is dialogue left to hear? The host's game loads here after it (CoopSync.cpp). Safety: a queue where nobody
	// talks for 20 s does not hold the load.
	BOOLEAN TalkClientLinesLeft()
	{
		static UINT32 uiQuietSince = 0, uiLastAsked = 0;
		UINT32 uiNow = GetTickCount();
		BOOLEAN fTalking = gpCurrentTalkingFace != NULL && gpCurrentTalkingFace->fTalking;
		if ( fTalking || uiNow - uiLastAsked > 1000 )
			uiQuietSince = uiNow;
		uiLastAsked = uiNow;
		if ( !fTalking && DialogueQueueIsEmpty() && gHeldTalk.empty() )
			return FALSE;
		if ( uiNow - uiQuietSince <= 20000 )
			return TRUE;
		Log( "client: talk: lines queued but nobody talked for 20 s: the load goes on" );
		return FALSE;
	}

	static void ClientUpdate()
	{
		// My talk's line has ended here (or left my queue without being said): the host's conversation goes on.
		if ( gusMyLine != 0 )
		{
			BOOLEAN fOver = gfMyLineStarted ? !FaceTalking( giMyLineFace ) : DialogueQueueIsEmpty() &&
				( gpCurrentTalkingFace == NULL || !gpCurrentTalkingFace->fTalking ) && GetTickCount() - guiMyLineSince > 1000;
			if ( fOver )
				ClientSendLineOver( gusMyLine, FALSE );
		}
		if ( gfClosePending )
		{
			BOOLEAN fQuiet = !FaceTalking( gTalkPanel.iFaceIndex ) && DialogueQueueIsEmpty();
			if ( gpCurrentTalkingFace != NULL && gpCurrentTalkingFace->fTalking )
				guiClosePendingSince = GetTickCount();		// a long line is not a stuck queue
			if ( fQuiet || GetTickCount() - guiClosePendingSince > 20000 )
			{
				if ( !fQuiet )
					EmptyDialogueQueue();
				if ( gfInTalkPanel )
					ClientClosePanel( fQuiet ? "the host closed it" : "the host closed it; lines still queued after 20 s dropped" );
				gfClosePending = FALSE;
				gfLocalTalk = FALSE;
			}
		}
		while ( !gHeldTalk.empty() && !ClientTalkHeld( gHeldTalk.front() ) )
		{
			std::vector<UINT8> data = gHeldTalk.front();
			gHeldTalk.pop_front();
			CoopReader msg( data );
			ClientApplyTalk( msg );
		}
		if ( gubKnownTalker == NO_TALKER )
			FreeListenFace( FALSE );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids (tools/coop_items_blocks.sh). Run from tactical's frame (the chat box is a screen of its own):
	// "/npc <profile> <x> <y>" (host): that NPC stands at the tile, as the quest debug screen's AddNPCToGridNo.
	// "/talk <merc> <soldier>": the talk click of that merc on that soldier (HandleTalkInit after its target).
	// "/approach <n>": a panel button (the talker's side). "/talkdone": Done (HandleTalkingMenuEscape).
	static std::string gsPendingAid;

	static SOLDIERTYPE *AidMerc( const std::string &sName )
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *p = id;
			if ( p->bActive && p->bInSector && p->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ p->ubProfile ].zNickname ).c_str(), sName.c_str() ) == 0 )
				return p;
		}
		return NULL;
	}

	static void AidPlaceNPC( int iProfile, int iX, int iY )
	{
		if ( !IsHost() )
			return ShowStatus( "/npc: host only (test aid)." );
		if ( iProfile <= 0 || iProfile >= NUM_PROFILES || iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS || !gfWorldLoaded )
			return ShowStatus( "Usage: /npc <profile> <x> <y>" );
		if ( FindSoldierByProfileID( (UINT8)iProfile, FALSE ) != NULL )
			return ShowStatus( "/npc: profile %d is in the sector already.", iProfile );
		INT32 sGridNo = iY * WORLD_COLS + iX;
		if ( !IsLocationSittable( sGridNo, FALSE ) )
			return ShowStatus( "/npc: no room at %d,%d.", iX, iY );
		SOLDIERCREATE_STRUCT	MercCreateStruct;
		SoldierID				ubID;
		MercCreateStruct.initialize();
		MercCreateStruct.bTeam = CIV_TEAM;
		MercCreateStruct.ubProfile = (UINT8)iProfile;
		MercCreateStruct.sSectorX = gWorldSectorX;
		MercCreateStruct.sSectorY = gWorldSectorY;
		MercCreateStruct.bSectorZ = gbWorldSectorZ;
		MercCreateStruct.sInsertionGridNo = sGridNo;
		SOLDIERTYPE *pSoldier = TacticalCreateSoldier( &MercCreateStruct, &ubID );
		if ( pSoldier == NULL )
			return ShowStatus( "/npc: the engine made no soldier." );
		pSoldier->aiData.bOrders = STATIONARY;
		pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
		pSoldier->usStrategicInsertionData = sGridNo;
		UpdateMercInSector( pSoldier, gWorldSectorX, gWorldSectorY, gbWorldSectorZ );
		AllTeamsLookForAll( NO_INTERRUPTS );
		INT16 sX, sY;
		ConvertGridNoToXY( pSoldier->sGridNo, &sX, &sY );
		ShowStatus( "/npc: %s (profile %d) is soldier %u at %d,%d.", Name( pSoldier ).c_str(), iProfile, (UINT32)(UINT16)pSoldier->ubID, sX, sY );
	}

	static void AidTalk( const std::string &sMerc, int iTarget )
	{
		const char *pSide = IsHost() ? "host" : "client";
		SOLDIERTYPE *pMerc = AidMerc( sMerc );
		SOLDIERTYPE *pTarget = iTarget >= 0 && iTarget < TOTAL_SOLDIERS ? MercPtrs[ iTarget ] : NULL;
		if ( pMerc == NULL || pTarget == NULL || !pTarget->bActive || !pTarget->bInSector )
			return ShowStatus( "/talk: no merc %s or soldier %d here.", sMerc.c_str(), iTarget );
		if ( !IsValidTalkableNPC( pTarget->ubID, FALSE, TRUE, FALSE ) )
			return ShowStatus( "/talk: soldier %d can not be talked to.", iTarget );
		if ( UITalk( pMerc, pTarget ) )
		{
			Log( "%s: /talk: %s to soldier %d: handled by co-op (a command or refused)", pSide, Name( pMerc ).c_str(), iTarget );
			return;
		}
		BOOLEAN fOK = HandleTalkInitFor( pMerc, pTarget, pTarget->sGridNo );
		Log( "%s: /talk: %s to soldier %d: engine %d", pSide, Name( pMerc ).c_str(), iTarget, fOK );
	}

	static void AidApproach( int iApproach )
	{
		const char *pSide = IsHost() ? "host" : "client";
		if ( !gfInTalkPanel || TalkPanelHidden() )
			return ShowStatus( "/approach: no talk panel of mine." );
		if ( UITalkApproach( (UINT8)iApproach ) )
			return Log( "client: /approach %d: sent", iApproach );
		INT32 iResult = CoopRunTalkApproach( (UINT8)iApproach );
		Log( "%s: /approach %d: result %d", pSide, iApproach, iResult );
	}

	static void RunPendingAid()
	{
		if ( gsPendingAid.empty() || guiCurrentScreen != GAME_SCREEN )
			return;
		std::string sText = gsPendingAid;
		gsPendingAid.clear();
		char zName[32] = "";
		int a = -1, b = -1, c = -1;
		if ( sscanf( sText.c_str(), "/npc %d %d %d", &a, &b, &c ) == 3 )
			AidPlaceNPC( a, b, c );
		else if ( sscanf( sText.c_str(), "/talk %31s %d", zName, &a ) == 2 )
			AidTalk( zName, a );
		else if ( sscanf( sText.c_str(), "/approach %d", &a ) == 1 )
			AidApproach( a );
		else if ( sText == "/talkclick" )		// a left click on the talk panel
		{
			TalkPanelBaseRegionClickCallback( NULL, MSYS_CALLBACK_REASON_LBUTTON_DWN );
			TalkPanelBaseRegionClickCallback( NULL, MSYS_CALLBACK_REASON_LBUTTON_UP );
			Log( "%s: /talkclick", IsHost() ? "host" : "client" );
		}
		else if ( sText == "/talkdone" )
		{
			if ( !gfInTalkPanel || TalkPanelHidden() )
				return ShowStatus( "/talkdone: no talk panel of mine." );
			gTalkPanel.fHandled = FALSE;
			BOOLEAN fOK = HandleTalkingMenuEscape( TRUE, FALSE );
			Log( "%s: /talkdone: %d", IsHost() ? "host" : "client", fOK );
		}
		else
			ShowStatus( "Usage: /npc <profile> <x> <y>, /talk <merc> <soldier>, /approach <n>, /talkdone" );
	}

	BOOLEAN TalkChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 5, "/npc " ) != 0 && sText.compare( 0, 6, "/talk " ) != 0 &&
			sText.compare( 0, 10, "/approach " ) != 0 && sText != "/talkdone" && sText != "/talkclick" )
			return FALSE;
		gsPendingAid = sText;
		return TRUE;
	}

	void TalkUpdate()
	{
		RunPendingAid();
		if ( IsHost() )
			HostUpdate();
		else if ( IsClient() )
			ClientUpdate();
	}

	// RecruitRPC and RecruitEPC (an NPC joins the team: an NPC action at a line's end or the panel's close, still in the
	// talk: seen in a log: "panel closed", MERC_NEW Ira, then "talk: over"). The player who
	// talked controls it, as a hire goes to the hiring player; before, every recruit went to the host.
	void RecruitedInTalk( UINT8 ubProfile )
	{
		if ( !IsActive() || !IsHost() || ubProfile == NO_PROFILE )
			return;
		if ( gubTalker == NO_TALKER )
		{
			Log( "host: %s recruited with no talk on: the host controls it", WideToUtf8( gMercProfiles[ ubProfile ].zNickname ).c_str() );
			return;
		}
		ControlSetOwner( ubProfile, gubTalker );
	}

	void TalkStop()
	{
		gubTalker = NO_TALKER;
		gfHidden = FALSE;
		gusTalkMerc = gusTalkNPC = NOBODY;
		gfOpenSent = FALSE;
		gfLockSent = FALSE;
		gfLocalTalk = FALSE;
		gfLocalLock = FALSE;
		gfClosePending = FALSE;
		gHeldTalk.clear();
		gusHeldLine = 0;
		gHeard.clear();
		gusMyLine = 0;
		gubKnownTalker = NO_TALKER;
		gsKnownTalk.clear();
		guiMapPress = 0;
	}
}
