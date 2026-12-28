#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "Interface.h"
#include "Interface Panels.h"
#include "Map Information.h"
#include "opplist.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "Weapons.h"

// How a merc is set to act: stealth, scope mode, weapon mode, barrels per shot,
// the grenade launcher's delayed explosion. Plain values on the soldier that the UI's keys and buttons change at once
// (ToggleStealthMode, ChangeScopeMode, ChangeWeaponMode) and the rules read later: noise and the cost of a step
// (stealth), sight and the chance to hit (scope), the shot itself.
//
// They belong to the merc's player. Client: a change its player made goes to the host as CMD_MODES, all five values
// (ModesClientScan, once per frame before the host's results are applied, and before a move or attack order). The host
// sets them; the state group "modes" (CoopGroups.cpp) shows every client the host's values, and so also what the host's
// engine changes itself (single shot again after an attached launcher's shot, hip fire ends when suppression makes a
// merc crouch, stealth off after a battle).
//
// A STATE the host sent before it ran my newest CMD_MODES has older values: not applied while an order is unanswered,
// nor when its seq is below the answer's. What the engine changes here while a host result is applied is not my
// player's choice and is not sent. Another player's merc changed by my UI is set back.

extern SOLDIERTYPE	*gpSMCurrentMerc;
extern BOOLEAN		gfUIForceReExamineCursorData;

namespace coop
{
	struct MODES
	{
		INT8	bStealth;
		INT8	bScope;
		INT8	bWeapon;
		UINT8	ubBarrel;
		UINT8	ubDelay;

		bool operator==( const MODES &o ) const
		{
			return bStealth == o.bStealth && bScope == o.bScope && bWeapon == o.bWeapon && ubBarrel == o.ubBarrel && ubDelay == o.ubDelay;
		}
	};

	struct KNOWN
	{
		UINT32	uiUnique;
		MODES	modes;
	};

	static std::map<UINT16, KNOWN>	gKnown;			// client: the values the host has or gets (sent, applied, loaded)
	static std::map<UINT16, UINT32>	gUnanswered;	// client: soldier -> CMD_MODES without an answer
	static std::map<UINT16, UINT32>	gAnswerSeq;		// client: soldier -> the host's seq of the newest answer

	static MODES ModesOf( SOLDIERTYPE *pSoldier )
	{
		MODES m;
		m.bStealth = pSoldier->bStealthMode ? 1 : 0;
		m.bScope = pSoldier->bScopeMode;
		m.bWeapon = pSoldier->bWeaponMode;
		m.ubBarrel = max( 1, pSoldier->usBarrelMode );		// 0 and 1 are the same (UseGunWrapper)
		m.ubDelay = pSoldier->usGLDelayMode ? 1 : 0;
		return m;
	}

	static std::string ModesText( const MODES &m )
	{
		char zText[96];
		sprintf( zText, "stealth %d, scope %d, weapon %d, barrels %u, delay %u", m.bStealth, m.bScope, m.bWeapon, m.ubBarrel, m.ubDelay );
		return zText;
	}

	static BOOLEAN ModesValid( const MODES &m )
	{
		return m.bStealth >= 0 && m.bStealth <= 1 && m.bScope >= USE_ALT_WEAPON_HOLD && m.bScope < NUM_SCOPE_MODES &&
			m.bWeapon >= 0 && m.bWeapon < NUM_WEAPON_MODES && m.ubBarrel >= 1 && m.ubDelay <= 1;
	}

	static void ModesSet( SOLDIERTYPE *pSoldier, const MODES &m )
	{
		pSoldier->bStealthMode = m.bStealth;
		pSoldier->bScopeMode = m.bScope;
		pSoldier->usBarrelMode = m.ubBarrel;
		pSoldier->usGLDelayMode = m.ubDelay;
		// The burst flags only with a new weapon mode, as ChangeWeaponMode's end: they count while a burst runs, and the
		// number of autofire rounds is the player's (it goes with CMD_ATTACK).
		if ( pSoldier->bWeaponMode != m.bWeapon )
		{
			pSoldier->bWeaponMode = m.bWeapon;
			BOOLEAN fAuto = m.bWeapon == WM_AUTOFIRE || m.bWeapon == WM_ATTACHED_GL_AUTO || m.bWeapon == WM_ATTACHED_UB_AUTO;
			BOOLEAN fBurst = m.bWeapon == WM_BURST || m.bWeapon == WM_ATTACHED_GL_BURST || m.bWeapon == WM_ATTACHED_UB_BURST;
			pSoldier->bDoAutofire = fAuto ? 1 : 0;
			pSoldier->bDoBurst = fAuto || fBurst ? 1 : 0;
		}
		if ( pSoldier == gpSMCurrentMerc )
			gfUIStanceDifferent = TRUE;			// the panel's stealth button
		gfUIForceReExamineCursorData = TRUE;
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
	}

	// The state group's values (CoopGroups.cpp): the player team only, other teams' are the host's AI's.
	void ModesFields( SOLDIERTYPE *pSoldier, GROUP_FIELDS &f )
	{
		MODES m = { 0, 0, 0, 1, 0 };
		if ( pSoldier->bTeam == OUR_TEAM )
			m = ModesOf( pSoldier );
		GroupFieldAdd( f, "stealth", m.bStealth, 1, 0 );
		GroupFieldAdd( f, "scope", m.bScope, 1, 0 );
		GroupFieldAdd( f, "weapon", m.bWeapon, 1, 0 );
		GroupFieldAdd( f, "barrels", m.ubBarrel, 1, 0 );
		GroupFieldAdd( f, "delay", m.ubDelay, 1, 0 );
	}

	void ModesApply( SOLDIERTYPE *pSoldier, const GROUP_FIELDS &f, UINT32 uiSeq )
	{
		if ( pSoldier->bTeam != OUR_TEAM )
			return;
		UINT16	usID = (UINT16)pSoldier->ubID;
		MODES	m = { (INT8)f[0].iValue, (INT8)f[1].iValue, (INT8)f[2].iValue, (UINT8)f[3].iValue, (UINT8)f[4].iValue };

		std::map<UINT16, UINT32>::iterator a = gAnswerSeq.find( usID );
		if ( gUnanswered.count( usID ) || ( a != gAnswerSeq.end() && (INT32)( uiSeq - a->second ) < 0 ) )
		{
			Log( "client: seq %u modes of soldier %u not applied: older than my own change", uiSeq, usID );
			return;
		}
		if ( !ModesValid( m ) )
		{
			Log( "client: seq %u bad modes for soldier %u: %s", uiSeq, usID, ModesText( m ).c_str() );
			return;
		}
		if ( !( ModesOf( pSoldier ) == m ) )
			ModesSet( pSoldier, m );
		KNOWN known = { pSoldier->uiUniqueSoldierIdValue, m };
		gKnown[ usID ] = known;
	}

	static void ModesSend( SOLDIERTYPE *pSoldier, const MODES &m )
	{
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CMD_MODES, uiSeq );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( (UINT8)m.bStealth );
		msg.U8( (UINT8)m.bScope );
		msg.U8( (UINT8)m.bWeapon );
		msg.U8( m.ubBarrel );
		msg.U8( m.ubDelay );
		SendToHost( msg );
		gUnanswered[ (UINT16)pSoldier->ubID ] = uiSeq;
		DesyncOwnCommandSent( (UINT16)pSoldier->ubID, uiSeq );
		Log( "client: seq %u CMD_MODES soldier %u: %s", uiSeq, (UINT16)pSoldier->ubID, ModesText( m ).c_str() );
	}

	// Client: what my player changed since the last look goes to the host. fSend FALSE (right after host results were
	// applied): the values are only taken as known.
	static void ModesScan( BOOLEAN fSend )
	{
		if ( !gfWorldLoaded )
		{
			gKnown.clear();
			return;
		}
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE	*pSoldier = id;
			UINT16		usID = (UINT16)id;
			if ( pSoldier == NULL || !pSoldier->bActive || !pSoldier->bInSector )
			{
				gKnown.erase( usID );
				continue;
			}
			MODES	now = ModesOf( pSoldier );
			KNOWN	known = { pSoldier->uiUniqueSoldierIdValue, now };
			std::map<UINT16, KNOWN>::iterator it = gKnown.find( usID );
			if ( fSend && it != gKnown.end() && it->second.uiUnique == known.uiUnique && !( it->second.modes == now ) )
			{
				if ( ControlOwnerOf( pSoldier ) == LocalPlayerID() )
					ModesSend( pSoldier, now );
				else
				{
					Log( "client: modes of soldier %u (another player's) changed here, set back: %s", usID, ModesText( it->second.modes ).c_str() );
					ModesSet( pSoldier, it->second.modes );
					continue;
				}
			}
			gKnown[ usID ] = known;
		}
	}

	void ModesClientScan( BOOLEAN fSend )
	{
		// While the host loads or a sync arrives nothing is sent and nothing taken as known: a load resets the values
		// (ModesSyncLoaded), else the change goes out afterwards.
		if ( !IsClient() || !SessionIsConnected() || SyncClientSectorLoading() || SyncClientBusy() )
			return;
		ModesScan( fSend );
	}

	void ModesClientAnswered( UINT16 usID, UINT32 uiSeq, UINT32 uiOrder )
	{
		std::map<UINT16, UINT32>::iterator it = gUnanswered.find( usID );
		if ( it != gUnanswered.end() && it->second == uiOrder )
			gUnanswered.erase( it );
		gAnswerSeq[ usID ] = uiSeq;
		DesyncOwnCommandAnswered( usID, uiSeq, uiOrder );
	}

	void ModesSyncLoaded()
	{
		gKnown.clear();
		gUnanswered.clear();		// an order the host dropped while it loaded gets no answer
	}

	void ModesStop()
	{
		gKnown.clear();
		gUnanswered.clear();
		gAnswerSeq.clear();
	}

	// Host: CMD_MODES. No turn or attack check of its own: single player's keys have none (the order still waits for an
	// attack under way like every command).
	BOOLEAN ModesHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		MODES	m;
		m.bStealth = (INT8)msg.U8();
		m.bScope = (INT8)msg.U8();
		m.bWeapon = (INT8)msg.U8();
		m.ubBarrel = msg.U8();
		m.ubDelay = msg.U8();

		if ( !msg.OK() || !ModesValid( m ) )
		{
			Log( "host: bad CMD_MODES from player %u", ubPlayer );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_MODES", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		MODES old = ModesOf( pSoldier );
		ModesSet( pSoldier, m );
		Log( "host: CMD_MODES seq %u from player %u: soldier %u: %s (was %s)", msg.Seq(), ubPlayer, usID, ModesText( m ).c_str(),
			ModesText( old ).c_str() );
		if ( old.bScope != m.bScope )
			ManLooksForOtherTeams( pSoldier );		// as SetScopeMode (Turn Based Input.cpp)
		GroupsFlush( "the modes' answer" );			// the other players get them before what the merc does next
		return TRUE;
	}

	// Test aid "/modes" (both sides): the values of every merc in the sector.
	BOOLEAN ModesChatCommand( const std::string &sText )
	{
		if ( sText != "/modes" )
			return FALSE;
		std::string sAll;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( gfWorldLoaded && pSoldier->bActive && pSoldier->bInSector )
				sAll += ( sAll.empty() ? "" : "; " ) + std::to_string( (UINT32)(UINT16)id ) + ": " + ModesText( ModesOf( pSoldier ) );
		}
		Log( "%s: /modes %s", IsHost() ? "host" : "client", sAll.c_str() );
		ShowStatus( "/modes: logged." );
		return TRUE;
	}

	// The squad's stealth key (Alt+Z, a mouse button): only this player's mercs.
	BOOLEAN OthersMerc( SOLDIERTYPE *pMerc )
	{
		return IsActive() && SessionIsConnected() && pMerc != NULL && pMerc->bTeam == OUR_TEAM && ControlOwnerOf( pMerc ) != LocalPlayerID();
	}
}
