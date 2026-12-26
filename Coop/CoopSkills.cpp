#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "Dialogue Control.h"
#include "Map Information.h"
#include "Handle UI.h"
#include "Interface.h"
#include "Isometric Utils.h"
#include "Overhead.h"
#include "Points.h"
#include "Rotting Corpses.h"
#include "screenids.h"
#include "gameloop.h"
#include "SkillCheck.h"
#include "Soldier Control.h"
#include "Text.h"
#include "worlddef.h"

// The skill menu: radio, disguise, turncoats, spotter, focus, dragging, canteens;
// and the \ key (break the window ahead, or drag what lies there).
//
// Also the Ctrl+. box (canteens, take off the disguise, improve gear, the militia's sector gear, test the disguise):
// SKILL_FUNCTION. "Improve gear" takes from the ground for the ordering player's own mercs only; canteens for everyone's.
//
// The menus are each player's own (SkillMenu.cpp); on a client the choice goes to the host as CMD_SKILL, where the
// engine's function runs as if that merc were selected (UseSkill and its kin ask for the selected soldier, the screen
// and the interface level: set for the call, then put back). The lines go to the player as the command's result.
// Turning an enemy (SKILLS_CREATE_TURNCOAT): the client opens the engine's box itself; its approach is the command.
// Concealing and gathering intel are assignments that take the merc off the map: not yet (group 4).
//
// The state group "skills" shows the result to every client. Dragging: the host's walk moves the dragged person, corpse
// or structure with each step (SOLDIERTYPE::MoveMerc). On a client the walk it replays moves a dragged person the same
// way; corpses, structures and items come as the host's messages (CORPSE, MAP_CHANGE, ITEM_ADD), so its own walk leaves
// them alone. A client never ends a drag by itself (IsDragging).

extern SoldierID prisonerdialoguetargetID;					// Overhead.cpp
void TurnCoatAttemptMessageBoxCallBack( UINT8 ubExitValue );	// Overhead.cpp
void TacticalFunctionSelectionMessageBoxCallBack( UINT8 ubExitValue );	// Handle Items.cpp
extern SOLDIERTYPE *gpTempSoldier;							// Handle Items.cpp

namespace coop
{
	static INT16	gsApproach = 0;			// host: the approach of the client's order TurnCoatAttemptMessageBoxCallBack runs for

	static const char *OpName( UINT8 ubOp )
	{
		static const char *aNames[] = { "skill", "artillery", "reinforcements", "turncoat", "stop dragging", "window or drag", "function box" };
		return ubOp < SKILL_OPS ? aNames[ ubOp ] : "?";
	}

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : std::string( "?" );
	}

	// Client: the choice of my merc's skill menu, or the key. iID: SKILL_USE a soldier, or NOBODY + a corpse (as
	// UseSkill's ID); SKILL_ARTILLERY the team; SKILL_REINFORCE the number; SKILL_TURNCOAT the approach (sTile: the enemy's).
	BOOLEAN UISkill( SOLDIERTYPE *pSoldier, UINT8 ubOp, UINT8 ubSkill, INT32 sTile, UINT32 uiID, UINT32 uiSector )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		if ( ubOp == SKILL_USE && ubSkill == SKILLS_CREATE_TURNCOAT )
			return FALSE;		// the box opens here first
		if ( SyncHoldsCommand( "CMD_SKILL" ) )
			return TRUE;
		if ( ubOp == SKILL_USE && ubSkill == SKILLS_DRAG && sTile == NOWHERE && uiID >= NOBODY )
		{
			UINT32 uiHost;
			if ( !ItemsHostCorpse( uiID - TOTAL_SOLDIERS, uiHost ) )
			{
				Log( "client: corpse %u to drag is not known on the host", uiID - TOTAL_SOLDIERS );
				ShowStatus( "Co-op: that body cannot be dragged now." );
				return TRUE;
			}
			uiID = TOTAL_SOLDIERS + uiHost;		// not NOBODY + ...: a SoldierID stops there (corpse 0 always)
		}
		CoopWriter msg( COOP_MSG_CMD_SKILL, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( ubOp );
		msg.U8( ubSkill );
		msg.U32( (UINT32)sTile );
		msg.U32( uiID );
		msg.U32( uiSector );
		msg.U8( (UINT8)gsInterfaceLevel );
		SendToHost( msg );
		Log( "client: CMD_SKILL soldier %u (%s) %s, skill %u, tile %d, id %u, sector %u", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			OpName( ubOp ), ubSkill, sTile, uiID, uiSector );
		return TRUE;
	}

	BOOLEAN UISkillTurncoat( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, INT16 sApproach )
	{
		return pTarget != NULL && UISkill( pSoldier, SKILL_TURNCOAT, SKILLS_CREATE_TURNCOAT, pTarget->sGridNo, (UINT32)sApproach, 0 );
	}

	INT16 TurncoatApproach( INT16 sSelected )
	{
		return gsApproach != 0 ? gsApproach : sSelected;
	}

	static BOOLEAN RunOp( SOLDIERTYPE *pSoldier, UINT8 ubOp, UINT8 ubSkill, INT32 sTile, UINT32 uiID, UINT32 uiSector, INT8 bLevel, std::string &sWhy )
	{
		BOOLEAN fResult = FALSE;
		switch ( ubOp )
		{
			case SKILL_USE:
				if ( !pSoldier->CanUseSkill( ubSkill, TRUE, sTile ) )
				{
					sWhy = Name( pSoldier ) + " cannot do that now.";
					return FALSE;
				}
				fResult = pSoldier->UseSkill( ubSkill, sTile, uiID );
				break;
			case SKILL_ARTILLERY:
				if ( !pSoldier->CanUseSkill( SKILLS_RADIO_ARTILLERY ) )
				{
					sWhy = Name( pSoldier ) + " cannot call artillery now.";
					return FALSE;
				}
				ubSkill = SKILLS_RADIO_ARTILLERY;
				fResult = pSoldier->OrderArtilleryStrike( uiSector, sTile, (UINT8)uiID );
				break;
			case SKILL_REINFORCE:
				if ( !pSoldier->CanUseSkill( SKILLS_RADIO_CALLREINFORCEMENTS ) )
				{
					sWhy = Name( pSoldier ) + " cannot call reinforcements now.";
					return FALSE;
				}
				ubSkill = SKILLS_RADIO_CALLREINFORCEMENTS;
				fResult = pSoldier->RadioCallReinforcements( uiSector, (UINT16)uiID );
				break;
			case SKILL_TURNCOAT:
			{
				// HandleTurncoatAttempt's conditions (it opened the box on the client), then the box's callback.
				SOLDIERTYPE *pTarget = SimpleFindSoldier( sTile, bLevel );
				if ( pTarget == NULL || pTarget->bTeam != ENEMY_TEAM || pTarget->ubProfile != NO_PROFILE || ( pTarget->usSoldierFlagMask2 & SOLDIER_TURNCOAT ) ||
					gTacticalStatus.Team[ ENEMY_TEAM ].bAwareOfOpposition || pTarget->RecognizeAsCombatant( pSoldier->ubID ) ||
					!pSoldier->CanUseSkill( SKILLS_CREATE_TURNCOAT, TRUE, sTile ) )
				{
					sWhy = Name( pSoldier ) + " cannot approach that enemy now.";
					return FALSE;
				}
				prisonerdialoguetargetID = pTarget->ubID;
				gsApproach = (INT16)uiID;
				TurnCoatAttemptMessageBoxCallBack( 2 );
				gsApproach = 0;
				return TRUE;		// the engine has no remark for it
			}
			case SKILL_STOP_DRAG:
				pSoldier->CancelDrag();
				return TRUE;
			case SKILL_FUNCTION:
			{
				SOLDIERTYPE	*pOldTemp = gpTempSoldier;
				KeysFor		keys( ControlHostRunningCommand() ? ControlHostRunningFor() : LocalPlayerID() );		// "improve gear": the player's own mercs
				gpTempSoldier = pSoldier;
				TacticalFunctionSelectionMessageBoxCallBack( (UINT8)uiID );
				gpTempSoldier = pOldTemp;
				return TRUE;
			}
			case SKILL_WINDOW_OR_DRAG:		// Turn Based Input.cpp '\\'
				if ( pSoldier->CanBreakWindow() )
				{
					if ( !EnoughPoints( pSoldier, GetAPsToBreakWindow( pSoldier, TRUE ), BP_USE_CROWBAR, TRUE ) )
						return FALSE;
					pSoldier->BreakWindow();
				}
				else if ( pSoldier->CanStartDrag() )
				{
					INT32 sAhead = NewGridNo( pSoldier->sGridNo, DirectionInc( pSoldier->ubDirection ) );
					if ( !EnoughPoints( pSoldier, GetAPsToStartDrag( pSoldier, sAhead ), 0, TRUE ) )
						return FALSE;
					pSoldier->StartDrag();
				}
				return TRUE;
		}
		AdditionalTacticalCharacterDialogue_CallsLua( pSoldier, ADE_SKILL_RESULT, ubSkill, fResult );		// as SkillMenu.cpp
		Log( "host: CMD_SKILL soldier %u: the engine's result %u", (UINT16)pSoldier->ubID, fResult );
		return TRUE;
	}

	BOOLEAN SkillsHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT8	ubOp = msg.U8();
		UINT8	ubSkill = msg.U8();
		INT32	sTile = (INT32)msg.U32();
		UINT32	uiID = msg.U32();
		UINT32	uiSector = msg.U32();
		INT8	bLevel = (INT8)msg.U8();
		BOOLEAN	fTile = !TileIsOutOfBounds( sTile );
		BOOLEAN	fOK = msg.OK() && ubOp < SKILL_OPS && ubSkill < SKILLS_MAX && ( fTile || sTile == NOWHERE ) && uiSector < 256 && bLevel >= 0 && bLevel <= 1;
		if ( fOK && ubOp == SKILL_USE )
		{
			// The drag and the turncoat skills use the id. The menu gives a tile, or (drag) a soldier or a corpse.
			if ( ubSkill == SKILLS_CREATE_TURNCOAT || ubSkill == SKILLS_RADIO_ARTILLERY || ubSkill == SKILLS_RADIO_CALLREINFORCEMENTS )
				fOK = FALSE;
			else if ( ubSkill == SKILLS_DRAG && !fTile )
				fOK = uiID < (UINT32)TOTAL_SOLDIERS || ( uiID >= NOBODY && uiID - (UINT32)(UINT16)NOBODY < (UINT32)giNumRottingCorpse && gRottingCorpse[ uiID - NOBODY ].fActivated );
			else
				fOK = fTile && uiID <= NOBODY;
		}
		if ( fOK && ( ubOp == SKILL_ARTILLERY || ubOp == SKILL_TURNCOAT ) )
			fOK = fTile;
		if ( fOK && ubOp == SKILL_ARTILLERY )
			fOK = uiID == MILITIA_TEAM || uiID == OUR_TEAM;
		if ( fOK && ubOp == SKILL_TURNCOAT )
			fOK = uiID >= 1 && uiID <= 4;
		if ( fOK && ubOp == SKILL_FUNCTION )
			fOK = uiID >= 1 && uiID <= 7;
		if ( !fOK )
		{
			Log( "host: bad CMD_SKILL from player %u (op %u, skill %u, tile %d, id %u, sector %u)", ubPlayer, ubOp, ubSkill, sTile, uiID, uiSector );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_SKILL", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_SKILL seq %u from player %u: soldier %u (%s) %s, skill %u, tile %d, id %u, sector %u, ap %d", msg.Seq(), ubPlayer, usID,
			Name( pSoldier ).c_str(), OpName( ubOp ), ubSkill, sTile, uiID, uiSector, pSoldier->bActionPoints );
		const char *pMode = ControlModeRefusal( ubTurnBased );
		if ( pMode != NULL )
		{
			sWhy = pMode;
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;

		SoldierID	oldSelected = gusSelectedSoldier;
		INT16		sOldLevel = gsInterfaceLevel;
		UINT32		uiOldScreen = guiCurrentScreen;
		UINT32		uiOldOverride = guiPendingOverrideEvent;
		BOOLEAN		fOldMulti = gTacticalStatus.fAtLeastOneGuyOnMultiSelect;
		gusSelectedSoldier = pSoldier->ubID;
		gsInterfaceLevel = bLevel;
		// Concealing takes the last merc off the sector: the engine then unloads it and goes to the map screen from tactical only,
		// so it must see the host's own screen.
		BOOLEAN		fConceal = ubOp == SKILL_USE && ( ubSkill == SKILLS_INTEL_CONCEAL || ubSkill == SKILLS_INTEL_GATHERINTEL );
		if ( !fConceal )
			guiCurrentScreen = GAME_SCREEN;		// the host may be on its map screen (background tactical)
		gTacticalStatus.fAtLeastOneGuyOnMultiSelect = FALSE;
		ControlApplying( 1 );
		BOOLEAN fDone = RunOp( pSoldier, ubOp, ubSkill, sTile, uiID, uiSector, bLevel, sWhy );
		ControlApplying( -1 );
		gTacticalStatus.fAtLeastOneGuyOnMultiSelect = fOldMulti;
		guiCurrentScreen = uiOldScreen;
		guiPendingOverrideEvent = uiOldOverride;
		gsInterfaceLevel = sOldLevel;
		if ( !fConceal || ( gfWorldLoaded && oldSelected != NOBODY && oldSelected->bInSector ) )
			gusSelectedSoldier = oldSelected;
		GroupsFlush( "the skill" );
		return fDone;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The state group "skills" (CoopGroups.cpp)

#define RADIO_FLAGS		( SOLDIER_RADIO_OPERATOR_LISTENING | SOLDIER_RADIO_OPERATOR_JAMMING | SOLDIER_RADIO_OPERATOR_SCANNING )

	// The engine leaves sDragCorpseID at 0 for a merc that never dragged (and saves it so) and checks at each use that the
	// body lies beside the merc (IsDragging): so does the host's value here, and a client after a load (SkillsSyncLoaded).
	// r85-x: a client's Esc went out as "stop dragging" and lowered no weapon.
	static BOOLEAN CorpseBeside( SOLDIERTYPE *pSoldier )
	{
		INT16 sID = pSoldier->sDragCorpseID;
		return sID >= 0 && sID < giNumRottingCorpse && gRottingCorpse[ sID ].fActivated && pSoldier->bInSector && pSoldier->CanDragCorpse( sID );
	}

	static BOOLEAN DragsCorpse( SOLDIERTYPE *pSoldier )
	{
		return IsClient() ? pSoldier->sDragCorpseID >= 0 : CorpseBeside( pSoldier );
	}

	void SkillsSyncLoaded()
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			if ( id->bActive && id->sDragCorpseID >= 0 && !CorpseBeside( id ) )
				id->sDragCorpseID = -1;
	}

	void SkillsFields( SOLDIERTYPE *pSoldier, std::vector<GROUP_FIELD> &f )
	{
		BOOLEAN fOurs = pSoldier->bTeam == OUR_TEAM;
		GroupFieldAdd( f, "turncoat", ( pSoldier->usSoldierFlagMask2 & SOLDIER_TURNCOAT ) ? 1 : 0, 1, 0 );
		GroupFieldAdd( f, "radio", fOurs ? (INT32)( pSoldier->usSoldierFlagMask & RADIO_FLAGS ) : 0, 4, 0 );
		GroupFieldAdd( f, "focus", fOurs && ( pSoldier->usSoldierFlagMask2 & SOLDIER_TRAIT_FOCUS ) ? pSoldier->sFocusGridNo : NOWHERE, 4, 0 );
		GroupFieldAdd( f, "spotter", fOurs ? (INT16)pSoldier->usSkillCounter[ SOLDIER_COUNTER_SPOTTER ] : 0, 2, 0 );
		GroupFieldAdd( f, "suspicion", fOurs ? (INT32)pSoldier->usSkillCooldown[ SOLDIER_COOLDOWN_INTEL_PENALTY ] : 0, 4, 0 );
		GroupFieldAdd( f, "dragperson", fOurs ? (INT32)(UINT16)pSoldier->usDragPersonID : (INT32)(UINT16)NOBODY, 4, 0 );
		GroupFieldAdd( f, "dragcorpse", fOurs && DragsCorpse( pSoldier ) ? 1 : 0, 1, 0 );
		GroupFieldAdd( f, "dragtile", fOurs ? pSoldier->sDragGridNo : NOWHERE, 4, 0 );
	}

	void SkillsApply( SOLDIERTYPE *pSoldier, const std::vector<GROUP_FIELD> &f, UINT32 uiSeq )
	{
		if ( f[0].iValue )
			pSoldier->usSoldierFlagMask2 |= SOLDIER_TURNCOAT;
		else
			pSoldier->usSoldierFlagMask2 &= ~SOLDIER_TURNCOAT;
		if ( pSoldier->bTeam != OUR_TEAM )
			return;
		pSoldier->usSoldierFlagMask = ( pSoldier->usSoldierFlagMask & ~(UINT32)RADIO_FLAGS ) | ( (UINT32)f[1].iValue & RADIO_FLAGS );
		pSoldier->sFocusGridNo = f[2].iValue;
		if ( f[2].iValue != NOWHERE )
			pSoldier->usSoldierFlagMask2 |= SOLDIER_TRAIT_FOCUS;
		else
			pSoldier->usSoldierFlagMask2 &= ~SOLDIER_TRAIT_FOCUS;
		pSoldier->usSkillCounter[ SOLDIER_COUNTER_SPOTTER ] = (UINT16)f[3].iValue;
		pSoldier->usSkillCooldown[ SOLDIER_COOLDOWN_INTEL_PENALTY ] = (UINT32)f[4].iValue;
		UINT16	usPerson = (UINT16)f[5].iValue;
		BOOLEAN	fWas = pSoldier->usDragPersonID != NOBODY || pSoldier->sDragCorpseID >= 0 || pSoldier->sDragGridNo != NOWHERE;
		if ( (UINT16)pSoldier->usDragPersonID != usPerson )
			pSoldier->CancelDrag();		// puts the person down on the tile's middle, as the host's
		pSoldier->usDragPersonID = usPerson;
		pSoldier->sDragCorpseID = f[6].iValue ? 0 : -1;		// only that there is one: the host moves it
		pSoldier->sDragGridNo = f[7].iValue;
		BOOLEAN	fNow = usPerson != NOBODY || f[6].iValue || f[7].iValue != NOWHERE;
		if ( fWas != fNow )
			Log( "client: seq %u soldier %u %s (person %u, corpse %d, structure at %d)", uiSeq, (UINT16)pSoldier->ubID, fNow ? "drags" : "drags nothing",
				usPerson, f[6].iValue, f[7].iValue );
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
	}

	// Client: the last step of a walk is no walk here (the merc is put at the host's position, CoopAnim.cpp): the dragged
	// person moves with it as in MoveMerc: onto the tile the merc left, or by its offset on the same tile (Wolf
	// stayed a tile behind).
	void SkillsDragFollows( SOLDIERTYPE *pSoldier, INT32 sFrom )
	{
		if ( !IsClient() || pSoldier->usDragPersonID == NOBODY )
			return;
		SOLDIERTYPE *pPerson = pSoldier->usDragPersonID;
		if ( !pPerson->bActive || !pPerson->bInSector )
			return;
		INT32	sTile = sFrom != pSoldier->sGridNo ? sFrom : pPerson->sGridNo;
		INT16	sX, sY, sMercX, sMercY;
		ConvertGridNoToCenterCellXY( sTile, &sX, &sY );
		ConvertGridNoToCenterCellXY( pSoldier->sGridNo, &sMercX, &sMercY );
		FLOAT	dX = sX + pSoldier->dXPos - sMercX, dY = sY + pSoldier->dYPos - sMercY;
		pPerson->ubDirection = pSoldier->ubDirection;
		pPerson->EVENT_InternalSetSoldierPosition( dX, dY, FALSE, FALSE, FALSE );
	}

	// Host: a merc drags that soldier (its place changes without a walk of its own: not compared).
	BOOLEAN SkillsIsDragged( SOLDIERTYPE *pSoldier )
	{
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			if ( id->bActive && id->bInSector && id->usDragPersonID == pSoldier->ubID )
				return TRUE;
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aid: "/skill <merc> <number> [<x> <y> [<soldier id>]]" (UseSkill as the menu calls it; drag: a soldier id, or
	// "corpse" for the first body beside the merc), "/skill <merc> key" (the \ key), "/skill <merc> stop" (ESC),
	// "/skill <merc> box<1-7>" (a button of the Ctrl+. box),
	// "/skill <merc>" logs the group's values on this side.

	BOOLEAN SkillsChatCommand( const std::string &sText )
	{
		if ( sText.compare( 0, 7, "/skill " ) != 0 )
			return FALSE;
		char	zWho[64] = "", zWhat[16] = "", zID[16] = "";
		int		iX = -1, iY = -1;
		int		iArgs = sscanf( sText.c_str() + 7, "%63s %15s %d %d %15s", zWho, zWhat, &iX, &iY, zID );
		SOLDIERTYPE *pSoldier = NULL;
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
			if ( id->bActive && id->bInSector && !_stricmp( Name( id ).c_str(), zWho ) )
				pSoldier = id;
		if ( pSoldier == NULL || !gfWorldLoaded )
		{
			ShowStatus( "Usage: /skill <merc> [<number>|key|stop [<x> <y> [<soldier id>|corpse]]]" );
			return TRUE;
		}
		if ( iArgs == 1 )
		{
			std::vector<GROUP_FIELD> f;
			SkillsFields( pSoldier, f );
			Log( "%s: /skill soldier %u: %s", IsHost() ? "host" : "client", (UINT16)pSoldier->ubID, GroupFieldsText( f ).c_str() );
			ShowStatus( "/skill: logged." );
			return TRUE;
		}
		INT32	sTile = iX >= 0 && iY >= 0 && iX < WORLD_COLS && iY < WORLD_ROWS ? iY * WORLD_COLS + iX : NOWHERE;
		UINT8	ubOp = !_stricmp( zWhat, "key" ) ? SKILL_WINDOW_OR_DRAG : !_stricmp( zWhat, "stop" ) ? SKILL_STOP_DRAG : SKILL_USE;
		UINT8	ubSkill = ubOp == SKILL_USE ? (UINT8)atoi( zWhat ) : 0;
		UINT32	uiID = NOBODY;
		if ( !_strnicmp( zWhat, "box", 3 ) )
		{
			ubOp = SKILL_FUNCTION;
			ubSkill = 0;
			uiID = (UINT32)atoi( zWhat + 3 );
		}
		if ( ubSkill >= SKILLS_MAX )
			return TRUE;
		if ( ubOp == SKILL_USE && ubSkill != SKILLS_DRAG && zID[0] != 0 )
			uiID = (UINT32)atoi( zID );		// the menu's soldier (a turncoat)
		if ( ubSkill == SKILLS_DRAG && zID[0] != 0 )
		{
			sTile = NOWHERE;
			uiID = (UINT32)atoi( zID );
			if ( !_stricmp( zID, "corpse" ) )
			{
				std::vector<INT16> corpses = GetCorpseIDsNearGridNo( pSoldier->sGridNo, pSoldier->pathing.bLevel, 1 );
				if ( corpses.empty() )
				{
					ShowStatus( "/skill: no body beside the merc." );
					return TRUE;
				}
				uiID = TOTAL_SOLDIERS + corpses[0];
			}
		}
		if ( !UISkill( pSoldier, ubOp, ubSkill, sTile, uiID, 0 ) )
		{
			std::string sWhy;
			SoldierID old = gusSelectedSoldier;
			gusSelectedSoldier = pSoldier->ubID;
			RunOp( pSoldier, ubOp, ubSkill, sTile, uiID, 0, (INT8)gsInterfaceLevel, sWhy );
			gusSelectedSoldier = old;
		}
		ShowStatus( "/skill: %s, %s %u.", Name( pSoldier ).c_str(), OpName( ubOp ), ubSkill );
		return TRUE;
	}
}
