#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <stdlib.h>
#include <algorithm>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "Animation Control.h"
#include "GameSettings.h"
#include "Handle Items.h"
#include "Handle UI.h"
#include "Interface.h"
#include "Interface Control.h"
#include "Interface Cursors.h"
#include "Interface Items.h"
#include "Interface Panels.h"
#include "input.h"
#include "english.h"
#include "Isometric Utils.h"
#include "Item Types.h"
#include "Items.h"
#include "finances.h"
#include "Game Clock.h"
#include "LaptopSave.h"
#include "LOS.h"
#include "Map Information.h"
#include "message.h"
#include "MessageBoxScreen.h"
#include "opplist.h"
#include "Overhead.h"
#include "PATHAI.H"
#include "physics.h"
#include "Points.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier macros.h"
#include "Soldier Profile.h"
#include "Text.h"
#include "InterfaceItemImages.h"	// the host's own cursor (HostMapCursorSet)
#include "Cursor Control.h"
#include "Cursors.h"
#include "Weapons.h"
#include "worlddef.h"
#include "worldman.h"
#include "World Items.h"
#include "Tactical Save.h"
#include "Squads.h"
#include "Keys.h"
#include "Explosion Control.h"
#include "mousesystem.h"

extern BOOLEAN HandleNailsVestFetish( SOLDIERTYPE *pSoldier, UINT32 uiHandPos, UINT16 usReplaceItem );		// Interface Panels.cpp
BOOLEAN CheckPocketEmpty( SOLDIERTYPE *pSoldier, INT16 sPocket );		// Interface Items.cpp
extern BOOLEAN gfReEvaluateEveryonesNothingToDo;		// Assignments.cpp
extern UINT32 guiMapInventoryFilter;		// Map Screen Interface Map Inventory.cpp (a sort's filter)

// Client commands 1:
// a client's pick up (with the pickup menu), drop, give (pass) and throw (toss) of an item run on the host, through
// the engine functions its own UI calls; the client sees the results through what exists (MOVE, ANIM, SLOT,
// ITEM_ADD / ITEM_REMOVE, THROW, EXPLOSION). A grenade thrown from the hand is an attack (CMD_ATTACK, CoopControl.cpp).
//
// Pick up: SoldierPickupItem (Handle Items.cpp) on a client sends CMD_PICKUP (the pool's first item by its host index,
// the tile, the z level). The host checks the item is still there ("the item is gone": the second of two players
// asking for it), runs the UI's check (UIOkForItemPickup) and SoldierPickupItem: walk, pending action, the pickup
// animation, and at its script code 493 HandleSoldierPickupItem. With several items the engine opens the pickup menu
// there (Handle Items.cpp HandleSoldierPickupItem, after the walk and the bend down; the soldier frozen); for a
// client's merc the host sends PICKUP_MENU to that player instead (the host item indices the menu lists) and keeps the
// merc frozen. The client opens the engine's own menu over its pool (InitializeItemPickupMenu, paused as in single
// player); its OK (SoldierGetItemFromWorld with the selection) or Cancel (the menu closing unanswered) goes back as
// CMD_PICKUP_CHOICE; the host unfreezes the merc and runs SoldierGetItemFromWorld with the chosen items still there.
// A new order of that player for the merc, or the player leaving, closes a menu the host waits for.
//
// Drop, give, throw: the click with an item on the cursor (HandleItemPointerClick, Interface Items.cpp) runs its own
// checks on the client and picks its branch; the client sends that branch as CMD_ITEM_DROP, CMD_ITEM_GIVE (pass to a
// merc nearby, or give to an escort or recruited NPC) or CMD_THROW, with the source slot as it was before the drag
// (item, count, hash; kept at BeginItemPointer) and the cursor's count and hash. Its cursor empties at once. The host
// checks the slot still holds the same object (first command wins), takes the same objects out as BeginItemPointer
// did (MoveThisObjectTo, then HandleTacticalEffectsOfEquipmentChange as the inventory panel), into its own temporary
// object (never the host player's gpItemPointer), and runs the branch with it: the same calls and AP costs as the UI.
// A refusal sends that slot back to the player (SLOT), which puts the item back on its side.
//
// While a client drags an item (local until the drop), its desync check counts the slot as before the drag, and a
// SLOT for that slot from the host ends the drag ("item changed"). A sync load ends the drag and the menu first, and
// takes no cursor from the host's save (LoadItemCursorFromSavedGame).
//
// the inventory panel's placement (SMInvClickCallback -> UIHandleItemPlacement -> PlaceObject) is
// CMD_ITEM_MOVE, from a slot or from the player's cursor holder (what a swap or a partial stack left on its cursor;
// the host keeps one per player, HOLDER tells the player). Host logic that would put an item on the host player's
// cursor for a client's merc puts it into that player's holder; a player who leaves gets its holder's item placed.
// Ctrl+click (stack, attach) and the merge question are refused on a client (rolls; a later step).
//
// Test aids (both sides; run from tactical's frame, the chat box being a screen of its own):
//   /pickup <merc> <x> <y> [menu <i,j,..|all|cancel>]	the UI's pickup click at that tile (Turn Based Input.cpp,
//										the item pool branch); "menu": answer the next pickup menu of that merc so
//   /itemto <merc> <slot|hand> <x> <y>	the slot's item onto the cursor (BeginItemPointer, one object) and the
//										cursor's click at that tile (HandleItemPointerClick, with the UI state the
//										cursor code sets: the soldier there, the action points shown)
//   /toss <merc> <x> <y>				the attack click with the throwable item in hand at that tile (UIHandleMercAttack)
//   /cursor <merc> <slot|hand>			the slot's item onto the cursor (a drag that stays)
//   /invclick <merc> <slot|hand> [...]	the inventory panel's left click on each slot in turn (SMInvClickCallback;
//										the panel is switched to that merc first): pick up, place, swap
//   /invslots <merc> <slot|hand> [...]	log those slots (item, count, hash) and the cursor
//   /invclick tokens: c<slot> Ctrl+click, u<slot> Shift+right click, y<slot>/n<slot> a click whose message
//										box (the merge question) is answered yes/no, face a click on the merc's body
//   /desc <merc> <slot> attach [pos] | detach <item> | ammo	the description box of that slot and a click in it
//   /reload <merc>						the reload key (the point check, then AutoReload)
//   /ring <merc> <pos>					the key ring popup and a left click on that position
//   /care <merc>						log camouflage, smell, food, drink, breath, AP
//
// CMD_ITEM_OP, see HostCmdItemOp below.
//
// the map screen's inventory panel (MAPInvClickCallback, its body click, Shift+right click), the
// description box and the stack popup on both screens, and the sector inventory of the loaded sector use the same
// commands. CMD_ITEM_MOVE and CMD_ITEM_OP carry the screen (the host runs the map screen's checks: no 3 AP for another
// merc, the move cost only in combat) and the stack index of an object the stack popup took. CMD_ITEM_MOVE has a sector
// end: from a sector item (the host's world item index, its item, count and hash; the client finds the world item its
// stash entry was copied from) or into the sector (AddItemToPool at the merc's feet, as the stash's placement and the
// rebuild at the inventory's close do). The client's stash is a view: it is not saved back at the close (that rebuilds
// the world items, ClientSkipsSectorInvSave) and is built again from the world items after each host change. The
// stash's own edits (delete, flags, sort buttons, Alt, Ctrl, swaps with a sector item, the sector stack popup) and
// other sectors than the loaded one are refused on a client. The host refuses sector moves while its own
// sector inventory of that sector is open (its stash would write the old items back at its close).
//   /mapinv <merc> <slot|cN|uN|face> [...]	the map screen panel's click (MAPInvClickCallback: left, Ctrl+left,
//										Shift+right; face: the body), the merc selected and its inventory shown first
//   /pool sort <n>						the sector inventory's sort button n (SORT_*)
//   /pool open|close|log				the sector inventory of the loaded sector; log: its entries
//   /poolclick <n|item:<id>|empty> [shift]	the left click on stash entry n (or the first with that item, or the
//										first empty one; shift: the whole stack)
//   /popup <merc> <slot> <obj> [take|place|unload]	the stack popup of that slot, a click on object obj
//   /poolclick ... ctrl|ctrlshift|right|rightshift|rightctrl	with Ctrl, or the right click
//   /spopup <obj> [take|box|unload]		a click on the open sector stack list
//   /desc box attach [pos] | detach[ctrl] <item> | ammo	a click in the box open now
//   /desc pool <item> attach [pos] | detach[ctrl] <item> | ammo | quick <item>	the box of the first
//										stash entry of that item (the selected merc's); quick: the attachment list
//   /template write|read <merc> <name>	the stash's template buttons
//   /pocket <merc> <slot> <item> [ammo]	the pocket popup of an empty slot, its option

// Engine functions and values without a header.
BOOLEAN SoldierCanSeeCatchComing( SOLDIERTYPE *pSoldier, INT32 sSrcGridNo );		// Interface Items.cpp
BOOLEAN ItemPoolOKForPickup( SOLDIERTYPE *pSoldier, ITEM_POOL *pItemPool, INT8 bZLevel );	// Handle Items.cpp
void UIHandleMercAttack( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTargetSoldier, INT32 usMapPos );	// Handle UI.cpp
extern BOOLEAN		gfBadThrowItemCTGH;			// Interface Items.cpp
extern BOOLEAN		gfDontChargeAPsToPickup;
extern SOLDIERTYPE	*gpSMCurrentMerc;			// Interface Panels.cpp
extern INT8			gbItemPointerSrcSlot;		// Interface Items.cpp
extern void			DeletePool( ITEM_POOL *pItemPool );		// Interface Items.cpp
extern void			MercStealFromMerc( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget );	// Soldier Control.cpp
extern BOOLEAN		gfInItemPickupMenu;			// Interface Items.cpp
extern INT16		gsCurrentActionPoints;		// Handle UI.cpp (Sys Globals.h)
// the map screen and the sector inventory (mapscreen.cpp, Map Screen Interface Map Inventory.cpp).
extern BOOLEAN		fShowMapInventoryPool;
extern BOOLEAN		fMapInventoryItem;
extern BOOLEAN		fTeamPanelDirty;
extern BOOLEAN		fMapPanelDirty;
extern BOOLEAN		fCharacterInfoPanelDirty;
extern BOOLEAN		fItemDescDelete;			// Interface Items.cpp
extern UINT16		sSelMapX;
extern UINT16		sSelMapY;
extern INT32		iCurrentMapSectorZ;
extern std::vector<WORLDITEM>	pInventoryPoolList;
void MAPEndItemPointer();
void InternalMAPBeginItemPointer( SOLDIERTYPE *pSoldier );
void BuildStashForSelectedSector( INT16 sMapX, INT16 sMapY, INT16 sMapZ );
void CreateDestroyMapInventoryPoolButtons( BOOLEAN fExitFromMapScreen );	// the host's Ctrl+click into the sector
void ChangeSelectedMapSector( INT16 sMapX, INT16 sMapY, INT8 bMapZ );		// mapscreen.cpp
BOOLEAN CanPlayerUseSectorInventory( SOLDIERTYPE *pSelectedSoldier );
BOOLEAN CompatibleAmmoForGun( OBJECTTYPE *pTryObject, OBJECTTYPE *pTestObject );
INT8 MapInvClickAid( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubHow );			// mapscreen.cpp (test aids)
INT8 StackPopupAid( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubObj, UINT8 ubHow );	// mapscreen.cpp
INT8 MapPoolAid( UINT8 ubWhat, INT32 iIndex, UINT8 ubHow );						// Map Screen Interface Map Inventory.cpp
INT8 SectorPopupAid( UINT8 ubObj, UINT8 ubHow );									// mapscreen.cpp
BOOLEAN ItemDescAidQuickAttach( UINT16 usItem );									// Interface Items.cpp
BOOLEAN PocketPopupAid( SOLDIERTYPE *pSoldier, INT16 sPocket, UINT16 usItem, BOOLEAN fAmmo );	// Interface Items.cpp
void PocketPlaceFromStack( OBJECTTYPE * pObj, UINT16 pocket, SOLDIERTYPE* pSoldier );	// Interface Items.cpp
void PocketAmmoFromCrate( UINT16 item, UINT16 pocket, SOLDIERTYPE* pSoldier );		// Interface Items.cpp
void WriteEquipmentTemplate( SOLDIERTYPE* pSoldier, STR16 name );					// Handle Items.cpp
void ReadEquipmentTable( SOLDIERTYPE* pSoldier, std::string name );				// Handle Items.cpp

// key ring, money split, robot reload, reload all, sector item lists (no header for these).
BOOLEAN IsValidAmmoToReloadRobot( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObject );		// Interface Items.cpp
BOOLEAN MAPInternalInitItemDescriptionBox( OBJECTTYPE *pObject, UINT8 ubStatusIndex, SOLDIERTYPE *pSoldier );	// mapscreen.cpp
BOOLEAN ApplyEquipmentTemplateFlat( SOLDIERTYPE* pSoldier, const UINT16 *pFlat, UINT32 uiCount );	// Handle Items.cpp
extern MOUSE_REGION	gMPanelRegion;				// mapscreen.cpp (the host's own cursor)
extern OBJECTTYPE	*gpItemPopupObject;			// Interface Items.cpp (the sector stack list's entry)
void HandleTBReloadAllForSquad( INT8 bSquad );		// Turn Based Input.cpp
void HandleTBReloadAll( void );						// Turn Based Input.cpp
BOOLEAN MoneySplitAid( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT32 uiAmount );	// Interface Items.cpp (test aid)
BOOLEAN MoneyAccountAid( SOLDIERTYPE *pSoldier, UINT32 uiAmount );				// Interface Items.cpp (test aid, Part A2)
extern WorldItems	gAllWorldItems;				// World Items.cpp
extern SOLDIERTYPE	*gpItemDescSoldier;			// Interface Items.cpp
extern OBJECTTYPE	*gpItemDescObject;			// Interface Items.cpp (the menu's item)
extern OBJECTTYPE	*gpItemDescPrevObject;
extern BOOLEAN		gfItemDescObjectIsAttachment;
extern BOOLEAN		gfSkipDestroyTransformPopup;
BOOLEAN ItemDescHeadlessRun( UINT8 ubKind, INT32 iArg, SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, UINT8 ubStatusIndex, OBJECTTYPE *pParent, UINT32 uiScreen );
BOOLEAN ItemDescAidTransform( UINT8 ubKind, INT32 iArg );		// Interface Items.cpp (test aid)
BOOLEAN ItemDescAidOpenAttachment( UINT16 usItem );				// Interface Items.cpp (test aid)

#define NO_HOST_ITEM		0xFFFFFFFF
#define MAX_MENU_ITEMS		255

namespace coop
{
	enum ItemCmdKind		// CMD_ITEM_* : the branch of HandleItemPointerClick the client took
	{
		KIND_DROP = 0,		// at its feet or next to it (sDist <= 1, no other soldier there)
		KIND_PASS,			// to a merc of the team nearby (PASSING_ITEM_DISTANCE_OKLIFE): AutoPlaceObject
		KIND_GIVE,			// to a talkable soldier who is an escort or a recruited NPC: SoldierGiveItem (walk, animation)
		KIND_THROW,			// toss to the tile, or to a merc who sees it coming (catch)
		KIND_ROBOT,			// the item given to the robot: its reload (HandleItemPointerClick's robot branch)
	};

	static const char *KindName( UINT8 ubKind )
	{
		switch ( ubKind )
		{
			case KIND_DROP:		return "drop";
			case KIND_PASS:		return "pass";
			case KIND_GIVE:		return "give";
			case KIND_THROW:	return "throw";
			case KIND_ROBOT:	return "robot reload";
			default:			return "?";
		}
	}

	static std::string Name( SOLDIERTYPE *pSoldier )
	{
		return pSoldier != NULL ? WideToUtf8( pSoldier->GetName() ) : std::string( "nobody" );
	}

	static std::string ListText( const std::vector<UINT32> &list )
	{
		std::string s;
		for ( size_t i = 0; i < list.size(); i++ )
		{
			char z[16];
			_snprintf( z, sizeof(z) - 1, "%s%d", i ? " " : "", (INT32)list[i] );
			z[ sizeof(z) - 1 ] = '\0';
			s += z;
		}
		return s;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the drag (BeginItemPointer) and the slot before it

	enum { DRAG_SLOT = 0, DRAG_KEYRING = 1 };		// what the drag's ubSlot names
	// Where a command's cursor item comes from (CMD_ITEM_DROP/GIVE/THROW and CMD_ITEM_MOVE; the first two kinds
	// and the key ring for drop, give and throw too) and where a move puts it.
	enum { MOVE_FROM_SLOT = 0, MOVE_FROM_HOLDER = 1, MOVE_FROM_SECTOR = 2, MOVE_FROM_KEYRING = 3 };
	enum { MOVE_TO_SLOT = 0, MOVE_TO_SECTOR = 1, MOVE_TO_KEYRING = 2 };

	struct DRAG
	{
		BOOLEAN		fActive = FALSE;
		UINT16		usID = 0;
		UINT32		uiUnique = 0;
		UINT8		ubSlot = 0;
		OBJECTTYPE	before;				// the slot before the drag
		UINT32		uiBeforeHash = 0;
		UINT32		uiCursorHash = 0;
		UINT32		uiCmdSeq = 0;			// in flight: the command that touches the slot
		UINT16		usCmd = 0;
		UINT8		ubObj = 0xFF;			// the stack popup took that object of the stack (0xFF: from the top)
		UINT8		ubFrom = DRAG_SLOT;		// DRAG_KEYRING: ubSlot is a key ring position
		UINT8		ubKeyID = 0;			// the key ring position before the drag (DRAG_KEYRING)
		UINT8		ubKeyNumber = 0;
		UINT32		uiSplit = 0;			// money split from the slot (the amount; 0: a plain take)
		std::vector< std::pair<INT8, OBJECTTYPE> >	pockets;	// carrying gear: its pockets before the drag (below)
	};
	static DRAG			gDrag;
	// Commands sent from or to a slot whose answer from the host has not arrived yet, one entry per command and slot, in
	// the order sent (seen: a check the host took before it ran the throw arrived after the client had
	// emptied the slot locally, a false inventory difference). An entry ends with the host's SLOT that answers its
	// command (or a newer one: the host runs them in order; SLOT carries the command's seq), a sync load, or the
	// session's end. While a soldier has entries, the desync check leaves out its inventory and vitals (items-p3-45
	// check 358 taken before the host had the client's two moves; ItemCmdsPending), and a SLOT for a slot that a
	// still unanswered command of mine touches is not applied (the answer brings the host's value; else one frame of
	// slot 5 emptied by the answer to the first of two moves).
	static std::vector<DRAG>	gInFlight;
	static BOOLEAN		gfBeginPending = FALSE;
	static UINT16		gusBeginID = 0;
	static UINT8		gubBeginSlot = 0;
	static OBJECTTYPE	gBeginBefore;
	// Carrying gear taken from its slot takes its pockets' contents into its LBE node at once (BeginItemPointer:
	// MoveThisObjectTo with the soldier): until the drop's command the host still has them in the pockets (else
	// a check during such a drag "repaired" a pocket, the item was then in the pocket and the vest).
	static std::vector< std::pair<INT8, OBJECTTYPE> >	gBeginPockets;

	static void PocketsBefore( SOLDIERTYPE *pSoldier, UINT8 ubSlot, std::vector< std::pair<INT8, OBJECTTYPE> > &out )
	{
		out.clear();
		if ( !UsingNewInventorySystem() || !IsSlotAnLBESlot( ubSlot ) )
			return;
		std::vector<INT8> pockets;
		GetLBESlots( ubSlot, pockets );
		for ( size_t i = 0; i < pockets.size(); i++ )
			if ( pockets[i] >= 0 && (UINT32)pockets[i] < pSoldier->inv.size() )
				out.push_back( std::make_pair( pockets[i], pSoldier->inv[ pockets[i] ] ) );
	}
	static BOOLEAN		gfKeyBeginPending = FALSE;	// BeginKeyRingItemPointer runs
	static KEY_ON_RING	gKeyBeginBefore;
	static UINT8		gubKeyBeginPos = 0;

	// the map screen has its own cursor functions (mapscreen.cpp MAPEndItemPointer, InternalMAPBeginItemPointer).
	static BOOLEAN OnMapScreen()
	{
		return guiCurrentScreen == MAP_SCREEN || ( guiTacticalInterfaceFlags & INTERFACE_MAPSCREEN ) != 0;
	}

	// Another player's merc's items on this player's screen: free on the map screen unless that merc is
	// in the loaded sector and there is combat or its player is in tactical (the host repeats the check).
	static BOOLEAN OthersItemsFree( SOLDIERTYPE *pSoldier )
	{
		return OnMapScreen() && ControlMapItemsRefusal( pSoldier, LocalPlayerID() ).empty();
	}

	static void CursorEnd()
	{
		if ( OnMapScreen() )
			MAPEndItemPointer();
		else
			EndItemPointer();
	}

	static void CursorBegin( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, INT8 bSlot )
	{
		if ( OnMapScreen() )
		{
			gItemPointer = *pObj;
			InternalMAPBeginItemPointer( pSoldier );
			gbItemPointerSrcSlot = bSlot;
		}
		else
			InternalBeginItemPointer( pSoldier, pObj, bSlot );
	}

	static void PanelsDirty( SOLDIERTYPE *pSoldier )
	{
		if ( pSoldier != NULL )
			DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		if ( OnMapScreen() )
		{
			fTeamPanelDirty = TRUE;
			fMapPanelDirty = TRUE;
			fCharacterInfoPanelDirty = TRUE;	// the closed panel's hand slots (DisplayCharacterInfo)
		}
	}

	void ItemPointerBegins( SOLDIERTYPE *pSoldier, UINT8 ubSlot )
	{
		if ( !IsClient() || pSoldier == NULL || ubSlot >= pSoldier->inv.size() )
			return;
		gfBeginPending = TRUE;
		gusBeginID = (UINT16)pSoldier->ubID;
		gubBeginSlot = ubSlot;
		gBeginBefore = pSoldier->inv[ ubSlot ];
		PocketsBefore( pSoldier, ubSlot, gBeginPockets );
	}

	void ItemPointerBegun( SOLDIERTYPE *pSoldier, UINT8 ubSlot )
	{
		if ( !IsClient() || pSoldier == NULL )
			return;
		BOOLEAN fPending = gfBeginPending && gusBeginID == (UINT16)pSoldier->ubID && gubBeginSlot == ubSlot;
		gfBeginPending = FALSE;
		gDrag.fActive = FALSE;
		if ( !fPending || gpItemPointer == NULL || gpItemPointerSoldier != pSoldier || gbItemPointerSrcSlot != (INT8)ubSlot )
			return;
		gDrag.fActive = TRUE;
		gDrag.usID = (UINT16)pSoldier->ubID;
		gDrag.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		gDrag.ubSlot = ubSlot;
		gDrag.before = gBeginBefore;
		gDrag.pockets = gBeginPockets;
		gDrag.uiBeforeHash = GroupsObjectHash( gDrag.before );
		gDrag.uiCursorHash = GroupsObjectHash( *gpItemPointer );
		gDrag.ubObj = 0xFF;
		gDrag.ubFrom = DRAG_SLOT;
		gDrag.uiSplit = 0;
		if ( ControlHooksOn() )
			Log( "client: drag from soldier %u slot %u: item %u x%u (the slot had x%u)", gDrag.usID, ubSlot, gpItemPointer->usItem,
				gpItemPointer->ubNumberOfObjects, gDrag.before.ubNumberOfObjects );
	}

	// MAPBeginItemPointer does not set the source slot (BeginItemPointer does; DragValid checks it).
	void MapItemPointerBegun( SOLDIERTYPE *pSoldier, UINT8 ubSlot )
	{
		if ( !IsClient() || pSoldier == NULL )
			return;
		if ( gpItemPointer != NULL && gpItemPointerSoldier == pSoldier )
			gbItemPointerSrcSlot = (INT8)ubSlot;
		ItemPointerBegun( pSoldier, ubSlot );
	}

	// the stack popup took object ubObj of that slot onto the cursor (RemoveObjectAtIndex).
	static void SectorPopupTaken( UINT8 ubObj );		// below

	void StackPopupTaken( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubObj )
	{
		if ( ubSlot == 0xFF && InSectorStackPopup() && gpItemPointer != NULL && ControlHooksOn() && !ControlIsApplying() )
		{
			SectorPopupTaken( ubObj );
			return;
		}
		if ( !IsClient() || pSoldier == NULL )
			return;
		if ( gpItemPointer != NULL && gpItemPointerSoldier == pSoldier )
			gbItemPointerSrcSlot = (INT8)ubSlot;
		ItemPointerBegun( pSoldier, ubSlot );
		if ( gDrag.fActive )
		{
			gDrag.ubObj = ubObj;
			Log( "client: the drag is object %u of the stack (the stack popup)", ubObj );
		}
	}

	// the key ring (BeginKeyRingItemPointer): a drag from ring position ubPos.
	void KeyRingPointerBegins( SOLDIERTYPE *pSoldier, UINT8 ubPos )
	{
		gfKeyBeginPending = FALSE;
		if ( !IsClient() || pSoldier == NULL || pSoldier->pKeyRing == NULL || ubPos >= NUM_KEYS )
			return;
		gfKeyBeginPending = TRUE;
		gusBeginID = (UINT16)pSoldier->ubID;
		gubKeyBeginPos = ubPos;
		gKeyBeginBefore = pSoldier->pKeyRing[ ubPos ];
	}

	void KeyRingPointerBegun( SOLDIERTYPE *pSoldier, UINT8 ubPos )
	{
		if ( !IsClient() || pSoldier == NULL )
			return;
		BOOLEAN fPending = gfKeyBeginPending && gusBeginID == (UINT16)pSoldier->ubID && gubKeyBeginPos == ubPos;
		gfKeyBeginPending = FALSE;
		gDrag.fActive = FALSE;
		if ( !fPending || gpItemPointer == NULL || gpItemPointerSoldier != pSoldier )
			return;
		gDrag.fActive = TRUE;
		gDrag.usID = (UINT16)pSoldier->ubID;
		gDrag.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		gDrag.ubSlot = ubPos;
		gDrag.before.initialize();
		gDrag.pockets.clear();
		gDrag.uiBeforeHash = 0;
		gDrag.uiCursorHash = GroupsObjectHash( *gpItemPointer );
		gDrag.ubObj = 0xFF;
		gDrag.ubFrom = DRAG_KEYRING;
		gDrag.ubKeyID = gKeyBeginBefore.ubKeyID;
		gDrag.ubKeyNumber = gKeyBeginBefore.ubNumber;
		gDrag.uiSplit = 0;
		gbItemPointerSrcSlot = (INT8)ubPos;
		if ( ControlHooksOn() )
			Log( "client: drag from soldier %u key ring position %u: item %u x%u (the position had key %u x%u)", gDrag.usID, ubPos,
				gpItemPointer->usItem, gpItemPointer->ubNumberOfObjects, gDrag.ubKeyID, gDrag.ubKeyNumber );
	}

	// the description box's money split (RemoveMoney). Refused on a client: money from the player's account (the
	// host's balance), a split while the cursor holds money (it adds to it), money not in a slot. Else the split is a
	// drag from that slot with its amount (the commands' "split").
	BOOLEAN UIMoneySplitRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot, BOOLEAN fFromAccount, UINT32 uiAmount )
	{
		gfBeginPending = FALSE;
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() )
			return FALSE;
		// Part A2. RemoveMoney refused a held item other than money before this hook.
		// Held money: the split (from the account or the slot) adds to it, a command on the cursor's money; the account
		// with an empty cursor: a command that makes the cursor. Nothing changes here (the caller resets the amounts);
		// the host's SLOT and HOLDER bring the result.
		BOOLEAN fHolding = gpItemPointer != NULL && gpItemPointer->exists();
		if ( fHolding && gpItemPointer->usItem != MONEY )
			return ControlClientRefuses( pSoldier, "Splitting money while holding an item" );
		// The account's box opens only with an empty cursor (Interface Panels.cpp ~7850: with money on the cursor the
		// button deposits), so the account never adds to held money.
		if ( fFromAccount )
			return fHolding ? ControlClientRefuses( pSoldier, "Taking money from the account while holding money" )
				: UIInvOp( INV_OP_ACCOUNTMONEY, pSoldier, 0xFF, 0, (INT32)uiAmount );
		if ( fHolding )
		{
			if ( pSoldier == NULL || ubSlot >= pSoldier->inv.size() )
				return ControlClientRefuses( pSoldier, "Splitting money that is not in a slot" );
			return UIInvOp( INV_OP_MONEYADD, pSoldier, ubSlot, 0, (INT32)uiAmount, 0, 0 );
		}
		if ( pSoldier == NULL || ubSlot >= pSoldier->inv.size() )
			return ControlClientRefuses( pSoldier, "Splitting money that is not in a slot" );
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() && !OthersItemsFree( pSoldier ) )		// free on the map screen
			return ControlClientRefuses( pSoldier, "Splitting another player's money" );
		ItemPointerBegins( pSoldier, ubSlot );
		return FALSE;
	}

	void UIMoneySplitDone( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT32 uiAmount )
	{
		if ( !IsClient() || pSoldier == NULL )
			return;
		if ( gpItemPointer != NULL && gpItemPointerSoldier == pSoldier )
			gbItemPointerSrcSlot = (INT8)ubSlot;
		ItemPointerBegun( pSoldier, ubSlot );
		if ( gDrag.fActive )
		{
			gDrag.uiSplit = uiAmount;
			Log( "client: the drag is %u of the money in the slot (the split)", uiAmount );
		}
	}

	// The cursor holds what that drag put there, still.
	static BOOLEAN DragValid()
	{
		if ( !gDrag.fActive || gpItemPointer == NULL || gpItemPointerSoldier == NULL )
			return FALSE;
		SOLDIERTYPE *pSoldier = gpItemPointerSoldier;
		return (UINT16)pSoldier->ubID == gDrag.usID && pSoldier->uiUniqueSoldierIdValue == gDrag.uiUnique &&
			gbItemPointerSrcSlot == (INT8)gDrag.ubSlot && GroupsObjectHash( *gpItemPointer ) == gDrag.uiCursorHash;
	}

	OBJECTTYPE *ItemCmdsDragOriginal( SOLDIERTYPE *pSoldier, UINT32 uiSlot )
	{
		if ( !IsClient() || pSoldier == NULL )
			return NULL;
		for ( DRAG &d : gInFlight )		// the oldest: the slot as the host has it until it runs my commands
			if ( d.ubFrom == DRAG_SLOT && d.usID == (UINT16)pSoldier->ubID && d.uiUnique == pSoldier->uiUniqueSoldierIdValue && d.ubSlot == uiSlot )
				return &d.before;
		if ( !gDrag.fActive || gDrag.ubFrom != DRAG_SLOT || (UINT16)pSoldier->ubID != gDrag.usID || !DragValid() )
			return NULL;
		if ( uiSlot == gDrag.ubSlot )
			return &gDrag.before;
		for ( size_t i = 0; i < gDrag.pockets.size(); i++ )
			if ( (UINT32)gDrag.pockets[i].first == uiSlot )
				return &gDrag.pockets[i].second;
		return NULL;
	}

	// the key ring position before my drag or my command from it (the check's "keyring" group).
	BOOLEAN ItemCmdsKeyRingOriginal( SOLDIERTYPE *pSoldier, UINT32 uiPos, UINT8 &ubKeyID, UINT8 &ubNumber )
	{
		if ( !IsClient() || pSoldier == NULL )
			return FALSE;
		for ( DRAG &d : gInFlight )
			if ( d.ubFrom == DRAG_KEYRING && d.usID == (UINT16)pSoldier->ubID && d.uiUnique == pSoldier->uiUniqueSoldierIdValue && d.ubSlot == uiPos )
			{
				ubKeyID = d.ubKeyID;
				ubNumber = d.ubKeyNumber;
				return TRUE;
			}
		if ( !gDrag.fActive || gDrag.ubFrom != DRAG_KEYRING || (UINT16)pSoldier->ubID != gDrag.usID || uiPos != gDrag.ubSlot || !DragValid() )
			return FALSE;
		ubKeyID = gDrag.ubKeyID;
		ubNumber = gDrag.ubKeyNumber;
		return TRUE;
	}

	BOOLEAN ItemCmdsPending( SOLDIERTYPE *pSoldier )
	{
		if ( !IsClient() || pSoldier == NULL )
			return FALSE;
		for ( DRAG &d : gInFlight )
			if ( d.usID == (UINT16)pSoldier->ubID && d.uiUnique == pSoldier->uiUniqueSoldierIdValue )
				return TRUE;
		return FALSE;
	}

	// the description box stays open after a client's attach, detach or ammo click,
	// as in single player. Its clicks wait until the host answers (the SLOT of that slot answering the command, or a
	// refusal); then the box is opened again on the slot's new item (its attachment regions were made from the old one).
	struct BOX_WAIT
	{
		BOOLEAN		fActive = FALSE;
		BOOLEAN		fRefresh = FALSE;
		UINT16		usID = 0;
		UINT8		ubSlot = 0;
		UINT32		uiSeq = 0;
		BOOLEAN		fSector = FALSE;		// the box of a sector entry (shared slot uiPool, object ubSub)
		UINT32		uiPool = 0;
		UINT8		ubSub = 0;
	};
	static BOX_WAIT		gBoxWait;

	static void BoxAnswered( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT32 uiAnswers )
	{
		if ( !gBoxWait.fActive || uiAnswers == 0 || uiAnswers < gBoxWait.uiSeq || (UINT16)pSoldier->ubID != gBoxWait.usID || ubSlot != gBoxWait.ubSlot )
			return;
		gBoxWait.fActive = FALSE;
		gBoxWait.fRefresh = TRUE;
		Log( "client: the description box's command %u is answered (SLOT of soldier %u slot %u): the box shows the new item", uiAnswers,
			(UINT16)pSoldier->ubID, ubSlot );
	}

	// Client, from the frame: the box of that slot opened again (tactical: as the panel's right click; the map screen: as
	// its panel's), or nothing if the player closed it meanwhile.
	static void BoxRefresh()
	{
		if ( !gBoxWait.fRefresh )
			return;
		gBoxWait.fRefresh = FALSE;
		SOLDIERTYPE *pSoldier = gBoxWait.usID < TOTAL_SOLDIERS ? MercPtrs[ gBoxWait.usID ] : NULL;
		if ( gBoxWait.fSector )
		{
			// the box of a sector entry: closed, my view built again from the host's list (it waits
			// while a box points into it), then the box of that shared slot's entry again.
			gBoxWait.fSector = FALSE;
			if ( pSoldier == NULL || !InItemDescriptionBox() || gpItemDescSoldier != pSoldier || !fShowMapInventoryPool )
			{
				Log( "%s: the description box of shared slot %u was closed meanwhile", IsHost() ? "host" : "client", gBoxWait.uiPool );
				return;
			}
			DeleteItemDescriptionBox();
			fItemDescDelete = FALSE;
			if ( InSectorStackPopup() )
			{
				// The sector stack list points into my view too: it is not built again now, so the box stays closed.
				Log( "%s: the description box of shared slot %u closed (the sector stack list is open)", IsHost() ? "host" : "client", gBoxWait.uiPool );
				return;
			}
			INT32 iView = SectorInvRebuildViewFor( gBoxWait.uiPool );
			BOOLEAN fOpen = FALSE;
			if ( iView >= 0 && pInventoryPoolList[ iView ].object.exists() )
				fOpen = MAPInternalInitItemDescriptionBox( &pInventoryPoolList[ iView ].object,
					gBoxWait.ubSub < pInventoryPoolList[ iView ].object.ubNumberOfObjects ? gBoxWait.ubSub : 0, pSoldier );
			fMapPanelDirty = TRUE;
			Log( "%s: the description box of shared slot %u %s", IsHost() ? "host" : "client", gBoxWait.uiPool, fOpen ? "opened again on the host's item" :
				"closed (the entry is empty or the box did not open)" );
			return;
		}
		// an attachment's own box (a transformed attachment) counts as its parent slot's box; it
		// opens again as that slot's box (the attachment it showed may be gone or moved in the host's item).
		BOOLEAN fAttachmentBox = pSoldier != NULL && InItemDescriptionBox() && gfItemDescObjectIsAttachment && gBoxWait.ubSlot < pSoldier->inv.size() &&
			gpItemDescPrevObject == &pSoldier->inv[ gBoxWait.ubSlot ];
		if ( pSoldier == NULL || !InItemDescriptionBox() || gpItemDescSoldier != pSoldier || ( ItemDescObjectSlot() != gBoxWait.ubSlot && !fAttachmentBox ) )
		{
			Log( "client: the description box of soldier %u slot %u was closed meanwhile", gBoxWait.usID, gBoxWait.ubSlot );
			return;
		}
		DeleteItemDescriptionBox();
		fItemDescDelete = FALSE;
		BOOLEAN fOpen = FALSE;
		if ( pSoldier->inv[ gBoxWait.ubSlot ].exists() )
		{
			if ( OnMapScreen() )
				fOpen = MAPInternalInitItemDescriptionBox( &pSoldier->inv[ gBoxWait.ubSlot ], 0, pSoldier );
			else
				fOpen = ItemDescAidOpen( pSoldier, gBoxWait.ubSlot );		// InitItemDescriptionBox as the panel's right click
		}
		PanelsDirty( pSoldier );
		Log( "client: the description box of soldier %u slot %u %s", gBoxWait.usID, gBoxWait.ubSlot,
			fOpen ? "opened again on the host's item" : "closed (the slot is empty or the box did not open)" );
	}

	static BOOLEAN BoxWaits( SOLDIERTYPE *pSoldier )
	{
		if ( !gBoxWait.fActive )
			return FALSE;
		ShowStatus( "Co-op: waiting for the host's answer to the last item action." );
		Log( "client: a description box click while command %u waits: not sent", gBoxWait.uiSeq );
		(void)pSoldier;
		return TRUE;
	}

	BOOLEAN ItemCmdsSlotChanged( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT32 uiSeq, UINT32 uiAnswers )
	{
		if ( !IsClient() || pSoldier == NULL )
			return TRUE;
		BOOLEAN	fHad = FALSE;
		UINT32	uiNewest = 0;
		for ( size_t i = gInFlight.size(); i-- > 0; )
		{
			DRAG &d = gInFlight[i];
			if ( d.ubFrom != DRAG_SLOT || d.usID != (UINT16)pSoldier->ubID || d.ubSlot != ubSlot )
				continue;
			fHad = TRUE;
			if ( uiAnswers != 0 && d.uiCmdSeq <= uiAnswers )
			{
				Log( "client: seq %u SLOT for soldier %u slot %u answers my command %u: settled", uiSeq, (UINT16)pSoldier->ubID, ubSlot,
					d.uiCmdSeq );
				gInFlight.erase( gInFlight.begin() + i );
			}
			else if ( d.uiCmdSeq > uiNewest )
				uiNewest = d.uiCmdSeq;
		}
		if ( uiNewest != 0 )
		{
			Log( "client: seq %u SLOT for soldier %u slot %u (answers %u) not applied: my command %u touches it, its answer brings the host's value",
				uiSeq, (UINT16)pSoldier->ubID, ubSlot, uiAnswers, uiNewest );
			return FALSE;
		}
		(void)fHad;
		BoxAnswered( pSoldier, ubSlot, uiAnswers );		// the description box waits for this
		if ( !gDrag.fActive || gDrag.ubFrom != DRAG_SLOT || (UINT16)pSoldier->ubID != gDrag.usID || ubSlot != gDrag.ubSlot )
			return TRUE;
		if ( !DragValid() )
		{
			gDrag.fActive = FALSE;
			return TRUE;
		}
		UINT16 usItem = gpItemPointer->usItem;
		gDrag.fActive = FALSE;
		if ( guiCurrentScreen != GAME_SCREEN && !OnMapScreen() )
		{
			Log( "client: seq %u SLOT for soldier %u slot %u while I drag item %u off tactical and the map screen: the drag stays", uiSeq,
				(UINT16)pSoldier->ubID, ubSlot, usItem );
			return TRUE;
		}
		Log( "client: seq %u SLOT for soldier %u slot %u ends my drag of item %u (item changed on the host)", uiSeq,
			(UINT16)pSoldier->ubID, ubSlot, usItem );
		CursorEnd();
		gfDontChargeAPsToPickup = FALSE;
		ShowStatus( "Co-op: %s's item changed on the host; the drag ends.", Name( pSoldier ).c_str() );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the cursor holder (per player). The host keeps, per player, the item a client's swap
	// or partial placement left on that player's cursor (in no slot), with the merc it belongs to and the slot it came
	// from (the panel's move cost counts from there, iLastHandPos). HOLDER tells that player what it holds: after each
	// CMD_ITEM_MOVE (the answer, with the command's seq), and on its own (seq 0) when host logic puts an item there (a
	// pickup with no room, an NPC handing an item back) and after a sync's begin (the load ends the client's cursor).

	struct HOLDER
	{
		BOOLEAN		fActive = FALSE;
		UINT16		usID = 0;
		UINT32		uiUnique = 0;
		UINT8		ubLastSlot = 0xFF;		// 0xFF: none (NO_SLOT)
		OBJECTTYPE	obj;
		BOOLEAN		fSeenInLoaded = FALSE;	// its merc was seen in the loaded sector while it held this
	};
	static std::map<UINT8, HOLDER>	gHolders;			// host: by player
	static UINT8	gubReloadAllPlayer = 0;				// host: whose mercs a reload all reloads (0: the host's key)

	static void HostSendHolder( UINT8 ubPlayer, UINT32 uiAnswers, const char *pWhy )
	{
		HOLDER				&h = gHolders[ ubPlayer ];
		std::vector<UINT8>	bytes;
		if ( h.fActive && !SyncObjectToBytes( h.obj, bytes ) )
			Log( "host: player %u's cursor holder could not be written, sent as empty", ubPlayer );
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_HOLDER, uiSeq );
		msg.U32( uiAnswers );
		msg.U16( h.usID );
		msg.U32( h.uiUnique );
		msg.U8( h.ubLastSlot );
		msg.U32( h.fActive ? GroupsObjectHash( h.obj ) : 0 );
		msg.Bytes( bytes.data(), (UINT32)bytes.size() );
		SendToPlayer( ubPlayer, msg );
		if ( h.fActive )
			Log( "host: seq %u HOLDER to player %u: item %u x%u of soldier %u (from slot %d), hash %08x, answers %u (%s)", uiSeq, ubPlayer,
				h.obj.usItem, h.obj.ubNumberOfObjects, h.usID, h.ubLastSlot == 0xFF ? -1 : (INT32)h.ubLastSlot, GroupsObjectHash( h.obj ),
				uiAnswers, pWhy );
		else
			Log( "host: seq %u HOLDER to player %u: empty, answers %u (%s)", uiSeq, ubPlayer, uiAnswers, pWhy );
	}

	// Client: what the host keeps for my cursor, as far as I know (set by my own placement, then by HOLDER).
	struct CLIENT_HOLDER
	{
		BOOLEAN		fActive = FALSE;
		UINT16		usID = 0;
		UINT32		uiUnique = 0;
		UINT32		uiHash = 0;
	};
	static CLIENT_HOLDER	gHolder;
	static UINT32			guiLastMoveSeq = 0;		// my last CMD_ITEM_MOVE
	static UINT32			guiLastMoveAnswered = 0;	// the last of them a HOLDER answered

	// The cursor holds the holder's item, still.
	static BOOLEAN HolderValid()
	{
		if ( !gHolder.fActive || gpItemPointer == NULL || gpItemPointerSoldier == NULL )
			return FALSE;
		return (UINT16)gpItemPointerSoldier->ubID == gHolder.usID && gpItemPointerSoldier->uiUniqueSoldierIdValue == gHolder.uiUnique &&
			GroupsObjectHash( *gpItemPointer ) == gHolder.uiHash;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the click with the item on the cursor (HandleItemPointerClick)

	static BOOLEAN PlayerTypeTarget( SOLDIERTYPE *pTarget )
	{
		if ( pTarget->ubProfile == NO_PROFILE )
			return FALSE;
		UINT8 ubType = gMercProfiles[ pTarget->ubProfile ].Type;
		return ubType == PROFILETYPE_AIM || ubType == PROFILETYPE_MERC || ubType == PROFILETYPE_IMP || RPC_RECRUITED( pTarget );
	}

	// A merc, or a vehicle with its trunk (VEHICLE_INVENTORY).
	static BOOLEAN HasItemSlots( SOLDIERTYPE *pSoldier )
	{
		return IS_MERC_BODY_TYPE( pSoldier ) || ( gGameExternalOptions.fVehicleInventory && ( pSoldier->flags.uiStatusFlags & SOLDIER_VEHICLE ) );
	}

	static BOOLEAN PassTarget( SOLDIERTYPE *pTarget )
	{
		return pTarget->bTeam == gbPlayerNum && !AM_AN_EPC( pTarget ) &&
			!( !gGameExternalOptions.fVehicleInventory && ( pTarget->flags.uiStatusFlags & SOLDIER_VEHICLE ) );
	}

	BOOLEAN UIItemPointerClick( SOLDIERTYPE *pSoldier, INT32 usMapPos, SOLDIERTYPE *pGiveTo, SOLDIERTYPE *pTarget, INT16 sDist,
		BOOLEAN &fResult )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || gpItemPointer == NULL )
			return FALSE;
		fResult = FALSE;

		// The branch HandleItemPointerClick would take (Interface Items.cpp, after its distance).
		UINT16 usCmd;
		UINT8 ubKind;
		if ( pGiveTo != NULL )
		{
			if ( pGiveTo->flags.uiStatusFlags & SOLDIER_ROBOT )
				ubKind = KIND_ROBOT;
			else
				ubKind = KIND_GIVE;		// a player-type target, or an NPC: the host starts the client's talk
			usCmd = COOP_MSG_CMD_ITEM_GIVE;
		}
		else if ( sDist <= 1 && !( pTarget != NULL && pTarget != pSoldier ) )
		{
			usCmd = COOP_MSG_CMD_ITEM_DROP;
			ubKind = KIND_DROP;
		}
		else if ( sDist <= PASSING_ITEM_DISTANCE_OKLIFE && pTarget != NULL && PassTarget( pTarget ) )
		{
			usCmd = COOP_MSG_CMD_ITEM_GIVE;
			ubKind = KIND_PASS;
		}
		else
		{
			if ( gfBadThrowItemCTGH )
			{
				ScreenMsg( FONT_MCOLOR_LTYELLOW, MSG_UI_FEEDBACK, TacticalStr[ CANNOT_THROW_TO_DEST_STR ] );
				return TRUE;
			}
			usCmd = COOP_MSG_CMD_THROW;
			ubKind = KIND_THROW;
		}

		// The command names where the item came from: a drag straight from a slot (BeginItemPointer; with the stack
		// popup's object or a money split) or from the key ring, or the player's holder (what the host keeps for its cursor).
		UINT8 ubSource;
		if ( DragValid() )
			ubSource = gDrag.ubFrom == DRAG_KEYRING ? MOVE_FROM_KEYRING : MOVE_FROM_SLOT;
		else if ( HolderValid() )
			ubSource = MOVE_FROM_HOLDER;
		else
			return ControlClientRefuses( pSoldier, "Using an item that did not come straight from a slot" );
		if ( SyncHoldsCommand( MsgTypeName( usCmd ) ) )
			return TRUE;		// the item stays on the cursor

		BOOLEAN	fHolder = ubSource == MOVE_FROM_HOLDER, fKeyRing = ubSource == MOVE_FROM_KEYRING;
		UINT32	uiCmdSeq = NextSeq();
		CoopWriter msg( usCmd, uiCmdSeq );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( ubKind );
		msg.U8( fHolder ? 0xFF : gDrag.ubSlot );
		msg.U16( fHolder ? gpItemPointer->usItem : fKeyRing ? gDrag.ubKeyID : gDrag.before.usItem );
		msg.U8( fHolder ? gpItemPointer->ubNumberOfObjects : fKeyRing ? gDrag.ubKeyNumber : gDrag.before.ubNumberOfObjects );
		msg.U32( fHolder ? gHolder.uiHash : gDrag.uiBeforeHash );
		msg.U8( gpItemPointer->ubNumberOfObjects );
		msg.U32( fHolder ? gHolder.uiHash : gDrag.uiCursorHash );
		msg.U32( (UINT32)usMapPos );
		SOLDIERTYPE *pOther = pGiveTo != NULL ? pGiveTo : pTarget;
		msg.U16( pOther != NULL ? (UINT16)pOther->ubID : 0xFFFF );
		msg.U32( pOther != NULL ? pOther->uiUniqueSoldierIdValue : 0 );
		msg.U8( (UINT8)gsInterfaceLevel );
		msg.U8( ubSource );
		msg.U8( fHolder ? 0xFF : gDrag.ubObj );
		msg.U32( fHolder ? 0 : gDrag.uiSplit );
		SendToHost( msg );
		Log( "client: %s soldier %u (%s) %s %d: item %u x%u (of x%u), %s to %d (soldier %d, level %d)%s%s", MsgTypeName( usCmd ),
			(UINT16)pSoldier->ubID, Name( pSoldier ).c_str(), fHolder ? "holder" : fKeyRing ? "key ring" : "slot", fHolder ? -1 : (INT32)gDrag.ubSlot,
			gpItemPointer->usItem, gpItemPointer->ubNumberOfObjects, fHolder ? gpItemPointer->ubNumberOfObjects : fKeyRing ? gDrag.ubKeyNumber :
			gDrag.before.ubNumberOfObjects, KindName( ubKind ), usMapPos, pOther != NULL ? (INT32)(UINT16)pOther->ubID : -1, gsInterfaceLevel,
			!fHolder && gDrag.ubObj != 0xFF ? "; a stack's object" : "", !fHolder && gDrag.uiSplit ? "; a money split" : "" );

		// The cursor empties; the slot comes back by SLOT if the host refuses (the client shows it at once).
		// Until the SLOT answering it arrives, the slot is in flight (gInFlight). The host also answers with
		// HOLDER (what stays on the cursor: a partial pass, the holder's item after a refusal).
		if ( !fHolder )
		{
			gDrag.uiCmdSeq = uiCmdSeq;
			gDrag.usCmd = usCmd;
			gInFlight.push_back( gDrag );
		}
		gDrag.fActive = FALSE;
		gHolder.fActive = FALSE;
		guiLastMoveSeq = uiCmdSeq;
		gfDontChargeAPsToPickup = FALSE;
		CursorEnd();
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		fResult = TRUE;
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host: the item commands

	struct ITEM_CMD
	{
		UINT16	usID;
		UINT32	uiUnique;
		UINT8	ubTurnBased;
		UINT8	ubKind;
		UINT8	ubSlot;
		UINT16	usItem;
		UINT8	ubCount;
		UINT32	uiBeforeHash;
		UINT8	ubCursorCount;
		UINT32	uiCursorHash;
		INT32	sMapPos;
		UINT16	usOther;
		UINT32	uiOtherUnique;
		INT8	bLevel;
		UINT8	ubObj;			// the stack popup's object index (0xFF: from the top, as BeginItemPointer)
		UINT8	ubSource;		// MOVE_FROM_SLOT, _HOLDER or _KEYRING (ubSlot: the ring position; usItem, ubCount: its key and count)
		UINT32	uiSplit;		// a money split from the slot (the amount)
	};

	static BOOLEAN ReadItemCmd( CoopReader &msg, ITEM_CMD &c )
	{
		c.usID = msg.U16();
		c.uiUnique = msg.U32();
		c.ubTurnBased = msg.U8();
		c.ubKind = msg.U8();
		c.ubSlot = msg.U8();
		c.usItem = msg.U16();
		c.ubCount = msg.U8();
		c.uiBeforeHash = msg.U32();
		c.ubCursorCount = msg.U8();
		c.uiCursorHash = msg.U32();
		c.sMapPos = (INT32)msg.U32();
		c.usOther = msg.U16();
		c.uiOtherUnique = msg.U32();
		c.bLevel = (INT8)msg.U8();
		c.ubSource = msg.U8();
		c.ubObj = msg.U8();
		c.uiSplit = msg.U32();
		return msg.OK() && !TileIsOutOfBounds( c.sMapPos ) && c.ubKind <= KIND_ROBOT && c.bLevel >= 0 && c.bLevel <= 1 &&
			c.ubCursorCount > 0 && c.ubCursorCount <= c.ubCount && ( c.ubSource == MOVE_FROM_SLOT || c.ubSource == MOVE_FROM_HOLDER ||
			c.ubSource == MOVE_FROM_KEYRING );
	}

	// The slot as the client had it before its drag. The holder and the key ring are checked by HostTake.
	static BOOLEAN HostSlotMatches( SOLDIERTYPE *pSoldier, const ITEM_CMD &c, std::string &sWhy )
	{
		if ( c.ubSource == MOVE_FROM_HOLDER || c.ubSource == MOVE_FROM_KEYRING )
			return TRUE;
		if ( c.ubSlot >= pSoldier->inv.size() )
		{
			sWhy = "The host could not read the item order.";
			return FALSE;
		}
		OBJECTTYPE &slot = pSoldier->inv[ c.ubSlot ];
		UINT32 uiHash = GroupsObjectHash( slot );
		if ( slot.usItem != c.usItem || slot.ubNumberOfObjects != c.ubCount || uiHash != c.uiBeforeHash )
		{
			Log( "host: item order for soldier %u slot %u: here item %u x%u hash %08x, the client's item %u x%u hash %08x",
				c.usID, c.ubSlot, slot.usItem, slot.ubNumberOfObjects, uiHash, c.usItem, c.ubCount, c.uiBeforeHash );
			sWhy = Name( pSoldier ) + "'s item is not the same on the host any more (an order before yours changed it).";
			return FALSE;
		}
		return TRUE;
	}

	// the command's other sources. The holder: the player's (HostItemCmd and the move set gpTakeHolder); the key
	// ring: BeginKeyRingItemPointer's take (RemoveKeyFromSlot one key, RemoveKeysFromSlot all of them with Shift).
	static HOLDER		*gpTakeHolder = NULL;
	static HOLDER		gTakeHolderBefore;
	static KEY_ON_RING	gTakeKeyBefore;
	// Carrying gear taken from its slot takes its pockets' contents along (MoveThisObjectTo with the soldier moves them
	// into the gear's LBE node): a refused take and HostPutBack put them back too (a refused
	// take lost a vest's contents on the host).
	static std::vector< std::pair<INT8, OBJECTTYPE> >	gTakePocketsBefore;

	static void TakePocketsRestore( SOLDIERTYPE *pSoldier )
	{
		for ( size_t i = 0; i < gTakePocketsBefore.size(); i++ )
			pSoldier->inv[ gTakePocketsBefore[i].first ] = gTakePocketsBefore[i].second;
	}

	static BOOLEAN HostTakeOther( SOLDIERTYPE *pSoldier, const ITEM_CMD &c, OBJECTTYPE &taken, OBJECTTYPE &before, std::string &sWhy )
	{
		before.initialize();
		taken.initialize();
		if ( c.ubSource == MOVE_FROM_HOLDER )
		{
			HOLDER &h = *gpTakeHolder;
			if ( !h.fActive || h.usID != c.usID || h.uiUnique != c.uiUnique || GroupsObjectHash( h.obj ) != c.uiCursorHash )
			{
				Log( "host: item order: the holder here %s item %u hash %08x of soldier %u; the client's hash %08x of soldier %u", h.fActive ? "holds" : "empty,",
					h.obj.usItem, h.fActive ? GroupsObjectHash( h.obj ) : 0, h.usID, c.uiCursorHash, c.usID );
				sWhy = "The item on your cursor is not the same on the host.";
				return FALSE;
			}
			gTakeHolderBefore = h;
			taken = h.obj;
			h = HOLDER();
			return TRUE;
		}
		// MOVE_FROM_KEYRING
		if ( pSoldier->pKeyRing == NULL || c.ubSlot >= NUM_KEYS )
		{
			sWhy = "The host could not read the item order.";
			return FALSE;
		}
		KEY_ON_RING &k = pSoldier->pKeyRing[ c.ubSlot ];
		if ( k.ubNumber == 0 || k.ubKeyID != (UINT8)c.usItem || k.ubNumber != c.ubCount )
		{
			Log( "host: item order for soldier %u key ring position %u: here key %u x%u, the client's key %u x%u", c.usID, c.ubSlot, k.ubKeyID,
				k.ubNumber, c.usItem, c.ubCount );
			sWhy = Name( pSoldier ) + "'s key ring is not the same on the host any more (an order before yours changed it).";
			return FALSE;
		}
		gTakeKeyBefore = k;
		BOOLEAN fOK = c.ubCursorCount >= k.ubNumber ? RemoveKeysFromSlot( pSoldier, (INT8)c.ubSlot, k.ubNumber, &taken ) :
			c.ubCursorCount == 1 ? RemoveKeyFromSlot( pSoldier, (INT8)c.ubSlot, &taken ) : FALSE;
		if ( !fOK || GroupsObjectHash( taken ) != c.uiCursorHash )
		{
			Log( "host: item order: taking x%u from soldier %u key ring position %u gave item %u x%u hash %08x, the client's cursor hash %08x", c.ubCursorCount,
				c.usID, c.ubSlot, taken.usItem, taken.ubNumberOfObjects, GroupsObjectHash( taken ), c.uiCursorHash );
			k = gTakeKeyBefore;
			sWhy = Name( pSoldier ) + "'s key could not be taken the same way on the host.";
			return FALSE;
		}
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		return TRUE;
	}

	// BeginItemPointer's move (Interface Items.cpp), into our own object, then what the inventory panel does after it
	// (HandleTacticalEffectsOfEquipmentChange, Interface Panels.cpp SMInvClickCallback).
	static BOOLEAN HostTake( SOLDIERTYPE *pSoldier, const ITEM_CMD &c, OBJECTTYPE &taken, OBJECTTYPE &before, std::string &sWhy )
	{
		if ( c.ubSource == MOVE_FROM_HOLDER || c.ubSource == MOVE_FROM_KEYRING )
			return HostTakeOther( pSoldier, c, taken, before, sWhy );
		OBJECTTYPE &slot = pSoldier->inv[ c.ubSlot ];
		int iMove = c.ubCursorCount >= c.ubCount ? ALL_OBJECTS : c.ubCursorCount;

		if ( !PackTaken( pSoldier, c.ubSlot, sWhy ) )		// CoopInvKeys.cpp: the panel click's zipper
			return FALSE;
		before = slot;
		taken.initialize();
		gTakePocketsBefore.clear();
		if ( UsingNewInventorySystem() && IsSlotAnLBESlot( c.ubSlot ) )
		{
			std::vector<INT8> pockets;
			GetLBESlots( c.ubSlot, pockets );
			for ( size_t i = 0; i < pockets.size(); i++ )
				if ( pockets[i] >= 0 && (UINT32)pockets[i] < pSoldier->inv.size() )
					gTakePocketsBefore.push_back( std::make_pair( pockets[i], pSoldier->inv[ pockets[i] ] ) );
		}
		if ( c.uiSplit != 0 )
		{
			// RemoveMoney (Interface Items.cpp): the split amount onto the cursor (CreateMoney), the rest stays; the
			// box's close deletes the slot's money when none is left (DeleteItemDescriptionBox).
			if ( slot.usItem == MONEY && c.ubObj == 0xFF && c.ubCursorCount == 1 && slot[0]->data.money.uiMoneyAmount >= c.uiSplit )
			{
				CreateMoney( c.uiSplit, &taken );
				UINT32 uiLeft = slot[0]->data.money.uiMoneyAmount - c.uiSplit;
				if ( uiLeft == 0 )
					DeleteObj( &slot );
				else
					slot[0]->data.money.uiMoneyAmount = uiLeft;
			}
		}
		else if ( c.ubObj != 0xFF )
		{
			// the stack popup's take (ItemPopupRegionCallback: RemoveObjectAtIndex), one object.
			if ( c.ubObj < slot.ubNumberOfObjects && c.ubCursorCount == 1 )
				slot.RemoveObjectAtIndex( c.ubObj, &taken );
		}
		else
		{
			slot.MoveThisObjectTo( taken, iMove, pSoldier, c.ubSlot );
			if ( !taken.exists() )
				slot.MoveThisObjectTo( taken, iMove );
		}
		if ( !taken.exists() || GroupsObjectHash( taken ) != c.uiCursorHash )
		{
			Log( "host: item order for soldier %u slot %u: taking x%u gave item %u x%u hash %08x, the client's cursor hash %08x",
				c.usID, c.ubSlot, c.ubCursorCount, taken.usItem, taken.ubNumberOfObjects, GroupsObjectHash( taken ), c.uiCursorHash );
			slot = before;
			TakePocketsRestore( pSoldier );
			sWhy = Name( pSoldier ) + "'s item could not be taken the same way on the host.";
			return FALSE;
		}
		HandleTacticalEffectsOfEquipmentChange( pSoldier, c.ubSlot, before.usItem, NOTHING );
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
		return TRUE;
	}

	// A branch failed after the take: the slot as before (what the client has after the refusal's SLOT). The
	// holder or the key ring position as before.
	static void HostPutBack( SOLDIERTYPE *pSoldier, const ITEM_CMD &c, OBJECTTYPE &before )
	{
		if ( c.ubSource == MOVE_FROM_HOLDER )
		{
			*gpTakeHolder = gTakeHolderBefore;
			return;
		}
		if ( c.ubSource == MOVE_FROM_KEYRING )
		{
			if ( pSoldier->pKeyRing != NULL && c.ubSlot < NUM_KEYS )
				pSoldier->pKeyRing[ c.ubSlot ] = gTakeKeyBefore;
			DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
			return;
		}
		pSoldier->inv[ c.ubSlot ] = before;
		TakePocketsRestore( pSoldier );
		HandleTacticalEffectsOfEquipmentChange( pSoldier, c.ubSlot, NOTHING, before.usItem );
		DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
	}

	// HandleItemPointerClick's first check: the action points the cursor showed for that branch (Interface Items.cpp
	// ~8880-8935: the basic pickup cost for a drop or a pass, the toss cost, the give cost).
	static BOOLEAN HostEnoughPoints( SOLDIERTYPE *pSoldier, INT16 sCost )
	{
		return EnoughPoints( pSoldier, sCost, 0, TRUE );
	}

	// Drop: HandleItemPointerClick's branch for sDist <= 1 (Interface Items.cpp ~9258-9325).
	static BOOLEAN HostDrop( SOLDIERTYPE *pSoldier, const ITEM_CMD &c, std::string &sWhy, std::string &sHow )
	{
		if ( PythSpacesAway( pSoldier->sGridNo, c.sMapPos ) > 1 )
		{
			sWhy = Name( pSoldier ) + " is not next to that spot on the host.";
			return FALSE;
		}
		INT16 sCost = GetBasicAPsToPickupItem( pSoldier );
		if ( !HostEnoughPoints( pSoldier, sCost ) )
			return FALSE;		// the engine's line (captured)

		OBJECTTYPE taken, before;
		if ( !HostTake( pSoldier, c, taken, before, sWhy ) )
			return FALSE;
		DeductPoints( pSoldier, sCost, 0 );
		if ( c.sMapPos == pSoldier->sGridNo )
		{
			SoldierDropItem( pSoldier, &taken );
			sHow = "dropped at its feet";
			return TRUE;
		}
		// FindBestPath without copying the route leaves it in guiPathingData; keep its first entry (HostCanAffordFirstStep).
		UINT32	uiKept = guiPathingData[0];
		BOOLEAN	fAdjacent = !NewOKDestination( pSoldier, c.sMapPos, FALSE, pSoldier->pathing.bLevel ) ||
			FindBestPath( pSoldier, c.sMapPos, pSoldier->pathing.bLevel, WALKING, NO_COPYROUTE, 0 ) == 1;
		guiPathingData[0] = uiKept;
		if ( !fAdjacent )
		{
			SoldierDropItem( pSoldier, &taken );
			sHow = "dropped in place (that spot is further on foot)";
			return TRUE;
		}
		switch ( gAnimControl[ pSoldier->usAnimState ].ubHeight )
		{
			case ANIM_STAND:
				OBJECTTYPE::CopyToOrCreateAt( &pSoldier->pTempObject, &taken );
				if ( pSoldier->pTempObject != NULL )
				{
					pSoldier->aiData.sPendingActionData2 = c.sMapPos;
					pSoldier->EVENT_SetSoldierDesiredDirection( (INT8)GetDirectionFromGridNo( c.sMapPos, pSoldier ) );
					pSoldier->EVENT_InitNewSoldierAnim( DROP_ADJACENT_OBJECT, 0, FALSE );
				}
				sHow = "dropped next to it (animation)";
				break;
			case ANIM_CROUCH:
			case ANIM_PRONE:
				AddItemToPool( c.sMapPos, &taken, 1, pSoldier->pathing.bLevel, 0, -1 );
				NotifySoldiersToLookforItems();
				sHow = "dropped next to it";
				break;
		}
		return TRUE;
	}

	// Pass to a merc nearby: HandleItemPointerClick's transfer branch (Interface Items.cpp ~9340-9447).
	static BOOLEAN HostPass( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, const ITEM_CMD &c, std::string &sWhy, std::string &sHow )
	{
		if ( !PassTarget( pTarget ) || pTarget == pSoldier )
		{
			sWhy = Name( pTarget ) + " cannot take items that way.";
			return FALSE;
		}
		if ( PythSpacesAway( pSoldier->sGridNo, pTarget->sGridNo ) > PASSING_ITEM_DISTANCE_OKLIFE )
		{
			sWhy = Name( pTarget ) + " is too far from " + Name( pSoldier ) + " on the host.";
			return FALSE;
		}
		if ( !HostEnoughPoints( pSoldier, GetBasicAPsToPickupItem( pSoldier ) ) )
			return FALSE;
		if ( !EnoughPoints( pTarget, 3, 0, TRUE ) || !EnoughPoints( pSoldier, 3, 0, TRUE ) )
			return FALSE;
		if ( !SoldierTo3DLocationLineOfSightTest( pTarget, pSoldier->sGridNo, pSoldier->pathing.bLevel, 3, TRUE, CALC_FROM_ALL_DIRS ) )
		{
			sWhy = Name( pTarget ) + " cannot see " + Name( pSoldier ) + ".";
			return FALSE;
		}

		OBJECTTYPE taken, before;
		if ( !HostTake( pSoldier, c, taken, before, sWhy ) )
			return FALSE;
		DeductPoints( pTarget, 3, 0, UNTRIGGERED_INTERRUPT );
		DeductPoints( pSoldier, 3, 0, UNTRIGGERED_INTERRUPT );
		UINT16 usItem = taken.usItem;
		if ( !AutoPlaceObject( pTarget, &taken, TRUE ) )
		{
			ScreenMsg( FONT_MCOLOR_LTYELLOW, MSG_INTERFACE, pMessageStrings[ MSG_NO_ROOM_TO_PASS_ITEM ], ShortItemNames[ usItem ], pTarget->name );
			HostPutBack( pSoldier, c, before );
			return FALSE;
		}
		ScreenMsg( FONT_MCOLOR_LTYELLOW, MSG_INTERFACE, pMessageStrings[ MSG_ITEM_PASSED_TO_MERC ], ShortItemNames[ usItem ], pTarget->name );
		if ( taken.exists() )
		{
			// the UI keeps the rest on the cursor: here it goes to the player's holder (its cursor).
			HOLDER &h = *gpTakeHolder;
			h = HOLDER();
			h.fActive = TRUE;
			h.usID = (UINT16)pSoldier->ubID;
			h.uiUnique = pSoldier->uiUniqueSoldierIdValue;
			h.ubLastSlot = c.ubSource == MOVE_FROM_SLOT ? c.ubSlot : 0xFF;
			h.obj = taken;
			Log( "host: CMD_ITEM_GIVE soldier %u: %s took part of it, the rest (item %u x%u) to the player's holder", c.usID, Name( pTarget ).c_str(),
				taken.usItem, taken.ubNumberOfObjects );
		}

		// The turn towards each other and the pass animation (as the UI).
		UINT8 ubFacingDirection = (UINT8)GetDirectionFromGridNo( pSoldier->sGridNo, pTarget );
		pTarget->EVENT_StopMerc( pTarget->sGridNo, pTarget->ubDirection );
		if ( !pTarget->MercInWater() )
		{
			pTarget->EVENT_SetSoldierDesiredDirection( ubFacingDirection );
			pTarget->flags.fTurningUntilDone = TRUE;
			if ( gAnimControl[ pTarget->usAnimState ].ubEndHeight == ANIM_STAND )
				pTarget->usPendingAnimation = PASS_OBJECT;
		}
		if ( !pSoldier->MercInWater() )
		{
			pSoldier->EVENT_SetSoldierDesiredDirection( gOppositeDirection[ ubFacingDirection ] );
			pSoldier->flags.fTurningUntilDone = TRUE;
			if ( gAnimControl[ pSoldier->usAnimState ].ubEndHeight == ANIM_STAND )
				pSoldier->usPendingAnimation = PASS_OBJECT;
		}
		sHow = "passed to soldier " + std::to_string( (UINT16)pTarget->ubID ) + " (" + Name( pTarget ) + ")";
		return TRUE;
	}

	// Give: HandleItemPointerClick's give branch for a talkable soldier (Interface Items.cpp ~9156-9232), for an escort
	// or recruited NPC (no conversation: SoldierGiveItemFromAnimation's "to a player" part).
	static BOOLEAN HostGive( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, const ITEM_CMD &c, std::string &sWhy, std::string &sHow )
	{
		if ( pTarget->flags.uiStatusFlags & SOLDIER_ROBOT )
		{
			sWhy = "Giving an item to " + Name( pTarget ) + " is not possible for clients yet.";
			return FALSE;
		}
		// An NPC (before, the client could not give Enrico's letter to Fatima): as the cursor's
		// give (HandleItemPointerClick), the give starts a conversation (SetEngagedInConvFromPCAction, until the give's
		// end); one game-wide, so refused while another runs.
		const BOOLEAN fNPC = !PlayerTypeTarget( pTarget );
		if ( ShopLends( pTarget ) )
		{
			sWhy = ShopLentText();
			return FALSE;
		}
		if ( fNPC && !TalkHostGiveAllowed( sWhy ) )
			return FALSE;
		if ( !IsValidTalkableNPC( pTarget->ubID, TRUE, FALSE, TRUE ) )
		{
			sWhy = Name( pTarget ) + " cannot take an item now.";
			return FALSE;
		}
		if ( !HostEnoughPoints( pSoldier, (INT16)GetAPsToGiveItem( pSoldier, pTarget->sGridNo ) ) )
			return FALSE;
		// SoldierGiveItem does nothing without a tile next to the target, and the UI would lose the item then: check first.
		UINT8	ubDirection;
		INT32	sAdjusted;
		if ( FindAdjacentGridEx( pSoldier, pTarget->sGridNo, &ubDirection, &sAdjusted, TRUE, FALSE ) == -1 )
		{
			sWhy = Name( pSoldier ) + " cannot get to " + Name( pTarget ) + ".";
			return FALSE;
		}

		OBJECTTYPE taken, before;
		if ( !HostTake( pSoldier, c, taken, before, sWhy ) )
			return FALSE;
		SoldierGiveItem( pSoldier, pTarget, &taken, (INT8)c.ubSlot );
		if ( fNPC )
			TalkHostGiveStarts( pSoldier, pTarget );	// the client is the talker; then SetEngagedInConvFromPCAction
		sHow = "given to soldier " + std::to_string( (UINT16)pTarget->ubID ) + " (walk and animation)" + ( fNPC ? ", a talk" : "" );
		return TRUE;
	}

	// the robot's reload, HandleItemPointerClick's robot branch (Interface Items.cpp): the robot's ammo check, a
	// tile next to it, the cost (GetAPsToReloadRobot, the cursor's check), the cursor's item as the merc's temp object,
	// pending MERC_RELOADROBOT and the walk, or EVENT_SoldierBeginReloadRobot there; the reload itself at the animation
	// (Soldier Ani.cpp: ReloadGun, the rest back with AutoPlaceObject). Not copied: the branch's
	// "inv[ gbItemPointerSrcSlot ].RemoveObjectsFromStack(1)", which takes one more object from what is left in the
	// source slot (the cursor already holds the item: one magazine lost, as the give's DeleteObj).
	static BOOLEAN HostRobot( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pRobot, const ITEM_CMD &c, std::string &sWhy, std::string &sHow )
	{
		if ( !( pRobot->flags.uiStatusFlags & SOLDIER_ROBOT ) )
		{
			sWhy = Name( pRobot ) + " is not the robot.";
			return FALSE;
		}
		if ( !HostEnoughPoints( pSoldier, (INT16)GetAPsToReloadRobot( pSoldier, pRobot ) ) )
			return FALSE;
		UINT8	ubDirection;
		INT32	sAdjusted;
		INT32	sActionGridNo = FindAdjacentGridEx( pSoldier, pRobot->sGridNo, &ubDirection, &sAdjusted, TRUE, FALSE );
		if ( sActionGridNo == -1 )
		{
			sWhy = Name( pSoldier ) + " cannot get to " + Name( pRobot ) + ".";
			return FALSE;
		}
		OBJECTTYPE taken, before;
		if ( !HostTake( pSoldier, c, taken, before, sWhy ) )
			return FALSE;
		if ( !IsValidAmmoToReloadRobot( pRobot, &taken ) )
		{
			HostPutBack( pSoldier, c, before );
			return FALSE;		// the engine's line says why (captured)
		}
		OBJECTTYPE::CopyToOrCreateAt( &pSoldier->pTempObject, &taken );
		UINT8 ubSlot = c.ubSource == MOVE_FROM_SLOT ? c.ubSlot : (UINT8)NO_SLOT;
		pSoldier->aiData.sPendingActionData2 = sAdjusted;
		pSoldier->aiData.uiPendingActionData1 = ubSlot;
		pSoldier->aiData.bPendingActionData3 = ubDirection;
		pSoldier->aiData.ubPendingActionAnimCount = 0;
		if ( pSoldier->sGridNo != sActionGridNo )
		{
			pSoldier->aiData.ubPendingAction = MERC_RELOADROBOT;
			pSoldier->EVENT_InternalGetNewSoldierPath( sActionGridNo, pSoldier->usUIMovementMode, FALSE, FALSE );
			sHow = "walks to the robot, then reloads it";
		}
		else
		{
			pSoldier->EVENT_SoldierBeginReloadRobot( sAdjusted, ubDirection, ubSlot );
			sHow = "reloads the robot";
		}
		SetUIBusy( pSoldier->ubID );
		return TRUE;
	}

	// Throw: HandleItemPointerClick's toss branch (Interface Items.cpp ~9449-9541); the miss rolls of
	// CalculateLaunchItemParamsForThrow (physics.cpp) are the host's.
	static BOOLEAN HostThrow( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, const ITEM_CMD &c, std::string &sWhy, std::string &sHow )
	{
		INT32 sMapPos = c.sMapPos;
		if ( pTarget != NULL )
		{
			if ( gAnimControl[ pTarget->usAnimState ].uiFlags & ANIM_MOVING )
			{
				sWhy = Name( pTarget ) + " is moving on the host.";
				return FALSE;
			}
			sMapPos = pTarget->sGridNo;		// the UI throws at the soldier under the cursor
		}
		if ( !HostEnoughPoints( pSoldier, APBPConstants[ AP_TOSS_ITEM ] ) )
			return FALSE;

		OBJECTTYPE taken, before;
		if ( !HostTake( pSoldier, c, taken, before, sWhy ) )
			return FALSE;
		pSoldier->flags.fDontChargeTurningAPs = TRUE;

		UINT8	ubThrowActionCode = NO_THROW_ACTION;
		UINT32	uiThrowActionData = 0;
		INT16	sEndZ = 0;
		INT32	sGridNo = sMapPos;
		UINT8	ubDirection;
		if ( pTarget != NULL && pTarget->bTeam == gbPlayerNum && pTarget->stats.bLife >= OKLIFE && !AM_AN_EPC( pTarget ) &&
			!( !gGameExternalOptions.fVehicleInventory && ( pTarget->flags.uiStatusFlags & SOLDIER_VEHICLE ) ) &&
			SoldierCanSeeCatchComing( pTarget, pSoldier->sGridNo ) )
		{
			ubThrowActionCode = THROW_TARGET_MERC_CATCH;
			uiThrowActionData = (UINT16)pTarget->ubID;
			sGridNo = pTarget->sGridNo;
			switch ( gAnimControl[ pTarget->usAnimState ].ubHeight )
			{
				case ANIM_STAND:	sEndZ = 150;	break;
				case ANIM_CROUCH:	sEndZ = 80;		break;
				case ANIM_PRONE:	sEndZ = 10;		break;
			}
			if ( pTarget->pathing.bLevel > 0 )
				sEndZ = 0;
			ubDirection = (UINT8)GetDirectionFromGridNo( pSoldier->sGridNo, pTarget );
			pTarget->SoldierGotoStationaryStance();
			pTarget->EVENT_SetSoldierDesiredDirection( ubDirection );
		}
		ubDirection = (UINT8)GetDirectionFromGridNo( sGridNo, pSoldier );
		pSoldier->EVENT_SetSoldierDesiredDirection( ubDirection );
		pSoldier->flags.fTurningUntilDone = TRUE;

		CalculateLaunchItemParamsForThrow( pSoldier, sGridNo, (UINT8)c.bLevel, (INT16)( c.bLevel * 256 + sEndZ ), &taken, 100,
			ubThrowActionCode, uiThrowActionData, taken.usItem );
		pSoldier->usGrenadeItem = 0;
		HandleSoldierThrowItem( pSoldier, sMapPos );
		char z[96];
		_snprintf( z, sizeof(z) - 1, "thrown to %d%s, pending animation %u", sGridNo,
			ubThrowActionCode == THROW_TARGET_MERC_CATCH ? " (a catch)" : "", pSoldier->usPendingAnimation );
		z[ sizeof(z) - 1 ] = '\0';
		sHow = z;
		return TRUE;
	}

	// the pockets of carrying gear in that slot (new inventory system) go with it (MoveThisObjectTo, PlaceObject):
	// the player gets them before the command's own answers, so its in-flight marks end on the host's whole inventory.
	static void HostSendLBEPockets( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT32 uiAnswers )
	{
		if ( pSoldier == NULL || ubSlot >= pSoldier->inv.size() || !UsingNewInventorySystem() || !IsSlotAnLBESlot( ubSlot ) )
			return;
		std::vector<INT8> pockets;
		GetLBESlots( ubSlot, pockets );
		for ( size_t i = 0; i < pockets.size(); i++ )
			if ( pockets[i] >= 0 && (UINT32)pockets[i] < pSoldier->inv.size() )
				GroupsSendSlotTo( ubPlayer, pSoldier, (UINT8)pockets[i], " (carrying gear's pocket)", uiAnswers );
	}

	static BOOLEAN HostItemCmd( UINT8 ubPlayer, UINT16 usCmd, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		ITEM_CMD c;
		gpTakeHolder = &gHolders[ ubPlayer ];
		if ( !ReadItemCmd( msg, c ) || ( usCmd == COOP_MSG_CMD_ITEM_DROP ) != ( c.ubKind == KIND_DROP ) ||
			( usCmd == COOP_MSG_CMD_THROW ) != ( c.ubKind == KIND_THROW ) )
		{
			Log( "host: bad %s from player %u", MsgTypeName( usCmd ), ubPlayer );
			sWhy = "The host could not read the item order.";
			HostSendHolder( ubPlayer, msg.Seq(), "refused" );		// the player's cursor waits for it
			return FALSE;
		}
		usID = c.usID;
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, c.usID, c.uiUnique, MsgTypeName( usCmd ), sWhy );
		if ( pSoldier == NULL )
		{
			HostSendHolder( ubPlayer, msg.Seq(), "refused" );
			return FALSE;
		}
		INT16 sAPBefore = pSoldier->bActionPoints;
		Log( "host: %s seq %u from player %u: soldier %u (%s) %s %d item %u x%u (of x%u), %s to %d (soldier %d), %s, ap %d%s%s",
			MsgTypeName( usCmd ), msg.Seq(), ubPlayer, c.usID, Name( pSoldier ).c_str(), c.ubSource == MOVE_FROM_HOLDER ? "holder" :
			c.ubSource == MOVE_FROM_KEYRING ? "key ring" : "slot", c.ubSource == MOVE_FROM_HOLDER ? -1 : (INT32)c.ubSlot, c.usItem, c.ubCursorCount,
			c.ubCount, KindName( c.ubKind ), c.sMapPos, c.usOther == 0xFFFF ? -1 : (INT32)c.usOther, c.ubTurnBased ? "turn-based" : "real time", sAPBefore,
			c.ubObj != 0xFF ? "; a stack's object" : "", c.uiSplit ? "; a money split" : "" );

		BOOLEAN		fDone = FALSE;
		std::string	sHow;
		SOLDIERTYPE	*pOther = NULL;
		if ( ( c.ubTurnBased ? TRUE : FALSE ) != ControlInTurnBasedCombat() )
			sWhy = ControlInTurnBasedCombat() ? "Combat started before the order reached the host. Order again."
				: "Combat ended before the order reached the host. Order again.";
		else
			sWhy = ControlTurnRefusal( pSoldier );
		if ( sWhy.empty() && c.usOther != 0xFFFF )
		{
			pOther = WorldSoldier( c.usOther, c.uiOtherUnique );
			if ( pOther == NULL || pOther->stats.bLife <= 0 )
				sWhy = "The soldier you aimed at is gone.";
		}
		if ( sWhy.empty() && ( c.ubKind == KIND_PASS || c.ubKind == KIND_GIVE || c.ubKind == KIND_ROBOT ) && pOther == NULL )
			sWhy = "The host could not read the item order.";
		if ( sWhy.empty() && pSoldier->stats.bLife < OKLIFE )
			sWhy = Name( pSoldier ) + " cannot do that now.";
		if ( sWhy.empty() && c.ubSource != MOVE_FROM_HOLDER && gpTakeHolder->fActive )
			sWhy = "The host gave you an item onto your cursor before this order (it is on your cursor now).";
		std::vector<UINT32> passBefore;		// the pass target's slots before, to send what changed at once
		if ( sWhy.empty() && c.ubKind == KIND_PASS && pOther != NULL )
			for ( UINT32 i = 0; i < pOther->inv.size(); i++ )
				passBefore.push_back( GroupsObjectHash( pOther->inv[ i ] ) );
		if ( sWhy.empty() && HostSlotMatches( pSoldier, c, sWhy ) )
		{
			ControlApplying( +1 );
			switch ( c.ubKind )
			{
				case KIND_DROP:		fDone = HostDrop( pSoldier, c, sWhy, sHow );			break;
				case KIND_PASS:		fDone = HostPass( pSoldier, pOther, c, sWhy, sHow );	break;
				case KIND_GIVE:		fDone = HostGive( pSoldier, pOther, c, sWhy, sHow );	break;
				case KIND_THROW:	fDone = HostThrow( pSoldier, pOther, c, sWhy, sHow );	break;
				case KIND_ROBOT:	fDone = HostRobot( pSoldier, pOther, c, sWhy, sHow );	break;
			}
			ControlApplying( -1 );
		}
		if ( fDone )
			Log( "host: %s soldier %u run: %s, ap %d -> %d", MsgTypeName( usCmd ), c.usID, sHow.c_str(), sAPBefore, pSoldier->bActionPoints );
		// The answer for the player's in-flight mark of the slot (done: the item left it here at once, HostTake; refused:
		// the player's drag ended on its side when it sent). The pockets of carrying gear first; the key ring comes
		// as its state group (flushed first); then HOLDER (what stays on the player's cursor: the rest of a pass, or the
		// holder's item after a refusal).
		std::string sNote = std::string( fDone ? " (" : " (refused " ) + MsgTypeName( usCmd ) + ")";
		if ( fDone && c.ubKind == KIND_PASS && pOther != NULL && passBefore.size() == pOther->inv.size() )
		{
			// the target's changed slots at once (AutoPlaceObject's slot and, for
			// carrying gear, the pockets its contents went into), not left to the slot scan.
			for ( UINT32 i = 0; i < pOther->inv.size(); i++ )
				if ( GroupsObjectHash( pOther->inv[ i ] ) != passBefore[ i ] )
					GroupsSendSlotTo( ubPlayer, pOther, (UINT8)i, " (the pass target)", msg.Seq() );
		}
		if ( c.ubSource == MOVE_FROM_SLOT )
		{
			HostSendLBEPockets( ubPlayer, pSoldier, c.ubSlot, msg.Seq() );
			GroupsSendSlotTo( ubPlayer, pSoldier, c.ubSlot, sNote.c_str(), msg.Seq() );
		}
		else if ( c.ubSource == MOVE_FROM_KEYRING )
			GroupsFlush( "a key ring command" );
		HostSendHolder( ubPlayer, msg.Seq(), fDone ? KindName( c.ubKind ) : "refused" );
		return fDone;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the inventory panel's placement (SMInvClickCallback with an item on the cursor -> UIHandleItemPlacement ->
	// PlaceObject: place, stack, swap; a different merc: 3 AP each checked, 2 deducted; the same merc: the move cost
	// GetInvMovementCost from the last slot when the inventory AP option is on, subtracted directly).
	//
	// Client: UIInvPlaceBegins (after the panel's AP check, before its branches) refuses what cannot be a command (an
	// item that came neither straight from a slot nor from the holder, keys, carrying gear slots, the shop) and keeps
	// the source and the target slot as they are; the engine then places locally (shown at once) and UIInvPlaced sends
	// CMD_ITEM_MOVE: the source (a slot: item, count, hash before the drag, the cursor's count and hash; or the holder:
	// its hash), the target merc and slot with its item, count and hash before. Both slots count as before in the desync
	// check until the host's SLOT for them (gInFlight). What stays on the cursor is the holder (gHolder) as far as the
	// client knows; the host's HOLDER answer confirms or corrects it.
	//
	// Host: the command's merc must be the player's (the source merc; for the holder, the holder's merc), the target a
	// merc of the team here. The source slot unchanged, taken as BeginItemPointer took it (HostTake), or the holder's
	// item; then the target slot unchanged, the panel's checks (CanItemFitInPosition for the same merc, the AP check,
	// HandleNailsVestFetish), PlaceObject on our own object, the panel's AP and HandleTacticalEffectsOfEquipmentChange.
	// What PlaceObject leaves in the object goes to the player's holder. Both slots go to the player as SLOT (also
	// when they did not change: its in-flight marks end), then HOLDER. A refusal puts everything back, sends the same.


	struct PLACE			// client: the placement UIInvPlaceBegins approved, sent by UIInvPlaced
	{
		BOOLEAN		fValid = FALSE;
		UINT8		ubSource = MOVE_FROM_SLOT;
		UINT16		usSrcID = 0;
		UINT32		uiSrcUnique = 0;
		UINT8		ubSrcSlot = 0;
		UINT8		ubSrcObj = 0xFF;		// the stack popup's object index (0xFF: from the top)
		UINT32		uiWorld = 0;			// MOVE_FROM_SECTOR: the host's world item index
		OBJECTTYPE	srcBefore;
		UINT32		uiSrcBeforeHash = 0;
		UINT8		ubCursorCount = 0;
		UINT32		uiCursorHash = 0;
		UINT8		ubDestKind = MOVE_TO_SLOT;
		UINT16		usDestID = 0;			// MOVE_TO_SECTOR: the merc at whose feet it goes (the cursor's merc)
		UINT32		uiDestUnique = 0;
		UINT8		ubDestSlot = 0;
		OBJECTTYPE	destBefore;
		UINT32		uiDestBeforeHash = 0;
		UINT32		uiSplit = 0;			// a money split (MOVE_FROM_SLOT)
		UINT8		ubKeyID = 0;			// MOVE_FROM_KEYRING: the position's key and count before the drag
		UINT8		ubKeyNumber = 0;
		BOOLEAN		fNoCost = FALSE;		// the merge question's "no" (UIHandleItemPlacement without the panel's move cost)
		INT16		sSectorX = 0;			// the sector of a sector source or end (the loaded one or another)
		INT16		sSectorY = 0;
		INT8		bSectorZ = 0;
		UINT32		uiDestPool = 0xFFFFFFFF;	// MOVE_TO_SECTOR's shared slot (0xFFFFFFFF: the first empty one / at the feet)
	};
	static PLACE	gPlace;

	// client: an item taken from the sector inventory's stash (BeginInventoryPoolPtr), with the world item (the
	// host's index) its stash entry was copied from (BuildStashForSelectedSector copies gWorldItems' entries).
	struct POOL_DRAG
	{
		BOOLEAN		fActive = FALSE;
		UINT32		uiHost = 0;
		UINT32		uiClient = 0;
		OBJECTTYPE	before;				// the world item's object
		UINT32		uiBeforeHash = 0;
		UINT8		ubCursorCount = 0;
		UINT32		uiCursorHash = 0;		// the same take from the world item's object (what the host takes)
		UINT32		uiCursorNow = 0;		// the cursor's own hash right after the take (PoolDragValid)
		INT16		sSectorX = 0;			// the sector (another one: uiHost is the index in the host's list of it)
		INT16		sSectorY = 0;
		INT8		bSectorZ = 0;
		UINT8		ubObj = 0xFF;			// the sector stack list's take: that object (0xFF: from the top)
	};
	static POOL_DRAG	gPool;
	static BOOLEAN		gfPoolBeginPending = FALSE;
	static WORLDITEM	gPoolBeginEntry;
	static BOOLEAN		gfMapBoxClose = FALSE;		// client: a box action on the map screen closes the box next frame

	static BOOLEAN LoadedSectorSelected()
	{
		return gfWorldLoaded && (INT32)sSelMapX == (INT32)gWorldSectorX && (INT32)sSelMapY == (INT32)gWorldSectorY &&
			iCurrentMapSectorZ == (INT32)gbWorldSectorZ;
	}

	// The cursor holds what the stash's take put there, still (a sector item has no cursor merc).
	static BOOLEAN PoolDragValid()
	{
		return gPool.fActive && gpItemPointer != NULL && gpItemPointerSoldier == NULL && GroupsObjectHash( *gpItemPointer ) == gPool.uiCursorNow;
	}

	BOOLEAN UIInvRefused( SOLDIERTYPE *pSoldier, const char *pWhat )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() )
			return FALSE;
		return ControlClientRefuses( pSoldier, pWhat );
	}

	// The cursor's item for a placement: from a slot (the drag), the holder or a sector item. FALSE: refused
	// (the line shown) or held by a sync (*pfHeld).
	static BOOLEAN PlaceSource( SOLDIERTYPE *pDest, BOOLEAN *pfHeld )
	{
		*pfHeld = FALSE;
		gPlace.fValid = FALSE;
		BOOLEAN fFromPool = gpItemPointerSoldier == NULL && PoolDragValid();
		SOLDIERTYPE *pSrc = fFromPool ? pDest : gpItemPointerSoldier;
		if ( pSrc == NULL )
			return !ControlClientRefuses( pDest, "Placing an item that did not come straight from a slot" );
		if ( ControlOwnerOf( pSrc ) != LocalPlayerID() && !OthersItemsFree( pSrc ) )		// free on the map screen
			return !ControlClientRefuses( pDest, fFromPool ? "Giving a sector item to another player's merc" : "Moving another player's item" );
		// keys (a slot's or the key ring's), carrying gear with its pockets and money splits are moves too.
		BOOLEAN fFromSlot = !fFromPool && DragValid() && gDrag.ubFrom == DRAG_SLOT;
		BOOLEAN fFromKey = !fFromPool && DragValid() && gDrag.ubFrom == DRAG_KEYRING;
		if ( !fFromPool && !fFromSlot && !fFromKey && !HolderValid() )
			return !ControlClientRefuses( pDest, "Placing an item that did not come straight from a slot" );
		if ( SyncHoldsCommand( "CMD_ITEM_MOVE" ) )
		{
			*pfHeld = TRUE;
			return FALSE;
		}
		gPlace.ubSource = fFromPool ? MOVE_FROM_SECTOR : fFromSlot ? MOVE_FROM_SLOT : fFromKey ? MOVE_FROM_KEYRING : MOVE_FROM_HOLDER;
		gPlace.usSrcID = (UINT16)pSrc->ubID;
		gPlace.uiSrcUnique = pSrc->uiUniqueSoldierIdValue;
		gPlace.ubSrcSlot = fFromSlot || fFromKey ? gDrag.ubSlot : 0xFF;
		gPlace.ubSrcObj = fFromSlot ? gDrag.ubObj : fFromPool ? gPool.ubObj : 0xFF;	// the sector stack list's object
		gPlace.uiWorld = fFromPool ? gPool.uiHost : 0;
		gPlace.srcBefore = fFromSlot ? gDrag.before : fFromPool ? gPool.before : OBJECTTYPE();
		gPlace.uiSrcBeforeHash = fFromSlot ? gDrag.uiBeforeHash : fFromPool ? gPool.uiBeforeHash : 0;
		gPlace.ubCursorCount = fFromPool ? gPool.ubCursorCount : gpItemPointer->ubNumberOfObjects;
		gPlace.uiCursorHash = fFromPool ? gPool.uiCursorHash : GroupsObjectHash( *gpItemPointer );
		gPlace.uiSplit = fFromSlot ? gDrag.uiSplit : 0;
		gPlace.ubKeyID = fFromKey ? gDrag.ubKeyID : 0;
		gPlace.ubKeyNumber = fFromKey ? gDrag.ubKeyNumber : 0;
		gPlace.fNoCost = FALSE;
		gPlace.uiDestPool = 0xFFFFFFFF;
		gPlace.sSectorX = fFromPool ? gPool.sSectorX : 0;
		gPlace.sSectorY = fFromPool ? gPool.sSectorY : 0;
		gPlace.bSectorZ = fFromPool ? gPool.bSectorZ : 0;
		return TRUE;
	}

	BOOLEAN UIInvPlaceBegins( SOLDIERTYPE *pDest, UINT8 ubSlot )
	{
		gPlace.fValid = FALSE;
		if ( ShopClientOpen() )
			return FALSE;		// the slots are lent, the shop's deal or close carries them
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pDest == NULL || gpItemPointer == NULL )
			return FALSE;
		BOOLEAN fHeld = FALSE;
		if ( !PlaceSource( pDest, &fHeld ) )
			return TRUE;		// refused, or held: the item stays on the cursor
		gPlace.ubDestKind = MOVE_TO_SLOT;
		gPlace.usDestID = (UINT16)pDest->ubID;
		gPlace.uiDestUnique = pDest->uiUniqueSoldierIdValue;
		gPlace.ubDestSlot = ubSlot;
		gPlace.destBefore = pDest->inv[ ubSlot ];
		gPlace.uiDestBeforeHash = GroupsObjectHash( gPlace.destBefore );
		gPlace.fValid = TRUE;
		return FALSE;
	}

	// One entry per command and slot (an older command on the same slot keeps its own: the host has the slot as before
	// the oldest until it runs it).
	static void InFlightAdd( UINT16 usID, UINT32 uiUnique, UINT8 ubSlot, const OBJECTTYPE &before, UINT32 uiCmdSeq, UINT16 usCmd )
	{
		DRAG d;
		d.fActive = TRUE;
		d.usID = usID;
		d.uiUnique = uiUnique;
		d.ubSlot = ubSlot;
		d.before = before;
		d.uiCmdSeq = uiCmdSeq;
		d.usCmd = usCmd;
		gInFlight.push_back( d );
	}

	static void InFlightAddKey( UINT16 usID, UINT32 uiUnique, UINT8 ubPos, UINT8 ubKeyID, UINT8 ubNumber, UINT32 uiCmdSeq, UINT16 usCmd )
	{
		DRAG d;
		d.fActive = TRUE;
		d.usID = usID;
		d.uiUnique = uiUnique;
		d.ubSlot = ubPos;
		d.ubFrom = DRAG_KEYRING;
		d.ubKeyID = ubKeyID;
		d.ubKeyNumber = ubNumber;
		d.uiCmdSeq = uiCmdSeq;
		d.usCmd = usCmd;
		gInFlight.push_back( d );
	}

	static const char *MoveSourceText( UINT8 ubSource )
	{
		return ubSource == MOVE_FROM_SLOT ? "slot of" : ubSource == MOVE_FROM_HOLDER ? "holder of" : ubSource == MOVE_FROM_KEYRING ? "key ring of" :
			"sector for";
	}

	// Sends the placement gPlace describes (the engine placed it here already).
	static void SendPlace()
	{
		gPlace.fValid = FALSE;
		BOOLEAN		fMap = OnMapScreen();
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CMD_ITEM_MOVE, uiSeq );
		msg.U16( gPlace.usSrcID );
		msg.U32( gPlace.uiSrcUnique );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( gPlace.ubSource );
		msg.U8( gPlace.ubSrcSlot );
		msg.U16( gPlace.ubSource == MOVE_FROM_KEYRING ? (UINT16)gPlace.ubKeyID : gPlace.srcBefore.usItem );
		msg.U8( gPlace.ubSource == MOVE_FROM_KEYRING ? gPlace.ubKeyNumber : gPlace.srcBefore.ubNumberOfObjects );
		msg.U32( gPlace.uiSrcBeforeHash );
		msg.U8( gPlace.ubCursorCount );
		msg.U32( gPlace.uiCursorHash );
		msg.U16( gPlace.usDestID );
		msg.U32( gPlace.uiDestUnique );
		msg.U8( gPlace.ubDestSlot );
		msg.U16( gPlace.destBefore.usItem );
		msg.U8( gPlace.destBefore.ubNumberOfObjects );
		msg.U32( gPlace.uiDestBeforeHash );
		msg.U8( fMap ? 1 : 0 );				// the screen (the host runs its checks)
		msg.U8( gPlace.ubSrcObj );
		msg.U32( gPlace.uiWorld );
		msg.U8( gPlace.ubDestKind );
		msg.U32( gPlace.uiSplit );
		msg.U8( gPlace.fNoCost ? 1 : 0 );
		msg.U16( (UINT16)gPlace.sSectorX );
		msg.U16( (UINT16)gPlace.sSectorY );
		msg.U8( (UINT8)gPlace.bSectorZ );
		msg.U32( gPlace.uiDestPool );
		SendToHost( msg );
		guiLastMoveSeq = uiSeq;

		// Both slots count as before until the host's SLOT for them (the source slot as before the drag).
		if ( gPlace.ubSource == MOVE_FROM_SLOT )
			InFlightAdd( gPlace.usSrcID, gPlace.uiSrcUnique, gPlace.ubSrcSlot, gPlace.srcBefore, uiSeq, COOP_MSG_CMD_ITEM_MOVE );
		else if ( gPlace.ubSource == MOVE_FROM_KEYRING )
			InFlightAddKey( gPlace.usSrcID, gPlace.uiSrcUnique, gPlace.ubSrcSlot, gPlace.ubKeyID, gPlace.ubKeyNumber, uiSeq, COOP_MSG_CMD_ITEM_MOVE );
		if ( gPlace.ubDestKind == MOVE_TO_SLOT &&
			( gPlace.ubSource != MOVE_FROM_SLOT || gPlace.usSrcID != gPlace.usDestID || gPlace.ubSrcSlot != gPlace.ubDestSlot ) )
			InFlightAdd( gPlace.usDestID, gPlace.uiDestUnique, gPlace.ubDestSlot, gPlace.destBefore, uiSeq, COOP_MSG_CMD_ITEM_MOVE );
		gDrag.fActive = FALSE;
		if ( gPlace.ubSource == MOVE_FROM_SECTOR )
			gPool.fActive = FALSE;
		if ( gPlace.ubSource == MOVE_FROM_SECTOR || gPlace.ubDestKind == MOVE_TO_SECTOR )
			SectorInvViewDirty();

		// what a placement into the sector left (a swap's item, what did not fit) is held
		// by the host with the placing merc, also for a sector item's (no merc on my cursor yet).
		if ( gPlace.ubDestKind == MOVE_TO_SECTOR && gpItemPointer != NULL && gpItemPointer->exists() && gpItemPointerSoldier == NULL &&
			gPlace.usDestID < TOTAL_SOLDIERS )
			gpItemPointerSoldier = MercPtrs[ gPlace.usDestID ];
		// What stays on the cursor (a swap, a partial stack) is the holder now, as far as I know.
		gHolder.fActive = gpItemPointer != NULL && gpItemPointerSoldier != NULL;
		if ( gHolder.fActive )
		{
			gHolder.usID = (UINT16)gpItemPointerSoldier->ubID;
			gHolder.uiUnique = gpItemPointerSoldier->uiUniqueSoldierIdValue;
			gHolder.uiHash = GroupsObjectHash( *gpItemPointer );
		}
		char zDest[64];
		if ( gPlace.ubDestKind == MOVE_TO_SECTOR )
			_snprintf( zDest, sizeof(zDest) - 1, "the sector at soldier %u", gPlace.usDestID );
		else if ( gPlace.ubDestKind == MOVE_TO_KEYRING )
			_snprintf( zDest, sizeof(zDest) - 1, "soldier %u key ring position %u", gPlace.usDestID, gPlace.ubDestSlot );
		else
			_snprintf( zDest, sizeof(zDest) - 1, "soldier %u slot %u", gPlace.usDestID, gPlace.ubDestSlot );
		zDest[ sizeof(zDest) - 1 ] = '\0';
		Log( "client: CMD_ITEM_MOVE seq %u: %s soldier %u slot %d item %u x%u (of x%u) -> %s (was item %u x%u); cursor now %s%s%s",
			uiSeq, MoveSourceText( gPlace.ubSource ), gPlace.usSrcID, gPlace.ubSrcSlot == 0xFF ? -1 : (INT32)gPlace.ubSrcSlot,
			(UINT32)( gPlace.ubSource != MOVE_FROM_HOLDER ? gPlace.srcBefore.usItem : 0 ), gPlace.ubCursorCount, gPlace.srcBefore.ubNumberOfObjects,
			zDest, gPlace.destBefore.usItem, gPlace.destBefore.ubNumberOfObjects, gHolder.fActive ? "holds the rest (holder)" : "empty",
			fMap ? "; map screen" : "", gPlace.ubSource == MOVE_FROM_SECTOR ? "; from the sector inventory" :
			gPlace.ubSrcObj != 0xFF ? "; a stack's object" : gPlace.uiSplit ? "; a money split" : gPlace.fNoCost ? "; the merge question's no" : "" );
	}

	void UIInvPlaced( SOLDIERTYPE *pDest, UINT8 ubSlot )
	{
		if ( !IsClient() || !gPlace.fValid )
			return;
		if ( pDest == NULL || gPlace.ubDestKind != MOVE_TO_SLOT || (UINT16)pDest->ubID != gPlace.usDestID || ubSlot != gPlace.ubDestSlot )
		{
			gPlace.fValid = FALSE;
			return;
		}
		SendPlace();
		PanelsDirty( pDest );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the sector inventory (Map Screen Interface Map Inventory.cpp MapInvenPoolSlots) and the map screen panel's
	// Ctrl+click (MAPBeginItemPointer: the slot's item into the sector). The stash is my view of the host's
	// shared list (CoopSectorInv.cpp); a client's take and placement name its shared slots (CMD_ITEM_MOVE), the host's
	// own run the same take and place code at once (SectorInvHostApplyTake / ApplyPlace).

	static BOOLEAN PoolHooksOn()
	{
		if ( IsClient() )
			return ControlHooksOn() && !ControlIsApplying();
		return IsHost() && SectorInvViewing() && !ControlIsApplying();
	}

	// The stash's own edits that are no commands yet: refused for every player (the host's would
	// change only its view of the shared list).
	static BOOLEAN PoolRefuses( const char *pWhat )
	{
		if ( IsClient() )
			return ControlClientRefuses( NULL, pWhat );
		ShowStatus( "Co-op: %s is not possible in a co-op game yet.", pWhat );
		Log( "host: refused my own sector inventory action: %s", pWhat );
		return TRUE;
	}

	struct HOST_POOL		// host: my cursor's sector item (taken out of the world at the take), where it lay
	{
		BOOLEAN		fActive = FALSE;
		INT32		sGridNo = -1;
		UINT8		ubLevel = 0;
		BOOLEAN		fPlace = FALSE;		// a placement of mine ran (UIPoolPlaceBegins): the cursor after it
		UINT32		uiCursorHash = 0;
	};
	static HOST_POOL	gHostPool;

	BOOLEAN UIPoolClickRefused( INT32 iIndex )
	{
		if ( !PoolHooksOn() || iIndex < 0 || iIndex >= (INT32)pInventoryPoolList.size() )
			return FALSE;
		OBJECTTYPE &entry = pInventoryPoolList[ iIndex ].object;
		if ( gpItemPointer == NULL )
		{
			if ( !entry.exists() )
				return FALSE;		// the engine returns
			if ( _KeyDown( DEL ) )
				return PoolRefuses( "Deleting sector items" );
			// Ctrl+click (into the merc) is a command at the engine's take (UIPoolCtrlToMerc).
			if ( _KeyDown( ALT ) )
				return PoolRefuses( "Selling or converting a sector item" );
			WORLDITEM w;
			if ( IsClient() && !SectorInvSharedEntry( SectorInvViewToShared( iIndex ), w ) )
				return PoolRefuses( "Taking a sector item before the host's list arrived" );
			return FALSE;
		}
		// Ctrl stacking is a command (UIPoolCleanStack); a rest or a swapped item goes to the
		// player's holder on the host.
		return FALSE;
	}

	BOOLEAN UIPoolActionRefused( const char *pWhat )
	{
		if ( !PoolHooksOn() )
			return FALSE;
		return PoolRefuses( pWhat );
	}

	BOOLEAN SectorInvCloseSkipsSave()
	{
		if ( !SectorInvCloseView() )
			return FALSE;
		gPool.fActive = FALSE;
		gHostPool = HOST_POOL();
		return TRUE;
	}

	void UIPoolBegins( INT32 iIndex )
	{
		gfPoolBeginPending = FALSE;
		if ( !PoolHooksOn() || iIndex < 0 || iIndex >= (INT32)pInventoryPoolList.size() )
			return;
		gfPoolBeginPending = TRUE;
		gPoolBeginEntry = pInventoryPoolList[ iIndex ];
	}

	// Host: my take ran on my view: the same take on the shared list and the world at once (the cursor holds it, out of
	// the world, as a client's holder). Ctrl (into the merc at once) included: what left the entry is the take.
	static void HostPoolTaken( INT32 iIndex )
	{
		INT16 sX, sY;
		INT8 bZ;
		UINT32 uiSlot = SectorInvViewToShared( iIndex );
		OBJECTTYPE &after = pInventoryPoolList[ iIndex ].object;
		WORLDITEM &e = gPoolBeginEntry;
		UINT8 ubTaken = (UINT8)( e.object.ubNumberOfObjects - ( after.exists() ? after.ubNumberOfObjects : 0 ) );
		if ( ubTaken == 0 || !SectorInvViewedSector( sX, sY, bZ ) )
			return;
		OBJECTTYPE copy = e.object, taken, check;
		copy.MoveThisObjectTo( taken, ubTaken >= e.object.ubNumberOfObjects ? ALL_OBJECTS : ubTaken );
		std::string sWhy;
		if ( !SectorInvHostTakeCheck( sX, sY, bZ, uiSlot, e.object.usItem, e.object.ubNumberOfObjects, GroupsObjectHash( e.object ), ubTaken,
			GroupsObjectHash( taken ), check, sWhy ) )
		{
			// My view was not the shared list (it should be: it is built again whenever nothing points into it).
			Log( "host: my take from view entry %d (shared slot %u) does not match the shared list: %s; undone", iIndex, uiSlot, sWhy.c_str() );
			pInventoryPoolList[ iIndex ] = e;
			if ( gpItemPointer != NULL && gpItemPointerSoldier == NULL )
				MAPEndItemPointer();
			ShowStatus( "Co-op: %s", sWhy.c_str() );
			SectorInvViewDirty();
			return;
		}
		SectorInvHostApplyTake( sX, sY, bZ, uiSlot, ubTaken );
		SectorInvHostPublish();
		gHostPool.fActive = gpItemPointer != NULL && gpItemPointerSoldier == NULL;
		gHostPool.sGridNo = e.sGridNo;
		gHostPool.ubLevel = e.ubLevel;
		Log( "host: my take of x%u of item %u from shared slot %u%s", ubTaken, e.object.usItem, uiSlot,
			gHostPool.fActive ? " onto my cursor" : " (straight into the merc)" );
	}

	void UIPoolBegun( INT32 iIndex )
	{
		if ( !gfPoolBeginPending )
			return;
		gfPoolBeginPending = FALSE;
		if ( IsHost() )
		{
			HostPoolTaken( iIndex );
			return;
		}
		gPool.fActive = FALSE;
		if ( gpItemPointer == NULL || gpItemPointerSoldier != NULL )
			return;
		INT16 sX, sY;
		INT8 bZ;
		UINT32 uiSlot = SectorInvViewToShared( iIndex );
		WORLDITEM w;
		if ( !SectorInvViewedSector( sX, sY, bZ ) || !SectorInvSharedEntry( uiSlot, w ) || !w.object.exists() )
		{
			Log( "client: sector inventory entry %d: no shared slot for it (slot %d); placing it is refused", iIndex,
				uiSlot == 0xFFFFFFFF ? -1 : (INT32)uiSlot );
			return;
		}
		gPool.fActive = TRUE;
		gPool.uiHost = uiSlot;		// the shared slot
		gPool.sSectorX = sX;
		gPool.sSectorY = sY;
		gPool.bSectorZ = bZ;
		gPool.uiClient = (UINT32)iIndex;
		gPool.ubObj = 0xFF;
		gPool.before = w.object;
		gPool.uiBeforeHash = GroupsObjectHash( gPool.before );
		gPool.ubCursorCount = gpItemPointer->ubNumberOfObjects;
		OBJECTTYPE copy = gPool.before, taken;
		copy.MoveThisObjectTo( taken, gPool.ubCursorCount >= gPool.before.ubNumberOfObjects ? ALL_OBJECTS : gPool.ubCursorCount );
		gPool.uiCursorHash = GroupsObjectHash( taken );
		gPool.uiCursorNow = GroupsObjectHash( *gpItemPointer );
		Log( "client: sector inventory entry %d: item %u x%u (of x%u) onto the cursor: shared slot %u of %d,%d,%d", iIndex, gpItemPointer->usItem,
			gPool.ubCursorCount, gPool.before.ubNumberOfObjects, uiSlot, sX, sY, bZ );
	}

	// Host: my placement onto view entry iIndex: the same placement on the shared list and the world first (the engine
	// then does it on my view and my cursor; UIPoolPlaced compares the cursor).
	// the sector stack list's take put object ubObj of my view entry onto my cursor (with the
	// popup's merc). As a stash take: a sector item (no merc); a client keeps where it came from (gPool, with the object;
	// the host's list keeps it until the placement), the host takes it from the shared list at once (HostPoolTaken).
	static void SectorPopupTaken( UINT8 ubObj )
	{
		INT16 sX, sY;
		INT8 bZ;
		INT32 iView = -1;
		for ( UINT32 i = 0; i < pInventoryPoolList.size(); i++ )
			if ( &pInventoryPoolList[ i ].object == gpItemPopupObject )
				iView = (INT32)i;
		UINT32 uiSlot = SectorInvViewToShared( iView );
		WORLDITEM w;
		gpItemPointerSoldier = NULL;		// a sector item, as BeginInventoryPoolPtr's cursor
		if ( iView < 0 || !SectorInvViewedSector( sX, sY, bZ ) || uiSlot == 0xFFFFFFFF || !SectorInvSharedEntry( uiSlot, w ) || !w.object.exists() )
		{
			Log( "%s: the sector stack list's take: no shared slot for view entry %d; the cursor ends", IsHost() ? "host" : "client", iView );
			MAPEndItemPointer();
			SectorInvViewDirty();
			return;
		}
		OBJECTTYPE copy = w.object, taken;
		copy.RemoveObjectAtIndex( ubObj, &taken );
		if ( IsHost() )
		{
			std::string sWhy;
			OBJECTTYPE check;
			if ( !SectorInvHostTakeAtCheck( sX, sY, bZ, uiSlot, ubObj, w.object.usItem, w.object.ubNumberOfObjects, GroupsObjectHash( w.object ),
				GroupsObjectHash( taken ), check, sWhy ) )
			{
				Log( "host: my stack list take of object %u of shared slot %u: %s; undone", ubObj, uiSlot, sWhy.c_str() );
				MAPEndItemPointer();
				SectorInvViewDirty();
				ShowStatus( "Co-op: %s", sWhy.c_str() );
				return;
			}
			SectorInvHostApplyTakeAt( sX, sY, bZ, uiSlot, ubObj );
			SectorInvHostPublish();
			gHostPool.fActive = TRUE;
			gHostPool.sGridNo = w.sGridNo;
			gHostPool.ubLevel = w.ubLevel;
			Log( "host: my stack list take of object %u (item %u) from shared slot %u", ubObj, w.object.usItem, uiSlot );
			return;
		}
		gPool = POOL_DRAG();
		gPool.fActive = TRUE;
		gPool.uiHost = uiSlot;
		gPool.sSectorX = sX;
		gPool.sSectorY = sY;
		gPool.bSectorZ = bZ;
		gPool.uiClient = (UINT32)iView;
		gPool.ubObj = ubObj;
		gPool.before = w.object;
		gPool.uiBeforeHash = GroupsObjectHash( w.object );
		gPool.ubCursorCount = 1;
		gPool.uiCursorHash = GroupsObjectHash( taken );
		gPool.uiCursorNow = GroupsObjectHash( *gpItemPointer );
		Log( "client: the sector stack list's object %u (item %u) onto the cursor: shared slot %u of %d,%d,%d", ubObj, w.object.usItem, uiSlot, sX, sY, bZ );
	}

	static BOOLEAN HostPoolPlace( INT32 iIndex, INT16 sX, INT16 sY, INT8 bZ )
	{
		gHostPool.fPlace = FALSE;
		UINT32 uiDest = SectorInvViewToShared( iIndex );
		SOLDIERTYPE *pSrc = gpItemPointerSoldier;
		INT32 sGridNo = -1;
		UINT8 ubLevel = 0;
		BOOLEAN fLoaded = gfWorldLoaded && sX == gWorldSectorX && sY == gWorldSectorY && bZ == gbWorldSectorZ;
		if ( pSrc != NULL )
		{
			if ( pSrc->sSectorX != sX || pSrc->sSectorY != sY || pSrc->bSectorZ != bZ || pSrc->flags.fBetweenSectors )
				return PoolRefuses( "Putting an item into a sector its merc is not in" );
			if ( fLoaded )
			{
				sGridNo = pSrc->sGridNo;
				ubLevel = (UINT8)pSrc->pathing.bLevel;
			}
		}
		else if ( gHostPool.fActive )
		{
			sGridNo = gHostPool.sGridNo;
			ubLevel = gHostPool.ubLevel;
		}
		else if ( fLoaded )
			return PoolRefuses( "Placing a sector item whose tile is not known" );
		INT32 sOldGrid = -1;
		UINT8 ubOldLevel = 0;
		BOOLEAN fOld = uiDest != 0xFFFFFFFF && SectorInvHostSlotItem( sX, sY, bZ, uiDest, sOldGrid, ubOldLevel );
		OBJECTTYPE obj = *gpItemPointer;
		UINT32 uiUsed = SectorInvHostApplyPlace( sX, sY, bZ, uiDest, obj, sGridNo, ubLevel );
		SectorInvHostPublish();
		gHostPool.fPlace = TRUE;
		gHostPool.uiCursorHash = obj.exists() ? GroupsObjectHash( obj ) : 0;
		if ( obj.exists() && pSrc == NULL )
		{
			// A swap or what did not fit: on my cursor, out of the world; a swapped item lay at the slot's tile.
			gHostPool.fActive = TRUE;
			if ( fOld && obj.usItem != gpItemPointer->usItem )
			{
				gHostPool.sGridNo = sOldGrid;
				gHostPool.ubLevel = ubOldLevel;
			}
		}
		else if ( !obj.exists() )
			gHostPool.fActive = FALSE;
		Log( "host: my placement onto view entry %d: shared slot %u", iIndex, uiUsed );
		return FALSE;
	}

	BOOLEAN UIPoolPlaceBegins( INT32 iIndex )
	{
		gPlace.fValid = FALSE;
		if ( !PoolHooksOn() || gpItemPointer == NULL )
			return FALSE;
		INT16 sX, sY;
		INT8 bZ;
		if ( !SectorInvViewedSector( sX, sY, bZ ) )
			return FALSE;
		if ( IsHost() )
			return HostPoolPlace( iIndex, sX, sY, bZ );
		UINT32 uiDest = SectorInvViewToShared( iIndex );
		WORLDITEM dest;
		if ( !SectorInvSharedEntry( uiDest == 0xFFFFFFFF ? 0 : uiDest, dest ) )
			return PoolRefuses( "Placing into the sector inventory before the host's list arrived" );
		if ( uiDest == 0xFFFFFFFF )
			dest = WORLDITEM();
		BOOLEAN fHeld = FALSE;
		SOLDIERTYPE *pSrc;
		if ( PoolDragValid() )
		{
			if ( uiDest == gPool.uiHost )
				return FALSE;		// back where it came from: nothing to send (UIPoolPlaced)
			pSrc = SectorInvSelectedMerc();
			if ( pSrc == NULL )
				return PoolRefuses( "Moving a sector item with no merc selected" );
			if ( !PlaceSource( pSrc, &fHeld ) )
				return TRUE;
		}
		else
		{
			pSrc = gpItemPointerSoldier;
			if ( !PlaceSource( pSrc, &fHeld ) )
				return TRUE;
			if ( pSrc->sSectorX != sX || pSrc->sSectorY != sY || pSrc->bSectorZ != bZ || pSrc->flags.fBetweenSectors )
			{
				gPlace.fValid = FALSE;
				return ControlClientRefuses( pSrc, "Putting an item into a sector its merc is not in" );
			}
		}
		gPlace.ubDestKind = MOVE_TO_SECTOR;
		gPlace.usDestID = (UINT16)pSrc->ubID;
		gPlace.uiDestUnique = pSrc->uiUniqueSoldierIdValue;
		gPlace.sSectorX = sX;		// the shown sector (the host checks the merc is there)
		gPlace.sSectorY = sY;
		gPlace.bSectorZ = bZ;
		gPlace.ubDestSlot = 0xFF;
		gPlace.uiDestPool = uiDest;
		gPlace.destBefore = dest.fExists && dest.object.exists() ? dest.object : OBJECTTYPE();
		gPlace.uiDestBeforeHash = GroupsObjectHash( gPlace.destBefore );
		gPlace.fValid = TRUE;
		return FALSE;
	}

	void UIPoolPlaced( INT32 iIndex )
	{
		SectorInvViewDirty();
		if ( IsHost() )
		{
			if ( gHostPool.fPlace )
			{
				UINT32 uiNow = gpItemPointer != NULL && gpItemPointer->exists() ? GroupsObjectHash( *gpItemPointer ) : 0;
				if ( uiNow != gHostPool.uiCursorHash )
					Log( "host: my placement: the cursor here %08x, the shared list's placement left %08x (open item)", uiNow, gHostPool.uiCursorHash );
				gHostPool.fPlace = FALSE;
			}
			return;
		}
		if ( !IsClient() )
			return;
		if ( !gPlace.fValid || gPlace.ubDestKind != MOVE_TO_SECTOR )
		{
			gPlace.fValid = FALSE;
			if ( gPool.fActive && !PoolDragValid() )
			{
				Log( "client: the sector item went back into the sector inventory here (nothing sent; the view is built again)" );
				gPool.fActive = FALSE;
			}
			return;
		}
		SendPlace();
		// what the placement left on my cursor (a swap's item, what did not fit) is the
		// host's holder now; its HOLDER answer puts it on my cursor (with the merc).
		PanelsDirty( NULL );
	}

	BOOLEAN TacticalSlotRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot, INT32 iReason )
	{
		if ( ShopSlotRefused( pSoldier, ubSlot, iReason ) )
			return TRUE;
		if ( !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM || OthersItemsFree( pSoldier ) ||
			ControlOwnerOf( pSoldier ) == LocalPlayerID() )
			return FALSE;		// the map screen: free unless combat or its player in tactical (MAPInvClickCallback)
		const INT32 iDown = MSYS_CALLBACK_REASON_LBUTTON_DWN | MSYS_CALLBACK_REASON_RBUTTON_DWN;
		const INT32 iUp = MSYS_CALLBACK_REASON_LBUTTON_UP | MSYS_CALLBACK_REASON_RBUTTON_UP;
		if ( !( iReason & ( iDown | iUp ) ) )
			return FALSE;
		if ( gpItemPointer != NULL && ubSlot < pSoldier->inv.size() && !pSoldier->inv[ ubSlot ].exists() &&
			!( iReason & ( MSYS_CALLBACK_REASON_RBUTTON_DWN | MSYS_CALLBACK_REASON_RBUTTON_UP ) ) )
			return FALSE;		// a give into an empty slot
		static UINT32 uiLast = 0;
		// The map screen takes an item on the button's release (MAPInvClickCallback): the line on either.
		if ( ( iReason & ( OnMapScreen() ? ( iDown | iUp ) : iDown ) ) && GetTickCount() - uiLast >= 1000 )
		{
			uiLast = GetTickCount();
			Log( "%s: tactical: soldier %u slot %d of player %u refused (another player's merc's items stay with it)", IsHost() ? "host" : "client",
				(UINT16)pSoldier->ubID, ubSlot == 0xFF ? -1 : (INT32)ubSlot, ControlOwnerOf( pSoldier ) );
			if ( OnMapScreen() )
				ShowStatus( "%s", ControlMapItemsRefusal( pSoldier, LocalPlayerID() ).c_str() );
			else
				ShowStatus( "%s is %s's merc: its items stay with it in tactical (the map screen allows it).", Name( pSoldier ).c_str(),
					PlayerName( ControlOwnerOf( pSoldier ) ).c_str() );
		}
		return TRUE;
	}

	BOOLEAN UIMapCtrlPickupRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || !_KeyDown( CTRL ) )
			return FALSE;
		std::string sWhy;		// another player's merc: free on the map screen, in any sector
		if ( !MercInLoadedSector( pSoldier ) )
			sWhy = ControlAwayMercRefusal( pSoldier );
		if ( sWhy.empty() )
			return FALSE;
		ShowStatus( "Co-op: %s", sWhy.c_str() );
		return TRUE;
	}

	BOOLEAN UIMapSlotToSector( SOLDIERTYPE *pSoldier, UINT8 ubSlot, OBJECTTYPE *pObj )
	{
		// host: AutoPlaceObjectToWorld shows the merc's sector's stash and puts the item into it (my view only);
		// the same showing, then the shared list's placement (its first empty slot; the merc's tile, another sector: the
		// entry point).
		if ( IsHost() && IsActive() && SessionIsConnected() && !ControlIsApplying() && pSoldier != NULL && pObj != NULL && pObj->exists() )
		{
			INT16 sX = pSoldier->sSectorX, sY = pSoldier->sSectorY;
			INT8 bZ = pSoldier->bSectorZ;
			if ( fShowMapInventoryPool && ( (INT16)sSelMapX != sX || (INT16)sSelMapY != sY || (INT8)iCurrentMapSectorZ != bZ ) )
			{
				fShowMapInventoryPool = FALSE;
				CreateDestroyMapInventoryPoolButtons( FALSE );
			}
			ChangeSelectedMapSector( sX, sY, bZ );
			if ( !fShowMapInventoryPool )
			{
				fShowMapInventoryPool = TRUE;
				CreateDestroyMapInventoryPoolButtons( FALSE );
			}
			if ( !SectorInvHostHasSession( sX, sY, bZ ) )
				return FALSE;		// not a co-op view (the engine's own path)
			BOOLEAN fLoaded = gfWorldLoaded && sX == gWorldSectorX && sY == gWorldSectorY && bZ == gbWorldSectorZ;
			UINT16 usItem = pObj->usItem;
			UINT32 uiSlot = SectorInvHostApplyPlace( sX, sY, bZ, 0xFFFFFFFF, *pObj, fLoaded ? pSoldier->sGridNo : -1,
				fLoaded ? (UINT8)pSoldier->pathing.bLevel : 0 );
			SectorInvHostPublish();
			Log( "host: my Ctrl+click: item %u of soldier %u slot %u into the shared list of %d,%d,%d, slot %u", usItem, (UINT16)pSoldier->ubID,
				ubSlot, sX, sY, bZ, uiSlot );
			pObj->initialize();
			return TRUE;
		}
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || pObj == NULL || ubSlot >= pSoldier->inv.size() )
			return FALSE;
		BOOLEAN fPending = gfBeginPending && gusBeginID == (UINT16)pSoldier->ubID && gubBeginSlot == ubSlot;
		gfBeginPending = FALSE;
		if ( !fPending || !pObj->exists() )
			return FALSE;
		if ( SyncHoldsCommand( "CMD_ITEM_MOVE" ) )
		{
			pSoldier->inv[ ubSlot ] = gBeginBefore;		// MAPBeginItemPointer took it out already
			for ( size_t i = 0; i < gBeginPockets.size(); i++ )		// and the pockets' contents of carrying gear
				pSoldier->inv[ gBeginPockets[i].first ] = gBeginPockets[i].second;
			pObj->initialize();
			PanelsDirty( pSoldier );
			return TRUE;
		}
		gPlace.ubSource = MOVE_FROM_SLOT;
		gPlace.usSrcID = (UINT16)pSoldier->ubID;
		gPlace.uiSrcUnique = pSoldier->uiUniqueSoldierIdValue;
		gPlace.ubSrcSlot = ubSlot;
		gPlace.ubSrcObj = 0xFF;
		gPlace.uiWorld = 0;
		gPlace.srcBefore = gBeginBefore;
		gPlace.uiSrcBeforeHash = GroupsObjectHash( gPlace.srcBefore );
		gPlace.ubCursorCount = pObj->ubNumberOfObjects;
		gPlace.uiCursorHash = GroupsObjectHash( *pObj );
		gPlace.ubDestKind = MOVE_TO_SECTOR;
		gPlace.usDestID = (UINT16)pSoldier->ubID;
		gPlace.uiDestUnique = pSoldier->uiUniqueSoldierIdValue;
		gPlace.sSectorX = pSoldier->sSectorX;		// the merc's sector (as above)
		gPlace.sSectorY = pSoldier->sSectorY;
		gPlace.bSectorZ = pSoldier->bSectorZ;
		gPlace.ubDestSlot = 0xFF;
		gPlace.uiDestPool = 0xFFFFFFFF;		// the first empty slot of an open shared list
		gPlace.destBefore = OBJECTTYPE();
		gPlace.uiDestBeforeHash = 0;
		pObj->initialize();		// the host's ITEM_ADD brings it into the sector here
		SendPlace();
		PanelsDirty( pSoldier );
		return TRUE;
	}

	// Client: HOLDER, at the host's time. An answer to an older move of mine (a newer one is on its way) or a HOLDER
	// of its own while a move of mine is on its way is skipped: the newer answer decides.
	static void ClientApplyHolder( CoopReader &msg )
	{
		UINT32		uiAnswers = msg.U32();
		UINT16		usID = msg.U16();
		UINT32		uiUnique = msg.U32();
		UINT8		ubLastSlot = msg.U8();
		UINT32		uiHash = msg.U32();
		UINT32		uiLength = 0;
		const UINT8	*pData = msg.Bytes( uiLength, 65536 );
		if ( !msg.OK() )
		{
			Log( "client: seq %u bad HOLDER", msg.Seq() );
			return;
		}
		// a command of mine from the key ring is settled by its HOLDER (the host sent the key ring group first).
		for ( size_t i = gInFlight.size(); uiAnswers != 0 && i-- > 0; )
			if ( gInFlight[i].ubFrom == DRAG_KEYRING && gInFlight[i].uiCmdSeq <= uiAnswers )
			{
				Log( "client: seq %u HOLDER answers my command %u from the key ring: settled", msg.Seq(), gInFlight[i].uiCmdSeq );
				gInFlight.erase( gInFlight.begin() + i );
			}
		if ( uiAnswers != 0 )
		{
			if ( uiAnswers != guiLastMoveSeq )
			{
				Log( "client: seq %u HOLDER answers my move %u; my move %u is newer: skipped", msg.Seq(), uiAnswers, guiLastMoveSeq );
				return;
			}
			guiLastMoveAnswered = uiAnswers;
		}
		else if ( guiLastMoveAnswered != guiLastMoveSeq )
		{
			Log( "client: seq %u HOLDER of the host's own while my move %u is on its way: skipped (its answer decides)", msg.Seq(), guiLastMoveSeq );
			return;
		}

		if ( uiLength == 0 )
		{
			if ( HolderValid() )
			{
				Log( "client: seq %u HOLDER empty (answers %u): my cursor's item %u ends", msg.Seq(), uiAnswers, gpItemPointer->usItem );
				CursorEnd();
				gfDontChargeAPsToPickup = FALSE;
			}
			else
				Log( "client: seq %u HOLDER empty (answers %u): as here", msg.Seq(), uiAnswers );
			gHolder.fActive = FALSE;
			return;
		}
		if ( HolderValid() && gHolder.uiHash == uiHash && gHolder.usID == usID )
		{
			Log( "client: seq %u HOLDER item %u x%u (answers %u): the same as my cursor", msg.Seq(), gpItemPointer->usItem,
				gpItemPointer->ubNumberOfObjects, uiAnswers );
			return;
		}
		OBJECTTYPE obj;
		SOLDIERTYPE *pSoldier = TeamMerc( usID, uiUnique );		// in any sector (the map screen)
		if ( !SyncObjectFromBytes( pData, uiLength, obj ) || pSoldier == NULL )
		{
			Log( "client: seq %u HOLDER of soldier %u: %s, not taken", msg.Seq(), usID, pSoldier == NULL ? "soldier not here" : "item unreadable" );
			return;
		}
		if ( gpItemPointer != NULL )
		{
			// What I hold now is not the host's: a drag of mine not sent yet goes back to its slot (as single player puts
			// a pickup with no room on the ground when the cursor is busy; here the host decided first).
			if ( DragValid() && gpItemPointerSoldier != NULL && gDrag.ubSlot < gpItemPointerSoldier->inv.size() )
			{
				gpItemPointerSoldier->inv[ gDrag.ubSlot ] = gDrag.before;
				DirtyMercPanelInterface( gpItemPointerSoldier, DIRTYLEVEL2 );
				Log( "client: seq %u HOLDER: my drag of item %u goes back to soldier %u slot %u", msg.Seq(), gpItemPointer->usItem, gDrag.usID,
					gDrag.ubSlot );
			}
			else
				Log( "client: seq %u HOLDER: my cursor's item %u ends (not the host's)", msg.Seq(), gpItemPointer->usItem );
			if ( gPool.fActive )
				SectorInvViewDirty();		// a sector item of mine: the view is built again
			gDrag.fActive = FALSE;
			gPool.fActive = FALSE;
			CursorEnd();
		}
		CursorBegin( pSoldier, &obj, ubLastSlot == 0xFF ? NO_SLOT : (INT8)ubLastSlot );
		if ( ubLastSlot != 0xFF )
			InvPanelSetLastSlot( ubLastSlot );
		gHolder.fActive = gpItemPointer != NULL;
		gHolder.usID = usID;
		gHolder.uiUnique = uiUnique;
		gHolder.uiHash = gpItemPointer != NULL ? GroupsObjectHash( *gpItemPointer ) : 0;
		Log( "client: seq %u HOLDER item %u x%u of soldier %u (answers %u): on my cursor now%s", msg.Seq(), obj.usItem, obj.ubNumberOfObjects, usID,
			uiAnswers, gHolder.uiHash == uiHash ? "" : " (hash DIFFERS)" );
		ShowStatus( "Co-op: %s's item is on your cursor.", Name( pSoldier ).c_str() );
	}

	// The answer to command uiAnswers (its seq): both slots, also unchanged ones (the player's in-flight marks end).
	static void HostMoveSlotsTo( UINT8 ubPlayer, SOLDIERTYPE *pSrc, UINT8 ubSrcSlot, SOLDIERTYPE *pDest, UINT8 ubDestSlot, const char *pWhy,
		UINT32 uiAnswers )
	{
		// carrying gear's pockets first (they moved with it), then the command's own slots.
		if ( pSrc != NULL && ubSrcSlot != 0xFF )
			HostSendLBEPockets( ubPlayer, pSrc, ubSrcSlot, uiAnswers );
		if ( pDest != NULL && ubDestSlot != 0xFF && !( pDest == pSrc && ubDestSlot == ubSrcSlot ) )
			HostSendLBEPockets( ubPlayer, pDest, ubDestSlot, uiAnswers );
		if ( pSrc != NULL && ubSrcSlot != 0xFF )
			GroupsSendSlotTo( ubPlayer, pSrc, ubSrcSlot, pWhy, uiAnswers );
		if ( pDest != NULL && ubDestSlot != 0xFF && !( pDest == pSrc && ubDestSlot == ubSrcSlot ) )
			GroupsSendSlotTo( ubPlayer, pDest, ubDestSlot, pWhy, uiAnswers );
	}

	// another sector's items (not the loaded one): its list in gAllWorldItems, as the stash builds it for that
	// sector (BuildStashForSelectedSector) and writes it back (SaveSeenAndUnseenItems -> UpdateWorldItems).
	static BOOLEAN IsLoadedSector( INT16 sX, INT16 sY, INT8 bZ )
	{
		return gfWorldLoaded && sX == gWorldSectorX && sY == gWorldSectorY && bZ == gbWorldSectorZ;
	}

	static std::string HostOtherSectorRefusal( SOLDIERTYPE *pMerc, INT16 sX, INT16 sY, INT8 bZ )
	{
		// a host's stash opened before the co-op game (the engine's own, not the shared list) writes its list back.
		if ( fShowMapInventoryPool && !SectorInvViewing() && (INT16)sSelMapX == sX && (INT16)sSelMapY == sY && (INT8)iCurrentMapSectorZ == bZ )
			return "The host has this sector's inventory open (it would write its own list back); order again when it is closed.";
		if ( pMerc == NULL || pMerc->sSectorX != sX || pMerc->sSectorY != sY || pMerc->bSectorZ != bZ || pMerc->flags.fBetweenSectors )
			return "That merc is not in that sector.";
		if ( !CanPlayerUseSectorInventory( pMerc ) )
			return "The sector inventory cannot be used there now.";
		return "";
	}

	// The host's list of that sector (a copy) and its size; FALSE: none.
	static BOOLEAN OtherSectorList( INT16 sX, INT16 sY, INT8 bZ, std::vector<WORLDITEM> &items )
	{
		items.clear();
		INT32 ii = FindWorldItemSector( sX, sY, bZ );
		if ( ii < 0 )
			return FALSE;
		items = gAllWorldItems.Items[ ii ];
		if ( items.size() > gAllWorldItems.NumItems[ ii ] )
			items.resize( gAllWorldItems.NumItems[ ii ] );
		return TRUE;
	}

	// The map screen: an item from pFrom's inventory (or its player's cursor) to pTo, as MapscreenCanPassItemToCharNum
	// (Map Screen Interface.cpp), which works on this player's own cursor and list. Empty: it may.
	static std::string HostMapPassRefusal( SOLDIERTYPE *pFrom, SOLDIERTYPE *pTo )
	{
		if ( !MercInLoadedSector( pTo ) )
		{
			std::string sWhy = ControlAwayMercRefusal( pTo );
			if ( !sWhy.empty() )
				return sWhy;
		}
		if ( pFrom == pTo )
			return "";
		if ( gTacticalStatus.fEnemyInSector && MercInLoadedSector( pTo ) )
			return "Passing items between mercs on the map screen is not possible with enemies in the sector.";
		if ( pFrom->sSectorX != pTo->sSectorX || pFrom->sSectorY != pTo->sSectorY || pFrom->bSectorZ != pTo->bSectorZ ||
			( pFrom->flags.fBetweenSectors ? 1 : 0 ) != ( pTo->flags.fBetweenSectors ? 1 : 0 ) ||
			( pTo->flags.fBetweenSectors && ( pFrom->bAssignment != pTo->bAssignment || ( pTo->bAssignment == VEHICLE && pFrom->iVehicleId != pTo->iVehicleId ) ) ) )
			return Name( pTo ) + " is not where " + Name( pFrom ) + " is.";
		return "";
	}

	// Host: the merc outside the loaded sector whose items a command changes now. The engine drops what does not fit with
	// AddItemToPool at the merc's tile (ReloadGun, AttachObject), a tile of another sector then: AddItemToPool asks here.
	static SOLDIERTYPE	*gpAwayRun = NULL;

	struct AWAY_RUN
	{
		AWAY_RUN( SOLDIERTYPE *p )	{ gpAwayRun = p != NULL && !MercInLoadedSector( p ) ? p : NULL; }
		~AWAY_RUN()					{ gpAwayRun = NULL; }
	};

	// may a client's move use the loaded sector's items now? Empty: yes.
	static std::string HostSectorRefusal( SOLDIERTYPE *pMerc )
	{
		if ( fShowMapInventoryPool && !SectorInvViewing() && LoadedSectorSelected() )
			return "The host has this sector's inventory open (it would write its own list back); order again when it is closed.";
		if ( !MercInLoadedSector( pMerc ) || pMerc->flags.fBetweenSectors )
			return "That merc is not in the sector the host has loaded.";
		if ( !CanPlayerUseSectorInventory( pMerc ) )
			return "The sector inventory cannot be used during a battle there.";
		return "";
	}

	static BOOLEAN HostCmdItemMove( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		ITEM_CMD	c = {};
		c.usID = msg.U16();
		c.uiUnique = msg.U32();
		c.ubTurnBased = msg.U8();
		UINT8	ubSource = msg.U8();
		c.ubSlot = msg.U8();
		c.usItem = msg.U16();
		c.ubCount = msg.U8();
		c.uiBeforeHash = msg.U32();
		c.ubCursorCount = msg.U8();
		c.uiCursorHash = msg.U32();
		UINT16	usDestID = msg.U16();
		UINT32	uiDestUnique = msg.U32();
		UINT8	ubDestSlot = msg.U8();
		UINT16	usDestItem = msg.U16();
		UINT8	ubDestCount = msg.U8();
		UINT32	uiDestHash = msg.U32();
		UINT8	ubScreen = msg.U8();
		c.ubObj = msg.U8();
		UINT32	uiWorld = msg.U32();
		UINT8	ubDestKind = msg.U8();
		c.uiSplit = msg.U32();
		UINT8	ubNoCost = msg.U8();
		INT16	sSecX = (INT16)msg.U16();
		INT16	sSecY = (INT16)msg.U16();
		INT8	bSecZ = (INT8)msg.U8();
		UINT32	uiDestPool = msg.U32();			// MOVE_TO_SECTOR's shared slot (0xFFFFFFFF: the first empty one)
		c.ubSource = ubSource == MOVE_FROM_KEYRING ? MOVE_FROM_KEYRING : MOVE_FROM_SLOT;	// HostTake's source (the holder is taken below)
		usID = c.usID;
		BOOLEAN		fMap = ubScreen != 0, fFromSector = ubSource == MOVE_FROM_SECTOR, fToSector = ubDestKind == MOVE_TO_SECTOR;
		BOOLEAN		fToKeyRing = ubDestKind == MOVE_TO_KEYRING;
		BOOLEAN		fOtherSector = ( fFromSector || fToSector ) && !IsLoadedSector( sSecX, sSecY, bSecZ );
		SOLDIERTYPE	*pSrcAny = !msg.OK() ? NULL : fMap ? TeamMerc( c.usID, c.uiUnique ) : WorldSoldier( c.usID, c.uiUnique );
		SOLDIERTYPE	*pDestAny = !msg.OK() ? NULL : fMap ? TeamMerc( usDestID, uiDestUnique ) : WorldSoldier( usDestID, uiDestUnique );
		UINT8		ubSrcSlot = ubSource == MOVE_FROM_SLOT ? c.ubSlot : 0xFF;
		UINT8		ubAnswerDest = fToSector || fToKeyRing ? 0xFF : ubDestSlot;
		gpTakeHolder = &gHolders[ ubPlayer ];
		if ( !msg.OK() || ubSource > MOVE_FROM_KEYRING || ubDestKind > MOVE_TO_KEYRING || c.ubCursorCount == 0 ||
			( ubSource != MOVE_FROM_HOLDER && c.ubCursorCount > c.ubCount ) || pDestAny == NULL || ( !fToSector && !fToKeyRing && ubDestSlot >= pDestAny->inv.size() ) ||
			( fToKeyRing && ( ubDestSlot >= NUM_KEYS || pDestAny->pKeyRing == NULL ) ) ||
			( ( ubSource == MOVE_FROM_SLOT || ubSource == MOVE_FROM_KEYRING ) && ( pSrcAny == NULL || c.ubSlot >= pSrcAny->inv.size() ) ) || ( ( fFromSector || fToSector ) && !fMap ) ||
			( fFromSector && ( fToKeyRing || pSrcAny != pDestAny ) ) || ( fToSector && pDestAny != pSrcAny ) ||
			( c.ubObj != 0xFF && ubSource != MOVE_FROM_SLOT && !( fFromSector && c.ubCursorCount == 1 ) ) ||
			( c.uiSplit != 0 && ubSource != MOVE_FROM_SLOT ) )
		{
			Log( "host: bad CMD_ITEM_MOVE from player %u", ubPlayer );
			sWhy = "The host could not read the item order.";
			if ( msg.OK() )
			{
				HostMoveSlotsTo( ubPlayer, pSrcAny != NULL && ubSrcSlot < pSrcAny->inv.size() ? pSrcAny : NULL, ubSrcSlot,
					pDestAny != NULL && ubAnswerDest < pDestAny->inv.size() ? pDestAny : NULL, ubAnswerDest, " (refused CMD_ITEM_MOVE)", msg.Seq() );
				HostSendHolder( ubPlayer, msg.Seq(), "refused" );
			}
			return FALSE;
		}
		HOLDER		&h = gHolders[ ubPlayer ];
		SOLDIERTYPE	*pSrc = fMap ? ControlCommandSoldierAnyOwner( ubPlayer, c.usID, c.uiUnique, "CMD_ITEM_MOVE", sWhy )
			: ControlCommandSoldier( ubPlayer, c.usID, c.uiUnique, "CMD_ITEM_MOVE", sWhy );
		SOLDIERTYPE	*pDest = pDestAny;
		INT16		sSrcAP = pSrcAny != NULL ? pSrcAny->bActionPoints : 0, sDestAP = pDest->bActionPoints;
		char		zDest[80], zSrc[48] = "";
		if ( fToSector )
			_snprintf( zDest, sizeof(zDest) - 1, "the sector at soldier %u (%s)%s", usDestID, Name( pDest ).c_str(), fOtherSector ? ", another sector" : "" );
		else if ( fToKeyRing )
			_snprintf( zDest, sizeof(zDest) - 1, "soldier %u (%s) key ring position %u", usDestID, Name( pDest ).c_str(), ubDestSlot );
		else
			_snprintf( zDest, sizeof(zDest) - 1, "soldier %u (%s) slot %u (item %u x%u)", usDestID, Name( pDest ).c_str(), ubDestSlot, usDestItem, ubDestCount );
		zDest[ sizeof(zDest) - 1 ] = '\0';
		if ( fFromSector )
			_snprintf( zSrc, sizeof(zSrc) - 1, "; %s item %u", fOtherSector ? "other sector" : "world", uiWorld );
		else if ( c.ubObj != 0xFF )
			_snprintf( zSrc, sizeof(zSrc) - 1, "; object %u of the stack", c.ubObj );
		else if ( c.uiSplit )
			_snprintf( zSrc, sizeof(zSrc) - 1, "; a money split of %u", c.uiSplit );
		else if ( ubNoCost )
			_snprintf( zSrc, sizeof(zSrc) - 1, "; the merge question's no (no move cost)" );
		zSrc[ sizeof(zSrc) - 1 ] = '\0';
		Log( "host: CMD_ITEM_MOVE seq %u from player %u: %s soldier %u slot %d item %u x%u (of x%u) -> %s, %s, ap %d/%d%s%s",
			msg.Seq(), ubPlayer, MoveSourceText( ubSource ), c.usID, ubSrcSlot == 0xFF ? -1 : (INT32)ubSrcSlot,
			c.usItem, c.ubCursorCount, c.ubCount, zDest, c.ubTurnBased ? "turn-based" : "real time", sSrcAP, sDestAP, fMap ? "; map screen" : "", zSrc );

		BOOLEAN		fDone = FALSE, fTaken = FALSE;
		OBJECTTYPE	obj, before;
		INT32		iCost = 0;
		UINT16		usOldDest = fToSector || fToKeyRing ? NOTHING : pDest->inv[ ubDestSlot ].usItem;
		std::vector<WORLDITEM>	other;		// another sector's list (changed, then written back)
		AWAY_RUN	away( pSrc != NULL ? pDest : NULL );
		if ( pSrc != NULL )
		{
			if ( fMap && !MercInLoadedSector( pSrc ) )
				sWhy.clear();		// combat and its turns are the loaded sector's
			else if ( ( c.ubTurnBased ? TRUE : FALSE ) != ControlInTurnBasedCombat() )
				sWhy = ControlInTurnBasedCombat() ? "Combat started before the order reached the host. Order again."
					: "Combat ended before the order reached the host. Order again.";
			else
				sWhy = ControlTurnRefusal( pSrc );
			if ( sWhy.empty() && !fToSector && ( pDest->bTeam != gbPlayerNum || !pDest->bActive || ( !pDest->bInSector && !fMap ) || !HasItemSlots( pDest ) || AM_AN_EPC( pDest ) ) )
				sWhy = "The host cannot put an item into that soldier's inventory.";
			if ( sWhy.empty() && fMap && !fToSector )
				sWhy = HostMapPassRefusal( pSrc, pDest );
			// Tactical: another player's merc's items stay with it; giving into an empty slot is allowed.
			// Map screen: the same while that merc is not free there (combat, its player in tactical).
			if ( sWhy.empty() && ( !fMap || !ControlMapItemsRefusal( pDest, ubPlayer ).empty() ) && !fToSector && !fToKeyRing &&
				ControlOwnerOf( pDest ) != ubPlayer && pDest->inv[ ubDestSlot ].exists() )
				sWhy = Name( pDest ) + " is " + PlayerName( ControlOwnerOf( pDest ) ) + "'s merc: in tactical only an empty slot takes your item.";
			if ( sWhy.empty() && ( fFromSector || fToSector ) )
				sWhy = fOtherSector ? HostOtherSectorRefusal( pSrc, sSecX, sSecY, bSecZ ) : HostSectorRefusal( pSrc );
			// a sector slot is the shared list's (the client views it, so the host has it open).
			BOOLEAN fSession = ( fFromSector || fToSector ) && SectorInvHostHasSession( sSecX, sSecY, bSecZ );
			if ( sWhy.empty() && ( fFromSector || ( fToSector && uiDestPool != 0xFFFFFFFF ) ) && !fSession )
				sWhy = "The host has no open list of that sector's inventory (open it again).";
			if ( sWhy.empty() && fToSector && uiDestPool != 0xFFFFFFFF && !SectorInvHostDestMatches( sSecX, sSecY, bSecZ, uiDestPool, usDestItem, ubDestCount, uiDestHash ) )
				sWhy = "That sector inventory slot is not the same on the host any more (an order before yours changed it).";
			if ( sWhy.empty() && ubSource == MOVE_FROM_HOLDER && ( !h.fActive || h.usID != c.usID || h.uiUnique != c.uiUnique ||
				GroupsObjectHash( h.obj ) != c.uiCursorHash ) )
			{
				Log( "host: CMD_ITEM_MOVE: player %u's holder here: %s item %u hash %08x of soldier %u; the client's hash %08x of soldier %u", ubPlayer,
					h.fActive ? "holds" : "empty,", h.obj.usItem, h.fActive ? GroupsObjectHash( h.obj ) : 0, h.usID, c.uiCursorHash, c.usID );
				sWhy = "The item on your cursor is not the same on the host.";
			}
			if ( sWhy.empty() && ubSource != MOVE_FROM_HOLDER && h.fActive )
				sWhy = "The host gave you an item onto your cursor before this order (it is on your cursor now).";
			if ( sWhy.empty() && ( ubSource == MOVE_FROM_SLOT || ubSource == MOVE_FROM_KEYRING ) && HostSlotMatches( pSrc, c, sWhy ) )
				fTaken = HostTake( pSrc, c, obj, before, sWhy );
			else if ( sWhy.empty() && ubSource == MOVE_FROM_HOLDER )
			{
				obj = h.obj;
				fTaken = TRUE;
			}
			else if ( sWhy.empty() && fFromSector )		// the shared list's slot (uiWorld), checked, not changed yet
				fTaken = c.ubObj != 0xFF ? SectorInvHostTakeAtCheck( sSecX, sSecY, bSecZ, uiWorld, c.ubObj, c.usItem, c.ubCount, c.uiBeforeHash,
					c.uiCursorHash, obj, sWhy ) : SectorInvHostTakeCheck( sSecX, sSecY, bSecZ, uiWorld, c.usItem, c.ubCount, c.uiBeforeHash, c.ubCursorCount,
					c.uiCursorHash, obj, sWhy );		// c.ubObj, the sector stack list's object
		}
		// The holder's merc is the cursor's merc (UIHandleItemPlacement set gpItemPointerSoldier to the target).
		SOLDIERTYPE	*pCursor = pSrc;
		INT32		iLast = ubSource == MOVE_FROM_SLOT ? (INT32)c.ubSlot : ubSource == MOVE_FROM_HOLDER && h.ubLastSlot != 0xFF ? (INT32)h.ubLastSlot : -1;
		INT32		sSectorGrid = -1;
		if ( fTaken && fToSector && SectorInvHostHasSession( sSecX, sSecY, bSecZ ) )
		{
			// into the shared list's slot (or its first empty one) and the world: the stash's placement
			// (PlaceObjectInInventoryStash); a sector item first leaves its slot. Its tile: a sector item's own, a merc's
			// item the merc's (another sector: the entry point). What comes back (a swap, what did not fit) goes into
			// the slot the sector item came from, or to the player's holder (a merc's item).
			INT32	sGrid = -1;
			UINT8	ubLev = 0;
			if ( fFromSector )
				SectorInvHostSlotItem( sSecX, sSecY, bSecZ, uiWorld, sGrid, ubLev );
			else if ( !fOtherSector )
			{
				sGrid = pSrc->sGridNo;
				ubLev = (UINT8)pSrc->pathing.bLevel;
			}
			if ( fFromSector && c.ubObj != 0xFF )
				SectorInvHostApplyTakeAt( sSecX, sSecY, bSecZ, uiWorld, c.ubObj );
			else if ( fFromSector )
				SectorInvHostApplyTake( sSecX, sSecY, bSecZ, uiWorld, c.ubCursorCount );
			// what comes back (a swap's item, what did not fit) stays on the cursor as in the
			// engine (PlaceObjectInInventoryStash): the player's holder, also for a sector item (was: back into its slot,
			// so a client's partial swap and overfull stack were refused).
			UINT32 uiUsed = SectorInvHostApplyPlace( sSecX, sSecY, bSecZ, uiDestPool, obj, sGrid, ubLev );
			Log( "host: CMD_ITEM_MOVE into the shared list of %d,%d,%d: slot %u%s", sSecX, sSecY, bSecZ, uiUsed,
				fFromSector ? ( " (from slot " + std::to_string( uiWorld ) + ")" ).c_str() : "" );
			sSectorGrid = sGrid;
			fDone = TRUE;
		}
		else if ( fTaken && fToSector && fOtherSector )
		{
			// the stash's placement for a sector not loaded (MapInvenPoolSlots: no tile, so "use the entry point";
			// seen, reachable), written back as the stash's close does (UpdateWorldItems).
			OtherSectorList( sSecX, sSecY, bSecZ, other );
			WORLDITEM w;
			w.fExists = TRUE;
			w.sGridNo = -1;
			w.ubLevel = 0;
			w.bVisible = 1;
			w.usFlags = WORLD_ITEM_REACHABLE | WORLD_ITEM_GRIDNO_NOT_SET_USE_ENTRY_POINT;
			w.object = obj;
			other.push_back( w );
			UpdateWorldItems( sSecX, sSecY, bSecZ, (UINT32)other.size(), other );
			obj.initialize();
			fDone = TRUE;
		}
		else if ( fTaken && fToSector )
		{
			// The stash's placement (MapInvenPoolSlots: the cursor merc's tile and level, seen, reachable), made a world
			// item as the inventory's close does (SaveSeenAndUnseenItems -> RefreshWorldItemsIntoItemPools -> AddItemToPool).
			sSectorGrid = pSrc->sGridNo;
			ControlApplying( +1 );
			AddItemToPool( pSrc->sGridNo, &obj, 1, pSrc->pathing.bLevel, WORLD_ITEM_REACHABLE, 0 );
			ControlApplying( -1 );
			obj.initialize();
			fDone = TRUE;
		}
		else if ( fTaken && fToKeyRing )
		{
			// KeyRingSlotInvClickCallback with a key on the cursor: another merc's ring costs 2 points each (both
			// checked first); the same key or an empty position: AddKeysToSlot (what does not fit stays on the cursor),
			// another key: SwapKeysToSlot (the ring's keys onto the cursor).
			BOOLEAN fOther = pDest != pCursor;
			KEY_ON_RING &k = pDest->pKeyRing[ ubDestSlot ];
			if ( !( Item[ obj.usItem ].usItemClass & IC_KEY ) )
				sWhy = "Only keys go on the key ring.";
			else if ( fOther && pCursor->stats.bLife >= CONSCIOUSNESS && !EnoughPoints( pCursor, 2, 0, TRUE ) )
				sWhy = " ";
			else if ( fOther && pDest->stats.bLife >= CONSCIOUSNESS && !EnoughPoints( pDest, 2, 0, TRUE ) )
				sWhy = " ";
			else
			{
				ControlApplying( +1 );
				if ( k.ubKeyID == INVALID_KEY_NUMBER || k.ubNumber == 0 || k.ubKeyID == obj[0]->data.key.ubKeyID )
				{
					UINT8 ubTaken = AddKeysToSlot( pDest, (INT8)ubDestSlot, &obj );
					if ( ubTaken )
					{
						obj.ubNumberOfObjects -= ubTaken;		// as the callback does to the cursor
						if ( !obj.exists() )
							obj.initialize();
						fDone = TRUE;
					}
					else
						sWhy = "The key ring takes no more of that key.";
				}
				else
				{
					SwapKeysToSlot( pDest, (INT8)ubDestSlot, &obj );
					fDone = TRUE;
				}
				if ( fDone && fOther )
				{
					if ( pCursor->stats.bLife >= CONSCIOUSNESS )
						DeductPoints( pCursor, 2, 0, UNTRIGGERED_INTERRUPT );
					if ( pDest->stats.bLife >= CONSCIOUSNESS )
						DeductPoints( pDest, 2, 0, UNTRIGGERED_INTERRUPT );
				}
				ControlApplying( -1 );
				DirtyMercPanelInterface( pDest, DIRTYLEVEL2 );
			}
			if ( !fDone && ( ubSource == MOVE_FROM_SLOT || ubSource == MOVE_FROM_KEYRING ) )
				HostPutBack( pSrc, c, before );
		}
		else if ( fTaken )
		{
			OBJECTTYPE &dest = pDest->inv[ ubDestSlot ];
			if ( dest.usItem != usDestItem || dest.ubNumberOfObjects != ubDestCount || GroupsObjectHash( dest ) != uiDestHash )
			{
				Log( "host: CMD_ITEM_MOVE: soldier %u slot %u here item %u x%u hash %08x, the client's item %u x%u hash %08x", usDestID, ubDestSlot,
					dest.usItem, dest.ubNumberOfObjects, GroupsObjectHash( dest ), usDestItem, ubDestCount, uiDestHash );
				sWhy = Name( pDest ) + "'s slot is not the same on the host any more (an order before yours changed it).";
			}
			BOOLEAN fOther = pDest != pCursor;
			if ( !fMap )
			{
				// SMInvClickCallback's checks: the same merc: it must fit, the move cost; another merc: 3 AP each.
				if ( sWhy.empty() && !fOther )
				{
					if ( !CanItemFitInPosition( pDest, &obj, (INT8)ubDestSlot, FALSE ) )
						sWhy = "That does not fit there.";
					if ( sWhy.empty() && UsingInventoryCostsAPSystem() && iLast >= 0 )
						iCost = GetInvMovementCost( &obj, (INT16)iLast, (INT16)ubDestSlot );
					iCost = ( iCost * ( 100 + pDest->GetBackgroundValue( BG_INVENTORY ) ) ) / 100;
					if ( ubNoCost )
						iCost = 0;		// the merge question's "no" (MergeMessageBoxCallBack: UIHandleItemPlacement only)
					if ( sWhy.empty() && iCost != 0 && pDest->bActionPoints < iCost && iLast >= 0 && !pDest->inv[ iLast ].exists() )
						sWhy = WideToUtf8( TacticalStr[ NOT_ENOUGH_APS_STR ] );
				}
				if ( sWhy.empty() && fOther )
				{
					if ( pCursor->stats.bLife >= CONSCIOUSNESS && !EnoughPoints( pCursor, 3, 0, TRUE ) )
						sWhy = " ";		// the engine's line says why (captured)
					else if ( pDest->stats.bLife >= CONSCIOUSNESS && !EnoughPoints( pDest, 3, 0, TRUE ) )
						sWhy = " ";
				}
			}
			else
			{
				// MAPInvClickCallback's checks: the fit and the move cost only in combat in the merc's sector; passing
				// to another merc as MapscreenCanPassItemToCharNum allows it (not with enemies in the loaded sector).
				if ( sWhy.empty() && UsingInventoryCostsAPSystem() && ( gTacticalStatus.uiFlags & INCOMBAT ) && MercInLoadedSector( pDest ) )
				{
					if ( !CanItemFitInPosition( pDest, &obj, (INT8)ubDestSlot, FALSE ) )
						sWhy = "That does not fit there.";
					if ( sWhy.empty() && iLast >= 0 )
						iCost = GetInvMovementCost( &obj, (INT16)iLast, (INT16)ubDestSlot );
					iCost = ( iCost * ( 100 + pDest->GetBackgroundValue( BG_INVENTORY ) ) ) / 100;
					if ( sWhy.empty() && iCost > 0 && pDest->bActionPoints < iCost && iLast >= 0 && !pDest->inv[ iLast ].exists() )
						sWhy = WideToUtf8( TacticalStr[ NOT_ENOUGH_APS_STR ] );
				}
			}
			if ( sWhy.empty() && HandleNailsVestFetish( pDest, ubDestSlot, obj.usItem ) )
				sWhy = Name( pDest ) + " will not do that.";
			if ( sWhy.empty() )
				PackPlaced( pDest, ubDestSlot, sWhy );		// CoopInvKeys.cpp
			if ( sWhy.empty() )
			{
				ControlApplying( +1 );
				UINT16 usNew = obj.usItem;
				if ( PlaceObject( pDest, (INT8)ubDestSlot, &obj ) )
				{
					// UIHandleItemPlacement's points and effects, then the panel's own cost (the map screen: its cost only).
					if ( fOther && !fMap )
					{
						if ( pCursor->stats.bLife >= CONSCIOUSNESS )
							DeductPoints( pCursor, 2, 0, UNTRIGGERED_INTERRUPT );
						if ( pDest->stats.bLife >= CONSCIOUSNESS )
							DeductPoints( pDest, 2, 0, UNTRIGGERED_INTERRUPT );
					}
					HandleTacticalEffectsOfEquipmentChange( pDest, ubDestSlot, usOldDest, usNew );
					if ( !fOther || fMap )
						pDest->bActionPoints -= iCost;
					fDone = TRUE;
				}
				else
					sWhy = "That does not fit there.";
				ControlApplying( -1 );
			}
			if ( !fDone )
			{
				// Back as it was: the slot, or the holder (obj untouched: PlaceObject failed or was not called); a sector
				// item was not changed yet.
				if ( ubSource == MOVE_FROM_SLOT || ubSource == MOVE_FROM_KEYRING )
					HostPutBack( pSrc, c, before );
			}
			else if ( fFromSector )
			{
				// the shared slot gives what was taken (the rest of its stack stays; loaded sector: ITEM_REMOVE,
				// ITEM_ADD; another sector: written back).
				INT32 sGrid = -1;
				UINT8 ubLev = 0;
				SectorInvHostSlotItem( sSecX, sSecY, bSecZ, uiWorld, sGrid, ubLev );
				if ( c.ubObj != 0xFF )
					SectorInvHostApplyTakeAt( sSecX, sSecY, bSecZ, uiWorld, c.ubObj );
				else
					SectorInvHostApplyTake( sSecX, sSecY, bSecZ, uiWorld, c.ubCursorCount );
				sSectorGrid = sGrid;
			}
		}
		if ( sWhy == " " )
			sWhy.clear();

		if ( fDone )
		{
			if ( obj.exists() )
			{
				h.fActive = TRUE;
				h.usID = (UINT16)pDest->ubID;
				h.uiUnique = pDest->uiUniqueSoldierIdValue;
				h.ubLastSlot = fToKeyRing || fToSector ? 0xFF : ubDestSlot;
				h.obj = obj;
				h.fSeenInLoaded = FALSE;
			}
			else
				h = HOLDER();
			PanelsDirty( pDest );
			if ( fToSector )
				Log( "host: CMD_ITEM_MOVE soldier %u run: %s -> the sector at %d; holder %s item %u x%u", c.usID, ubSource == MOVE_FROM_SLOT ? "slot" : "holder",
					sSectorGrid, h.fActive ? "holds" : "empty,", h.fActive ? h.obj.usItem : 0, h.fActive ? h.obj.ubNumberOfObjects : 0 );
			else
				Log( "host: CMD_ITEM_MOVE soldier %u run: %s -> soldier %u slot %u now item %u x%u; holder %s item %u x%u; cost %d, ap %d -> %d / %d -> %d%s",
					c.usID, ubSource == MOVE_FROM_SLOT ? "slot" : ubSource == MOVE_FROM_HOLDER ? "holder" : "sector", usDestID, ubDestSlot,
					pDest->inv[ ubDestSlot ].usItem, pDest->inv[ ubDestSlot ].ubNumberOfObjects, h.fActive ? "holds" : "empty,", h.fActive ? h.obj.usItem : 0,
					h.fActive ? h.obj.ubNumberOfObjects : 0, iCost, sSrcAP, pSrc->bActionPoints, sDestAP, pDest->bActionPoints,
					fFromSector ? "; from the shared sector list" : "" );
		}
		SectorInvHostPublish();		// the changed slots to the viewers before the answer
		HostMoveSlotsTo( ubPlayer, ubSrcSlot != 0xFF ? pSrcAny : NULL, ubSrcSlot, ubAnswerDest != 0xFF ? pDest : NULL, ubAnswerDest,
			fDone ? " (CMD_ITEM_MOVE)" : " (refused CMD_ITEM_MOVE)", msg.Seq() );
		if ( ubSource == MOVE_FROM_KEYRING || fToKeyRing )
			GroupsFlush( "a key ring command" );		// the key ring group before the answer
		HostSendHolder( ubPlayer, msg.Seq(), fDone ? "the move" : "refused" );
		return fDone;
	}

	// Host: after a sync's begin to that player (its load ends its cursor): what it holds, again (kept: applied after the load).
	void ItemCmdsHostSyncBegun( UINT8 ubPlayer )
	{
		std::map<UINT8, HOLDER>::iterator it = gHolders.find( ubPlayer );
		if ( it != gHolders.end() && it->second.fActive )
			HostSendHolder( ubPlayer, 0, "after a sync" );
	}

	// Host: a player's held item goes into its merc (AutoPlaceObject), else to the ground at its feet (the loaded
	// sector's ground: the merc is there, or has just left it from that tile). The player leaves; before a
	// real save and when the merc leaves the loaded sector; then the player gets HOLDER empty.
	static const char *HostItemToMercSector( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, INT32 sGridNo, INT8 bLevel );

	static void HostPlaceHolder( UINT8 ubPlayer, const char *pWhy, BOOLEAN fTell )
	{
		std::map<UINT8, HOLDER>::iterator it = gHolders.find( ubPlayer );
		if ( it == gHolders.end() || !it->second.fActive )
			return;
		HOLDER h = it->second;
		it->second = HOLDER();
		SOLDIERTYPE *pSoldier = TeamMerc( h.usID, h.uiUnique );		// in any sector, or on the way to one
		UINT16 usItem = h.obj.usItem;
		if ( pSoldier == NULL )
			Log( "host: player %u's held item %u of soldier %u (%s): the merc is not on the team any more, the item is lost (open item)", ubPlayer, usItem, h.usID, pWhy );
		else if ( pSoldier->stats.bLife > 0 && AutoPlaceObject( pSoldier, &h.obj, FALSE ) )
		{
			DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
			Log( "host: player %u's held item %u (%s): placed into soldier %u's inventory", ubPlayer, usItem, pWhy, h.usID );
		}
		else if ( gfWorldLoaded && !TileIsOutOfBounds( pSoldier->sGridNo ) && pSoldier->sSectorX == gWorldSectorX &&
			pSoldier->sSectorY == gWorldSectorY && pSoldier->bSectorZ == gbWorldSectorZ )		// there, or has just left it from that tile
		{
			ControlApplying( +1 );
			AddItemToPool( pSoldier->sGridNo, &h.obj, 1, pSoldier->pathing.bLevel, 0, -1 );
			ControlApplying( -1 );
			Log( "host: player %u's held item %u (%s): no room in soldier %u, on the ground at %d", ubPlayer, usItem, pWhy, h.usID, pSoldier->sGridNo );
		}
		else
		{
			ControlApplying( +1 );
			const char *pWhere = HostItemToMercSector( pSoldier, &h.obj, -1, 0 );
			ControlApplying( -1 );
			Log( "host: player %u's held item %u (%s): no room in soldier %u, into %s of %d,%d,%d", ubPlayer, usItem, pWhy, h.usID, pWhere,
				pSoldier->sSectorX, pSoldier->sSectorY, pSoldier->bSectorZ );
		}
		if ( fTell )
		{
			HostSendHolder( ubPlayer, 0, pWhy );
			SendNotice( ubPlayer, "Co-op: the item on your cursor was put back (%s).", pWhy );
		}
	}

	// The savegame holds no held item (HostBeforeSave put them back), and a sync's begin would give the old game's item to
	// its player again.
	void ItemCmdsHostGameLoads()
	{
		for ( std::map<UINT8, HOLDER>::iterator it = gHolders.begin(); it != gHolders.end(); ++it )
			if ( it->second.fActive )
				Log( "host: player %u's held item %u was the old game's: forgotten", it->first, it->second.obj.usItem );
		gHolders.clear();
	}

	static void HostHolderPlayerLeft( UINT8 ubPlayer )
	{
		HostPlaceHolder( ubPlayer, "the player left", FALSE );
		gHolders.erase( ubPlayer );
	}

	void ItemCmdsHostPlaceHolders( const char *pWhy )
	{
		std::vector<UINT8> players;
		for ( std::map<UINT8, HOLDER>::iterator it = gHolders.begin(); it != gHolders.end(); ++it )
			if ( it->second.fActive )
				players.push_back( it->first );
		for ( size_t i = 0; i < players.size(); i++ )
			HostPlaceHolder( players[i], pWhy, TRUE );
	}

	// Host, each frame: a held item whose merc was in the loaded sector and has left it.
	static void HostWatchHolders()
	{
		std::vector<UINT8> leaving;
		for ( std::map<UINT8, HOLDER>::iterator it = gHolders.begin(); it != gHolders.end(); ++it )
		{
			HOLDER &h = it->second;
			if ( !h.fActive )
				continue;
			SOLDIERTYPE *pSoldier = TeamMerc( h.usID, h.uiUnique );
			BOOLEAN fIn = MercInLoadedSector( pSoldier ) && !pSoldier->flags.fBetweenSectors;
			if ( fIn )
				h.fSeenInLoaded = TRUE;
			else if ( h.fSeenInLoaded )
				leaving.push_back( it->first );
		}
		for ( size_t i = 0; i < leaving.size(); i++ )
			HostPlaceHolder( leaving[i], "the merc left the sector", TRUE );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the inventory actions that roll or change the soldier (CMD_ITEM_OP): Ctrl+click (CleanUpStack, or attach
	// each object), the merge question's "yes", the description box's attach and detach, unload (Shift+right click, the
	// box's ammo button) and reload (the ammo button with ammo on the cursor), an item used on the merc's body
	// (ApplyConsumable: camouflage, canteen, food, drugs) and the reload key (AutoReload).
	//
	// Client (UIInvOp, at each UI site after the site's own checks, before its engine call): nothing changes here. An
	// action with the cursor's item sends where that item came from (a slot, as CMD_ITEM_MOVE, or the holder); the cursor
	// ends at once and the source slot is in flight. The host answers with SLOT for the slots it names and HOLDER (what
	// the action left on the cursor, or what a detach or unload put there); the soldier's other changes come as state
	// groups (vitals, care) and SLOT from the scan.
	//
	// Host (HostCmdItemOp): the player's merc (the cursor's merc, else the merc acted on), the same mode and turn, the
	// slots unchanged, then the UI site's checks and its engine calls, on our own object as the cursor. A refusal before
	// the engine call puts everything back. What the action leaves on the cursor goes to the player's holder (also when
	// the engine call failed: single player keeps it on the cursor).

	enum { OP_FROM_SLOT = 0, OP_FROM_HOLDER = 1, OP_FROM_NONE = 2, OP_FROM_KEYRING = 3, OP_FROM_SECTOR = 4 };	// 4: the shared sector list

	static const char *OpName( UINT8 ubOp )
	{
		static const char *aNames[] = { "sort", "ctrl", "merge", "attach", "detach", "unload", "reload", "apply", "autoreload", "stackplace", "reloadall",
			"accountmoney", "moneyadd", "itemdesc", "autoplace", "cleanstack", "pocketfill", "pocketammo" };
		return ubOp <= INV_OP_LAST ? aNames[ ubOp ] : "?";
	}

	static const char *OpWhat( UINT8 ubOp )
	{
		static const char *aWhat[] = { "Sorting a stack", "Stacking or attaching with Ctrl+click", "Merging items", "Attaching an item",
			"Removing an attachment", "Unloading a gun", "Reloading a gun", "Using an item on a merc", "Reloading", "Placing an item into a stack's list",
			"Reloading all mercs", "Taking money from the account", "Adding money to the money you hold", "A transformation menu option",
			"Putting a sector item into the merc", "Spreading a stack's points", "Filling a pocket from the sector inventory",
			"Filling a pocket with magazines from a sector crate" };
		return ubOp <= INV_OP_LAST ? aWhat[ ubOp ] : "?";
	}

	// The action takes the cursor's item.
	static BOOLEAN OpUsesCursor( UINT8 ubOp )
	{
		return ubOp == INV_OP_CTRL || ubOp == INV_OP_MERGE || ubOp == INV_OP_ATTACH || ubOp == INV_OP_RELOAD || ubOp == INV_OP_APPLY ||
			ubOp == INV_OP_STACKPLACE || ubOp == INV_OP_MONEYADD || ubOp == INV_OP_AUTOPLACE || ubOp == INV_OP_CLEANSTACK;
	}

	// The action works on no slot (the account's money).
	static BOOLEAN OpWithoutSlot( UINT8 ubOp, UINT8 ubFlag )
	{
		(void)ubFlag;
		return ubOp == INV_OP_APPLY || ubOp == INV_OP_AUTORELOAD || ubOp == INV_OP_RELOADALL || ubOp == INV_OP_ACCOUNTMONEY || ubOp == INV_OP_AUTOPLACE;
	}

	// The action puts an item onto an empty cursor.
	static BOOLEAN OpMakesCursor( UINT8 ubOp )
	{
		return ubOp == INV_OP_DETACH || ubOp == INV_OP_UNLOAD || ubOp == INV_OP_ACCOUNTMONEY;
	}

	// a sector entry an action works on (pEntry: my stash's view entry) or the cursor comes from.
	struct SEC_END
	{
		BOOLEAN		fActive = FALSE;
		INT16		sX = 0, sY = 0;
		INT8		bZ = -1;
		UINT32		uiSlot = 0xFFFFFFFF;	// the shared slot
		UINT8		ubObj = 0xFF;			// a source: the stack object taken (0xFF: from the top)
		UINT8		ubCount = 0;			// a source from the top: how many (0: all)
		OBJECTTYPE	before;					// the shared entry as I have it
	};

	static BOOLEAN IsViewEntry( OBJECTTYPE *pObj )
	{
		if ( pObj == NULL || !fShowMapInventoryPool || !SectorInvViewing() )
			return FALSE;
		for ( UINT32 i = 0; i < pInventoryPoolList.size(); i++ )
			if ( &pInventoryPoolList[ i ].object == pObj )
				return TRUE;
		return FALSE;
	}

	// pEntry is my stash's entry (the box's or the stack list's object): its shared slot. NULL: found; else refused.
	static const char *SectorEndOf( OBJECTTYPE *pEntry, SEC_END &e )
	{
		e = SEC_END();
		if ( pEntry == NULL || !fShowMapInventoryPool || !SectorInvViewing() )
			return "Using the description box of an item that is not in a slot";
		for ( UINT32 i = 0; i < pInventoryPoolList.size(); i++ )
		{
			if ( &pInventoryPoolList[ i ].object != pEntry )
				continue;
			WORLDITEM w;
			e.uiSlot = SectorInvViewToShared( (INT32)i );
			if ( !SectorInvViewedSector( e.sX, e.sY, e.bZ ) || e.uiSlot == 0xFFFFFFFF || !SectorInvSharedEntry( e.uiSlot, w ) || !w.fExists ||
				!w.object.exists() )
				return "Using a sector item before the host's list arrived";
			e.before = w.object;
			e.fActive = TRUE;
			return NULL;
		}
		return "Using the description box of an item that is not in a slot";
	}

	static BOOLEAN HostOwnSectorOp( UINT8 ubOp, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubSub, INT32 iPos, UINT16 usAttach, UINT8 ubFlag,
		const SEC_END &tgt, const SEC_END *pQuickSrc );

	// The command: ubSlot of pSoldier, or the sector entry pEntry (my stash's view entry; ubSlot 0xFF). The cursor's
	// item: a slot's drag, the holder, a sector item taken here (gPool), or pQuickSrc (the box's quick attach list: an
	// object of a sector entry, nothing on the cursor).
	static BOOLEAN ClientInvOp( UINT8 ubOp, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubSub, INT32 iPos, UINT16 usAttach, UINT8 ubFlag,
		OBJECTTYPE *pEntry, const SEC_END *pQuickSrc = NULL )
	{
		if ( !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || ubOp > INV_OP_LAST )
			return FALSE;
		const char *pWhat = OpWhat( ubOp );
		SEC_END tgt;
		if ( pEntry != NULL )
		{
			const char *pRefused = SectorEndOf( pEntry, tgt );
			if ( pRefused != NULL )
				return IsClient() ? ControlClientRefuses( pSoldier, pRefused ) : PoolRefuses( pRefused );
		}
		if ( IsHost() )		// my own action on a sector entry (else the engine's own code)
			return ( tgt.fActive || pQuickSrc != NULL ) && SectorInvViewing() ? HostOwnSectorOp( ubOp, pSoldier, ubSlot, ubSub, iPos, usAttach, ubFlag, tgt,
				pQuickSrc ) : FALSE;
		if ( !IsClient() )
			return FALSE;
		gPlace.fValid = FALSE;		// the map screen too (its checks on the host: the screen in the command)
		if ( ShopClientOpen() )		// what stays in the slots is local; what rolls or makes items is not
		{
			BOOLEAN fStack = ubOp == INV_OP_CTRL && ubSlot < pSoldier->inv.size() && gpItemPointer != NULL &&
				( !pSoldier->inv[ ubSlot ].exists() || gpItemPointer->usItem == pSoldier->inv[ ubSlot ].usItem );
			return ubOp == INV_OP_SORT || fStack ? FALSE : ShopRefuses( pWhat );
		}
		BOOLEAN fCursor = OpUsesCursor( ubOp );
		BOOLEAN fBox = ubOp == INV_OP_ATTACH || ubOp == INV_OP_DETACH || ubOp == INV_OP_RELOAD || ( ubOp == INV_OP_UNLOAD && ubFlag == 1 ) ||
			ubOp == INV_OP_ITEMDESC;		// the box opens again on the host's result
		if ( ubSlot == 0xFF && !tgt.fActive && !OpWithoutSlot( ubOp, ubFlag ) )
			return ControlClientRefuses( pSoldier, "Using the description box of an item that is not in a slot" );
		if ( ubSlot != 0xFF && ubSlot >= pSoldier->inv.size() )
			return ControlClientRefuses( pSoldier, pWhat );
		if ( fBox && BoxWaits( pSoldier ) )
			return TRUE;		// the box waits for the host's answer to its last click

		UINT8		ubSource = OP_FROM_NONE;
		SOLDIERTYPE	*pActor = pSoldier;
		SEC_END		src;
		OBJECTTYPE	cursor;
		if ( pQuickSrc != NULL )
		{
			// The quick attach list: the object the engine would take (RemoveObjectAtIndex, or the whole entry).
			src = *pQuickSrc;
			OBJECTTYPE copy = src.before;
			if ( src.ubObj != 0xFF )
				copy.RemoveObjectAtIndex( src.ubObj, &cursor );
			else
				copy.MoveThisObjectTo( cursor, src.ubCount == 0 || src.ubCount >= copy.ubNumberOfObjects ? ALL_OBJECTS : src.ubCount );
			pActor = SectorInvSelectedMerc();
			if ( pActor == NULL || !cursor.exists() )
				return ControlClientRefuses( pSoldier, pActor == NULL ? "Moving a sector item with no merc selected" : pWhat );
			ubSource = OP_FROM_SECTOR;
		}
		else if ( fCursor )
		{
			if ( gpItemPointer == NULL )
				return ControlClientRefuses( pSoldier, pWhat );
			cursor = *gpItemPointer;
			if ( gpItemPointerSoldier == NULL )
			{
				// a sector item I took (nothing sent yet): the host takes it from its shared slot.
				if ( !PoolDragValid() )
					return ControlClientRefuses( pSoldier, "Using an item that did not come straight from a slot" );
				pActor = SectorInvSelectedMerc();
				if ( pActor == NULL )
					return ControlClientRefuses( pSoldier, "Moving a sector item with no merc selected" );
				src.fActive = TRUE;
				src.sX = gPool.sSectorX;
				src.sY = gPool.sSectorY;
				src.bZ = gPool.bSectorZ;
				src.uiSlot = gPool.uiHost;
				src.ubObj = gPool.ubObj;
				src.before = gPool.before;
				ubSource = OP_FROM_SECTOR;
			}
			else
			{
				pActor = gpItemPointerSoldier;
				if ( DragValid() )
					ubSource = gDrag.ubFrom == DRAG_KEYRING ? OP_FROM_KEYRING : OP_FROM_SLOT;
				else if ( HolderValid() )
					ubSource = OP_FROM_HOLDER;
				else
					return ControlClientRefuses( pSoldier, "Using an item that did not come straight from a slot" );
			}
		}
		BOOLEAN fFree = OthersItemsFree( pSoldier ) && OthersItemsFree( pActor );		// another player's merc's items: free on the map screen
		if ( !fFree && fCursor && ControlOwnerOf( pActor ) != LocalPlayerID() )
			return ControlClientRefuses( pSoldier, "Using another player's item" );
		if ( !fFree && !fCursor && ControlOwnerOf( pSoldier ) != LocalPlayerID() )
			return ControlClientRefuses( pSoldier, "Changing another player's merc's items" );
		if ( !fFree && pActor != pSoldier && ControlOwnerOf( pSoldier ) != LocalPlayerID() && tgt.fActive )
			return ControlClientRefuses( pSoldier, "Changing another player's merc's items" );
		if ( src.fActive && tgt.fActive && ( src.sX != tgt.sX || src.sY != tgt.sY || src.bZ != tgt.bZ ) )
			return ControlClientRefuses( pSoldier, "Using an item of another sector" );
		if ( SyncHoldsCommand( "CMD_ITEM_OP" ) )
			return TRUE;		// as the panel's placement: nothing happens, the item stays on the cursor

		OBJECTTYPE	dest;
		if ( ubSlot != 0xFF )
			dest = pSoldier->inv[ ubSlot ];
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CMD_ITEM_OP, uiSeq );
		msg.U16( (UINT16)pActor->ubID );
		msg.U32( pActor->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U8( ubOp );
		BOOLEAN fDrag = ubSource == OP_FROM_SLOT || ubSource == OP_FROM_KEYRING;
		msg.U8( ubSource );
		msg.U8( fDrag ? gDrag.ubSlot : 0xFF );
		msg.U16( ubSource == OP_FROM_SLOT ? gDrag.before.usItem : ubSource == OP_FROM_KEYRING ? (UINT16)gDrag.ubKeyID :
			ubSource == OP_FROM_SECTOR ? src.before.usItem : 0 );
		msg.U8( ubSource == OP_FROM_SLOT ? gDrag.before.ubNumberOfObjects : ubSource == OP_FROM_KEYRING ? gDrag.ubKeyNumber :
			ubSource == OP_FROM_SECTOR ? src.before.ubNumberOfObjects : 0 );
		msg.U32( ubSource == OP_FROM_SLOT ? gDrag.uiBeforeHash : ubSource == OP_FROM_SECTOR ? GroupsObjectHash( src.before ) : 0 );
		msg.U8( fCursor ? cursor.ubNumberOfObjects : 0 );
		msg.U32( fCursor ? GroupsObjectHash( cursor ) : 0 );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ubSlot );
		msg.U16( dest.usItem );
		msg.U8( dest.ubNumberOfObjects );
		msg.U32( ubSlot != 0xFF ? GroupsObjectHash( dest ) : 0 );
		msg.U8( ubSub );
		msg.U32( (UINT32)iPos );
		msg.U16( usAttach );
		msg.U8( ubFlag );
		msg.U8( OnMapScreen() ? 1 : 0 );
		msg.U8( ubSource == OP_FROM_SLOT ? gDrag.ubObj : 0xFF );
		msg.U32( ubSource == OP_FROM_SLOT ? gDrag.uiSplit : 0 );
		const SEC_END &sec = tgt.fActive ? tgt : src;
		msg.U8( tgt.fActive ? 1 : 0 );
		msg.U16( (UINT16)sec.sX );
		msg.U16( (UINT16)sec.sY );
		msg.U8( (UINT8)sec.bZ );
		msg.U32( tgt.uiSlot );
		msg.U16( tgt.fActive ? tgt.before.usItem : 0 );
		msg.U8( tgt.fActive ? tgt.before.ubNumberOfObjects : 0 );
		msg.U32( tgt.fActive ? GroupsObjectHash( tgt.before ) : 0 );
		msg.U32( src.uiSlot );
		msg.U8( src.ubObj );
		SendToHost( msg );

		// The slots this command touches (the test reads them): the source slot is in flight (emptied here by the drag).
		char zTouch[48] = "";
		if ( ubSource == OP_FROM_SLOT )
		{
			InFlightAdd( gDrag.usID, gDrag.uiUnique, gDrag.ubSlot, gDrag.before, uiSeq, COOP_MSG_CMD_ITEM_OP );
			_snprintf( zTouch, sizeof(zTouch) - 1, "%u:%u", gDrag.usID, gDrag.ubSlot );
			zTouch[ sizeof(zTouch) - 1 ] = '\0';
		}
		else if ( ubSource == OP_FROM_KEYRING )
			InFlightAddKey( gDrag.usID, gDrag.uiUnique, gDrag.ubSlot, gDrag.ubKeyID, gDrag.ubKeyNumber, uiSeq, COOP_MSG_CMD_ITEM_OP );
		UINT16 usCursorItem = fCursor ? cursor.usItem : 0;
		UINT8 ubCursorCount = fCursor ? cursor.ubNumberOfObjects : 0;
		if ( fCursor && pQuickSrc == NULL )
		{
			gDrag.fActive = FALSE;
			gHolder.fActive = FALSE;
			gPool.fActive = FALSE;		// a sector item's take: the host's list keeps it until it ran
			gfDontChargeAPsToPickup = FALSE;
			CursorEnd();
		}
		if ( fCursor || OpMakesCursor( ubOp ) )
			guiLastMoveSeq = uiSeq;		// its HOLDER answer decides the cursor
		if ( fBox && InItemDescriptionBox() && ( ubSlot != 0xFF || tgt.fActive ) )
		{
			// the box stays open and waits for the host's answer (BoxAnswered, BoxRefresh).
			// also on a sector entry (answered by the command's result, after its SECTOR_LIST).
			gBoxWait.fActive = TRUE;
			gBoxWait.fRefresh = FALSE;
			gBoxWait.usID = (UINT16)pSoldier->ubID;
			gBoxWait.ubSlot = ubSlot;
			gBoxWait.uiSeq = uiSeq;
			gBoxWait.fSector = tgt.fActive;
			gBoxWait.uiPool = tgt.uiSlot;
			gBoxWait.ubSub = gubItemDescStatusIndex;
		}
		if ( tgt.fActive || src.fActive )
			SectorInvViewDirty();
		PanelsDirty( pSoldier );
		Log( "client: CMD_ITEM_OP seq %u: %s by soldier %u, cursor %s item %u x%u, on soldier %u slot %d (item %u x%u), sub %u, pos %d, attachment %u, flag %u; touches [%s]%s",
			uiSeq, OpName( ubOp ), (UINT16)pActor->ubID, ubSource == OP_FROM_SLOT ? "from slot" : ubSource == OP_FROM_HOLDER ? "from holder" :
			ubSource == OP_FROM_SECTOR ? "from a sector entry" : "none", usCursorItem, ubCursorCount, (UINT16)pSoldier->ubID, ubSlot == 0xFF ? -1 : (INT32)ubSlot,
			dest.usItem, dest.ubNumberOfObjects, ubSub, iPos, usAttach, ubFlag, zTouch,
			tgt.fActive || src.fActive ? ( "; sector " + std::to_string( sec.sX ) + "," + std::to_string( sec.sY ) + "," + std::to_string( sec.bZ ) +
			( tgt.fActive ? " on shared slot " + std::to_string( tgt.uiSlot ) : std::string() ) +
			( src.fActive ? " cursor from shared slot " + std::to_string( src.uiSlot ) + ( src.ubObj != 0xFF ? " object " + std::to_string( src.ubObj ) : std::string() ) :
			std::string() ) ).c_str() : "" );
		return TRUE;
	}

	BOOLEAN UIInvOp( UINT8 ubOp, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubSub, INT32 iPos, UINT16 usAttach, UINT8 ubFlag )
	{
		// no slot on a box action: the box's item may be a sector entry.
		BOOLEAN fBoxOp = ubOp == INV_OP_ATTACH || ubOp == INV_OP_DETACH || ubOp == INV_OP_RELOAD || ( ubOp == INV_OP_UNLOAD && ubFlag == 1 ) ||
			ubOp == INV_OP_ITEMDESC;
		OBJECTTYPE *pEntry = ubSlot == 0xFF && fBoxOp && InItemDescriptionBox() ? gpItemDescObject : NULL;
		if ( pEntry != NULL && !IsViewEntry( pEntry ) )
			pEntry = NULL;		// not a sector entry (a client refuses below: no slot)
		if ( pEntry == NULL && !IsClient() )
			return FALSE;
		return ClientInvOp( ubOp, pSoldier, ubSlot, ubSub, iPos, usAttach, ubFlag, pEntry );
	}

	// the hooks of the stash's own actions (Map Screen Interface Map Inventory.cpp, Interface
	// Items.cpp). TRUE: done in co-op (a client's command sent or refused, the host's own run on the shared list).
	static BOOLEAN SectorHooksOn()
	{
		return ControlHooksOn() && !ControlIsApplying() && ( IsClient() || ( IsHost() && SectorInvViewing() ) );
	}

	// Shift+right click on a loaded gun in the stash (MapInvenPoolSlots: EmptyWeaponMagazine onto the cursor,
	// the selected merc's).
	BOOLEAN UIPoolUnload( OBJECTTYPE *pEntry, SOLDIERTYPE *pSelected )
	{
		if ( !SectorHooksOn() || pEntry == NULL || pSelected == NULL )
			return FALSE;
		return ClientInvOp( INV_OP_UNLOAD, pSelected, 0xFF, 0, -1, 0, 0, pEntry );
	}

	// the left click's take with Ctrl (BeginInventoryPoolPtr: x1, Shift all, into the selected merc). The host's
	// own runs in the engine (HostPoolTaken mirrors its take); a client's is a command (nothing changes here first).
	BOOLEAN UIPoolCtrlToMerc( INT32 iIndex )
	{
		if ( !IsClient() || !SectorHooksOn() || iIndex < 0 || iIndex >= (INT32)pInventoryPoolList.size() || !_KeyDown( CTRL ) )
			return FALSE;
		SOLDIERTYPE *pMerc = SectorInvSelectedMerc();
		if ( pMerc == NULL )
			return PoolRefuses( "Moving a sector item with no merc selected" );
		SEC_END src;
		const char *pRefused = SectorEndOf( &pInventoryPoolList[ iIndex ].object, src );
		if ( pRefused != NULL )
			return PoolRefuses( pRefused );
		src.ubCount = _KeyDown( SHIFT ) ? 0 : 1;
		return ClientInvOp( INV_OP_AUTOPLACE, pMerc, 0xFF, 0, -1, 0, _KeyDown( SHIFT ) ? 1 : 0, NULL, &src );
	}

	// Ctrl+click with the cursor's item on a stash entry (CleanUpStack( entry, cursor )).
	BOOLEAN UIPoolCleanStack( INT32 iIndex )
	{
		if ( !SectorHooksOn() || iIndex < 0 || iIndex >= (INT32)pInventoryPoolList.size() || gpItemPointer == NULL )
			return FALSE;
		SOLDIERTYPE *pMerc = SectorInvSelectedMerc();
		if ( pMerc == NULL )
			return PoolRefuses( "Moving a sector item with no merc selected" );
		if ( !pInventoryPoolList[ iIndex ].object.exists() )
			return FALSE;		// the engine's CleanUpStack on an empty entry changes nothing
		return ClientInvOp( INV_OP_CLEANSTACK, pMerc, 0xFF, 0, -1, 0, 0, &pInventoryPoolList[ iIndex ].object );
	}

	// The pocket popup : an empty pocket's click with the stash shown lists
	// stash items for it. A stash entry into the pocket (the entry is the command's sector target).
	BOOLEAN UIPocketFill( OBJECTTYPE *pEntry, UINT16 usPocket, SOLDIERTYPE *pSoldier )
	{
		if ( !SectorHooksOn() || pEntry == NULL || pSoldier == NULL )
			return FALSE;
		if ( !IsViewEntry( pEntry ) )
			return IsClient() ? ControlClientRefuses( pSoldier, "Filling a pocket from an item that is not in the sector inventory" ) : FALSE;
		return ClientInvOp( INV_OP_POCKETFILL, pSoldier, 0xFF, 0, (INT32)usPocket, 0, 0, pEntry );
	}

	// Magazines from a stash crate: the crate popupCallbackAmmo takes (the first one of that ammo type and calibre).
	BOOLEAN UIPocketAmmo( UINT16 usItem, UINT16 usPocket, SOLDIERTYPE *pSoldier )
	{
		if ( !SectorHooksOn() || pSoldier == NULL || usItem == 0 || usItem >= gMAXITEMS_READ )
			return FALSE;
		for ( UINT32 i = 0; i < pInventoryPoolList.size(); i++ )
		{
			OBJECTTYPE &o = pInventoryPoolList[ i ].object;
			if ( Magazine[ Item[ o.usItem ].ubClassIndex ].ubMagType >= AMMO_BOX &&
				Magazine[ Item[ o.usItem ].ubClassIndex ].ubAmmoType == Magazine[ Item[ usItem ].ubClassIndex ].ubAmmoType &&
				Magazine[ Item[ o.usItem ].ubClassIndex ].ubCalibre == Magazine[ Item[ usItem ].ubClassIndex ].ubCalibre )
				return ClientInvOp( INV_OP_POCKETAMMO, pSoldier, 0xFF, 0, (INT32)usPocket, usItem, 0, &o );
		}
		return FALSE;		// no crate: the engine does nothing either
	}

	// the box's quick attach list (popupCallbackItem, the map screen with the stash shown): pStack's object ubObj
	// (0xFF: the whole entry) into attachment position iPos of the box's object ubStatus.
	BOOLEAN UIQuickAttach( OBJECTTYPE *pStack, UINT8 ubObj, UINT8 ubStatus, INT32 iPos )
	{
		if ( !SectorHooksOn() || pStack == NULL || gpItemDescSoldier == NULL || !InItemDescriptionBox() )
			return FALSE;
		SEC_END src;
		const char *pRefused = SectorEndOf( pStack, src );
		if ( pRefused != NULL )
			return PoolRefuses( pRefused );
		src.ubObj = ubObj;
		UINT8 ubSlot = ItemDescObjectSlot();
		OBJECTTYPE *pEntry = ubSlot == 0xFF && IsViewEntry( gpItemDescObject ) ? gpItemDescObject : NULL;
		if ( ubSlot == 0xFF && pEntry == NULL )
			return PoolRefuses( "Using the description box of an item that is not in a slot" );
		return ClientInvOp( INV_OP_ATTACH, gpItemDescSoldier, ubSlot, ubStatus, iPos, 0, 2, pEntry, &src );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the transformation menu on a client. The menu opens on the client's own copy of the item (equal to
	// the host's: slots are mirrored); its own boxes (the stack's yes, timer, frequency, disarm) run here; the chosen
	// option goes to the host as CMD_ITEM_OP INV_OP_ITEMDESC: a merc's slot (or an attachment of it), or a sector entry
	// (or an attachment of it) as its sector target. The host runs the menu's own function on its
	// item (ItemDescHeadlessRun).

	struct TF_WHERE
	{
		BOOLEAN	fPool = FALSE;		// a sector item: iView, my stash's entry
		INT32	iView = -1;
		UINT8	ubSlot = 0xFF;		// else the merc's slot
		UINT8	ubSub = 0;			// the stack object (an attachment: its parent's)
		UINT8	ubAtt = 0;			// an attachment: its index + 1
	};

	// Where the description box's item is. NULL: found; else what is refused.
	static const char *TransformWhere( TF_WHERE &w )
	{
		w = TF_WHERE();
		SOLDIERTYPE *pSoldier = gpItemDescSoldier;
		if ( gfItemDescObjectIsAttachment )
		{
			OBJECTTYPE *pParent = gpItemDescPrevObject;
			if ( pParent == NULL )
				return "Transforming an attachment whose item the box lost";
			// an attachment of a sector entry (its parent is the entry)
			if ( fShowMapInventoryPool )
				for ( UINT32 i = 0; i < pInventoryPoolList.size(); i++ )
					if ( &pInventoryPoolList[ i ].object == pParent )
					{
						w.fPool = TRUE;
						w.iView = (INT32)i;
					}
			for ( UINT32 i = 0; !w.fPool && i < pSoldier->inv.size() && i < 0xFF; i++ )
				if ( &pSoldier->inv[ i ] == pParent )
					w.ubSlot = (UINT8)i;
			if ( w.ubSlot == 0xFF && !w.fPool )
				return "Transforming an attachment of an item that is not in a slot";
			for ( UINT8 k = 0; k < pParent->ubNumberOfObjects; k++ )
				for ( UINT32 idx = 0; idx < (*pParent)[ k ]->attachments.size() && idx < 0xFF; idx++ )
					if ( (*pParent)[ k ]->GetAttachmentAtIndex( (UINT8)idx ) == gpItemDescObject )
					{
						w.ubSub = k;
						w.ubAtt = (UINT8)( idx + 1 );
						return NULL;
					}
			return "Transforming an attachment the box lost";
		}
		w.ubSlot = ItemDescObjectSlot();
		if ( w.ubSlot != 0xFF )
		{
			w.ubSub = gubItemDescStatusIndex;
			return NULL;
		}
		if ( fShowMapInventoryPool )
			for ( UINT32 i = 0; i < pInventoryPoolList.size(); i++ )
				if ( &pInventoryPoolList[ i ].object == gpItemDescObject )
				{
					w.fPool = TRUE;
					w.iView = (INT32)i;
					w.ubSub = gubItemDescStatusIndex;
					return NULL;
				}
		return "The transformation menu of an item that is not in a slot";
	}

	BOOLEAN UITransformMenuRefused()
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() )
			return FALSE;
		SOLDIERTYPE *pSoldier = gpItemDescSoldier;
		if ( pSoldier == NULL || gpItemDescObject == NULL )
			return ControlClientRefuses( NULL, "The transformation menu without a merc" );
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() && !OthersItemsFree( pSoldier ) )		// free on the map screen
			return ControlClientRefuses( pSoldier, "Changing another player's merc's items" );
		TF_WHERE w;
		const char *pRefused = TransformWhere( w );
		if ( pRefused != NULL )
			return ControlClientRefuses( pSoldier, pRefused );
		return FALSE;
	}

	BOOLEAN UITransformOp( UINT8 ubKind, INT32 iArg )
	{
		if ( !ControlHooksOn() || ControlIsApplying() || ubKind >= TF_KINDS || ( !IsClient() && !( IsHost() && SectorInvViewing() ) ) )
			return FALSE;
		SOLDIERTYPE *pSoldier = gpItemDescSoldier;
		if ( pSoldier == NULL || gpItemDescObject == NULL )
			return IsClient() ? ControlClientRefuses( NULL, "A transformation without a merc" ) : FALSE;
		TF_WHERE w;
		const char *pRefused = TransformWhere( w );
		if ( IsHost() && ( pRefused != NULL || !w.fPool ) )
			return FALSE;		// the host's own sector entries only (its slots: the engine's code)
		if ( pRefused != NULL )
			return ControlClientRefuses( pSoldier, pRefused );
		INT32 iPos = (INT32)( ( (UINT32)iArg & 0xFFFF ) | ( (UINT32)w.ubAtt << 16 ) | ( ( guiCurrentScreen & 0xFF ) << 24 ) );
		// a sector entry (or an attachment of it) is the command's sector target
		return ClientInvOp( INV_OP_ITEMDESC, pSoldier, w.fPool ? 0xFF : w.ubSlot, w.ubSub, iPos, w.ubAtt != 0 ? gpItemDescObject->usItem : 0, ubKind,
			w.fPool ? &pInventoryPoolList[ w.iView ].object : NULL );
	}

	// the merge question's "no" places without the panel's move cost, as single player
	// (MergeMessageBoxCallBack calls UIHandleItemPlacement; SMInvClickCallback's cost is not deducted then).
	void UIInvMergeDeclined( SOLDIERTYPE *pDest, UINT8 ubSlot )
	{
		gPlace.fNoCost = TRUE;
		UIInvPlaced( pDest, ubSlot );
	}

	// a key placed on the key ring (KeyRingSlotInvClickCallback with a key on the cursor, after its point checks):
	// a CMD_ITEM_MOVE to that ring position. Shown here at once; the source and the position are in
	// flight until the host's key ring group and HOLDER (a rest, a swapped key) answer.
	BOOLEAN UIKeyRingPlace( SOLDIERTYPE *pRingOwner, UINT8 ubPos )
	{
		gPlace.fValid = FALSE;
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() || pRingOwner == NULL || gpItemPointer == NULL )
			return FALSE;
		BOOLEAN fHeld = FALSE;
		if ( !PlaceSource( pRingOwner, &fHeld ) )
			return TRUE;
		if ( gPlace.ubSource == MOVE_FROM_SECTOR )
		{
			gPlace.fValid = FALSE;
			return ControlClientRefuses( pRingOwner, "Putting a sector item on the key ring (put it into a slot first)" );
		}
		gPlace.ubDestKind = MOVE_TO_KEYRING;
		gPlace.usDestID = (UINT16)pRingOwner->ubID;
		gPlace.uiDestUnique = pRingOwner->uiUniqueSoldierIdValue;
		gPlace.ubDestSlot = ubPos;
		gPlace.destBefore = OBJECTTYPE();
		gPlace.uiDestBeforeHash = pRingOwner->pKeyRing != NULL ? (UINT32)pRingOwner->pKeyRing[ ubPos ].ubKeyID | ( (UINT32)pRingOwner->pKeyRing[ ubPos ].ubNumber << 8 ) : 0;
		if ( pRingOwner->pKeyRing == NULL )
		{
			SendPlace();
			gHolder.fActive = FALSE;		// the cursor ends here; the host's HOLDER brings back what stays
			gDrag.fActive = FALSE;
			gfDontChargeAPsToPickup = FALSE;
			CursorEnd();
			PanelsDirty( pRingOwner );
			return TRUE;
		}
		// shown at once as slot moves are: the engine's branch after this hook
		// (KeyRingSlotInvClickCallback: AddKeysToSlot for an empty position or the same key, else SwapKeysToSlot) on my
		// cursor, without its point deduction (the host's vitals bring it). The position counts as before (in flight)
		// until the host's key ring group and its HOLDER confirm or undo it; the found day comes with the group.
		UINT8 ubBeforeID = pRingOwner->pKeyRing[ ubPos ].ubKeyID, ubBeforeNumber = pRingOwner->pKeyRing[ ubPos ].ubNumber;
		UINT8 ubCursorKey = (*gpItemPointer)[0]->data.key.ubKeyID, ubTaken = 0;
		BOOLEAN fSwap = !( ubBeforeID == INVALID_KEY_NUMBER || ubBeforeID == ubCursorKey );
		if ( !fSwap )
		{
			ubTaken = AddKeysToSlot( pRingOwner, (INT8)ubPos, gpItemPointer );
			gpItemPointer->ubNumberOfObjects -= ubTaken;
		}
		else
			SwapKeysToSlot( pRingOwner, (INT8)ubPos, gpItemPointer );
		SendPlace();
		InFlightAddKey( gPlace.usDestID, gPlace.uiDestUnique, ubPos, ubBeforeID, ubBeforeNumber, guiLastMoveSeq, COOP_MSG_CMD_ITEM_MOVE );
		Log( "client: key ring position %u of soldier %u shown at once: %s (was key %u x%u, now key %u x%u)", ubPos, gPlace.usDestID,
			fSwap ? "swapped" : "added", ubBeforeID, ubBeforeNumber, pRingOwner->pKeyRing[ ubPos ].ubKeyID, pRingOwner->pKeyRing[ ubPos ].ubNumber );
		gDrag.fActive = FALSE;
		gfDontChargeAPsToPickup = FALSE;
		if ( !gpItemPointer->exists() )
		{
			gHolder.fActive = FALSE;
			CursorEnd();
		}
		PanelsDirty( pRingOwner );
		fInterfacePanelDirty = DIRTYLEVEL2;
		return TRUE;
	}

	// SMInvClickCallback's checks before its Ctrl and merge branches (fOKToGo, Nails), for the cursor item obj of
	// pCursor placed on pDest's slot. iLast: the panel's last slot (iLastHandPos).
	static BOOLEAN HostPanelChecks( SOLDIERTYPE *pCursor, SOLDIERTYPE *pDest, UINT8 ubSlot, OBJECTTYPE &obj, INT32 iLast, std::string &sWhy )
	{
		if ( pDest == pCursor )
		{
			if ( !CanItemFitInPosition( pDest, &obj, (INT8)ubSlot, FALSE ) )
			{
				sWhy = "That does not fit there.";
				return FALSE;
			}
			INT32 iCost = 0;
			if ( UsingInventoryCostsAPSystem() && iLast >= 0 )
				iCost = GetInvMovementCost( &obj, (INT16)iLast, (INT16)ubSlot );
			iCost = ( iCost * ( 100 + pDest->GetBackgroundValue( BG_INVENTORY ) ) ) / 100;
			if ( iCost != 0 && pDest->bActionPoints < iCost && iLast >= 0 && !pDest->inv[ iLast ].exists() )
			{
				sWhy = WideToUtf8( TacticalStr[ NOT_ENOUGH_APS_STR ] );
				return FALSE;
			}
		}
		else
		{
			if ( pCursor->stats.bLife >= CONSCIOUSNESS && !EnoughPoints( pCursor, 3, 0, TRUE ) )
				return FALSE;		// the engine's line says why (captured)
			if ( pDest->stats.bLife >= CONSCIOUSNESS && !EnoughPoints( pDest, 3, 0, TRUE ) )
				return FALSE;
		}
		if ( HandleNailsVestFetish( pDest, ubSlot, obj.usItem ) )
		{
			sWhy = Name( pDest ) + " will not do that.";
			return FALSE;
		}
		return TRUE;
	}

	struct OP_ARGS
	{
		UINT8		ubOp;
		SOLDIERTYPE	*pCursor;		// the cursor's merc (gpItemPointerSoldier), NULL: no cursor item
		SOLDIERTYPE	*pDest;			// the merc acted on (gpSMCurrentMerc, gpItemDescSoldier)
		UINT8		ubSlot;			// its slot (0xFF: none)
		UINT8		ubSub;
		INT32		iPos;
		UINT16		usAttach;
		UINT8		ubFlag;
		INT32		iLast;			// the panel's last slot
		BOOLEAN		fMap;			// from the map screen (its own checks)
		OBJECTTYPE	*pTarget;		// a sector entry acted on (in SectorInvHostRun's copy), else NULL
	};

	// MAPInvClickCallback's checks before its Ctrl branch: the fit and the move cost only in combat in the merc's
	// sector, then Nails.
	static BOOLEAN HostMapPanelChecks( SOLDIERTYPE *pDest, UINT8 ubSlot, OBJECTTYPE &obj, INT32 iLast, std::string &sWhy )
	{
		if ( UsingInventoryCostsAPSystem() && ( gTacticalStatus.uiFlags & INCOMBAT ) && MercInLoadedSector( pDest ) )
		{
			if ( !CanItemFitInPosition( pDest, &obj, (INT8)ubSlot, FALSE ) )
			{
				sWhy = "That does not fit there.";
				return FALSE;
			}
			INT32 iCost = iLast >= 0 ? GetInvMovementCost( &obj, (INT16)iLast, (INT16)ubSlot ) : 0;
			iCost = ( iCost * ( 100 + pDest->GetBackgroundValue( BG_INVENTORY ) ) ) / 100;
			if ( iCost > 0 && pDest->bActionPoints < iCost && iLast >= 0 && !pDest->inv[ iLast ].exists() )
			{
				sWhy = WideToUtf8( TacticalStr[ NOT_ENOUGH_APS_STR ] );
				return FALSE;
			}
		}
		if ( HandleNailsVestFetish( pDest, ubSlot, obj.usItem ) )
		{
			sWhy = Name( pDest ) + " will not do that.";
			return FALSE;
		}
		return TRUE;
	}

	// the menu's rules for an option (ItemDescTransformRegionCallback, its TestValid functions); the
	// action points are the engine's own check in the run. Empty: allowed.
	static std::string TransformOptionRefusal( UINT8 ubKind, INT32 iArg, OBJECTTYPE *pObj, OBJECTTYPE *pParent, UINT32 uiScreen )
	{
		const std::string sNone = "That item has no such option on the host.";
		UINT32 uiClass = Item[ pObj->usItem ].usItemClass;
		if ( pParent != NULL && ( uiClass & IC_GUN ) )
			return sNone;		// a gun that is an attachment gets no options
		BOOLEAN fBomb = uiClass == IC_BOMB && pObj->ubNumberOfObjects == 1 && HasAttachmentOfClass( pObj, ( AC_DETONATOR | AC_REMOTEDET ) );
		BOOLEAN fArmed = fBomb && ( (*pObj)[0]->data.misc.bDetonatorType == BOMB_TIMED || (*pObj)[0]->data.misc.bDetonatorType == BOMB_REMOTE );
		switch ( ubKind )
		{
			case TF_TRANSFORM:
				if ( iArg < 0 || iArg > MAXITEMS || Transform[ iArg ].usItem != pObj->usItem )
					return sNone;
				return fArmed ? "An armed bomb has to be disarmed first." : "";
			case TF_CRATE_INV:
				if ( uiClass != IC_AMMO || Magazine[ Item[ pObj->usItem ].ubClassIndex ].ubMagType < AMMO_BOX )
					return sNone;
				return ( gTacticalStatus.uiFlags & INCOMBAT ) ? "Ammo crates cannot be split in combat." : "";
			case TF_CRATE_POOL:
			{
				// The menu's crate options (sector entries only): a magazine of the crate's calibre and ammo type, not bigger,
				// no box; not in combat.
				UINT16 usMag = (UINT16)iArg;
				if ( uiClass != IC_AMMO || Magazine[ Item[ pObj->usItem ].ubClassIndex ].ubMagType < AMMO_BOX || usMag == 0 || usMag >= gMAXITEMS_READ ||
					!( Item[ usMag ].usItemClass & IC_AMMO ) ||
					Magazine[ Item[ usMag ].ubClassIndex ].ubCalibre != Magazine[ Item[ pObj->usItem ].ubClassIndex ].ubCalibre ||
					Magazine[ Item[ usMag ].ubClassIndex ].ubAmmoType != Magazine[ Item[ pObj->usItem ].ubClassIndex ].ubAmmoType ||
					Magazine[ Item[ usMag ].ubClassIndex ].ubMagSize > Magazine[ Item[ pObj->usItem ].ubClassIndex ].ubMagSize ||
					Magazine[ Item[ usMag ].ubClassIndex ].ubMagType >= AMMO_BOX )
					return sNone;
				return ( gTacticalStatus.uiFlags & INCOMBAT ) ? "Ammo crates cannot be split in combat." : "";
			}
			case TF_BLOWUP:
				return ( uiClass == IC_GRENADE && pObj->ubNumberOfObjects == 1 && ( uiScreen == GAME_SCREEN || uiScreen == MAP_SCREEN ) ) ? "" : sNone;
			case TF_ARM:
				return ( fBomb && !fArmed ) ? "" : sNone;
			case TF_DISARM:
				return fArmed ? "" : sNone;
			case TF_GRENADEMODE:
				return ( !gGameExternalOptions.fDelayedGrenadeExplosion && CanDelayGrenadeExplosion( pObj->usItem ) && Item[ pObj->usItem ].ubCursor == TOSSCURS &&
					!fArmed ) ? "" : sNone;
		}
		return sNone;
	}

	// The UI site's checks and engine calls. FALSE: refused before any engine change (sWhy, or the engine's captured
	// line). obj: the cursor's item (in and out).
	static BOOLEAN HostRunOp( const OP_ARGS &a, OBJECTTYPE &obj, std::string &sWhy, std::string &sHow )
	{
		SOLDIERTYPE	*pDest = a.pDest;
		OBJECTTYPE	*pObj = a.pTarget != NULL ? a.pTarget : a.ubSlot != 0xFF ? &pDest->inv[ a.ubSlot ] : NULL;
		char		z[160];
		switch ( a.ubOp )
		{
			case INV_OP_SORT:		// SMInvClickCallback, Ctrl with an empty cursor
				CleanUpStack( pObj, NULL );
				sHow = "CleanUpStack";
				return TRUE;

			case INV_OP_CTRL:		// SMInvClickCallback, Ctrl with the cursor's item (MAPInvClickCallback's the same)
			{
				if ( a.fMap ? !HostMapPanelChecks( pDest, a.ubSlot, obj, a.iLast, sWhy ) : !HostPanelChecks( a.pCursor, pDest, a.ubSlot, obj, a.iLast, sWhy ) )
					return FALSE;
				if ( !obj.exists() || !pObj->exists() )
					sHow = "nothing (a slot is empty)";
				else if ( obj.usItem == pObj->usItem )
				{
					CleanUpStack( pObj, &obj );
					sHow = "CleanUpStack with the cursor";
				}
				else
				{
					UINT8 ubCount = __min( pObj->ubNumberOfObjects, obj.ubNumberOfObjects ), i = 0;
					for ( ; i < ubCount; i++ )
					{
						if ( gTacticalStatus.uiFlags & INCOMBAT )
						{
							UINT16 usCost = AttachmentAPCost( obj.usItem, pObj->usItem, pDest );
							usCost = ( usCost * ( 100 + pDest->GetBackgroundValue( BG_INVENTORY ) ) ) / 100;
							if ( !EnoughPoints( pDest, usCost, 0, TRUE ) )
								break;		// the engine returns here, the item stays on the cursor
							pDest->bActionPoints -= usCost;
						}
						pObj->AttachObject( pDest, &obj, TRUE, i );
					}
					_snprintf( z, sizeof(z) - 1, "AttachObject on %u of %u objects", i, ubCount );
					z[ sizeof(z) - 1 ] = '\0';
					sHow = z;
				}
				return TRUE;
			}

			case INV_OP_MERGE:		// MergeMessageBoxCallBack, "yes"
			{
				if ( !HostPanelChecks( a.pCursor, pDest, a.ubSlot, obj, a.iLast, sWhy ) )
					return FALSE;
				if ( !ValidMerge( obj.usItem, pObj->usItem ) )
				{
					sWhy = "Those items do not merge.";
					return FALSE;
				}
				BOOLEAN fOK = pObj->AttachObject( a.pCursor, &obj, FALSE );
				gfReEvaluateEveryonesNothingToDo = TRUE;
				sHow = fOK ? "merged (AttachObject)" : "AttachObject failed";
				return TRUE;
			}

			case INV_OP_ATTACH:		// ItemDescAttachmentsCallback with the cursor's item -> DoAttachment
			{
				BOOLEAN fEnough = EnoughPoints( a.pCursor, AttachmentAPCost( obj.usItem, pObj, a.pCursor ), 0, FALSE ), fFree = FALSE;
				if ( !fEnough )
					for ( UINT8 ubLoop = BODYPOSSTART; ubLoop < SMALLPOCKFINAL; ubLoop++ )
						if ( CanItemFitInPosition( a.pCursor, &obj, ubLoop, FALSE ) && CheckPocketEmpty( a.pCursor, ubLoop ) )
						{
							fFree = TRUE;
							break;
						}
				if ( !fEnough && fFree )
				{
					sWhy = WideToUtf8( TacticalStr[ NOT_ENOUGH_APS_STR ] );
					return FALSE;
				}
				if ( a.ubSub >= pObj->ubNumberOfObjects )
				{
					sWhy = "The host could not read the item order.";
					return FALSE;
				}
				BOOLEAN fOK = pObj->AttachObject( pDest, &obj, TRUE, a.ubSub, a.iPos );
				gfReEvaluateEveryonesNothingToDo = TRUE;
				sHow = fOK ? "attached (AttachObject)" : "AttachObject failed";
				return TRUE;
			}

			case INV_OP_DETACH:		// ItemDescAttachmentsCallback with an empty cursor
			{
				if ( a.ubSub >= pObj->ubNumberOfObjects || a.iPos < 0 || a.iPos > 255 )
				{
					sWhy = "The host could not read the item order.";
					return FALSE;
				}
				OBJECTTYPE *pAttachment = (*pObj)[ a.ubSub ]->GetAttachmentAtIndex( (UINT8)a.iPos );
				if ( pAttachment == NULL || !pAttachment->exists() || pAttachment->usItem != a.usAttach )
				{
					sWhy = "That attachment is not there any more on the host.";
					return FALSE;
				}
				if ( !EnoughPoints( pDest, AttachmentAPCost( pAttachment->usItem, pObj, pDest ), 0, TRUE ) )
					return FALSE;
				// the callback's two special branches (ItemDescAttachmentsCallback, empty cursor). An armed bomb's
				// detonator: it explodes (tactical: IgniteExplosion at the merc; the map screen: InventoryExplosion), the bomb
				// is deleted. The engine tests gpItemPointerSoldier there (a stale cursor merc, or NULL); here the merc acted on.
				if ( ( Item[ pObj->usItem ].usItemClass & IC_BOMB ) && ( (*pObj)[ a.ubSub ]->data.misc.bDetonatorType == BOMB_TIMED ||
					(*pObj)[ a.ubSub ]->data.misc.bDetonatorType == BOMB_REMOTE ) )
				{
					if ( !a.fMap )
						IgniteExplosion( (*pObj)[0]->data.misc.ubBombOwner - 2, pDest->sX, pDest->sY, (INT16)( gpWorldLevelData[ pDest->sGridNo ].sHeight ),
							pDest->sGridNo, pObj->usItem, pDest->pathing.bLevel, pDest->ubDirection, pObj );
					else
						pDest->InventoryExplosion();
					DeleteObj( pObj );
					sHow = a.fMap ? "an armed bomb's detonator: InventoryExplosion, the bomb deleted" : "an armed bomb's detonator: IgniteExplosion, the bomb deleted";
					return TRUE;
				}
				// Carrying gear attached to an item: what is in its pockets first goes to the merc (worn: AutoPlaceObject, else
				// the ground) or to the ground (an item not worn: its LBE node), as the callback does.
				if ( Item[ pAttachment->usItem ].usItemClass == IC_LBEGEAR )
				{
					std::vector<INT8> pocketKey;
					switch ( LoadBearingEquipment[ Item[ pObj->usItem ].ubClassIndex ].lbeClass )
					{
						case THIGH_PACK:	GetLBESlots( LTHIGHPOCKPOS, pocketKey );	break;
						case VEST_PACK:		GetLBESlots( VESTPOCKPOS, pocketKey );		break;
						case COMBAT_PACK:	GetLBESlots( CPACKPOCKPOS, pocketKey );		break;
						case BACKPACK:		GetLBESlots( BPACKPOCKPOS, pocketKey );		break;
						default:
							sWhy = "That carrying gear cannot be removed.";
							return FALSE;
					}
					UINT8 ubCount = 0;
					for ( std::list<OBJECTTYPE>::iterator iter = (*pObj)[ a.ubSub ]->attachments.begin(); iter != (*pObj)[ a.ubSub ]->attachments.end(); ++iter, ++ubCount )
					{
						if ( &(*iter) != pAttachment )
							continue;
						std::vector<UINT16> usSlots = GetItemSlots( pObj );
						if ( ubCount >= usSlots.size() )
							break;
						INT32 iPocket = AttachmentSlots[ usSlots[ ubCount ] ].ubPocketMapping - 1;
						if ( iPocket < 0 )
							break;
						if ( pObj->IsActiveLBE( a.ubSub ) )
						{
							LBENODE *pLBE = pObj->GetLBEPointer( a.ubSub );
							if ( pLBE != NULL && (UINT32)iPocket < pLBE->inv.size() && pLBE->inv[ iPocket ].exists() )
								AutoPlaceObjectToWorld( pDest, &pLBE->inv[ iPocket ], TRUE );
						}
						else if ( (UINT32)iPocket < pocketKey.size() && pDest->inv[ pocketKey[ iPocket ] ].exists() )
						{
							if ( !AutoPlaceObject( pDest, &pDest->inv[ pocketKey[ iPocket ] ], FALSE ) )
								AutoPlaceObjectToWorld( pDest, &pDest->inv[ pocketKey[ iPocket ] ], TRUE );
						}
						break;
					}
				}
				OBJECTTYPE taken;
				if ( !pObj->RemoveAttachment( pAttachment, &taken, a.ubSub, pDest ) )
				{
					sWhy = "That attachment cannot be removed.";
					return FALSE;
				}
				obj = taken;
				if ( gGameExternalOptions.fScopeModes && Item[ pObj->usItem ].usItemClass == IC_GUN )
				{
					ChangeScopeMode( pDest, NOWHERE );
					if ( MercInLoadedSector( pDest ) )
						ManLooksForOtherTeams( pDest );
				}
				gfReEvaluateEveryonesNothingToDo = TRUE;
				sHow = "RemoveAttachment";
				// the map screen box's Ctrl detach puts it into the sector inventory
				// (AutoPlaceObjectToWorld( gpItemPointerSoldier, gpItemPointer ), the cursor ends).
				if ( a.fMap && a.ubFlag == 1 )
				{
					AutoPlaceObjectToWorld( pDest, &obj );
					obj.initialize();
					sHow = "RemoveAttachment, Ctrl: into the sector (AutoPlaceObjectToWorld)";
				}
				return TRUE;
			}

			case INV_OP_AUTOPLACE:		// BeginInventoryPoolPtr's Ctrl branch, obj: what the click took
			{
				// The engine: a vehicle stacks into its slots, then empty ones; the robot takes nothing; else AutoPlaceObject.
				// What is left: the caller (Shift with some placed: back into its slot; else onto the cursor).
				UINT8 ubBefore = obj.ubNumberOfObjects;
				if ( pDest->flags.uiStatusFlags & SOLDIER_VEHICLE )
				{
					BOOLEAN fAll = FALSE;
					for ( int x = 0; x < NUM_INV_SLOTS && !fAll; x++ )
						if ( vehicleInv[ x ] && pDest->inv[ x ].usItem == obj.usItem && TryToStackInSlot( pDest, &obj, x ) )
							fAll = TRUE;
					if ( !fAll && obj.ubNumberOfObjects == ubBefore )
						for ( int x = 0; x < NUM_INV_SLOTS; x++ )
						{
							if ( !vehicleInv[ x ] || pDest->inv[ x ].exists() )
								continue;
							obj.MoveThisObjectTo( pDest->inv[ x ], obj.ubNumberOfObjects, pDest, x );
							if ( obj.ubNumberOfObjects == 0 || obj.ubNumberOfObjects < ubBefore )
								break;
						}
					if ( fAll )
						obj.initialize();
				}
				else if ( !AM_A_ROBOT( pDest ) )
					AutoPlaceObject( pDest, &obj, FALSE, NO_SLOT, TRUE );
				if ( obj.ubNumberOfObjects == 0 )
					obj.initialize();
				_snprintf( z, sizeof(z) - 1, "%s: x%u of x%u placed", ( pDest->flags.uiStatusFlags & SOLDIER_VEHICLE ) ? "vehicle slots" :
					AM_A_ROBOT( pDest ) ? "the robot takes nothing" : "AutoPlaceObject", (UINT32)( ubBefore - ( obj.exists() ? obj.ubNumberOfObjects : 0 ) ),
					(UINT32)ubBefore );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}

			case INV_OP_POCKETFILL:		// popupCallbackPlaceLeastDamagedFromStack (its checks inside: fit, empty)
			case INV_OP_POCKETAMMO:		// popupCallbackAmmo (the crate: the copy's entry; not in combat inside)
			{
				if ( a.pTarget == NULL || a.iPos < 0 || a.iPos >= (INT32)pDest->inv.size() || ( a.ubOp == INV_OP_POCKETAMMO &&
					( a.usAttach == 0 || a.usAttach >= gMAXITEMS_READ || !( Item[ a.usAttach ].usItemClass & IC_AMMO ) ) ) )
				{
					sWhy = "The host could not read the item order.";
					return FALSE;
				}
				if ( pDest->inv[ a.iPos ].exists() )
				{
					sWhy = "That pocket is not empty on the host.";
					return FALSE;
				}
				if ( a.ubOp == INV_OP_POCKETFILL )
					PocketPlaceFromStack( pObj, (UINT16)a.iPos, pDest );
				else
					PocketAmmoFromCrate( a.usAttach, (UINT16)a.iPos, pDest );
				HandleTacticalEffectsOfEquipmentChange( pDest, (UINT32)a.iPos, NOTHING, pDest->inv[ a.iPos ].usItem );
				_snprintf( z, sizeof(z) - 1, "%s: pocket %d now item %u x%u", a.ubOp == INV_OP_POCKETFILL ? "PocketPlaceFromStack" : "PocketAmmoFromCrate", a.iPos,
					pDest->inv[ a.iPos ].usItem, pDest->inv[ a.iPos ].ubNumberOfObjects );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}

			case INV_OP_CLEANSTACK:		// MapInvenPoolSlots, Ctrl with the cursor's item: CleanUpStack( entry, cursor )
			{
				CleanUpStack( pObj, &obj );
				if ( obj.ubNumberOfObjects == 0 )
					obj.initialize();
				sHow = obj.exists() ? "CleanUpStack, the cursor keeps an item" : "CleanUpStack, the cursor emptied";
				return TRUE;
			}

			case INV_OP_UNLOAD:		// Shift+right click (flag 0; the stack index is the slot, as the engine passes it), the ammo button (flag 1)
			{
				if ( a.ubFlag == 0 )
				{
					if ( Item[ pObj->usItem ].usItemClass != IC_GUN || (*pObj)[ a.ubSub ]->data.gun.ubGunShotsLeft == 0 ||
						ItemIsSingleShotRocketLauncher( pObj->usItem ) )
					{
						sWhy = "That gun has nothing to unload on the host.";
						return FALSE;
					}
				}
				else if ( !EnoughPoints( pDest, APBPConstants[ AP_RELOAD_GUN ], 0, TRUE ) )
					return FALSE;
				OBJECTTYPE taken;
				EmptyWeaponMagazine( pObj, &taken, a.ubSub );
				obj = taken;
				sHow = taken.exists() ? "EmptyWeaponMagazine" : "EmptyWeaponMagazine: nothing came out";
				return TRUE;
			}

			case INV_OP_RELOAD:		// ItemDescAmmoCallback with ammo on the cursor (tactical branch)
			{
				if ( Item[ obj.usItem ].usItemClass != IC_AMMO || Magazine[ Item[ obj.usItem ].ubClassIndex ].ubMagType >= AMMO_BOX )
				{
					sWhy = "Only a magazine reloads a gun here.";
					return FALSE;
				}
				if ( !EnoughPoints( pDest, APBPConstants[ AP_RELOAD_GUN ], 0, TRUE ) )
					return FALSE;
				OBJECTTYPE old;
				EmptyWeaponMagazine( pObj, &old, a.ubSub );
				BOOLEAN fReloaded = FALSE;
				if ( Magazine[ Item[ obj.usItem ].ubClassIndex ].ubCalibre == Weapon[ Item[ pObj->usItem ].ubClassIndex ].ubCalibre )
					fReloaded = ReloadGun( pDest, pObj, &obj );
				if ( obj.ubNumberOfObjects == 0 )
				{
					obj = old;		// the old magazine onto the cursor
					sHow = fReloaded ? "reloaded, the old magazine on the cursor" : "the cursor's magazine used, the old one on the cursor";
				}
				else
				{
					// the map screen's branch drops it into the sector with AutoPlaceObjectToWorld.
					if ( old.exists() && !AutoPlaceObject( pDest, &old, TRUE ) )
					{
						if ( a.fMap )
							AutoPlaceObjectToWorld( pDest, &old );
						else
							AddItemToPool( pDest->sGridNo, &old, 1, pDest->pathing.bLevel, WORLD_ITEM_REACHABLE, 0 );
					}
					sHow = fReloaded ? "reloaded, the old magazine into the inventory" : "not reloaded, the old magazine into the inventory";
				}
				return TRUE;
			}

			case INV_OP_APPLY:		// SMInvClickCamoCallback
			{
				if ( pDest->stats.bLife < CONSCIOUSNESS )
				{
					sWhy = Name( pDest ) + " cannot take that now.";
					return FALSE;
				}
				// clothes too (ApplyClothes: palettes and the disguise; the "clothes" state group shows them).
				BOOLEAN fUsed = ApplyConsumable( pDest, &obj, FALSE, TRUE );
				if ( !fUsed )
					ScreenMsg( FONT_MCOLOR_LTYELLOW, MSG_UI_FEEDBACK, TacticalStr[ CANNOT_DO_INV_STUFF_STR ] );
				_snprintf( z, sizeof(z) - 1, "ApplyConsumable %d, camo %d/%d/%d/%d", (INT32)fUsed, pDest->bCamo, pDest->urbanCamo, pDest->desertCamo,
					pDest->snowCamo );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}

			case INV_OP_STACKPLACE:		// ItemPopupRegionCallback with the cursor's item on object a.ubSub of the slot's stack
			{
				// Any empty cell of the list adds to the stack (PlaceObjectAtObjectIndex; seen: cell 8 of a
				// stack of 3 was refused).
				const UINT8 ubCell = min( a.ubSub, pObj->ubNumberOfObjects );
				BOOLEAN fReloaded = FALSE;
				if ( ubCell < pObj->ubNumberOfObjects && ( CompatibleAmmoForGun( &obj, pObj ) || ValidLaunchable( obj.usItem, pObj->usItem ) ) )
				{
					if ( Item[ pObj->usItem ].usItemClass == IC_GUN && Item[ obj.usItem ].usItemClass == IC_AMMO &&
						Weapon[ pObj->usItem ].ubCalibre == Magazine[ Item[ obj.usItem ].ubClassIndex ].ubCalibre )
						fReloaded = ReloadGun( pDest, pObj, &obj, ubCell );
					else if ( Item[ pObj->usItem ].usItemClass == IC_LAUNCHER && ValidLaunchable( obj.usItem, pObj->usItem ) )
						fReloaded = ReloadGun( pDest, pObj, &obj, ubCell );
				}
				// The sector stack list's cap is the stack size (InitSectorStackPopup: ItemSlotLimit( obj, STACK_SIZE_LIMIT )).
				UINT32 uiCap = a.pTarget != NULL ? ItemSlotLimit( pObj, STACK_SIZE_LIMIT ) : ItemSlotLimit( pObj, a.ubSlot, pDest );
				BOOLEAN fLeft = PlaceObjectAtObjectIndex( &obj, pObj, ubCell, uiCap );
				if ( !fLeft || obj.ubNumberOfObjects == 0 )
					obj.initialize();		// the engine ends the cursor
				_snprintf( z, sizeof(z) - 1, "%sPlaceObjectAtObjectIndex %u (cap %u): %s", fReloaded ? "ReloadGun, " : "", ubCell, uiCap,
					obj.exists() ? "the cursor keeps an item" : "the cursor emptied" );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}

			case INV_OP_RELOADALL:		// HandleTBReloadAll for the client's squad (both of its branches: no enemy / enemies in the sector)
			{
				// only the ordering player's own mercs of that squad (pDest: the client's
				// selected merc, its own: UIReloadAll checks it, ControlCommandSoldier here).
				gubReloadAllPlayer = ControlOwnerOf( a.pDest );
				HandleTBReloadAllForSquad( (INT8)a.ubFlag );
				gubReloadAllPlayer = 0;
				_snprintf( z, sizeof(z) - 1, "HandleTBReloadAllForSquad( %u ) for player %u's mercs", a.ubFlag, ControlOwnerOf( a.pDest ) );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}

			case INV_OP_ACCOUNTMONEY:	// RemoveMoney with gfAddingMoneyToMercFromPlayersAccount, empty cursor
			case INV_OP_MONEYADD:		// RemoveMoney with money on the cursor: CreateMoney, AddObjectsToStack onto it
			{
				UINT32 uiAmount = (UINT32)a.iPos;
				BOOLEAN fAccount = a.ubOp == INV_OP_ACCOUNTMONEY;
				if ( uiAmount == 0 || ( a.ubOp == INV_OP_MONEYADD && obj.usItem != MONEY ) )
				{
					sWhy = "That money split is not possible on the host.";
					return FALSE;
				}
				if ( fAccount )
				{
					if ( (INT64)LaptopSaveInfo.iCurrentBalance < (INT64)uiAmount )
					{
						sWhy = "The account does not have that much money on the host.";
						return FALSE;
					}
					// As RemoveMoney: the transfer to that merc in the player's books.
					AddTransactionToPlayersBook( TRANSFER_FUNDS_TO_MERC, pDest->ubProfile, GetWorldTotalMin(), -(INT32)uiAmount );
				}
				else
				{
					if ( pObj == NULL || pObj->usItem != MONEY || (*pObj)[0]->data.money.uiMoneyAmount < uiAmount )
					{
						sWhy = Name( pDest ) + " does not have that much money there on the host.";
						return FALSE;
					}
					(*pObj)[0]->data.money.uiMoneyAmount -= uiAmount;
					if ( (*pObj)[0]->data.money.uiMoneyAmount == 0 )
						pObj->initialize();		// as the description box's close for an emptied money item (Interface Items.cpp ~8636)
				}
				OBJECTTYPE money;
				CreateMoney( uiAmount, &money );
				if ( a.ubOp == INV_OP_MONEYADD )
					obj.AddObjectsToStack( money, -1, 0, NUM_INV_SLOTS, MAX_OBJECTS_PER_SLOT );
				else
					obj = money;
				_snprintf( z, sizeof(z) - 1, "%u from %s%s; the cursor holds %u", uiAmount, fAccount ? "the account" : "the slot",
					a.ubOp == INV_OP_MONEYADD ? " added to the held money" : "", obj.exists() ? (*(&obj))[0]->data.money.uiMoneyAmount : 0 );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}

			case INV_OP_ITEMDESC:		// a transformation menu option, by the menu's own function (headless)
			{
				UINT8	ubKind = a.ubFlag;
				INT32	iArg = a.iPos & 0xFFFF;
				UINT8	ubAtt = (UINT8)( ( (UINT32)a.iPos >> 16 ) & 0xFF );
				UINT32	uiScreen = ( (UINT32)a.iPos >> 24 ) & 0xFF;
				// The stash's crate split only on a sector entry itself (the run's copy is the stash).
				if ( ubKind >= TF_KINDS || ( ubKind == TF_CRATE_POOL && ( a.pTarget == NULL || ubAtt != 0 ) ) || a.ubSub >= pObj->ubNumberOfObjects )
				{
					sWhy = "The host could not read the item order.";
					return FALSE;
				}
				OBJECTTYPE	*pTarget = pObj, *pParent = NULL;
				UINT8		ubStatus = a.ubSub;
				if ( ubAtt != 0 )
				{
					pTarget = (*pObj)[ a.ubSub ]->GetAttachmentAtIndex( (UINT8)( ubAtt - 1 ) );
					if ( pTarget == NULL || !pTarget->exists() || pTarget->usItem != a.usAttach )
					{
						sWhy = "That attachment is not there any more on the host.";
						return FALSE;
					}
					pParent = pObj;
					ubStatus = 0;		// the engine opens an attachment's box with object 0 (InternalInitItemDescriptionBox)
				}
				sWhy = TransformOptionRefusal( ubKind, iArg, pTarget, pParent, uiScreen );
				if ( !sWhy.empty() )
					return FALSE;
				UINT16 usItem = pTarget->usItem;
				if ( !ItemDescHeadlessRun( ubKind, iArg, pDest, pTarget, ubStatus, pParent, uiScreen ) )
				{
					sWhy = "The host could not read the item order.";
					return FALSE;
				}
				_snprintf( z, sizeof(z) - 1, "menu option %u (argument %d) on item %u%s, screen %u", ubKind, iArg, usItem, pParent != NULL ? " (an attachment)" : "",
					uiScreen );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}

			case INV_OP_AUTORELOAD:		// HandleTacticalReload
			{
				INT16 sAPs = GetAPsToAutoReload( pDest, a.ubFlag != 0 );
				if ( !EnoughPoints( pDest, sAPs, 0, TRUE ) )
					return FALSE;
				// A jammed gun: AutoReload only tries to unjam it, says how that went, and returns FALSE either way.
				BOOLEAN fJammed = FALSE;
				for ( UINT8 ubHand = HANDPOS; ubHand <= SECONDHANDPOS; ubHand++ )
				{
					OBJECTTYPE *pGun = pDest->inv[ ubHand ].exists() ? pDest->GetUsedWeapon( &pDest->inv[ ubHand ] ) : NULL;
					fJammed |= ( pGun != NULL && pGun->exists() && Item[ pGun->usItem ].usItemClass == IC_GUN && (*pGun)[0]->data.gun.bGunAmmoStatus < 0 );
				}
				if ( !AutoReload( pDest, a.ubFlag != 0 ) )
				{
					pDest->DoMercBattleSound( BATTLE_SOUND_CURSE1 );
					if ( fJammed )
					{
						sHow = "AutoReload of a jammed gun: unjamming tried";
						return TRUE;
					}
					sWhy = Name( pDest ) + " has nothing to reload with.";
					return FALSE;
				}
				_snprintf( z, sizeof(z) - 1, "AutoReload (cost %d)", sAPs );
				z[ sizeof(z) - 1 ] = '\0';
				sHow = z;
				return TRUE;
			}
		}
		sWhy = "The host could not read the item order.";
		return FALSE;
	}

	static BOOLEAN HostCmdItemOp( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		ITEM_CMD	c = {};
		c.usID = msg.U16();
		c.uiUnique = msg.U32();
		c.ubTurnBased = msg.U8();
		OP_ARGS		a = {};
		a.ubOp = msg.U8();
		UINT8		ubSource = msg.U8();
		c.ubSlot = msg.U8();
		c.usItem = msg.U16();
		c.ubCount = msg.U8();
		c.uiBeforeHash = msg.U32();
		c.ubCursorCount = msg.U8();
		c.uiCursorHash = msg.U32();
		UINT16		usDestID = msg.U16();
		UINT32		uiDestUnique = msg.U32();
		a.ubSlot = msg.U8();
		UINT16		usDestItem = msg.U16();
		UINT8		ubDestCount = msg.U8();
		UINT32		uiDestHash = msg.U32();
		a.ubSub = msg.U8();
		a.iPos = (INT32)msg.U32();
		a.usAttach = msg.U16();
		a.ubFlag = msg.U8();
		a.fMap = msg.U8() != 0;
		c.ubObj = msg.U8();
		c.uiSplit = msg.U32();			// a sector entry acted on and / or the cursor from a sector entry (OP_FROM_SECTOR; then c's
		// item, count and hash are that entry's, ubSecObj the stack object taken, 0xFF: c.ubCursorCount from the top).
		UINT8		ubSecTarget = msg.U8();
		INT16		sSecX = (INT16)msg.U16();
		INT16		sSecY = (INT16)msg.U16();
		INT8		bSecZ = (INT8)msg.U8();
		UINT32		uiTgtPool = msg.U32();
		UINT16		usTgtItem = msg.U16();
		UINT8		ubTgtCount = msg.U8();
		UINT32		uiTgtHash = msg.U32();
		UINT32		uiSrcPool = msg.U32();
		UINT8		ubSecObj = msg.U8();
		BOOLEAN		fSecTarget = ubSecTarget != 0, fSecSource = ubSource == OP_FROM_SECTOR, fSector = fSecTarget || fSecSource;
		BOOLEAN		fSameEntry = fSecTarget && fSecSource && uiSrcPool == uiTgtPool;
		c.ubSource = ubSource == OP_FROM_KEYRING ? MOVE_FROM_KEYRING : MOVE_FROM_SLOT;	// HostTake's source (the holder is taken below)
		gpTakeHolder = &gHolders[ ubPlayer ];
		usID = c.usID;
		BOOLEAN		fCursor = OpUsesCursor( a.ubOp ), fMakes = OpMakesCursor( a.ubOp );
		SOLDIERTYPE	*pSrcAny = !msg.OK() ? NULL : a.fMap ? TeamMerc( c.usID, c.uiUnique ) : WorldSoldier( c.usID, c.uiUnique );
		SOLDIERTYPE	*pDestAny = !msg.OK() ? NULL : a.fMap ? TeamMerc( usDestID, uiDestUnique ) : WorldSoldier( usDestID, uiDestUnique );
		UINT8		ubSrcSlot = ubSource == OP_FROM_SLOT ? c.ubSlot : 0xFF;
		BOOLEAN		fDragSrc = ubSource == OP_FROM_SLOT || ubSource == OP_FROM_KEYRING;
		if ( !msg.OK() || a.ubOp > INV_OP_LAST || ubSource > OP_FROM_SECTOR || fCursor != ( ubSource != OP_FROM_NONE ) ||
			( fCursor && c.ubCursorCount == 0 ) || ( fDragSrc && ( pSrcAny == NULL || c.ubSlot >= pSrcAny->inv.size() || c.ubCursorCount > c.ubCount ) ) ||
			pDestAny == NULL || ( a.ubSlot != 0xFF && a.ubSlot >= pDestAny->inv.size() ) ||
			( a.ubSlot == 0xFF && !fSecTarget && !OpWithoutSlot( a.ubOp, a.ubFlag ) ) || ( fSecTarget && a.ubSlot != 0xFF ) || ( !fCursor && usDestID != c.usID ) ||
			( c.ubObj != 0xFF && ubSource != OP_FROM_SLOT ) || ( c.uiSplit != 0 && ubSource != OP_FROM_SLOT ) ||
			( fSector && ( !a.fMap || sSecX < 1 || sSecX > 16 || sSecY < 1 || sSecY > 16 || bSecZ < 0 || bSecZ > 3 ) ) ||
			( fSecSource && ( pSrcAny == NULL || ( ubSecObj == 0xFF && c.ubCursorCount > c.ubCount ) || ( ubSecObj != 0xFF && c.ubCursorCount != 1 ) ) ) ||
			( a.ubOp == INV_OP_AUTOPLACE && !( fSecSource && !fSecTarget && a.ubSlot == 0xFF ) ) || ( a.ubOp == INV_OP_CLEANSTACK && !fSecTarget ) )
		{
			Log( "host: bad CMD_ITEM_OP from player %u", ubPlayer );
			sWhy = "The host could not read the item order.";
			if ( msg.OK() )
			{
				HostMoveSlotsTo( ubPlayer, ubSrcSlot != 0xFF && pSrcAny != NULL && ubSrcSlot < pSrcAny->inv.size() ? pSrcAny : NULL, ubSrcSlot,
					pDestAny != NULL && a.ubSlot != 0xFF && a.ubSlot < pDestAny->inv.size() ? pDestAny : NULL, a.ubSlot, " (refused CMD_ITEM_OP)", msg.Seq() );
				if ( fCursor || fMakes )
					HostSendHolder( ubPlayer, msg.Seq(), "refused" );
			}
			return FALSE;
		}
		HOLDER		&h = gHolders[ ubPlayer ];
		SOLDIERTYPE	*pActor = a.fMap ? ControlCommandSoldierAnyOwner( ubPlayer, c.usID, c.uiUnique, "CMD_ITEM_OP", sWhy )
			: ControlCommandSoldier( ubPlayer, c.usID, c.uiUnique, "CMD_ITEM_OP", sWhy );
		SOLDIERTYPE	*pDest = pDestAny;
		INT16		sActAP = pSrcAny != NULL ? pSrcAny->bActionPoints : 0, sDestAP = pDest->bActionPoints;
		Log( "host: CMD_ITEM_OP seq %u from player %u: %s by soldier %u, cursor %s slot %d item %u x%u (of x%u), on soldier %u (%s) slot %d (item %u x%u), sub %u, pos %d, attachment %u, flag %u, %s, ap %d/%d%s%s",
			msg.Seq(), ubPlayer, OpName( a.ubOp ), c.usID, ubSource == OP_FROM_SLOT ? "from" : ubSource == OP_FROM_HOLDER ? "from holder," : "none,",
			ubSrcSlot == 0xFF ? -1 : (INT32)ubSrcSlot, c.usItem, c.ubCursorCount, c.ubCount, usDestID, Name( pDest ).c_str(),
			a.ubSlot == 0xFF ? -1 : (INT32)a.ubSlot, usDestItem, ubDestCount, a.ubSub, a.iPos, a.usAttach, a.ubFlag,
			c.ubTurnBased ? "turn-based" : "real time", sActAP, sDestAP, a.fMap ? "; map screen" : "", c.ubObj != 0xFF ? "; a stack's object" : "" );
		if ( fSector )
			Log( "host: CMD_ITEM_OP seq %u: sector %d,%d,%d: %s%s", msg.Seq(), sSecX, sSecY, bSecZ,
				fSecTarget ? ( "on shared slot " + std::to_string( uiTgtPool ) + " (item " + std::to_string( usTgtItem ) + " x" + std::to_string( ubTgtCount ) + ")" ).c_str() : "",
				fSecSource ? ( "; the cursor from shared slot " + std::to_string( uiSrcPool ) + ( ubSecObj != 0xFF ? " object " + std::to_string( ubSecObj ) : std::string() ) ).c_str() : "" );

		BOOLEAN		fDone = FALSE, fTaken = FALSE;
		OBJECTTYPE	obj, before;
		std::string	sHow;
		obj.initialize();
		AWAY_RUN	away( pActor != NULL ? pDest : NULL );
		if ( pActor != NULL )
		{
			if ( a.fMap && !MercInLoadedSector( pActor ) )
				sWhy.clear();		// combat and its turns are the loaded sector's
			else if ( ( c.ubTurnBased ? TRUE : FALSE ) != ControlInTurnBasedCombat() )
				sWhy = ControlInTurnBasedCombat() ? "Combat started before the order reached the host. Order again."
					: "Combat ended before the order reached the host. Order again.";
			else
				sWhy = ControlTurnRefusal( pActor );
			if ( sWhy.empty() && ( pDest->bTeam != gbPlayerNum || !pDest->bActive || ( !pDest->bInSector && !a.fMap ) || !HasItemSlots( pDest ) || AM_AN_EPC( pDest ) ) )
				sWhy = "The host cannot change that soldier's items.";
			if ( sWhy.empty() && a.fMap && !fSector )
				sWhy = HostMapPassRefusal( pActor, pDest );
			if ( sWhy.empty() && a.fMap && pDest != pActor )		// another player's merc, not free on the map screen now
				sWhy = ControlMapItemsRefusal( pDest, ubPlayer );
			// a sector entry: the mercs in that sector (the stash's own checks), its list open.
			if ( sWhy.empty() && fSector )
			{
				BOOLEAN fLoadedSec = IsLoadedSector( sSecX, sSecY, bSecZ );
				sWhy = fLoadedSec ? HostSectorRefusal( pActor ) : HostOtherSectorRefusal( pActor, sSecX, sSecY, bSecZ );
				if ( sWhy.empty() && pDest != pActor )
					sWhy = fLoadedSec ? HostSectorRefusal( pDest ) : HostOtherSectorRefusal( pDest, sSecX, sSecY, bSecZ );
				if ( sWhy.empty() && !SectorInvHostHasSession( sSecX, sSecY, bSecZ ) )
					sWhy = "The host has no open list of that sector's inventory (open it again).";
			}
			if ( sWhy.empty() && ubSource == OP_FROM_HOLDER && ( !h.fActive || h.usID != c.usID || h.uiUnique != c.uiUnique ||
				GroupsObjectHash( h.obj ) != c.uiCursorHash ) )
			{
				Log( "host: CMD_ITEM_OP: player %u's holder here: %s item %u hash %08x of soldier %u; the client's hash %08x of soldier %u", ubPlayer,
					h.fActive ? "holds" : "empty,", h.obj.usItem, h.fActive ? GroupsObjectHash( h.obj ) : 0, h.usID, c.uiCursorHash, c.usID );
				sWhy = "The item on your cursor is not the same on the host.";
			}
			if ( sWhy.empty() && ( fDragSrc || fSecSource || fMakes ) && h.fActive )
				sWhy = "The host gave you an item onto your cursor before this order (it is on your cursor now).";
			if ( sWhy.empty() && fDragSrc && HostSlotMatches( pActor, c, sWhy ) )
				fTaken = HostTake( pActor, c, obj, before, sWhy );
			else if ( sWhy.empty() && ubSource == OP_FROM_HOLDER )
			{
				obj = h.obj;
				fTaken = TRUE;
			}
			else if ( sWhy.empty() && fSecSource )		// checked here, taken once the action ran
				fTaken = ubSecObj == 0xFF ? SectorInvHostTakeCheck( sSecX, sSecY, bSecZ, uiSrcPool, c.usItem, c.ubCount, c.uiBeforeHash, c.ubCursorCount,
					c.uiCursorHash, obj, sWhy ) : SectorInvHostTakeAtCheck( sSecX, sSecY, bSecZ, uiSrcPool, ubSecObj, c.usItem, c.ubCount, c.uiBeforeHash,
					c.uiCursorHash, obj, sWhy );
			// The slot acted on, as the client had it when it sent the order: after the take (the stack popup takes
			// an object and places it back into the same slot's stack).
			if ( sWhy.empty() && a.ubSlot != 0xFF )
			{
				OBJECTTYPE &dest = pDest->inv[ a.ubSlot ];
				if ( dest.usItem != usDestItem || dest.ubNumberOfObjects != ubDestCount || GroupsObjectHash( dest ) != uiDestHash )
				{
					Log( "host: CMD_ITEM_OP: soldier %u slot %u here item %u x%u hash %08x, the client's item %u x%u hash %08x", usDestID, a.ubSlot,
						dest.usItem, dest.ubNumberOfObjects, GroupsObjectHash( dest ), usDestItem, ubDestCount, uiDestHash );
					sWhy = Name( pDest ) + "'s item is not the same on the host any more (an order before yours changed it).";
				}
			}
		}
		if ( pActor != NULL && sWhy.empty() && ( !fCursor || fTaken ) )
		{
			a.pCursor = fCursor ? pActor : NULL;
			a.pDest = pDest;
			a.iLast = ubSource == OP_FROM_SLOT ? (INT32)c.ubSlot : ( h.ubLastSlot == 0xFF ? -1 : (INT32)h.ubLastSlot );
			UINT16 usOld = a.ubSlot != 0xFF ? pDest->inv[ a.ubSlot ].usItem : NOTHING;
			INT32 sSrcGrid = -1;
			UINT8 ubSrcLevel = 0;
			if ( fSecSource )
				SectorInvHostSlotItem( sSecX, sSecY, bSecZ, uiSrcPool, sSrcGrid, ubSrcLevel );
			ControlApplying( +1 );
			if ( fSecTarget )
			{
				// the action on a working copy of the entry (the engine's stash globals as pDest in
				// that sector), merged back. The stack list's take from this same entry happens in the copy first.
				fDone = SectorInvHostRun( sSecX, sSecY, bSecZ, uiTgtPool, usTgtItem, ubTgtCount, uiTgtHash, 0, pDest, [&]( OBJECTTYPE *pEntry ) -> BOOLEAN
				{
					if ( fSameEntry )
					{
						OBJECTTYPE out;
						if ( ubSecObj != 0xFF )
							pEntry->RemoveObjectAtIndex( ubSecObj, &out );
						else
							pEntry->MoveThisObjectTo( out, c.ubCursorCount >= c.ubCount ? ALL_OBJECTS : c.ubCursorCount );
					}
					a.pTarget = pEntry;
					return HostRunOp( a, obj, sWhy, sHow );
				}, sWhy );
				a.pTarget = NULL;
			}
			else
				fDone = HostRunOp( a, obj, sWhy, sHow );
			ControlApplying( -1 );
			if ( fDone && fSecSource && !fSameEntry )
			{
				if ( ubSecObj != 0xFF )
					SectorInvHostApplyTakeAt( sSecX, sSecY, bSecZ, uiSrcPool, ubSecObj );
				else
					SectorInvHostApplyTake( sSecX, sSecY, bSecZ, uiSrcPool, c.ubCursorCount );
				// BeginInventoryPoolPtr's Ctrl+Shift: a rest after some were placed goes back into its slot; the quick attach
				// list's whole entry too (popupCallbackItem: the stack itself was the cursor).
				if ( obj.exists() && ubSecObj == 0xFF && ( ( a.ubOp == INV_OP_AUTOPLACE && a.ubFlag == 1 && obj.ubNumberOfObjects < c.ubCursorCount ) ||
					( a.ubOp == INV_OP_ATTACH && a.ubFlag == 2 ) ) )
				{
					SectorInvHostApplyPlace( sSecX, sSecY, bSecZ, uiSrcPool, obj, sSrcGrid, ubSrcLevel );
					obj.initialize();
				}
			}
			if ( fSector )
				SectorInvHostPublish();
			if ( fDone )
			{
				if ( a.ubSlot != 0xFF )
					HandleTacticalEffectsOfEquipmentChange( pDest, a.ubSlot, usOld, pDest->inv[ a.ubSlot ].usItem );
				PanelsDirty( pDest );
			}
		}
		if ( !fDone && fTaken && fDragSrc )
			HostPutBack( pActor, c, before );		// the holder stays as it was

		if ( fDone && ( fCursor || fMakes ) )
		{
			if ( obj.exists() )
			{
				// The cursor's merc: as before, or the merc acted on for what a detach, an unload or a reload put there
				// (the description box sets gpItemPointerSoldier = gpItemDescSoldier).
				SOLDIERTYPE *pHolder = ( fMakes || a.ubOp == INV_OP_RELOAD ) ? pDest : pActor;
				UINT8 ubLast = ubSource == OP_FROM_SLOT ? c.ubSlot : ubSource == OP_FROM_HOLDER ? h.ubLastSlot : a.ubSlot;
				h.fActive = TRUE;
				h.usID = (UINT16)pHolder->ubID;
				h.uiUnique = pHolder->uiUniqueSoldierIdValue;
				h.ubLastSlot = ubLast;
				h.obj = obj;
			}
			else
				h = HOLDER();
		}
		if ( sWhy == " " )
			sWhy.clear();
		if ( fDone )
			Log( "host: CMD_ITEM_OP soldier %u run: %s: %s; slot %d now item %u x%u; holder %s item %u x%u; ap %d -> %d / %d -> %d", c.usID, OpName( a.ubOp ),
				sHow.c_str(), a.ubSlot == 0xFF ? -1 : (INT32)a.ubSlot, a.ubSlot != 0xFF ? pDest->inv[ a.ubSlot ].usItem : 0,
				a.ubSlot != 0xFF ? pDest->inv[ a.ubSlot ].ubNumberOfObjects : 0, h.fActive ? "holds" : "empty,", h.fActive ? h.obj.usItem : 0,
				h.fActive ? h.obj.ubNumberOfObjects : 0, sActAP, pSrcAny != NULL ? pSrcAny->bActionPoints : 0, sDestAP, pDest->bActionPoints );
		HostMoveSlotsTo( ubPlayer, ubSrcSlot != 0xFF ? pSrcAny : NULL, ubSrcSlot, a.ubSlot != 0xFF ? pDest : NULL, a.ubSlot,
			fDone ? " (CMD_ITEM_OP)" : " (refused CMD_ITEM_OP)", msg.Seq() );
		if ( ubSource == OP_FROM_KEYRING )
			GroupsFlush( "a key ring command" );
		if ( fCursor || fMakes )
			HostSendHolder( ubPlayer, msg.Seq(), fDone ? OpName( a.ubOp ) : "refused" );
		return fDone;
	}

	// Host: my map screen cursor holds obj now (its merc pSoldier; NULL: a sector item, as BeginInventoryPoolPtr shows it).
	static void HostMapCursorSet( OBJECTTYPE &obj, SOLDIERTYPE *pSoldier )
	{
		if ( gpItemPointer != NULL )
			MAPEndItemPointer();
		gItemPointer = obj;
		if ( pSoldier != NULL )
		{
			InternalMAPBeginItemPointer( pSoldier );
			return;
		}
		gpItemPointer = &gItemPointer;
		gpItemPointerSoldier = NULL;
		guiExternVo = GetInterfaceGraphicForItem( &( Item[ gpItemPointer->usItem ] ) );
		gusExternVoSubIndex = g_bUsePngItemImages ? 0 : Item[ gpItemPointer->usItem ].ubGraphicNum;
		MSYS_ChangeRegionCursor( &gMPanelRegion, EXTERN_CURSOR );
		SetCurrentCursorFromDatabase( EXTERN_CURSOR );
		fMapInventoryItem = TRUE;
		fTeamPanelDirty = TRUE;
	}

	// my own action on a sector entry (the box, the stack list, the quick attach list,
	// Shift unload, Ctrl stacking, a menu option): my stash is only my view of the shared list, so the engine does not
	// run on it; the same host code as a client's command does (HostRunOp on SectorInvHostRun's copy of the entry), with
	// my own cursor (already out of its slot or the list: my engine's take; HostPoolTaken). What it leaves is my cursor.
	static BOOLEAN HostOwnSectorOp( UINT8 ubOp, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubSub, INT32 iPos, UINT16 usAttach, UINT8 ubFlag,
		const SEC_END &tgtIn, const SEC_END *pQuickSrc )
	{
		SEC_END tgt = tgtIn, quick = pQuickSrc != NULL ? *pQuickSrc : SEC_END();		// copies: GroupsObjectHash takes a non-const object
		BOOLEAN		fCursor = OpUsesCursor( ubOp ), fMakes = OpMakesCursor( ubOp );
		SOLDIERTYPE	*pMerc = SectorInvSelectedMerc();
		if ( pMerc == NULL || pSoldier == NULL )
			return PoolRefuses( "Using a sector item with no merc selected" );
		OP_ARGS a = {};
		a.ubOp = ubOp;
		a.pDest = pSoldier;
		a.ubSlot = tgt.fActive ? 0xFF : ubSlot;
		a.ubSub = ubSub;
		a.iPos = iPos;
		a.usAttach = usAttach;
		a.ubFlag = ubFlag;
		a.iLast = -1;
		a.fMap = TRUE;
		OBJECTTYPE	obj;
		std::string	sWhy, sHow;
		UINT8		ubTake = 0;
		INT32		sSrcGrid = -1;
		UINT8		ubSrcLevel = 0;
		obj.initialize();
		if ( pQuickSrc != NULL )
		{
			OBJECTTYPE copy = quick.before, taken;
			UINT8 ubAll = quick.before.ubNumberOfObjects;
			ubTake = quick.ubCount == 0 || quick.ubCount >= ubAll ? ubAll : quick.ubCount;
			SectorInvHostSlotItem( quick.sX, quick.sY, quick.bZ, quick.uiSlot, sSrcGrid, ubSrcLevel );
			if ( quick.ubObj != 0xFF )
				copy.RemoveObjectAtIndex( quick.ubObj, &taken );
			else
				copy.MoveThisObjectTo( taken, ubTake >= ubAll ? ALL_OBJECTS : ubTake );
			BOOLEAN fOK = quick.ubObj != 0xFF ?
				SectorInvHostTakeAtCheck( quick.sX, quick.sY, quick.bZ, quick.uiSlot, quick.ubObj, quick.before.usItem,
					quick.before.ubNumberOfObjects, GroupsObjectHash( quick.before ), GroupsObjectHash( taken ), obj, sWhy ) :
				SectorInvHostTakeCheck( quick.sX, quick.sY, quick.bZ, quick.uiSlot, quick.before.usItem,
					quick.before.ubNumberOfObjects, GroupsObjectHash( quick.before ), ubTake, GroupsObjectHash( taken ), obj, sWhy );
			if ( !fOK )
				return PoolRefuses( sWhy.c_str() );
			a.pCursor = pMerc;
		}
		else if ( fCursor )
		{
			if ( gpItemPointer == NULL || !gpItemPointer->exists() )
				return FALSE;
			obj = *gpItemPointer;
			a.pCursor = gpItemPointerSoldier != NULL ? gpItemPointerSoldier : pMerc;
		}
		UINT16 usTgtItem = tgt.before.usItem;
		ControlApplying( +1 );
		BOOLEAN fDone;
		if ( tgt.fActive )
			fDone = SectorInvHostRun( tgt.sX, tgt.sY, tgt.bZ, tgt.uiSlot, tgt.before.usItem, tgt.before.ubNumberOfObjects, GroupsObjectHash( tgt.before ), 0,
				pSoldier, [&]( OBJECTTYPE *pEntry ) -> BOOLEAN
				{
					a.pTarget = pEntry;
					return HostRunOp( a, obj, sWhy, sHow );
				}, sWhy );
		else
			fDone = HostRunOp( a, obj, sWhy, sHow );
		a.pTarget = NULL;
		ControlApplying( -1 );
		if ( fDone && pQuickSrc != NULL )
		{
			if ( quick.ubObj != 0xFF )
				SectorInvHostApplyTakeAt( quick.sX, quick.sY, quick.bZ, quick.uiSlot, quick.ubObj );
			else
				SectorInvHostApplyTake( quick.sX, quick.sY, quick.bZ, quick.uiSlot, ubTake );
			// What stays in its slot as in the engine: the quick attach list's whole entry (popupCallbackItem: the stack is
			// the cursor for DoAttachment, then dropped), Ctrl+Shift's rest after some were placed (BeginInventoryPoolPtr).
			if ( obj.exists() && quick.ubObj == 0xFF && ( ( ubOp == INV_OP_ATTACH && ubFlag == 2 ) ||
				( ubOp == INV_OP_AUTOPLACE && ubFlag == 1 && obj.ubNumberOfObjects < ubTake ) ) )
			{
				SectorInvHostApplyPlace( quick.sX, quick.sY, quick.bZ, quick.uiSlot, obj, sSrcGrid, ubSrcLevel );
				obj.initialize();
			}
		}
		SectorInvHostPublish();
		Log( "host: my own %s on %s: %s%s%s", OpName( ubOp ), tgt.fActive ? ( "shared slot " + std::to_string( tgt.uiSlot ) + " (item " +
			std::to_string( usTgtItem ) + ")" ).c_str() : "my merc's item", fDone ? sHow.c_str() : "refused: ", fDone ? "" : sWhy.c_str(),
			pQuickSrc != NULL ? ( "; from shared slot " + std::to_string( quick.uiSlot ) ).c_str() : "" );
		if ( !fDone )
		{
			if ( !sWhy.empty() && sWhy != " " )
				ShowStatus( "Co-op: %s", sWhy.c_str() );
			return TRUE;
		}
		// My cursor, as the engine leaves it: the cursor's rest (its merc as before), or what the action put there (the
		// merc acted on: the box sets gpItemPointerSoldier = gpItemDescSoldier).
		if ( fCursor && pQuickSrc == NULL )
		{
			if ( obj.exists() )
				HostMapCursorSet( obj, gpItemPointerSoldier );
			else
			{
				MAPEndItemPointer();
				gHostPool.fActive = FALSE;
			}
		}
		else if ( obj.exists() )
		{
			HostMapCursorSet( obj, ( fMakes || ubOp == INV_OP_RELOAD ) ? pSoldier : pMerc );
			gHostPool.fActive = FALSE;
		}
		PanelsDirty( pSoldier );
		SectorInvViewDirty();
		// The box of that entry again on its new item, next frame (BoxRefresh: it points into my view, built again then;
		// not here: this may run inside a popup's own callback, which the box's close deletes).
		if ( tgt.fActive && InItemDescriptionBox() )
		{
			gBoxWait = BOX_WAIT();
			gBoxWait.fRefresh = TRUE;
			gBoxWait.fSector = TRUE;
			gBoxWait.usID = (UINT16)gpItemDescSoldier->ubID;
			gBoxWait.uiPool = tgt.uiSlot;
			gBoxWait.ubSub = gubItemDescStatusIndex;
		}
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Pick up

	struct PICKUP_ORDER			// host: a player merc's last pickup order (for "the item is gone")
	{
		INT32	sGridNo;
		BOOLEAN	fHadPool;
	};
	static std::map<UINT16, PICKUP_ORDER>	gPickupOrders;

	struct HOST_MENU				// host: a pickup menu a client's player has open
	{
		UINT8				ubPlayer;
		UINT32				uiUnique;
		UINT32				uiMenu;
		INT32				sGridNo;
		INT8				bZLevel;
		std::vector<UINT32>	items;		// host indices, in the menu's order
	};
	static std::map<UINT16, HOST_MENU>	gHostMenus;		// soldier -> its menu
	static UINT32						guiNextMenu = 1;
	static BOOLEAN						gfKeptDontCharge = FALSE;	// host: gfDontChargeAPsToPickup before a client's pickup

	struct CLIENT_MENU				// client: the host's menu shown here
	{
		BOOLEAN	fActive = FALSE;
		BOOLEAN	fAnswered = FALSE;
		UINT32	uiMenu = 0;
		UINT16	usID = 0;
		UINT32	uiUnique = 0;
		INT32	sGridNo = 0;
		INT8	bZLevel = 0;
	};
	static CLIENT_MENU	gClientMenu;

	struct HOST_STEAL				// host: a steal menu a client's player has open
	{
		UINT8				ubPlayer;
		UINT32				uiUnique;
		UINT32				uiMenu;
		UINT16				usTarget;
		UINT32				uiTargetUnique;
		std::vector<UINT8>	slots;		// the target's slots, in the menu's order
		std::vector<UINT32>	hashes;		// their objects when the menu was sent
	};
	static std::map<UINT16, HOST_STEAL>	gHostSteals;		// soldier -> its menu

	struct CLIENT_STEAL				// client: the host's steal menu shown here
	{
		BOOLEAN	fActive = FALSE;
		BOOLEAN	fAnswered = FALSE;
		UINT32	uiMenu = 0;
		UINT16	usID = 0;
		UINT32	uiUnique = 0;
	};
	static CLIENT_STEAL	gClientSteal;
	static void HostCloseSteal( UINT16 usID, const char *pWhy );
	static void ClientSendStealCancel( const char *pWhy );

	BOOLEAN SoldierPickup( SOLDIERTYPE *pSoldier, INT32 iItemIndex, INT32 sGridNo, INT8 bZLevel )
	{
		if ( !ControlHooksOn() || pSoldier == NULL || pSoldier->bTeam != OUR_TEAM )
			return FALSE;

		if ( IsHost() )
		{
			ITEM_POOL *pPool = NULL;
			PICKUP_ORDER order = { sGridNo, GetItemPool( sGridNo, &pPool, pSoldier->pathing.bLevel ) };
			gPickupOrders[ (UINT16)pSoldier->ubID ] = order;
			if ( ControlIsApplying() || ControlOwnerOf( pSoldier ) == LocalPlayerID() )
				return FALSE;
			// A client's merc outside its command: the arrival's new order (Overhead.cpp, real time, the item tile became
			// free). Its walk is that player's order (NewPath refuses a UI path for another player's merc otherwise).
			ControlApplying( +1 );
			SoldierPickupItem( pSoldier, iItemIndex, sGridNo, bZLevel );
			ControlApplying( -1 );
			return TRUE;
		}

		// Client.
		if ( ControlIsApplying() )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		UnSetUIBusy( pSoldier->ubID );		// the UI may have locked itself (Turn Based Input.cpp); the order's own lock follows at the send (ControlClientCommandSent)
		if ( SyncHoldsCommand( "CMD_PICKUP" ) )
			return TRUE;
		UINT32		uiHost = NO_HOST_ITEM;
		ITEM_POOL	*pPool = NULL;
		BOOLEAN		fInPool = FALSE;
		if ( iItemIndex >= 0 && GetItemPool( sGridNo, &pPool, pSoldier->pathing.bLevel ) )
			for ( ; pPool != NULL; pPool = pPool->pNext )
				fInPool |= ( pPool->iItemIndex == iItemIndex );
		if ( fInPool && !ItemsHostIndexOf( (UINT32)iItemIndex, uiHost ) )
		{
			Log( "client: CMD_PICKUP soldier %u at %d: item %d has no host index, not sent", (UINT16)pSoldier->ubID, sGridNo, iItemIndex );
			ShowStatus( "Co-op: that item is not paired with the host's; ask for the game again (/sync)." );
			return TRUE;
		}
		CoopWriter msg( COOP_MSG_CMD_PICKUP, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U32( uiHost );
		msg.U32( (UINT32)sGridNo );
		msg.U8( (UINT8)bZLevel );
		SendToHost( msg );
		Log( "client: CMD_PICKUP soldier %u (%s) at %d (item %d here, %d on the host, z %d)", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			sGridNo, fInPool ? iItemIndex : -1, uiHost == NO_HOST_ITEM ? -1 : (INT32)uiHost, bZLevel );
		return TRUE;
	}

	static BOOLEAN HostCmdPickup( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT32	uiHost = msg.U32();
		INT32	sGridNo = (INT32)msg.U32();
		INT8	bZLevel = (INT8)msg.U8();
		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) )
		{
			Log( "host: bad CMD_PICKUP from player %u", ubPlayer );
			sWhy = "The host could not read the pickup order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_PICKUP", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		Log( "host: CMD_PICKUP seq %u from player %u: soldier %u (%s) at %d, item %d, z %d, %s, ap %d", msg.Seq(), ubPlayer, usID,
			Name( pSoldier ).c_str(), sGridNo, uiHost == NO_HOST_ITEM ? -1 : (INT32)uiHost, bZLevel, ubTurnBased ? "turn-based" : "real time",
			pSoldier->bActionPoints );
		if ( ( ubTurnBased ? TRUE : FALSE ) != ControlInTurnBasedCombat() )
		{
			sWhy = ControlInTurnBasedCombat() ? "Combat started before the order reached the host. Order again."
				: "Combat ended before the order reached the host. Order again.";
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;
		if ( uiHost != NO_HOST_ITEM && !ItemExistsAtLocation( sGridNo, (INT32)uiHost, pSoldier->pathing.bLevel ) )
		{
			Log( "host: CMD_PICKUP soldier %u: item %u at %d is gone", usID, uiHost, sGridNo );
			sWhy = "The item is gone.";
			return FALSE;
		}
		// The UI's check before its order (Turn Based Input.cpp: UIOkForItemPickup, Handle UI.cpp): a way there and, in
		// turn-based combat, the action points; its lines are captured.
		if ( !UIOkForItemPickup( pSoldier, sGridNo ) )
			return FALSE;
		SoldierPickupItem( pSoldier, uiHost == NO_HOST_ITEM ? NOTHING : (INT32)uiHost, sGridNo, bZLevel );	// the hook runs it as a command
		Log( "host: CMD_PICKUP soldier %u run: pending action %u, to %d (now at %d)", usID, pSoldier->aiData.ubPendingAction,
			pSoldier->aiData.sPendingActionData2, pSoldier->sGridNo );
		return TRUE;
	}

	// Host: the menu HandleSoldierPickupItem would open, for a client's merc.
	// The away host ("those menus can be closed"): a menu for one of its
	// own mercs does not open while it is on its map screen or laptop; the merc moves again and a line says why.
	BOOLEAN HostAwayMenuRefused( SOLDIERTYPE *pSoldier, const char *pMenu )
	{
		if ( !IsHost() || pSoldier == NULL || ControlOwnerOf( pSoldier ) != LocalPlayerID() || !StrategicHostBackground() )
			return FALSE;
		pSoldier->flags.fPauseAllAnimation = FALSE;
		UnSetUIBusy( pSoldier->ubID );
		Log( "host: away, the %s menu of soldier %u not opened", pMenu, (UINT16)pSoldier->ubID );
		ShowStatus( "Co-op: a %s menu for one of your mercs did not open: you were away from tactical.", pMenu );
		return TRUE;
	}

	BOOLEAN PickupMenuToPlayer( SOLDIERTYPE *pSoldier, INT32 sGridNo, INT8 bZLevel )
	{
		if ( HostAwayMenuRefused( pSoldier, "pickup" ) )
			return TRUE;
		if ( !IsHost() || pSoldier == NULL || ControlOwnerOf( pSoldier ) == LocalPlayerID() )
			return FALSE;
		HOST_MENU m;
		m.ubPlayer = ControlOwnerOf( pSoldier );
		m.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		m.uiMenu = guiNextMenu++;
		m.sGridNo = sGridNo;
		m.bZLevel = bZLevel;
		ITEM_POOL *pPool = NULL;
		if ( GetItemPool( sGridNo, &pPool, pSoldier->pathing.bLevel ) )
			for ( ; pPool != NULL && m.items.size() < MAX_MENU_ITEMS; pPool = pPool->pNext )
				if ( ItemPoolOKForDisplay( pPool, bZLevel ) )
					m.items.push_back( (UINT32)pPool->iItemIndex );
		gHostMenus[ (UINT16)pSoldier->ubID ] = m;
		// InitializeItemPickupMenu unlocks the UI as the menu opens (UnSetUIBusy): the player's lock ends first.
		UnSetUIBusy( pSoldier->ubID );

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_PICKUP_MENU, uiSeq );
		msg.U16( pSoldier->ubID );
		msg.U32( m.uiUnique );
		msg.U32( m.uiMenu );
		msg.U32( (UINT32)sGridNo );
		msg.U8( (UINT8)bZLevel );
		msg.U8( (UINT8)m.items.size() );
		for ( size_t i = 0; i < m.items.size(); i++ )
			msg.U32( m.items[i] );
		SendToPlayer( m.ubPlayer, msg );
		Log( "host: seq %u PICKUP_MENU to player %u: soldier %u at %d (z %d), menu %u, %u items [%s]; the merc waits", uiSeq, m.ubPlayer,
			(UINT16)pSoldier->ubID, sGridNo, bZLevel, m.uiMenu, (UINT32)m.items.size(), ListText( m.items ).c_str() );
		return TRUE;
	}

	// Host: that soldier's menu closes without a choice (the merc moves again, as RemoveItemPickupMenu does it).
	static void HostCloseMenu( UINT16 usID, const char *pWhy )
	{
		std::map<UINT16, HOST_MENU>::iterator it = gHostMenus.find( usID );
		if ( it == gHostMenus.end() )
			return;
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, it->second.uiUnique );
		if ( pSoldier != NULL )
			pSoldier->flags.fPauseAllAnimation = FALSE;
		Log( "host: pickup menu %u of soldier %u closed: %s", it->second.uiMenu, usID, pWhy );
		gHostMenus.erase( it );
	}

	void ItemCmdsHostOtherCommand( UINT16 usCmd, UINT16 usID )
	{
		if ( usCmd == COOP_MSG_CMD_MODES )		// stealth, scope: no order that ends a menu
			return;
		if ( usCmd != COOP_MSG_CMD_PICKUP_CHOICE && usCmd != COOP_MSG_CMD_ITEM_MOVE &&		// an inventory move is no order for the merc
			usCmd != COOP_MSG_CMD_SECTOR_SORT && usCmd != COOP_MSG_CMD_SECTOR_FLAGS && usCmd != COOP_MSG_CMD_SECTOR_TEMPLATE )		// nor a sort, TAB or template in the sector inventory
			HostCloseMenu( usID, "a new order for that merc" );
		if ( usCmd != COOP_MSG_CMD_STEAL_CHOICE && usCmd != COOP_MSG_CMD_PICKUP_CHOICE && usCmd != COOP_MSG_CMD_ITEM_MOVE &&
			usCmd != COOP_MSG_CMD_SECTOR_SORT && usCmd != COOP_MSG_CMD_SECTOR_FLAGS && usCmd != COOP_MSG_CMD_SECTOR_TEMPLATE )
			HostCloseSteal( usID, "a new order for that merc" );
	}

	void ItemCmdsPlayerLeft( UINT8 ubPlayer )
	{
		SectorInvPlayerLeft( ubPlayer );
		std::vector<UINT16> ids;
		for ( std::map<UINT16, HOST_MENU>::iterator it = gHostMenus.begin(); it != gHostMenus.end(); ++it )
			if ( it->second.ubPlayer == ubPlayer )
				ids.push_back( it->first );
		for ( size_t i = 0; i < ids.size(); i++ )
			HostCloseMenu( ids[i], "the player left" );
		ids.clear();
		for ( std::map<UINT16, HOST_STEAL>::iterator it = gHostSteals.begin(); it != gHostSteals.end(); ++it )
			if ( it->second.ubPlayer == ubPlayer )
				ids.push_back( it->first );
		for ( size_t i = 0; i < ids.size(); i++ )
			HostCloseSteal( ids[i], "the player left" );
		HostHolderPlayerLeft( ubPlayer );
		TrapBoxPlayerLeft( ubPlayer );
	}

	static BOOLEAN HostCmdPickupChoice( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32				uiUnique = msg.U32();
		UINT32				uiMenu = msg.U32();
		UINT8				ubCount = msg.U8();
		std::vector<UINT32>	chosen;
		for ( UINT8 i = 0; i < ubCount; i++ )
			chosen.push_back( msg.U32() );
		if ( !msg.OK() )
		{
			Log( "host: bad CMD_PICKUP_CHOICE from player %u", ubPlayer );
			sWhy = "The host could not read the pickup menu's answer.";
			return FALSE;
		}
		std::map<UINT16, HOST_MENU>::iterator it = gHostMenus.find( usID );
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_PICKUP_CHOICE", sWhy );
		Log( "host: CMD_PICKUP_CHOICE seq %u from player %u: soldier %u menu %u: %u items [%s]", msg.Seq(), ubPlayer, usID, uiMenu, ubCount,
			ListText( chosen ).c_str() );
		if ( it == gHostMenus.end() || it->second.uiMenu != uiMenu || it->second.ubPlayer != ubPlayer )
		{
			if ( sWhy.empty() )
				sWhy = "That pickup menu is no longer open on the host.";
			return FALSE;
		}
		HOST_MENU m = it->second;
		gHostMenus.erase( it );
		if ( pSoldier == NULL )
			return FALSE;
		pSoldier->flags.fPauseAllAnimation = FALSE;		// RemoveItemPickupMenu: "Unfreese guy!"
		if ( ubCount == 0 )
		{
			Log( "host: pickup menu %u of soldier %u cancelled by the player", uiMenu, usID );
			return TRUE;
		}

		// ItemPickupOK -> SoldierGetItemFromWorld( ITEM_PICKUP_SELECTION ): the selection is by position among the items
		// it may pick up, in pool order, as it counts them now. Any chosen item still at the tile counts, also one that
		// came after the menu was sent (the client's menu is built again when its pool changes).
		std::set<UINT32> want( chosen.begin(), chosen.end() );
		std::vector<BOOLEAN>	select;
		UINT32					uiThere = 0, uiPoolBefore = 0, uiPoolAfter = 0;
		ITEM_POOL				*pPool = NULL;
		if ( GetItemPool( m.sGridNo, &pPool, pSoldier->pathing.bLevel ) )
		{
			for ( ; pPool != NULL; pPool = pPool->pNext )
			{
				uiPoolBefore++;
				if ( !ItemPoolOKForPickup( pSoldier, pPool, m.bZLevel ) )
					continue;
				BOOLEAN fWant = want.count( (UINT32)pPool->iItemIndex ) ? TRUE : FALSE;
				select.push_back( fWant );
				uiThere += fWant ? 1 : 0;
			}
		}
		if ( uiThere == 0 )
		{
			sWhy = "The items are gone.";
			return FALSE;
		}
		select.resize( select.size() + 64, FALSE );		// the engine reads on if items are added meanwhile (its own comment)
		INT16 sAPBefore = pSoldier->bActionPoints;
		ControlApplying( +1 );
		SoldierGetItemFromWorld( pSoldier, ITEM_PICKUP_SELECTION, m.sGridNo, m.bZLevel, select.data() );
		ControlApplying( -1 );
		if ( GetItemPool( m.sGridNo, &pPool, pSoldier->pathing.bLevel ) )
			for ( ; pPool != NULL; pPool = pPool->pNext )
				uiPoolAfter++;
		Log( "host: CMD_PICKUP_CHOICE soldier %u: took %u of the chosen %u at %d, pool %u -> %u items, ap %d -> %d", usID, uiThere,
			(UINT32)chosen.size(), m.sGridNo, uiPoolBefore, uiPoolAfter, sAPBefore, pSoldier->bActionPoints );
		if ( uiThere < chosen.size() )
			sWhy = std::to_string( chosen.size() - uiThere ) + " of the chosen items were gone.";
		return TRUE;
	}

	void PickupFoundNothing( SOLDIERTYPE *pSoldier, INT32 sGridNo )
	{
		if ( !IsHost() || !SessionIsConnected() || pSoldier == NULL )
			return;
		std::map<UINT16, PICKUP_ORDER>::iterator it = gPickupOrders.find( (UINT16)pSoldier->ubID );
		if ( it == gPickupOrders.end() )
			return;
		PICKUP_ORDER order = it->second;
		gPickupOrders.erase( it );
		if ( order.sGridNo != sGridNo || !order.fHadPool )
			return;
		Log( "host: pickup by soldier %u (%s) at %d: the item is gone (taken before it got there)", (UINT16)pSoldier->ubID,
			Name( pSoldier ).c_str(), sGridNo );
		SendNotice( ControlOwnerOf( pSoldier ), "%s: the item is gone.", Name( pSoldier ).c_str() );
	}

	// Host logic that would put an item onto the host player's cursor, for a client's merc:
	// that player's holder and cursor; if that player holds an item already, the ground (single player: the cursor is
	// busy, the item goes back to the ground).
	INT8 ItemToPlayerCursor( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, BOOLEAN fPickup )
	{
		if ( !IsHost() || !IsActive() || pSoldier == NULL || pObj == NULL || ControlOwnerOf( pSoldier ) == LocalPlayerID() )
			return 0;
		UINT8	ubPlayer = ControlOwnerOf( pSoldier );
		HOLDER	&h = gHolders[ ubPlayer ];
		if ( fPickup )
			gfDontChargeAPsToPickup = gfKeptDontCharge;		// "no AP for the next drop" is the host cursor's, not this one's
		if ( h.fActive )
		{
			Log( "host: soldier %u (%s) has no room for item %u, and player %u holds item %u: it goes to the ground", (UINT16)pSoldier->ubID,
				Name( pSoldier ).c_str(), pObj->usItem, ubPlayer, h.obj.usItem );
			SendNotice( ubPlayer, "%s has no room for it, and you hold an item: it stays on the ground.", Name( pSoldier ).c_str() );
			return 1;
		}
		h.fActive = TRUE;
		h.usID = (UINT16)pSoldier->ubID;
		h.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		h.ubLastSlot = 0xFF;
		h.obj = *pObj;
		Log( "host: soldier %u (%s) has no room for item %u x%u: to player %u's cursor (holder)", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			pObj->usItem, pObj->ubNumberOfObjects, ubPlayer );
		HostSendHolder( ubPlayer, 0, fPickup ? "no room after a pickup" : "an NPC gave it back" );
		return 2;
	}

	BOOLEAN PickupFromWorld( SOLDIERTYPE *pSoldier, INT32 iItemIndex, INT32 sGridNo, INT8 bZLevel, BOOLEAN *pfSelectionList )
	{
		if ( pSoldier == NULL || !ControlHooksOn() )
			return FALSE;
		if ( IsHost() )
		{
			gfKeptDontCharge = gfDontChargeAPsToPickup;
			return FALSE;
		}
		// Client: never here (it changes the world): the menu's answer goes to the host, anything else is refused.
		if ( gClientMenu.fActive && !gClientMenu.fAnswered && (UINT16)pSoldier->ubID == gClientMenu.usID &&
			iItemIndex == ITEM_PICKUP_SELECTION && pfSelectionList != NULL && sGridNo == gClientMenu.sGridNo )
		{
			// The menu's selection, by position among the items it lists (pool order; the menu counts the items
			// ItemPoolOKForDisplay shows, SoldierGetItemFromWorld those ItemPoolOKForPickup takes: the same for a merc).
			std::vector<UINT32>	hostItems, missing;
			ITEM_POOL			*pPool = NULL;
			INT32				cnt = 0;
			if ( GetItemPool( sGridNo, &pPool, pSoldier->pathing.bLevel ) )
			{
				for ( ; pPool != NULL; pPool = pPool->pNext )
				{
					if ( !ItemPoolOKForPickup( pSoldier, pPool, bZLevel ) )
						continue;
					if ( pfSelectionList[ cnt++ ] == 1 )
					{
						UINT32 uiHost;
						if ( ItemsHostIndexOf( (UINT32)pPool->iItemIndex, uiHost ) )
							hostItems.push_back( uiHost );
						else
							missing.push_back( (UINT32)pPool->iItemIndex );
					}
				}
			}
			CoopWriter msg( COOP_MSG_CMD_PICKUP_CHOICE, NextSeq() );
			msg.U16( pSoldier->ubID );
			msg.U32( pSoldier->uiUniqueSoldierIdValue );
			msg.U32( gClientMenu.uiMenu );
			msg.U8( (UINT8)hostItems.size() );
			for ( size_t i = 0; i < hostItems.size(); i++ )
				msg.U32( hostItems[i] );
			SendToHost( msg );
			gClientMenu.fAnswered = TRUE;
			Log( "client: CMD_PICKUP_CHOICE menu %u soldier %u: %u items [host %s]%s%s", gClientMenu.uiMenu, (UINT16)pSoldier->ubID,
				(UINT32)hostItems.size(), ListText( hostItems ).c_str(), missing.empty() ? "" : ", not paired here: ", ListText( missing ).c_str() );
			return TRUE;
		}
		if ( !ControlClientRefuses( pSoldier, "Picking up items that way" ) )
			Log( "client: SoldierGetItemFromWorld by soldier %u at %d skipped (host logic)", (UINT16)pSoldier->ubID, sGridNo );
		return TRUE;
	}

	static void ClientSendMenuCancel( UINT16 usID, UINT32 uiUnique, UINT32 uiMenu, const char *pWhy )
	{
		CoopWriter msg( COOP_MSG_CMD_PICKUP_CHOICE, NextSeq() );
		msg.U16( usID );
		msg.U32( uiUnique );
		msg.U32( uiMenu );
		msg.U8( 0 );
		SendToHost( msg );
		Log( "client: CMD_PICKUP_CHOICE menu %u soldier %u: cancel (%s)", uiMenu, usID, pWhy );
	}

	void PickupMenuClosed( SOLDIERTYPE *pSoldier )
	{
		if ( IsClient() && gClientSteal.fActive )		// a steal menu
		{
			if ( pSoldier != NULL && (UINT16)pSoldier->ubID == gClientSteal.usID && !gClientSteal.fAnswered )
				ClientSendStealCancel( "the menu closed" );
			gClientSteal.fActive = FALSE;
			return;
		}
		if ( !IsClient() || !gClientMenu.fActive )
			return;
		if ( pSoldier != NULL && (UINT16)pSoldier->ubID == gClientMenu.usID && !gClientMenu.fAnswered )
			ClientSendMenuCancel( gClientMenu.usID, gClientMenu.uiUnique, gClientMenu.uiMenu, "the menu closed" );
		gClientMenu.fActive = FALSE;
	}

	static void ClientApplyPickupMenu( CoopReader &msg )
	{
		UINT16				usID = msg.U16();
		UINT32				uiUnique = msg.U32();
		UINT32				uiMenu = msg.U32();
		INT32				sGridNo = (INT32)msg.U32();
		INT8				bZLevel = (INT8)msg.U8();
		UINT8				ubCount = msg.U8();
		std::vector<UINT32>	hostItems;
		for ( UINT8 i = 0; i < ubCount; i++ )
			hostItems.push_back( msg.U32() );
		if ( !msg.OK() || TileIsOutOfBounds( sGridNo ) )
		{
			Log( "client: seq %u bad PICKUP_MENU", msg.Seq() );
			return;
		}
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, uiUnique );
		std::string sNot;
		if ( pSoldier == NULL || ControlOwnerOf( pSoldier ) != LocalPlayerID() )
			sNot = "not my merc here";
		else if ( gfInItemPickupMenu )
			sNot = "another pickup menu is open";
		else if ( gpItemPointer != NULL )
			sNot = "an item is on my cursor";
		else if ( guiCurrentScreen != GAME_SCREEN )
			sNot = "not in tactical";
		ITEM_POOL *pPool = NULL;
		if ( sNot.empty() && !GetItemPool( sGridNo, &pPool, pSoldier->pathing.bLevel ) )
			sNot = "no items there here";
		std::vector<UINT32> mine;		// my pool's listed items, as host indices (-1: not paired)
		if ( sNot.empty() )
		{
			for ( ITEM_POOL *p = pPool; p != NULL; p = p->pNext )
			{
				UINT32 uiHost = NO_HOST_ITEM;
				if ( ItemPoolOKForDisplay( p, bZLevel ) )
				{
					ItemsHostIndexOf( (UINT32)p->iItemIndex, uiHost );
					mine.push_back( uiHost );
				}
			}
		}
		if ( sNot.empty() && !InitializeItemPickupMenu( pSoldier, sGridNo, pPool, 0, 0, bZLevel ) )
			sNot = "the menu could not open";
		if ( !sNot.empty() )
		{
			Log( "client: seq %u PICKUP_MENU menu %u soldier %u at %d: not opened (%s)", msg.Seq(), uiMenu, usID, sGridNo, sNot.c_str() );
			ClientSendMenuCancel( usID, uiUnique, uiMenu, sNot.c_str() );
			ShowStatus( "Co-op: the pickup menu could not open (%s).", sNot.c_str() );
			return;
		}
		// What HandleSoldierPickupItem does around the menu; the game runs on under it and the merc is not frozen
		guiPendingOverrideEvent = G_GETTINGITEM;
		gClientMenu.fActive = TRUE;
		gClientMenu.fAnswered = FALSE;
		gClientMenu.uiMenu = uiMenu;
		gClientMenu.usID = usID;
		gClientMenu.uiUnique = uiUnique;
		gClientMenu.sGridNo = sGridNo;
		gClientMenu.bZLevel = bZLevel;
		Log( "client: seq %u PICKUP_MENU menu %u soldier %u at %d (z %d): host items [%s], here [%s]%s: menu opened", msg.Seq(), uiMenu,
			usID, sGridNo, bZLevel, ListText( hostItems ).c_str(), ListText( mine ).c_str(), mine == hostItems ? "" : " (DIFFER)" );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Co-op does not pause: the pickup, steal and door menus stop
	// neither the clock nor the timers, and the merc is not frozen meanwhile. A pickup menu is built again when its
	// tile's pool changes (ItemPickupMenuPoolChanged, Interface Items.cpp), a door menu closes when its door is
	// swapped or deleted (DoorMenuStructureChanging, Interface.cpp); MenuWatch closes a menu whose merc died,
	// collapsed or moved, and a steal menu whose target died, moved away or whose listed items changed.
	//
	// Steal (the same decision: on clients too): the hand cursor's click on an enemy (or a teammate one may steal from;
	// HandleHandCursorClick, Turn Based Input.cpp) calls MercStealFromMerc; on a client that is CMD_STEAL. The host runs
	// the UI's checks (target flags, action points) and MercStealFromMerc: walk, the steal animation, at its code 485
	// UseHandToHand with its rolls. With two items or more StealItems opens the steal menu; for a client's merc the
	// host sends STEAL_MENU instead (the target's listed slots with their objects, kept with their hashes). The client
	// puts the objects into its copy of the target, opens the engine's menu over a pool of those slots, and its OK goes
	// back as CMD_STEAL_CHOICE (the chosen slots; none: cancel). The host takes the chosen slots that still hold the
	// same object (SoldierStealItemFromSoldier, as ItemPickupOK).

	BOOLEAN GameRunsUnderMenus()
	{
		return IsActive() ? TRUE : FALSE;
	}


	// The hand cursor's steal condition (HandleHandCursorClick, Turn Based Input.cpp:5853, with FindSoldierFromMouse's
	// flags, Soldier Find.cpp:128-154): an enemy not unconscious, or a teammate one may steal from.
	static BOOLEAN StealTargetOK( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget )
	{
		BOOLEAN fOwned = pTarget->bTeam == gbPlayerNum;
		BOOLEAN fEnemy = !fOwned && !pTarget->aiData.bNeutral && pTarget->bSide != gbPlayerNum;
		BOOLEAN fUnconscious = pTarget->stats.bLife < OKLIFE || pTarget->usSkillCooldown[ SOLDIER_COOLDOWN_CRYO ];
		return ( fEnemy && !fUnconscious ) || ( fOwned && AllowedToStealFromTeamMate( pSoldier->ubID, pTarget->ubID ) );
	}

	BOOLEAN StealOrder( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget )
	{
		if ( !ControlHooksOn() || pSoldier == NULL || pTarget == NULL || pSoldier->bTeam != OUR_TEAM || !IsClient() )
			return FALSE;
		if ( ControlIsApplying() )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			ControlShowRefused( pSoldier );
			return TRUE;
		}
		UnSetUIBusy( pSoldier->ubID );
		if ( SyncHoldsCommand( "CMD_STEAL" ) )
			return TRUE;
		CoopWriter msg( COOP_MSG_CMD_STEAL, NextSeq() );
		msg.U16( pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U8( ControlInTurnBasedCombat() ? 1 : 0 );
		msg.U16( pTarget->ubID );
		msg.U32( pTarget->uiUniqueSoldierIdValue );
		SendToHost( msg );
		Log( "client: CMD_STEAL soldier %u (%s) from soldier %u (%s) at %d", (UINT16)pSoldier->ubID, Name( pSoldier ).c_str(),
			(UINT16)pTarget->ubID, Name( pTarget ).c_str(), pTarget->sGridNo );
		return TRUE;
	}

	static BOOLEAN HostCmdSteal( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT8	ubTurnBased = msg.U8();
		UINT16	usTarget = msg.U16();
		UINT32	uiTargetUnique = msg.U32();
		if ( !msg.OK() )
		{
			Log( "host: bad CMD_STEAL from player %u", ubPlayer );
			sWhy = "The host could not read the steal order.";
			return FALSE;
		}
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_STEAL", sWhy );
		if ( pSoldier == NULL )
			return FALSE;
		SOLDIERTYPE *pTarget = WorldSoldier( usTarget, uiTargetUnique );
		Log( "host: CMD_STEAL seq %u from player %u: soldier %u (%s) from soldier %u (%s), %s, ap %d", msg.Seq(), ubPlayer, usID,
			Name( pSoldier ).c_str(), usTarget, pTarget != NULL ? Name( pTarget ).c_str() : "gone", ubTurnBased ? "turn-based" : "real time",
			pSoldier->bActionPoints );
		if ( ( ubTurnBased ? TRUE : FALSE ) != ControlInTurnBasedCombat() )
		{
			sWhy = ControlInTurnBasedCombat() ? "Combat started before the order reached the host. Order again."
				: "Combat ended before the order reached the host. Order again.";
			return FALSE;
		}
		sWhy = ControlTurnRefusal( pSoldier );
		if ( !sWhy.empty() )
			return FALSE;
		if ( pTarget == NULL || pTarget->stats.bLife == 0 )
		{
			sWhy = "The target is gone.";
			return FALSE;
		}
		if ( !StealTargetOK( pSoldier, pTarget ) )
		{
			sWhy = "You cannot steal from " + Name( pTarget ) + " now.";
			return FALSE;
		}
		// The UI's action point check (HandleHandCursorClick): to the tile next to the target, then the steal.
		INT32	sAdjusted;
		UINT8	ubDirection;
		INT32	sAction = FindAdjacentGridEx( pSoldier, pTarget->sGridNo, &ubDirection, &sAdjusted, TRUE, FALSE );
		if ( sAction == -1 )
			sAction = sAdjusted;
		if ( !EnoughPoints( pSoldier, GetAPsToStealItem( pSoldier, pTarget, sAction ), 0, TRUE ) )
		{
			sWhy = Name( pSoldier ) + ": not enough action points.";
			return FALSE;
		}
		ControlApplying( +1 );
		MercStealFromMerc( pSoldier, pTarget );
		ControlApplying( -1 );
		Log( "host: CMD_STEAL soldier %u run: pending action %u, to %d (now at %d)", usID, pSoldier->aiData.ubPendingAction, sAction,
			pSoldier->sGridNo );
		return TRUE;
	}

	BOOLEAN StealMenuToPlayer( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pOpponent, TAG_ITEM_POOL *pItemPool )
	{
		if ( !IsHost() || !IsActive() || pSoldier == NULL || pOpponent == NULL || pSoldier->bTeam != OUR_TEAM ||
			ControlOwnerOf( pSoldier ) == LocalPlayerID() )
		{
			if ( pItemPool == NULL || !HostAwayMenuRefused( pSoldier, "steal" ) )
				return FALSE;
			DeletePool( pItemPool );		// the menu would have freed it
			return TRUE;
		}
		HOST_STEAL s;
		s.ubPlayer = ControlOwnerOf( pSoldier );
		s.uiUnique = pSoldier->uiUniqueSoldierIdValue;
		s.uiMenu = guiNextMenu++;
		s.usTarget = (UINT16)pOpponent->ubID;
		s.uiTargetUnique = pOpponent->uiUniqueSoldierIdValue;
		std::vector< std::vector<UINT8> > objects;
		for ( ITEM_POOL *p = pItemPool; p != NULL && s.slots.size() < MAX_MENU_ITEMS; p = p->pNext )
		{
			std::vector<UINT8> data;
			if ( !SyncObjectToBytes( pOpponent->inv[ p->iItemIndex ], data ) )
			{
				Log( "host: steal menu: slot %d of soldier %u could not be written; left out", p->iItemIndex, s.usTarget );
				continue;
			}
			s.slots.push_back( (UINT8)p->iItemIndex );
			s.hashes.push_back( GroupsObjectHash( pOpponent->inv[ p->iItemIndex ] ) );
			objects.push_back( data );
		}
		DeletePool( pItemPool );
		gHostSteals[ (UINT16)pSoldier->ubID ] = s;
		UnSetUIBusy( pSoldier->ubID );		// as InitializeStealItemPickupMenu

		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_STEAL_MENU, uiSeq );
		msg.U16( pSoldier->ubID );
		msg.U32( s.uiUnique );
		msg.U32( s.uiMenu );
		msg.U16( s.usTarget );
		msg.U32( s.uiTargetUnique );
		msg.U8( (UINT8)s.slots.size() );
		for ( size_t i = 0; i < s.slots.size(); i++ )
		{
			msg.U8( s.slots[i] );
			msg.Bytes( objects[i].data(), (UINT32)objects[i].size() );
		}
		SendToPlayer( s.ubPlayer, msg );
		Log( "host: seq %u STEAL_MENU to player %u: soldier %u from soldier %u, menu %u, %u slots", uiSeq, s.ubPlayer,
			(UINT16)pSoldier->ubID, s.usTarget, s.uiMenu, (UINT32)s.slots.size() );
		return TRUE;
	}

	static void HostCloseSteal( UINT16 usID, const char *pWhy )
	{
		std::map<UINT16, HOST_STEAL>::iterator it = gHostSteals.find( usID );
		if ( it == gHostSteals.end() )
			return;
		Log( "host: steal menu %u of soldier %u closed: %s", it->second.uiMenu, usID, pWhy );
		SOLDIERTYPE *pSoldier = WorldSoldier( usID, it->second.uiUnique );
		if ( pSoldier != NULL )
			pSoldier->usSoldierFlagMask &= ~SOLDIER_ACCESSTEAMMEMBER;		// RemoveItemPickupMenu's, for the menu that was the client's
		gHostSteals.erase( it );
	}

	static BOOLEAN HostCmdStealChoice( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32				uiUnique = msg.U32();
		UINT32				uiMenu = msg.U32();
		UINT8				ubCount = msg.U8();
		std::vector<UINT8>	chosen;
		for ( UINT8 i = 0; i < ubCount; i++ )
			chosen.push_back( msg.U8() );
		if ( !msg.OK() )
		{
			Log( "host: bad CMD_STEAL_CHOICE from player %u", ubPlayer );
			sWhy = "The host could not read the steal menu's answer.";
			return FALSE;
		}
		std::map<UINT16, HOST_STEAL>::iterator it = gHostSteals.find( usID );
		SOLDIERTYPE *pSoldier = ControlCommandSoldier( ubPlayer, usID, uiUnique, "CMD_STEAL_CHOICE", sWhy );
		Log( "host: CMD_STEAL_CHOICE seq %u from player %u: soldier %u menu %u: %u slots", msg.Seq(), ubPlayer, usID, uiMenu, ubCount );
		if ( it == gHostSteals.end() || it->second.uiMenu != uiMenu || it->second.ubPlayer != ubPlayer )
		{
			if ( sWhy.empty() )
				sWhy = "That steal menu is no longer open on the host.";
			return FALSE;
		}
		HOST_STEAL s = it->second;
		gHostSteals.erase( it );
		if ( pSoldier == NULL )
			return FALSE;
		pSoldier->usSoldierFlagMask &= ~SOLDIER_ACCESSTEAMMEMBER;		// RemoveItemPickupMenu's, for the menu that was the client's
		if ( ubCount == 0 )
		{
			Log( "host: steal menu %u of soldier %u cancelled by the player", uiMenu, usID );
			return TRUE;
		}
		SOLDIERTYPE *pOpponent = WorldSoldier( s.usTarget, s.uiTargetUnique );
		if ( pOpponent == NULL || pOpponent->stats.bLife == 0 )
		{
			sWhy = "The target is gone.";
			return FALSE;
		}
		if ( pOpponent->pathing.bLevel != pSoldier->pathing.bLevel || PythSpacesAway( pSoldier->sGridNo, pOpponent->sGridNo ) > 1 )
		{
			sWhy = Name( pOpponent ) + " moved away.";
			return FALSE;
		}
		// A pool of the chosen slots that still hold the object the menu showed (the menu's own pool kind: slot indices).
		ITEM_POOL	*pPool = NULL, *pLast = NULL;
		UINT32		uiTaken = 0;
		for ( size_t i = 0; i < chosen.size(); i++ )
		{
			std::vector<UINT8>::iterator f = std::find( s.slots.begin(), s.slots.end(), chosen[i] );
			if ( f == s.slots.end() || chosen[i] >= pOpponent->inv.size() )
				continue;
			if ( GroupsObjectHash( pOpponent->inv[ chosen[i] ] ) != s.hashes[ f - s.slots.begin() ] )
				continue;
			ITEM_POOL *p = (ITEM_POOL *)MemAlloc( sizeof( ITEM_POOL ) );
			memset( p, 0, sizeof( ITEM_POOL ) );
			p->iItemIndex = chosen[i];
			p->pPrev = pLast;
			if ( pLast != NULL )
				pLast->pNext = p;
			else
				pPool = p;
			pLast = p;
			uiTaken++;
		}
		if ( uiTaken == 0 )
		{
			sWhy = "The items changed.";
			return FALSE;
		}
		// ItemPickupOK's steal branch.
		UINT16	usLastItem = pOpponent->inv[ HANDPOS ].usItem;
		INT16	sAPBefore = pSoldier->bActionPoints;
		ControlApplying( +1 );
		SoldierStealItemFromSoldier( pSoldier, pOpponent, pPool, ITEM_PICKUP_ACTION_ALL, pOpponent->sGridNo, pOpponent->pathing.bLevel, NULL );
		ControlApplying( -1 );
		DeletePool( pPool );
		if ( !pOpponent->inv[ HANDPOS ].exists() && usLastItem != NOTHING )
			pOpponent->ReLoadSoldierAnimationDueToHandItemChange( usLastItem, NOTHING );
		Log( "host: CMD_STEAL_CHOICE soldier %u: took %u of the chosen %u from soldier %u, ap %d -> %d", usID, uiTaken, (UINT32)chosen.size(),
			s.usTarget, sAPBefore, pSoldier->bActionPoints );
		if ( uiTaken < chosen.size() )
			sWhy = std::to_string( chosen.size() - uiTaken ) + " of the chosen items had changed.";
		return TRUE;
	}

	BOOLEAN StealChoice( SOLDIERTYPE *pSoldier, TAG_ITEM_POOL *pItemPool, BOOLEAN *pfSelectionList )
	{
		if ( !IsClient() || !gClientSteal.fActive || gClientSteal.fAnswered || pSoldier == NULL || (UINT16)pSoldier->ubID != gClientSteal.usID )
			return FALSE;
		std::vector<UINT8> chosen;
		INT32 cnt = 0;
		for ( ITEM_POOL *p = pItemPool; p != NULL; p = p->pNext, cnt++ )
			if ( pfSelectionList != NULL && pfSelectionList[ cnt ] )
				chosen.push_back( (UINT8)p->iItemIndex );
		CoopWriter msg( COOP_MSG_CMD_STEAL_CHOICE, NextSeq() );
		msg.U16( gClientSteal.usID );
		msg.U32( gClientSteal.uiUnique );
		msg.U32( gClientSteal.uiMenu );
		msg.U8( (UINT8)chosen.size() );
		for ( size_t i = 0; i < chosen.size(); i++ )
			msg.U8( chosen[i] );
		SendToHost( msg );
		gClientSteal.fAnswered = TRUE;
		Log( "client: CMD_STEAL_CHOICE menu %u soldier %u: %u slots", gClientSteal.uiMenu, gClientSteal.usID, (UINT32)chosen.size() );
		return TRUE;
	}

	static void ClientSendStealCancel( const char *pWhy )
	{
		CoopWriter msg( COOP_MSG_CMD_STEAL_CHOICE, NextSeq() );
		msg.U16( gClientSteal.usID );
		msg.U32( gClientSteal.uiUnique );
		msg.U32( gClientSteal.uiMenu );
		msg.U8( 0 );
		SendToHost( msg );
		gClientSteal.fAnswered = TRUE;
		Log( "client: CMD_STEAL_CHOICE menu %u soldier %u: cancel (%s)", gClientSteal.uiMenu, gClientSteal.usID, pWhy );
	}

	static void ClientApplyStealMenu( CoopReader &msg )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT32	uiMenu = msg.U32();
		UINT16	usTarget = msg.U16();
		UINT32	uiTargetUnique = msg.U32();
		UINT8	ubCount = msg.U8();
		std::vector<UINT8>		slots;
		std::vector<OBJECTTYPE>	objects;
		BOOLEAN					fRead = TRUE;
		for ( UINT8 i = 0; i < ubCount && msg.OK(); i++ )
		{
			slots.push_back( msg.U8() );
			UINT32		uiLength = 0;
			const UINT8	*pData = msg.Bytes( uiLength, 1 << 20 );
			OBJECTTYPE	obj;
			if ( pData == NULL || !SyncObjectFromBytes( pData, uiLength, obj ) )
				fRead = FALSE;
			objects.push_back( obj );
		}
		if ( !msg.OK() || !fRead )
		{
			Log( "client: seq %u bad STEAL_MENU", msg.Seq() );
			return;
		}
		SOLDIERTYPE	*pSoldier = WorldSoldier( usID, uiUnique );
		SOLDIERTYPE	*pOpponent = WorldSoldier( usTarget, uiTargetUnique );
		std::string	sNot;
		if ( pSoldier == NULL || pOpponent == NULL )
			sNot = "a soldier is not here";
		else if ( gfInItemPickupMenu )
			sNot = "another item menu is open";
		else if ( slots.size() < 2 )
			sNot = "no items listed";
		gClientSteal.fActive = TRUE;		// for the cancel below and the menu's answer
		gClientSteal.fAnswered = FALSE;
		gClientSteal.uiMenu = uiMenu;
		gClientSteal.usID = usID;
		gClientSteal.uiUnique = uiUnique;
		if ( !sNot.empty() )
		{
			Log( "client: seq %u STEAL_MENU menu %u soldier %u: not opened (%s)", msg.Seq(), uiMenu, usID, sNot.c_str() );
			ClientSendStealCancel( sNot.c_str() );
			gClientSteal.fActive = FALSE;
			ShowStatus( "Co-op: the steal menu could not open (%s).", sNot.c_str() );
			return;
		}
		// The host's objects in my copy of the target (the menu shows its slots), and a pool of those slots.
		ITEM_POOL *pPool = NULL, *pLast = NULL;
		for ( size_t i = 0; i < slots.size(); i++ )
		{
			if ( slots[i] >= pOpponent->inv.size() )
				continue;
			pOpponent->inv[ slots[i] ] = objects[i];
			ITEM_POOL *p = (ITEM_POOL *)MemAlloc( sizeof( ITEM_POOL ) );
			memset( p, 0, sizeof( ITEM_POOL ) );
			p->iItemIndex = slots[i];
			p->pPrev = pLast;
			if ( pLast != NULL )
				pLast->pNext = p;
			else
				pPool = p;
			pLast = p;
		}
		InitializeStealItemPickupMenu( pSoldier, pOpponent, pPool, (UINT8)slots.size() );
		guiPendingOverrideEvent = G_GETTINGITEM;
		Log( "client: seq %u STEAL_MENU menu %u soldier %u from soldier %u: %u slots: menu opened", msg.Seq(), uiMenu, usID, usTarget,
			(UINT32)slots.size() );
	}

	// Every frame from ItemCmdsUpdate (host and client): an open pickup or steal menu whose merc died, collapsed or
	// moved closes as its Cancel does; a steal menu also when its target died, moved away or its listed items changed.
	struct MENU_WATCH
	{
		BOOLEAN								fSeen = FALSE;
		SOLDIERTYPE							*pSoldier = NULL;
		SOLDIERTYPE							*pOpponent = NULL;
		INT32								sMercGridNo = 0;
		std::vector< std::pair<INT32, UINT32> >	slots;		// steal menu: the target's listed slots and their objects
	};
	static MENU_WATCH	gMenuWatch;

	struct DOOR_WATCH
	{
		BOOLEAN		fSeen = FALSE;
		SOLDIERTYPE	*pSoldier = NULL;
		INT32		sMercGridNo = 0;
	};
	static DOOR_WATCH	gDoorWatch;

	// The door menu the same way: its merc down or moved (a blast at the door) closes it as Cancel.
	// The door itself is watched by the engine (DoorMenuStructureChanging: opened, closed or destroyed).
	static void DoorMenuWatch()
	{
		SOLDIERTYPE *pSoldier = NULL;
		if ( !GameRunsUnderMenus() || !DoorMenuSoldier( &pSoldier ) || pSoldier == NULL )
		{
			gDoorWatch.fSeen = FALSE;
			return;
		}
		if ( !gDoorWatch.fSeen || gDoorWatch.pSoldier != pSoldier )
		{
			gDoorWatch.fSeen = TRUE;
			gDoorWatch.pSoldier = pSoldier;
			gDoorWatch.sMercGridNo = pSoldier->sGridNo;
			return;
		}
		std::string sWhy;
		if ( !pSoldier->bActive || pSoldier->stats.bLife < OKLIFE || pSoldier->bCollapsed )
			sWhy = Name( pSoldier ) + " is down";
		else if ( pSoldier->sGridNo != gDoorWatch.sMercGridNo )
			sWhy = Name( pSoldier ) + " moved";
		if ( sWhy.empty() )
			return;
		Log( "%s: the door menu of soldier %u closes: %s", IsHost() ? "host" : "client", (UINT16)pSoldier->ubID, sWhy.c_str() );
		ShowStatus( "The door menu closed: %s.", sWhy.c_str() );
		gDoorWatch.fSeen = FALSE;
		CancelOpenDoorMenu();		// HandleOpenDoorMenu pops it down (a client's cancel goes to the host: DoorMenuClosed)
	}

	static void MenuWatch()
	{
		DoorMenuWatch();
		SOLDIERTYPE	*pSoldier = NULL, *pOpponent = NULL;
		INT32		sGridNo = 0;
		ITEM_POOL	*pPool = NULL;
		if ( !GameRunsUnderMenus() || !ItemPickupMenuState( &pSoldier, &sGridNo, &pOpponent, &pPool ) || pSoldier == NULL )
		{
			gMenuWatch.fSeen = FALSE;
			return;
		}
		if ( !gMenuWatch.fSeen || gMenuWatch.pSoldier != pSoldier || gMenuWatch.pOpponent != pOpponent )
		{
			gMenuWatch.fSeen = TRUE;
			gMenuWatch.pSoldier = pSoldier;
			gMenuWatch.pOpponent = pOpponent;
			gMenuWatch.sMercGridNo = pSoldier->sGridNo;
			gMenuWatch.slots.clear();
			if ( pOpponent != NULL )
				for ( ITEM_POOL *p = pPool; p != NULL; p = p->pNext )
					gMenuWatch.slots.push_back( std::make_pair( p->iItemIndex, GroupsObjectHash( pOpponent->inv[ p->iItemIndex ] ) ) );
			return;
		}
		std::string sWhy;
		if ( !pSoldier->bActive || pSoldier->stats.bLife < OKLIFE || pSoldier->bCollapsed )
			sWhy = Name( pSoldier ) + " is down";
		else if ( pSoldier->sGridNo != gMenuWatch.sMercGridNo )
			sWhy = Name( pSoldier ) + " moved";
		else if ( pOpponent != NULL )
		{
			if ( !pOpponent->bActive || pOpponent->stats.bLife == 0 )
				sWhy = Name( pOpponent ) + " died";
			else if ( pOpponent->pathing.bLevel != pSoldier->pathing.bLevel || PythSpacesAway( pSoldier->sGridNo, pOpponent->sGridNo ) > 1 )
				sWhy = Name( pOpponent ) + " moved away";
			else
				for ( size_t i = 0; i < gMenuWatch.slots.size() && sWhy.empty(); i++ )
					if ( GroupsObjectHash( pOpponent->inv[ gMenuWatch.slots[i].first ] ) != gMenuWatch.slots[i].second )
						sWhy = Name( pOpponent ) + "'s items changed";
		}
		if ( sWhy.empty() )
			return;
		Log( "%s: the %s menu of soldier %u closes: %s", IsHost() ? "host" : "client", pOpponent != NULL ? "steal" : "pickup",
			(UINT16)pSoldier->ubID, sWhy.c_str() );
		ShowStatus( "The %s menu closed: %s.", pOpponent != NULL ? "steal" : "pickup", sWhy.c_str() );
		gMenuWatch.fSeen = FALSE;
		ItemPickupMenuCancelNow();
	}

	BOOLEAN ItemCmdsClientApply( CoopReader &msg )
	{
		if ( msg.Type() == COOP_MSG_HOLDER )
		{
			ClientApplyHolder( msg );
			return TRUE;
		}
		if ( msg.Type() == COOP_MSG_STEAL_MENU )
		{
			ClientApplyStealMenu( msg );
			return TRUE;
		}
		if ( msg.Type() != COOP_MSG_PICKUP_MENU )
			return FALSE;
		ClientApplyPickupMenu( msg );
		return TRUE;
	}

	void ItemCmdsClientResult( UINT16 usCmd, UINT16 usID, BOOLEAN fDone, UINT32 uiOrder )
	{
		if ( !fDone && usCmd == COOP_MSG_CMD_PICKUP && usID < TOTAL_SOLDIERS )
			UnSetUIBusy( usID );
		// a refused move left a sector item on my cursor (a swap's item, taken from a slot the host did not
		// change): it stays in the host's list; my cursor's copy ends, the view is built again.
		if ( !fDone && usCmd == COOP_MSG_CMD_ITEM_MOVE && gPool.fActive && gpItemPointer != NULL && gpItemPointerSoldier == NULL )
		{
			Log( "client: my item move was refused: the sector item %u on my cursor ends (the host's list keeps it)", gpItemPointer->usItem );
			gPool.fActive = FALSE;
			CursorEnd();
			SectorInvViewDirty();
		}
		// A refused drop, give or throw: the host's early refusals (an unreadable order, a soldier no longer mine) send
		// no SLOT, so the slot stops counting as before the drag here; the desync check repairs it if it differs.
		// The entries of exactly that command (a refusal before the command's own code, e.g. too many held orders, sends
		// no SLOT; a later answer SLOT then finds no entry and applies).
		if ( !fDone && usCmd == COOP_MSG_CMD_ITEM_OP && gBoxWait.fActive && usID == gBoxWait.usID )
		{
			gBoxWait.fActive = FALSE;		// the box shows the item as it is
			gBoxWait.fRefresh = TRUE;
		}
		// a sector entry's box: the command's result (its SECTOR_LIST came first) answers it.
		if ( usCmd == COOP_MSG_CMD_ITEM_OP && gBoxWait.fActive && gBoxWait.fSector )
		{
			gBoxWait.fActive = FALSE;
			gBoxWait.fRefresh = TRUE;
		}
		if ( !fDone && ( usCmd == COOP_MSG_CMD_ITEM_DROP || usCmd == COOP_MSG_CMD_ITEM_GIVE || usCmd == COOP_MSG_CMD_THROW ||
			usCmd == COOP_MSG_CMD_ITEM_MOVE || usCmd == COOP_MSG_CMD_ITEM_OP ) )
		{
			for ( size_t i = gInFlight.size(); i-- > 0; )
				if ( gInFlight[i].uiCmdSeq == uiOrder )
					gInFlight.erase( gInFlight.begin() + i );
		}
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Sync load (client)

	void ItemCmdsClientBeforeLoad()
	{
		if ( !IsClient() )
			return;
		TrapBoxClientBeforeLoad();		// waiting trap boxes drop
		BoxesBeforeLoad();				// boxes waiting for a free screen drop
		if ( gfInItemPickupMenu )
		{
			Log( "client: the pickup menu closes (the host's game loads)" );
			if ( gpSMCurrentMerc != NULL )
				ItemPickupMenuCancelNow();		// a host menu not answered is cancelled (PickupMenuClosed); a steal menu's pool freed
			else if ( gClientMenu.fActive && !gClientMenu.fAnswered )
				ClientSendMenuCancel( gClientMenu.usID, gClientMenu.uiUnique, gClientMenu.uiMenu, "the host's game loads" );
			else if ( gClientSteal.fActive && !gClientSteal.fAnswered )
				ClientSendStealCancel( "the host's game loads" );
		}
		gClientMenu.fActive = FALSE;
		gClientSteal.fActive = FALSE;
		if ( gpItemPointer != NULL )
		{
			Log( "client: my drag of item %u (soldier %d slot %d) dropped: the host's game loads with its inventory", gpItemPointer->usItem,
				gpItemPointerSoldier != NULL ? (INT32)(UINT16)gpItemPointerSoldier->ubID : -1, gbItemPointerSrcSlot );
			CursorEnd();
			gfDontChargeAPsToPickup = FALSE;
		}
		gDrag.fActive = FALSE;
		gPool.fActive = FALSE;
		gfPoolBeginPending = FALSE;
		gfKeyBeginPending = FALSE;
		gBoxWait = BOX_WAIT();		// the load closes the box
		ControlClientUILockEnds( "a sync load" );
		SectorInvViewDirty();		// an open sector inventory is built again
		gInFlight.clear();		// the load brings the host's inventory
		// the cursor ended above; the host sends its holder again after the sync's begin (kept: applied after the
		// load). Answers to my moves from before the save are not replayed: none is awaited any more.
		gHolder.fActive = FALSE;
		gPlace.fValid = FALSE;
		guiLastMoveAnswered = guiLastMoveSeq;
	}

	BOOLEAN ClientSkipsSavedCursor( UINT16 usItem, BOOLEAN fActive )
	{
		if ( !IsClient() || !SessionIsConnected() )
			return FALSE;
		Log( "client: sync load: the save's item cursor not taken (item %u, %s on the host); mine %s", usItem, fActive ? "active" : "not active",
			gpItemPointer != NULL ? "ends" : "was empty" );
		gDrag.fActive = FALSE;
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// the sector inventory's sort buttons and TAB flags as host commands. CMD_SECTOR_SORT: soldier,
	// unique, sector x, y, z, the button (SORT_*), the player's filter (guiMapInventoryFilter: a sort changes only what
	// that player sees, as single player's filtered stash). CMD_SECTOR_FLAGS: soldier (the
	// selected merc or 0xFFFF; single player needs none), sector, the shared slot, its entry hash, Ctrl.

	// The merc a sort runs as: in that sector, where the sector inventory can be used; another player's under the rule
	// of moving the same items by hand (ControlMapItemsRefusal; e.g. a client without own mercs).
	static std::string HostSortMercRefusal( UINT8 ubPlayer, SOLDIERTYPE *pMerc, INT16 sX, INT16 sY, INT8 bZ )
	{
		if ( pMerc == NULL )
			return "That merc is not in the host's game.";
		std::string sWhy = ControlMapItemsRefusal( pMerc, ubPlayer );
		if ( !sWhy.empty() )
			return sWhy;
		return IsLoadedSector( sX, sY, bZ ) ? HostSectorRefusal( pMerc ) : HostOtherSectorRefusal( pMerc, sX, sY, bZ );
	}

	std::string ItemCmdsSectorRefusal( UINT8 ubPlayer, SOLDIERTYPE *pMerc, INT16 sX, INT16 sY, INT8 bZ )
	{
		return HostSortMercRefusal( ubPlayer, pMerc, sX, sY, bZ );
	}

	static BOOLEAN HostSectorSortRun( UINT8 ubPlayer, SOLDIERTYPE *pMerc, INT16 sX, INT16 sY, INT8 bZ, UINT8 ubOp, UINT32 uiFilter, std::string &sWhy )
	{
		sWhy = HostSortMercRefusal( ubPlayer, pMerc, sX, sY, bZ );
		if ( !sWhy.empty() && pMerc != NULL && ControlOwnerOf( pMerc ) != ubPlayer )
		{
			// Another player's merc selected and not free now: the sort runs as one of the player's own mercs that can use
			// this sector's inventory; refused (with the first reason) only if there is none.
			for ( UINT16 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
			{
				SOLDIERTYPE *pOwn = MercPtrs[ i ];
				if ( pOwn == NULL || !pOwn->bActive || ControlOwnerOf( pOwn ) != ubPlayer || !HostSortMercRefusal( ubPlayer, pOwn, sX, sY, bZ ).empty() )
					continue;
				Log( "host: sector sort (button %u) for player %u: %s selected is not theirs, runs as %s", ubOp, ubPlayer,
					WideToUtf8( pMerc->GetName() ).c_str(), WideToUtf8( pOwn->GetName() ).c_str() );
				pMerc = pOwn;
				sWhy.clear();
				break;
			}
		}
		if ( sWhy.empty() && !SectorInvHostSort( sX, sY, bZ, ubOp, uiFilter, pMerc, sWhy ) && sWhy.empty() )
			sWhy = "The host could not sort that sector.";
		if ( !sWhy.empty() )
			Log( "host: sector sort (button %u) for player %u refused: %s", ubOp, ubPlayer, sWhy.c_str() );
		SectorInvHostPublish();
		return sWhy.empty();
	}

	static BOOLEAN HostCmdSectorSort( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT8	ubOp = msg.U8();
		UINT32	uiFilter = msg.U32();
		if ( !msg.OK() || ubOp >= SORT_OPS )
		{
			Log( "host: bad CMD_SECTOR_SORT from player %u", ubPlayer );
			sWhy = "The host could not read the sort order.";
			return FALSE;
		}
		Log( "host: seq %u CMD_SECTOR_SORT from player %u: %d,%d,%d button %u, soldier %u, filter %08x", msg.Seq(), ubPlayer, sX, sY, bZ, ubOp,
			usID, uiFilter );
		return HostSectorSortRun( ubPlayer, TeamMerc( usID, uiUnique ), sX, sY, bZ, ubOp, uiFilter, sWhy );
	}

	static BOOLEAN HostCmdSectorFlags( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT32	uiSlot = msg.U32();
		UINT32	uiHash = msg.U32();
		UINT8	ubCtrl = msg.U8();
		if ( !msg.OK() )
		{
			Log( "host: bad CMD_SECTOR_FLAGS from player %u", ubPlayer );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		Log( "host: seq %u CMD_SECTOR_FLAGS from player %u: %d,%d,%d slot %u, %s", msg.Seq(), ubPlayer, sX, sY, bZ, uiSlot, ubCtrl ? "Ctrl+TAB" : "TAB" );
		BOOLEAN fDone = SectorInvHostTabFlags( sX, sY, bZ, uiSlot, uiHash, ubCtrl != 0, sWhy );
		SectorInvHostPublish();
		return fDone;
	}

	// CMD_SECTOR_TEMPLATE: soldier, unique, sector x, y, z, the player's filter, the template
	// (ApplyEquipmentTemplateFlat's list: count, then the words). ReadEquipmentTable's checks (the merc in that sector,
	// no combat or enemies), then the template on a working copy of the entries the player's filter shows (the engine's
	// stash is that player's view), as that merc; the merc's slots go out as SLOT, the lines (szGearTemplateText) to the
	// player (the command's capture).
	static BOOLEAN HostSectorTemplateRun( UINT8 ubPlayer, SOLDIERTYPE *pMerc, INT16 sX, INT16 sY, INT8 bZ, UINT32 uiFilter,
		const std::vector<UINT16> &flat, std::string &sWhy )
	{
		if ( pMerc == NULL )
			sWhy = "That merc is not in the host's game.";
		else if ( ControlOwnerOf( pMerc ) != ubPlayer )
			sWhy = "That is not your merc.";
		else if ( pMerc->sSectorX != sX || pMerc->sSectorY != sY || pMerc->bSectorZ != bZ || pMerc->flags.fBetweenSectors )
			sWhy = "That merc is not in this sector.";		// ReadEquipmentTable's szGearTemplateText[3]
		else if ( ( gTacticalStatus.uiFlags & INCOMBAT ) || gTacticalStatus.fEnemyInSector )
			sWhy = WideToUtf8( szGearTemplateText[ 1 ] );
		if ( sWhy.empty() )
			sWhy = IsLoadedSector( sX, sY, bZ ) ? HostSectorRefusal( pMerc ) : HostOtherSectorRefusal( pMerc, sX, sY, bZ );
		if ( !sWhy.empty() )
			return FALSE;
		// The engine's template code uses gItemPointer as its scratch object: my own cursor's item is kept around it.
		OBJECTTYPE	savedCursor = gItemPointer;
		BOOLEAN		fRead = TRUE;
		ControlApplying( +1 );
		BOOLEAN fDone = SectorInvHostRun( sX, sY, bZ, 0xFFFFFFFF, 0, 0, 0, uiFilter, pMerc, [&]( OBJECTTYPE * ) -> BOOLEAN
		{
			fRead = ApplyEquipmentTemplateFlat( pMerc, flat.empty() ? NULL : &flat[0], (UINT32)flat.size() );
			return fRead;
		}, sWhy );
		ControlApplying( -1 );
		gItemPointer = savedCursor;
		if ( !fRead )
			sWhy = "The host could not read the template.";
		SectorInvHostPublish();
		PanelsDirty( pMerc );
		Log( "host: player %u's template (%u words) on soldier %u from %d,%d,%d (filter %08x): %s", ubPlayer, (UINT32)flat.size(), (UINT32)pMerc->ubID,
			sX, sY, bZ, uiFilter, fDone ? "applied" : sWhy.c_str() );
		return fDone;
	}

	static BOOLEAN HostCmdSectorTemplate( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		INT16	sX = (INT16)msg.U16();
		INT16	sY = (INT16)msg.U16();
		INT8	bZ = (INT8)msg.U8();
		UINT32	uiFilter = msg.U32();
		UINT32	uiCount = msg.U32();
		std::vector<UINT16> flat;
		for ( UINT32 i = 0; msg.OK() && i < uiCount && i < 4096; i++ )
			flat.push_back( msg.U16() );
		if ( !msg.OK() || uiCount > 4096 || sX < 1 || sX > 16 || sY < 1 || sY > 16 || bZ < 0 || bZ > 3 )
		{
			Log( "host: bad CMD_SECTOR_TEMPLATE from player %u", ubPlayer );
			sWhy = "The host could not read the order.";
			return FALSE;
		}
		Log( "host: seq %u CMD_SECTOR_TEMPLATE from player %u: soldier %u, %d,%d,%d, %u words", msg.Seq(), ubPlayer, usID, sX, sY, bZ, uiCount );
		return HostSectorTemplateRun( ubPlayer, TeamMerc( usID, uiUnique ), sX, sY, bZ, uiFilter, flat, sWhy );
	}

	BOOLEAN UITemplate( SOLDIERTYPE *pSoldier, const UINT16 *pFlat, UINT32 uiCount )
	{
		if ( !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL || !SectorInvViewing() )
			return FALSE;
		INT16 sX, sY;
		INT8 bZ;
		if ( !SectorInvViewedSector( sX, sY, bZ ) )
			return FALSE;
		std::vector<UINT16> flat( pFlat, pFlat + ( pFlat != NULL ? uiCount : 0 ) );
		if ( IsHost() )
		{
			std::string sWhy;
			if ( !HostSectorTemplateRun( LocalPlayerID(), pSoldier, sX, sY, bZ, guiMapInventoryFilter, flat, sWhy ) && !sWhy.empty() )
				ShowStatus( "Co-op: %s", sWhy.c_str() );
			SectorInvViewDirty();
			return TRUE;
		}
		if ( !IsClient() )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) != LocalPlayerID() )
			return ControlClientRefuses( pSoldier, "Changing another player's merc's items" );
		if ( SyncHoldsCommand( "CMD_SECTOR_TEMPLATE" ) )
			return TRUE;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CMD_SECTOR_TEMPLATE, uiSeq );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U16( (UINT16)sX );
		msg.U16( (UINT16)sY );
		msg.U8( (UINT8)bZ );
		msg.U32( guiMapInventoryFilter );
		msg.U32( (UINT32)flat.size() );
		for ( size_t i = 0; i < flat.size(); i++ )
			msg.U16( flat[i] );
		SendToHost( msg );
		Log( "client: seq %u CMD_SECTOR_TEMPLATE soldier %u, %d,%d,%d, filter %08x, %u words", uiSeq, (UINT32)pSoldier->ubID, sX, sY, bZ,
			guiMapInventoryFilter, (UINT32)flat.size() );
		return TRUE;
	}

	// Also for the ammo button: an item a client's command puts off a merc
	// (AutoPlaceObjectToWorld) goes into that merc's sector, never into the host's own stash view.
	// An item into the sector that merc is in: the shared list, the world at sGridNo (-1: no tile), or that sector's items.
	static const char *HostItemToMercSector( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, INT32 sGridNo, INT8 bLevel )
	{
		INT16	sX = pSoldier->sSectorX, sY = pSoldier->sSectorY;
		INT8	bZ = pSoldier->bSectorZ;
		BOOLEAN	fLoaded = IsLoadedSector( sX, sY, bZ );
		if ( SectorInvHostHasSession( sX, sY, bZ ) )
		{
			SectorInvHostApplyPlace( sX, sY, bZ, 0xFFFFFFFF, *pObj, fLoaded ? sGridNo : -1, fLoaded ? (UINT8)bLevel : 0 );
			SectorInvHostPublish();
			pObj->initialize();
			return "the shared list";
		}
		if ( fLoaded && sGridNo != -1 )
		{
			AddItemToPool( sGridNo, pObj, 1, bLevel, WORLD_ITEM_REACHABLE, 0 );		// the engine's tactical branch
			return "the world at the merc";
		}
		AddItemsToUnLoadedSector( sX, sY, bZ, -1, 1, pObj, 0, WORLD_ITEM_REACHABLE | WORLD_ITEM_GRIDNO_NOT_SET_USE_ENTRY_POINT, 0, 1, FALSE );
		pObj->initialize();
		return "the sector's items (entry point)";
	}

	// From AddItemToPool, first: TRUE: a drop for gpAwayRun, put into that merc's sector.
	BOOLEAN AwayItemToPool( OBJECTTYPE *pObj )
	{
		if ( gpAwayRun == NULL || !ControlIsApplying() || pObj == NULL || !pObj->exists() )
			return FALSE;
		SOLDIERTYPE	*pSoldier = gpAwayRun;
		UINT16		usItem = pObj->usItem;
		gpAwayRun = NULL;
		const char	*pWhere = HostItemToMercSector( pSoldier, pObj, -1, 0 );
		gpAwayRun = pSoldier;
		Log( "host: a drop of item %u off soldier %u in another sector: into %s", usItem, (UINT16)pSoldier->ubID, pWhere );
		return TRUE;
	}

	BOOLEAN HostCmdPlaceToWorld( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, INT32 sGridNo, INT8 bLevel, BOOLEAN &fPlaced )
	{
		if ( !IsHost() || !IsActive() || !ControlHostRunningCommand() || !ControlIsApplying() || pSoldier == NULL || pObj == NULL || !pObj->exists() )
			return FALSE;
		INT16	sX = pSoldier->sSectorX, sY = pSoldier->sSectorY;
		INT8	bZ = pSoldier->bSectorZ;
		UINT16	usItem = pObj->usItem;
		UINT8	ubCount = pObj->ubNumberOfObjects;
		const char *pWhere = HostItemToMercSector( pSoldier, pObj, sGridNo, bLevel );
		fPlaced = TRUE;
		Log( "host: a client's command put item %u x%u off soldier %u into %s of %d,%d,%d", usItem, ubCount, (UINT16)pSoldier->ubID, pWhere, sX, sY, bZ );
		return TRUE;
	}

	BOOLEAN UIPoolSort( UINT8 ubOp )
	{
		if ( !PoolHooksOn() )
			return FALSE;
		INT16		sX, sY;
		INT8		bZ;
		SOLDIERTYPE	*pMerc = SectorInvSelectedMerc();
		if ( !SectorInvViewedSector( sX, sY, bZ ) )
			return PoolRefuses( "Sorting a sector inventory that is not a shared list" );
		if ( IsHost() )
		{
			std::string sWhy;
			if ( !HostSectorSortRun( LocalPlayerID(), pMerc, sX, sY, bZ, ubOp, guiMapInventoryFilter, sWhy ) )
				ShowStatus( "Co-op: %s", sWhy.c_str() );
			return TRUE;
		}
		WORLDITEM w;
		if ( pMerc == NULL )
			return PoolRefuses( "Sorting without a selected merc" );
		if ( !SectorInvSharedEntry( 0, w ) )
			return PoolRefuses( "Sorting before the host's list arrived" );
		// Another player's merc selected: the host runs the sort as one of ours (HostSectorSortRun) or says why not.
		if ( SyncHoldsCommand( "CMD_SECTOR_SORT" ) )
			return TRUE;
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CMD_SECTOR_SORT, uiSeq );
		msg.U16( (UINT16)pMerc->ubID );
		msg.U32( pMerc->uiUniqueSoldierIdValue );
		msg.U16( (UINT16)sX );
		msg.U16( (UINT16)sY );
		msg.U8( (UINT8)bZ );
		msg.U8( ubOp );
		msg.U32( guiMapInventoryFilter );
		SendToHost( msg );
		Log( "client: seq %u CMD_SECTOR_SORT %d,%d,%d button %u as soldier %u, filter %08x", uiSeq, sX, sY, bZ, ubOp, (UINT32)pMerc->ubID,
			guiMapInventoryFilter );
		return TRUE;
	}

	BOOLEAN UIPoolTabFlags( INT32 iIndex, BOOLEAN fCtrl )
	{
		if ( !PoolHooksOn() )
			return FALSE;
		INT16	sX, sY;
		INT8	bZ;
		UINT32	uiSlot = SectorInvViewToShared( iIndex );
		WORLDITEM w;
		if ( !SectorInvViewedSector( sX, sY, bZ ) || uiSlot == 0xFFFFFFFF || !SectorInvSharedEntry( uiSlot, w ) || !w.fExists || !w.object.exists() )
			return PoolRefuses( "Marking a sector item before the host's list arrived" );
		if ( IsHost() )
		{
			std::string sWhy;
			if ( !SectorInvHostTabFlags( sX, sY, bZ, uiSlot, SectorInvSlotHash( w ), fCtrl, sWhy ) )
				ShowStatus( "Co-op: %s", sWhy.c_str() );
			SectorInvHostPublish();
			return TRUE;
		}
		if ( SyncHoldsCommand( "CMD_SECTOR_FLAGS" ) )
			return TRUE;
		SOLDIERTYPE	*pMerc = SectorInvSelectedMerc();
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_CMD_SECTOR_FLAGS, uiSeq );
		msg.U16( pMerc != NULL ? (UINT16)pMerc->ubID : 0xFFFF );
		msg.U16( (UINT16)sX );
		msg.U16( (UINT16)sY );
		msg.U8( (UINT8)bZ );
		msg.U32( uiSlot );
		msg.U32( SectorInvSlotHash( w ) );
		msg.U8( fCtrl ? 1 : 0 );
		SendToHost( msg );
		Log( "client: seq %u CMD_SECTOR_FLAGS %d,%d,%d slot %u (view %d), %s", uiSeq, sX, sY, bZ, uiSlot, iIndex, fCtrl ? "Ctrl+TAB" : "TAB" );
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host dispatch (from HostRunCommand, CoopControl.cpp)

	BOOLEAN ItemCmdsIsCommand( UINT16 usCmd )
	{
		return usCmd == COOP_MSG_CMD_PICKUP || usCmd == COOP_MSG_CMD_PICKUP_CHOICE || usCmd == COOP_MSG_CMD_ITEM_DROP ||
			usCmd == COOP_MSG_CMD_ITEM_GIVE || usCmd == COOP_MSG_CMD_THROW || usCmd == COOP_MSG_CMD_ITEM_MOVE || usCmd == COOP_MSG_CMD_ITEM_OP ||
			usCmd == COOP_MSG_CMD_SECTOR_SORT || usCmd == COOP_MSG_CMD_SECTOR_FLAGS || usCmd == COOP_MSG_CMD_SECTOR_TEMPLATE ||
			usCmd == COOP_MSG_CMD_STEAL || usCmd == COOP_MSG_CMD_STEAL_CHOICE;
	}

	BOOLEAN ItemCmdsHostRun( UINT8 ubPlayer, UINT16 usCmd, CoopReader &msg, UINT16 &usID, std::string &sWhy )
	{
		switch ( usCmd )
		{
			case COOP_MSG_CMD_PICKUP:			return HostCmdPickup( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_PICKUP_CHOICE:	return HostCmdPickupChoice( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_ITEM_MOVE:		return HostCmdItemMove( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_ITEM_OP:			return HostCmdItemOp( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_SECTOR_SORT:		return HostCmdSectorSort( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_SECTOR_FLAGS:		return HostCmdSectorFlags( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_SECTOR_TEMPLATE:	return HostCmdSectorTemplate( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_STEAL:			return HostCmdSteal( ubPlayer, msg, usID, sWhy );
			case COOP_MSG_CMD_STEAL_CHOICE:		return HostCmdStealChoice( ubPlayer, msg, usID, sWhy );
			default:							return HostItemCmd( ubPlayer, usCmd, msg, usID, sWhy );
		}
	}

	// an item command refused before its own code (the host's held-orders queue full) gets
	// the HOLDER answer its code would give: the player's cursor shows the holder's item again (an order from the
	// holder emptied the client's cursor when it was sent; the host still holds the item).
	void ItemCmdsHostRefusedEarly( UINT8 ubPlayer, UINT16 usCmd, UINT32 uiSeq )
	{
		if ( !ItemCmdsIsCommand( usCmd ) || usCmd == COOP_MSG_CMD_PICKUP || usCmd == COOP_MSG_CMD_PICKUP_CHOICE ||	// pickups send no HOLDER
			usCmd == COOP_MSG_CMD_STEAL || usCmd == COOP_MSG_CMD_STEAL_CHOICE ||		// nor steals
			usCmd == COOP_MSG_CMD_SECTOR_SORT || usCmd == COOP_MSG_CMD_SECTOR_FLAGS || usCmd == COOP_MSG_CMD_SECTOR_TEMPLATE )		// nor the sector inventory's own commands
			return;
		Log( "host: %s seq %u from player %u refused before its code: HOLDER sent", MsgTypeName( usCmd ), uiSeq, ubPlayer );
		HostSendHolder( ubPlayer, uiSeq, "refused" );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Test aids, run from tactical's frame

	static std::vector<std::string>	gAids;			// waiting for tactical
	struct AUTO_MENU
	{
		BOOLEAN				fActive = FALSE;
		UINT16				usID = 0;
		BOOLEAN				fAll = FALSE;
		std::vector<UINT8>	positions;		// none and not all: cancel
		std::vector<UINT16>	items;			// "i<id>" tokens: the rows holding that item (steal menu)
		UINT32				uiAfter = 0;	// ms the menu stays open before the answer ("after <ms>")
		BOOLEAN				fSeen = FALSE;
		UINT32				uiSeen = 0;		// when the menu was first seen open here
	};
	static AUTO_MENU	gAutoMenu;

	// "/pickup ... menu <list> [after <ms>]", "/steal ... menu <list> [after <ms>]": the answer for that merc's menu.
	static void AidSetAutoMenu( SOLDIERTYPE *pSoldier, char *zList, int iAfter )
	{
		gAutoMenu = AUTO_MENU();
		gAutoMenu.fActive = TRUE;
		gAutoMenu.usID = (UINT16)pSoldier->ubID;
		gAutoMenu.fAll = !strcmp( zList, "all" );
		gAutoMenu.uiAfter = iAfter > 0 ? (UINT32)iAfter : 0;
		if ( strcmp( zList, "all" ) != 0 && strcmp( zList, "cancel" ) != 0 )
			for ( char *p = strtok( zList, "," ); p != NULL; p = strtok( NULL, "," ) )
			{
				if ( p[0] == 'i' )
					gAutoMenu.items.push_back( (UINT16)atoi( p + 1 ) );
				else
					gAutoMenu.positions.push_back( (UINT8)atoi( p ) );
			}
	}

	static SOLDIERTYPE *AidMerc( const char *zWho )
	{
		int iID = -1;
		if ( sscanf( zWho, "%d", &iID ) == 1 )
		{
			if ( iID < 0 || iID >= TOTAL_SOLDIERS )
				return NULL;
			SOLDIERTYPE *pSoldier = MercPtrs[ iID ];
			return pSoldier != NULL && pSoldier->bActive && ( pSoldier->bInSector || OnMapScreen() ) ? pSoldier : NULL;
		}
		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;
			if ( pSoldier->bActive && ( pSoldier->bInSector || OnMapScreen() ) && pSoldier->ubProfile != NO_PROFILE &&
				_stricmp( WideToUtf8( gMercProfiles[ pSoldier->ubProfile ].zNickname ).c_str(), zWho ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	static BOOLEAN AidSlot( SOLDIERTYPE *pSoldier, const char *zSlot, UINT8 &ubSlot )
	{
		int iSlot = !_stricmp( zSlot, "hand" ) ? HANDPOS : atoi( zSlot );
		if ( iSlot < 0 || iSlot >= (int)pSoldier->inv.size() || ( iSlot == 0 && strcmp( zSlot, "0" ) != 0 && _stricmp( zSlot, "hand" ) != 0 ) )
			return FALSE;
		ubSlot = (UINT8)iSlot;
		return TRUE;
	}

	static BOOLEAN AidTile( int iX, int iY, INT32 &sGridNo )
	{
		if ( iX < 0 || iY < 0 || iX >= WORLD_COLS || iY >= WORLD_ROWS )
			return FALSE;
		sGridNo = iY * WORLD_COLS + iX;
		return TRUE;
	}

	static const char *Side()
	{
		return IsHost() ? "host" : "client";
	}

	// The UI's pickup click on an item pool (Turn Based Input.cpp ~5900-5916).
	static void AidPickup( const std::string &sArgs )
	{
		char	zWho[64] = "", zMenu[16] = "", zList[64] = "", zAfter[16] = "";
		int		iX = -1, iY = -1, iAfter = 0;
		INT32	sGridNo;
		int		iArgs = sscanf( sArgs.c_str(), "%63s %d %d %15s %63s %15s %d", zWho, &iX, &iY, zMenu, zList, zAfter, &iAfter );
		if ( iArgs < 3 || !AidTile( iX, iY, sGridNo ) || ( iArgs >= 4 && ( strcmp( zMenu, "menu" ) != 0 || iArgs < 5 ) ) ||
			( iArgs >= 6 && ( strcmp( zAfter, "after" ) != 0 || iArgs < 7 ) ) )
			return ShowStatus( "Usage: /pickup <merc> <x> <y> [menu <i,j,..|all|cancel> [after <ms>]]" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/pickup: no merc '%s' here.", zWho );
		if ( iArgs >= 5 )
			AidSetAutoMenu( pSoldier, zList, iArgs == 7 ? iAfter : 0 );
		ITEM_POOL *pPool = NULL;
		if ( !GetItemPool( sGridNo, &pPool, pSoldier->pathing.bLevel ) || !ITEMPOOL_VISIBLE( pPool ) )
		{
			Log( "%s: /pickup soldier %u at %d: no visible items there", Side(), (UINT16)pSoldier->ubID, sGridNo );
			return ShowStatus( "/pickup: no items seen at %d,%d.", iX, iY );
		}
		INT8 bZLevel = GetLargestZLevelOfItemPool( pPool );
		Log( "%s: /pickup soldier %u (at %d, ap %d) at %d: item %d, z %d%s", Side(), (UINT16)pSoldier->ubID, pSoldier->sGridNo,
			pSoldier->bActionPoints, sGridNo, pPool->iItemIndex, bZLevel, gAutoMenu.fActive ? ", menu answer set" : "" );
		if ( UIOkForItemPickup( pSoldier, sGridNo ) )
			SoldierPickupItem( pSoldier, pPool->iItemIndex, sGridNo, bZLevel );
		else
			Log( "%s: /pickup soldier %u: UIOkForItemPickup refused", Side(), (UINT16)pSoldier->ubID );
		ShowStatus( "/pickup: %s at %d,%d.", Name( pSoldier ).c_str(), iX, iY );
	}

	// The drag: BeginItemPointer and what the inventory panel does after it (Interface Panels.cpp SMInvClickCallback).
	static BOOLEAN AidBegin( SOLDIERTYPE *pSoldier, UINT8 ubSlot )
	{
		if ( gpItemPointer != NULL || !pSoldier->inv[ ubSlot ].exists() )
			return FALSE;
		UINT16 usOld = pSoldier->inv[ ubSlot ].usItem;
		BeginItemPointer( pSoldier, ubSlot );
		if ( gpItemPointer == NULL )
			return FALSE;
		HandleTacticalEffectsOfEquipmentChange( pSoldier, ubSlot, usOld, NOTHING );
		return TRUE;
	}

	static void AidCursor( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16];
		UINT8	ubSlot;
		if ( sscanf( sArgs.c_str(), "%63s %15s", zWho, zSlot ) != 2 )
			return ShowStatus( "Usage: /cursor <merc> <slot|hand>" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL || !AidSlot( pSoldier, zSlot, ubSlot ) )
			return ShowStatus( "/cursor: no merc '%s' or slot '%s'.", zWho, zSlot );
		if ( !AidBegin( pSoldier, ubSlot ) )
			return ShowStatus( "/cursor: nothing to take (or an item is on the cursor already)." );
		Log( "%s: /cursor soldier %u slot %u: item %u x%u on the cursor", Side(), (UINT16)pSoldier->ubID, ubSlot, gpItemPointer->usItem,
			gpItemPointer->ubNumberOfObjects );
		ShowStatus( "/cursor: item %u on the cursor.", gpItemPointer->usItem );
	}

	// The cursor's click at a tile, with the UI state the cursor code sets (Interface Items.cpp ~8840-8935).
	// the hand cursor's steal click on a soldier (HandleHandCursorClick: MercStealFromMerc; a
	// client's goes to the host as CMD_STEAL).
	static void AidSteal( const std::string &sArgs )
	{
		char	zWho[64] = "", zTarget[64] = "", zMenu[16] = "", zList[64] = "", zAfter[16] = "";
		int		iAfter = 0;
		int		iArgs = sscanf( sArgs.c_str(), "%63s %63s %15s %63s %15s %d", zWho, zTarget, zMenu, zList, zAfter, &iAfter );
		if ( iArgs < 2 || ( iArgs >= 3 && ( strcmp( zMenu, "menu" ) != 0 || iArgs < 4 ) ) ||
			( iArgs >= 5 && ( strcmp( zAfter, "after" ) != 0 || iArgs < 6 ) ) )
			return ShowStatus( "Usage: /steal <merc> <target> [menu <i,j,..|i<item>,..|all|cancel> [after <ms>]]" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		SOLDIERTYPE *pTarget = AidMerc( zTarget );
		if ( pSoldier == NULL || pTarget == NULL )
			return ShowStatus( "/steal: no merc '%s' or '%s' here.", zWho, zTarget );
		if ( iArgs >= 4 )
			AidSetAutoMenu( pSoldier, zList, iArgs == 6 ? iAfter : 0 );
		Log( "%s: /steal soldier %u (at %d, ap %d) from soldier %u at %d, teammate access %d%s", Side(), (UINT16)pSoldier->ubID,
			pSoldier->sGridNo, pSoldier->bActionPoints, (UINT16)pTarget->ubID, pTarget->sGridNo,
			AllowedToStealFromTeamMate( pSoldier->ubID, pTarget->ubID ) ? 1 : 0, gAutoMenu.fActive ? ", menu answer set" : "" );
		MercStealFromMerc( pSoldier, pTarget );
	}

	static void AidItemTo( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16];
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		UINT8	ubSlot = 0;
		if ( sscanf( sArgs.c_str(), "%63s %15s %d %d", zWho, zSlot, &iX, &iY ) != 4 || !AidTile( iX, iY, sGridNo ) )
			return ShowStatus( "Usage: /itemto <merc> <slot|hand|held|ring<n>> <x> <y>" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		// "held": the item on the cursor as it is (the holder, a money split); "ring<n>": one key from ring position n.
		BOOLEAN fHeld = !_stricmp( zSlot, "held" ), fRing = !_strnicmp( zSlot, "ring", 4 );
		if ( pSoldier == NULL || ( !fHeld && !fRing && !AidSlot( pSoldier, zSlot, ubSlot ) ) )
			return ShowStatus( "/itemto: no merc '%s' or slot '%s'.", zWho, zSlot );
		OBJECTTYPE	before;
		UINT16		usItem = 0;
		if ( fHeld )
		{
			if ( gpItemPointer == NULL || gpItemPointerSoldier != pSoldier )
				return ShowStatus( "/itemto: no item of %s on the cursor.", Name( pSoldier ).c_str() );
			usItem = gpItemPointer->usItem;
		}
		else if ( fRing )
		{
			int iPos = atoi( zSlot + 4 );
			if ( gpItemPointer != NULL || pSoldier->pKeyRing == NULL || iPos < 0 || iPos >= 28 || pSoldier->pKeyRing[ iPos ].ubNumber == 0 )
				return ShowStatus( "/itemto: no key at ring position %d (or an item is on the cursor).", iPos );
			BeginKeyRingItemPointer( pSoldier, (UINT8)iPos );
			if ( gpItemPointer == NULL )
				return ShowStatus( "/itemto: the key ring gave nothing." );
			usItem = gpItemPointer->usItem;
		}
		else
		{
			before = pSoldier->inv[ ubSlot ];
			usItem = before.usItem;
			if ( !AidBegin( pSoldier, ubSlot ) )
				return ShowStatus( "/itemto: nothing to take (or an item is on the cursor already)." );
		}

		SoldierID	idThere = WhoIsThere2( sGridNo, pSoldier->pathing.bLevel );
		INT16		sDist = (INT16)PythSpacesAway( pSoldier->sGridNo, sGridNo );
		gusCurMousePos = (UINT32)sGridNo;
		gfUIFullTargetFound = ( idThere != NOBODY );
		gusUIFullTargetID = idThere;
		gfBadThrowItemCTGH = FALSE;
		SoldierID	idTalk;
		INT16		sCost;
		if ( IsValidTalkableNPCFromMouse( &idTalk, TRUE, FALSE, TRUE ) )
			sCost = (INT16)GetAPsToGiveItem( pSoldier, sGridNo );
		else
		{
			SOLDIERTYPE *pThere = gfUIFullTargetFound ? (SOLDIERTYPE *)idThere : NULL;
			BOOLEAN fPass = pThere != NULL && pThere != pSoldier && PassTarget( pThere ) && sDist <= PASSING_ITEM_DISTANCE_OKLIFE;
			BOOLEAN fCatch = pThere != NULL && pThere != pSoldier && PassTarget( pThere ) && !fPass;
			sCost = ( ( sDist <= 1 && !fCatch && !fPass ) || fPass ) ? GetBasicAPsToPickupItem( pSoldier ) : APBPConstants[ AP_TOSS_ITEM ];
		}
		gsCurrentActionPoints = sCost > 0 ? sCost : 1;
		BOOLEAN fClick = HandleItemPointerClick( sGridNo );
		BOOLEAN fBack = FALSE;
		if ( gpItemPointer != NULL && gpItemPointerSoldier == pSoldier && ( fHeld || fRing ) )
			fBack = FALSE;		// refused here: the item stays on the cursor
		else if ( gpItemPointer != NULL && gpItemPointerSoldier == pSoldier )
		{
			// Refused on this side: the item goes back to its slot.
			EndItemPointer();
			pSoldier->inv[ ubSlot ] = before;
			HandleTacticalEffectsOfEquipmentChange( pSoldier, ubSlot, NOTHING, usItem );
			DirtyMercPanelInterface( pSoldier, DIRTYLEVEL2 );
			gDrag.fActive = FALSE;
			fBack = TRUE;
		}
		Log( "%s: /itemto soldier %u (at %d, ap %d) slot %s item %u to %d (distance %d, soldier there %d, ap shown %d): click %d%s", Side(),
			(UINT16)pSoldier->ubID, pSoldier->sGridNo, pSoldier->bActionPoints, zSlot, usItem, sGridNo, sDist,
			idThere != NOBODY ? (INT32)(UINT16)idThere : -1, gsCurrentActionPoints, fClick, fBack ? ", item put back" : "" );
		ShowStatus( "/itemto: %s's item %u to %d,%d%s.", Name( pSoldier ).c_str(), usItem, iX, iY, fBack ? " (put back)" : "" );
	}

	// The attack click with the throwable item in hand (UIHandleMercAttack: a client's goes to the host as CMD_ATTACK).
	static void AidToss( const std::string &sArgs )
	{
		char	zWho[64], zMode[12] = "";
		int		iX = -1, iY = -1;
		INT32	sGridNo;
		if ( sscanf( sArgs.c_str(), "%63s %d %d %11s", zWho, &iX, &iY, zMode ) < 3 || !AidTile( iX, iY, sGridNo ) )
			return ShowStatus( "Usage: /toss <merc> <x> <y> [gl|glburst]" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/toss: no merc '%s' here.", zWho );
		UINT16 usItem = pSoldier->inv[ HANDPOS ].usItem;
		BOOLEAN fGLBurst = !_stricmp( zMode, "glburst" ), fGL = fGLBurst || !_stricmp( zMode, "gl" );		// the attached launcher's weapon mode, as its key sets it
		if ( usItem == NOTHING || ( Item[ usItem ].ubCursor != TOSSCURS && Item[ usItem ].usItemClass != IC_LAUNCHER && !fGL ) )
			return ShowStatus( "/toss: %s holds no throwable item or launcher (%u).", Name( pSoldier ).c_str(), usItem );
		if ( fGL )
		{
			pSoldier->bWeaponMode = fGLBurst ? WM_ATTACHED_GL_BURST : WM_ATTACHED_GL;
			pSoldier->bDoBurst = fGLBurst ? 1 : 0;
			pSoldier->bDoAutofire = 0;
		}
		Log( "%s: /toss soldier %u (at %d, ap %d) item %u to %d", Side(), (UINT16)pSoldier->ubID, pSoldier->sGridNo, pSoldier->bActionPoints,
			usItem, sGridNo );
		gusCurMousePos = (UINT32)sGridNo;
		UIHandleMercAttack( pSoldier, NULL, sGridNo );
		ShowStatus( "/toss: %s's item %u to %d,%d.", Name( pSoldier ).c_str(), usItem, iX, iY );
	}

	// the panel's clicks. FALSE: not yet (the panel is being switched to that merc), try again next frame.
	static UINT32	guiInvRetries = 0;
	static UINT8	gubBoxAnswer = 0;		// the answer for the next message box (the merge question)

	void ItemCmdsMsgBoxFrame()
	{
		if ( gubBoxAnswer == 0 || gMsgBox.bHandled != 0 )
			return;
		Log( "%s: message box answered %s by the aid", IsHost() ? "host" : "client", gubBoxAnswer == MSG_BOX_RETURN_YES ? "yes" : "no" );
		gMsgBox.bHandled = gubBoxAnswer;
		gubBoxAnswer = 0;
	}

	// the description box of a slot (as the panel's right click opens it) and a click in it:
	//   /desc <merc> <slot> attach [<pos>]	the attachment position's click with the cursor's item (no pos: -1, "any slot",
	//										as Ctrl+click attaches)
	//   /desc <merc> <slot> detach <item>	the click on that attachment (its position found by the item)
	//   /desc <merc> <slot> ammo			the ammo button (unload; reload with ammo on the cursor)
	// "tf" / "tfy" <kind> [<arg>]: the transformation menu's option (ItemDescAidTransform; tfy answers
	// the stack's question yes). Kinds: transform (arg: the item's n-th entry), cratepool (arg: the magazine), crateinv,
	// blowup, arm (arg: the box's answer), disarm, grenade. "/desc pool <item> tf ...": the first sector item of that item
	// in my stash, its box opened as the stash's right click does (the selected merc).
	static UINT8 AidTransformKind( const char *pName )
	{
		static const char *aKinds[] = { "transform", "cratepool", "crateinv", "blowup", "arm", "disarm", "grenade" };
		for ( UINT8 i = 0; i < TF_KINDS; i++ )
			if ( !_stricmp( pName, aKinds[ i ] ) )
				return i;
		return TF_KINDS;
	}

	static BOOLEAN AidDescTransform( SOLDIERTYPE *pSoldier, BOOLEAN fPool, UINT8 ubSlot, UINT16 usPoolItem, BOOLEAN fYes, UINT8 ubKind, INT32 iArg,
		UINT16 usAttachment )
	{
		ItemDescAidClose();
		INT32	iEntry = -1;
		BOOLEAN	fOpen = FALSE;
		if ( fPool )
		{
			for ( UINT32 i = 0; fShowMapInventoryPool && i < pInventoryPoolList.size() && iEntry < 0; i++ )
				if ( pInventoryPoolList[ i ].object.exists() && pInventoryPoolList[ i ].object.usItem == usPoolItem )
					iEntry = (INT32)i;
			fOpen = iEntry >= 0 && pSoldier != NULL && MAPInternalInitItemDescriptionBox( &pInventoryPoolList[ iEntry ].object, 0, pSoldier );
		}
		else
			fOpen = guiCurrentScreen == MAP_SCREEN ? ( pSoldier->inv[ ubSlot ].exists() && MAPInternalInitItemDescriptionBox( &pSoldier->inv[ ubSlot ], 0, pSoldier ) )
				: ItemDescAidOpen( pSoldier, ubSlot );
		if ( fOpen && usAttachment != 0 )
			fOpen = ItemDescAidOpenAttachment( usAttachment );		// "tfa": the attachment's own box
		if ( fOpen && fYes )
			gubBoxAnswer = MSG_BOX_RETURN_YES;		// the stack's question opens on the next frames; ItemCmds answers it then
		BOOLEAN fOK = fOpen && ItemDescAidTransform( ubKind, iArg );
		if ( fOpen && !fOK )
			ItemDescAidClose();
		if ( fPool )
			Log( "%s: /desc pool item %u tf %u %d (entry %d): %s", Side(), usPoolItem, ubKind, iArg, iEntry,
				!fOpen ? "the box did NOT open" : fOK ? "run" : "NOT run" );
		else
			Log( "%s: /desc soldier %u slot %u tf %u %d (attachment %u): %s; slot now item %u x%u", Side(), (UINT16)pSoldier->ubID, ubSlot, ubKind, iArg,
				usAttachment, !fOpen ? "the box did NOT open" : fOK ? "run" : "NOT run", pSoldier->inv[ ubSlot ].usItem, pSoldier->inv[ ubSlot ].ubNumberOfObjects );
		ShowStatus( "/desc: tf." );
		return TRUE;
	}

	static BOOLEAN AidDesc( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16], zWhat[16];
		int		iArg = -1;
		int		iN = sscanf( sArgs.c_str(), "%63s %15s %15s %d", zWho, zSlot, zWhat, &iArg );
		if ( iN >= 3 && ( !_stricmp( zWhat, "tf" ) || !_stricmp( zWhat, "tfy" ) || !_stricmp( zWhat, "tfa" ) ) )
		{
			char	zKind[16];
			int		iTfArg = 0, iAttach = 0, iM;
			BOOLEAN	fAtt = !_stricmp( zWhat, "tfa" );		// tfa <attachment item> <kind> [arg]: the attachment's box
			if ( fAtt )
				iM = sscanf( sArgs.c_str(), "%63s %15s %15s %d %15s %d", zWho, zSlot, zWhat, &iAttach, zKind, &iTfArg ) - 1;
			else
				iM = sscanf( sArgs.c_str(), "%63s %15s %15s %15s %d", zWho, zSlot, zWhat, zKind, &iTfArg );
			UINT8	ubKind = iM >= 4 ? AidTransformKind( zKind ) : TF_KINDS;
			BOOLEAN	fPool = !_stricmp( zWho, "pool" );
			SOLDIERTYPE *pSoldier = fPool ? SectorInvSelectedMerc() : AidMerc( zWho );
			UINT8	ubSlot = 0;
			if ( ubKind >= TF_KINDS || pSoldier == NULL || ( !fPool && !AidSlot( pSoldier, zSlot, ubSlot ) ) )
			{
				ShowStatus( "Usage: /desc <merc> <slot> | pool <item>  tf|tfy <kind> [arg]" );
				return TRUE;
			}
			if ( !fPool && guiCurrentScreen != MAP_SCREEN && ( gsCurInterfacePanel != SM_PANEL || gpSMCurrentMerc != pSoldier ) )
			{
				if ( guiInvRetries++ >= 40 )
				{
					Log( "%s: /desc soldier %u: the panel does not show its inventory (panel %d); not run", Side(), (UINT16)pSoldier->ubID, gsCurInterfacePanel );
					guiInvRetries = 0;
					return TRUE;
				}
				if ( !gfSwitchPanel )
				{
					gfSwitchPanel = TRUE;
					gbNewPanel = SM_PANEL;
					gubNewPanelParam = pSoldier->ubID;
				}
				return FALSE;
			}
			guiInvRetries = 0;
			return AidDescTransform( pSoldier, fPool, ubSlot, fPool ? (UINT16)atoi( zSlot ) : 0, !_stricmp( zWhat, "tfy" ), ubKind, iTfArg,
				fAtt && !fPool ? (UINT16)iAttach : 0 );
		}
		if ( iN >= 1 && !_stricmp( zWho, "close" ) )
		{
			// the box stays open after a click now; the test closes it before its next panel clicks.
			BOOLEAN fWas = InItemDescriptionBox();
			ItemDescAidClose();
			Log( "%s: /desc close: %s", Side(), fWas ? "closed" : "no box was open" );
			return TRUE;
		}
		if ( iN >= 2 && ( !_stricmp( zWho, "pool" ) || !_stricmp( zWho, "box" ) ) )
		{
			// "pool <item> <verb>": the box of the first stash entry of that item, as the stash's
			// right click opens it; "box <verb>": the box open now (e.g. the sector stack list's box of object k).
			BOOLEAN		fBox = !_stricmp( zWho, "box" );
			if ( fBox )
			{
				strcpy( zWhat, zSlot );		// "/desc box <verb> [arg]": the verb is the second word
				iArg = -1;
				sscanf( sArgs.c_str(), "%*s %*s %d", &iArg );
				iN = iArg >= 0 ? 4 : 3;
			}
			SOLDIERTYPE	*pMerc = SectorInvSelectedMerc();
			UINT16		usPoolItem = fBox ? 0 : (UINT16)atoi( zSlot );
			INT32		iEntry = -1;
			BOOLEAN		fOpen = fBox && InItemDescriptionBox(), fOK = FALSE;
			if ( !fBox )
			{
				for ( UINT32 i = 0; fShowMapInventoryPool && i < pInventoryPoolList.size() && iEntry < 0; i++ )
					if ( pInventoryPoolList[ i ].object.exists() && pInventoryPoolList[ i ].object.usItem == usPoolItem )
						iEntry = (INT32)i;
				ItemDescAidClose();
				fOpen = iEntry >= 0 && pMerc != NULL && MAPInternalInitItemDescriptionBox( &pInventoryPoolList[ iEntry ].object, 0, pMerc );
			}
			INT32 iPos = -1;
			if ( fOpen && !_stricmp( zWhat, "attach" ) )
				fOK = ItemDescAidAttachClick( iPos = ( iN >= 4 ? iArg : -1 ) );
			else if ( fOpen && ( !_stricmp( zWhat, "detach" ) || !_stricmp( zWhat, "detachctrl" ) ) )
			{
				iPos = ItemDescAidAttachmentIndex( (UINT16)iArg );
				BOOLEAN fCtrl = gfKeyState[ CTRL ];
				gfKeyState[ CTRL ] = !_stricmp( zWhat, "detachctrl" );		// the map box's Ctrl detach: into the sector
				fOK = iPos >= 0 && ItemDescAidAttachClick( iPos );
				gfKeyState[ CTRL ] = fCtrl;
			}
			else if ( fOpen && !_stricmp( zWhat, "ammo" ) )
				fOK = ItemDescAidAmmoClick();
			else if ( fOpen && !_stricmp( zWhat, "quick" ) )
				fOK = iN >= 4 && ItemDescAidQuickAttach( (UINT16)iArg );
			else if ( fOpen && !_stricmp( zWhat, "open" ) )
				fOK = TRUE;
			if ( fOpen && !fOK )
				ItemDescAidClose();
			Log( "%s: /desc %s item %u %s %d (entry %d, object %u): %s; box %s, cursor %s %u x%u", Side(), fBox ? "box" : "pool", usPoolItem, zWhat, iArg,
				iEntry, (UINT32)gubItemDescStatusIndex,
				!fOpen ? "the box did NOT open" : fOK ? "clicked" : "NOT clicked", InItemDescriptionBox() ? "open" : "closed",
				gpItemPointer != NULL ? "item" : "empty", gpItemPointer != NULL ? gpItemPointer->usItem : 0,
				gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
			ShowStatus( "/desc: pool %s.", zWhat );
			return TRUE;
		}
		SOLDIERTYPE *pSoldier = iN >= 3 ? AidMerc( zWho ) : NULL;
		UINT8 ubSlot = 0;
		// K tests: "attachy" / "attachn" answer the permanent attachment question (PermanantAttachmentMessageBoxCallBack)
		// yes / no, as "/invclick y5" does the merge question.
		UINT8 ubAnswer = !_stricmp( zWhat, "attachy" ) ? MSG_BOX_RETURN_YES : !_stricmp( zWhat, "attachn" ) ? MSG_BOX_RETURN_NO : 0;
		if ( ubAnswer != 0 )
			strcpy( zWhat, "attach" );
		if ( pSoldier == NULL || !AidSlot( pSoldier, zSlot, ubSlot ) || ( _stricmp( zWhat, "attach" ) && _stricmp( zWhat, "detach" ) && _stricmp( zWhat, "ammo" ) ) ||
			( !_stricmp( zWhat, "detach" ) && iN < 4 ) )
		{
			ShowStatus( "Usage: /desc <merc> <slot> attach [pos] | detach <item> | ammo" );
			return TRUE;
		}
		BOOLEAN fMap = guiCurrentScreen == MAP_SCREEN;		// Part A2 tests: the map panel's box
		if ( !fMap && ( gsCurInterfacePanel != SM_PANEL || gpSMCurrentMerc != pSoldier ) )
		{
			if ( guiInvRetries++ >= 40 )
			{
				Log( "%s: /desc soldier %u: the panel does not show its inventory (panel %d); not run", Side(), (UINT16)pSoldier->ubID, gsCurInterfacePanel );
				guiInvRetries = 0;
				return TRUE;
			}
			if ( !gfSwitchPanel )
			{
				gfSwitchPanel = TRUE;
				gbNewPanel = SM_PANEL;
				gubNewPanelParam = pSoldier->ubID;
			}
			return FALSE;
		}
		guiInvRetries = 0;
		ItemDescAidClose();
		// The map screen: as MAPInvClickCallback's right click (mapscreen.cpp ~10272).
		BOOLEAN fOpen = fMap ? ( pSoldier->inv[ ubSlot ].exists() && MAPInternalInitItemDescriptionBox( &pSoldier->inv[ ubSlot ], 0, pSoldier ) )
			: ItemDescAidOpen( pSoldier, ubSlot ), fOK = FALSE;
		INT32 iPos = -1;
		if ( fOpen && !_stricmp( zWhat, "attach" ) )
		{
			if ( ubAnswer != 0 )
				gubBoxAnswer = ubAnswer;		// the question opens on the next frames; ItemCmds answers it then
			fOK = ItemDescAidAttachClick( iPos = ( iN >= 4 ? iArg : -1 ) );
		}
		else if ( fOpen && !_stricmp( zWhat, "detach" ) )
		{
			iPos = ItemDescAidAttachmentIndex( (UINT16)iArg );
			fOK = iPos >= 0 && ItemDescAidAttachClick( iPos );
		}
		else if ( fOpen )
			fOK = ItemDescAidAmmoClick();
		// a box the aid opened and did not click stays open otherwise, and the panel's right clicks
		// after it go nowhere (SMInvClickCallback: "if ( !InItemDescriptionBox( ) )"); the failure is logged below.
		if ( fOpen && !fOK )
			ItemDescAidClose();
		OBJECTTYPE &slot = pSoldier->inv[ ubSlot ];
		Log( "%s: /desc soldier %u slot %u %s (position %d): %s; slot now item %u x%u, cursor %s %u x%u", Side(), (UINT16)pSoldier->ubID, ubSlot, zWhat,
			iPos, !fOpen ? "the box did NOT open" : fOK ? "clicked" : "NOT clicked", slot.usItem, slot.ubNumberOfObjects, gpItemPointer != NULL ? "item" : "empty",
			gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
		ShowStatus( "/desc: %s.", zWhat );
		return TRUE;
	}

	// the reload key (HandleTacticalReload: the action point check, then AutoReload), for that merc selected.
	static void AidReload( const std::string &sArgs )
	{
		SOLDIERTYPE *pSoldier = AidMerc( sArgs.c_str() );
		if ( pSoldier == NULL )
			return ShowStatus( "Usage: /reload <merc>" );
		INT16 sAPs = GetAPsToAutoReload( pSoldier, false );
		BOOLEAN fEnough = EnoughPoints( pSoldier, sAPs, 0, TRUE ), fOK = FALSE;
		if ( fEnough )
			fOK = AutoReload( pSoldier, false );
		Log( "%s: /reload soldier %u: cost %d, %s, AutoReload %d; hand item %u shots %u", Side(), (UINT16)pSoldier->ubID, sAPs,
			fEnough ? "enough points" : "NOT enough points", (INT32)fOK, pSoldier->inv[ HANDPOS ].usItem,
			pSoldier->inv[ HANDPOS ].exists() ? (UINT32)pSoldier->inv[ HANDPOS ][0]->data.gun.ubGunShotsLeft : 0 );
		ShowStatus( "/reload: %s.", Name( pSoldier ).c_str() );
	}

	// the care group's values (camouflage, smell, food, drink).
	static void AidCare( const std::string &sArgs )
	{
		SOLDIERTYPE *pSoldier = AidMerc( sArgs.c_str() );
		if ( pSoldier == NULL )
			return ShowStatus( "Usage: /care <merc>" );
		Log( "%s: /care soldier %u (%s): camo %d urban %d desert %d snow %d, smell %d, food %d, drink %d, breath %d, ap %d", Side(), (UINT16)pSoldier->ubID,
			sArgs.c_str(), pSoldier->bCamo, pSoldier->urbanCamo, pSoldier->desertCamo, pSoldier->snowCamo, pSoldier->aiData.bMonsterSmell, pSoldier->bFoodLevel,
			pSoldier->bDrinkLevel, pSoldier->bBreath, pSoldier->bActionPoints );
		ShowStatus( "/care: %s logged.", Name( pSoldier ).c_str() );
	}

	// /ring <merc> <pos>: the key ring popup of that merc (the panel switched to it first, as /invclick)
	// and a left click on that ring position (KeyRingClickAid): an empty cursor takes the key, a key on the cursor is
	// placed there (UIKeyRingPlace on a client).
	static BOOLEAN AidRing( const std::string &sArgs )
	{
		char	zWho[64];
		int		iPos = -1;
		SOLDIERTYPE *pSoldier = sscanf( sArgs.c_str(), "%63s %d", zWho, &iPos ) == 2 ? AidMerc( zWho ) : NULL;
		if ( pSoldier == NULL || iPos < 0 || iPos >= 28 )
		{
			ShowStatus( "Usage: /ring <merc> <ring position 0-27>" );
			return TRUE;
		}
		if ( gsCurInterfacePanel != SM_PANEL || gpSMCurrentMerc != pSoldier )
		{
			if ( guiInvRetries++ >= 40 )
			{
				Log( "%s: /ring soldier %u: the panel does not show its inventory (panel %d); not run", Side(), (UINT16)pSoldier->ubID,
					gsCurInterfacePanel );
				guiInvRetries = 0;
				return TRUE;
			}
			if ( !gfSwitchPanel )
			{
				gfSwitchPanel = TRUE;
				gbNewPanel = SM_PANEL;
				gubNewPanelParam = pSoldier->ubID;
			}
			return FALSE;
		}
		guiInvRetries = 0;
		BOOLEAN fOK = KeyRingClickAid( (UINT8)iPos );
		Log( "%s: /ring soldier %u position %d: %s; position now key %u x%u, cursor %s %u x%u", Side(), (UINT16)pSoldier->ubID, iPos,
			fOK ? "clicked" : "NOT clicked", pSoldier->pKeyRing != NULL ? pSoldier->pKeyRing[ iPos ].ubKeyID : 0,
			pSoldier->pKeyRing != NULL ? pSoldier->pKeyRing[ iPos ].ubNumber : 0, gpItemPointer != NULL ? "item" : "empty",
			gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
		ShowStatus( "/ring: %s.", fOK ? "clicked" : "not clicked" );
		return TRUE;
	}

	static BOOLEAN AidInvClick( const std::string &sArgs )
	{
		char	zWho[64];
		int		iUsed = 0;
		if ( sscanf( sArgs.c_str(), "%63s%n", zWho, &iUsed ) != 1 )
		{
			ShowStatus( "Usage: /invclick <merc> <slot|hand> [<slot|hand> ...]" );
			return TRUE;
		}
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		std::vector<UINT8> slots, hows;
		const char *p = sArgs.c_str() + iUsed;
		char zSlot[16];
		int iNext = 0;
		while ( pSoldier != NULL && sscanf( p, "%15s%n", zSlot, &iNext ) == 1 )
		{
			// "c5" Ctrl+click, "u5" Shift+right click, "y5" / "n5" a click whose message box (the merge question)
			// the aid answers yes / no, "face" a click on the merc's body.
			UINT8 ubSlot = 0, ubHow = 0;
			const char *zNum = zSlot;
			if ( !_stricmp( zSlot, "face" ) )
				ubHow = 3;
			else
			{
				if ( zSlot[0] == 'c' ) ubHow = 1;
				else if ( zSlot[0] == 'u' ) ubHow = 2;
				else if ( zSlot[0] == 'y' ) ubHow = 4;
				else if ( zSlot[0] == 'n' ) ubHow = 5;
				if ( ubHow != 0 )
					zNum = zSlot + 1;
				if ( !AidSlot( pSoldier, zNum, ubSlot ) )
				{
					ShowStatus( "/invclick: no slot '%s'.", zSlot );
					return TRUE;
				}
			}
			slots.push_back( ubSlot );
			hows.push_back( ubHow );
			p += iNext;
		}
		if ( pSoldier == NULL || slots.empty() )
		{
			ShowStatus( "/invclick: no merc '%s' or no slot.", zWho );
			return TRUE;
		}
		if ( gsCurInterfacePanel != SM_PANEL || gpSMCurrentMerc != pSoldier )
		{
			if ( guiInvRetries++ >= 40 )
			{
				Log( "%s: /invclick soldier %u: the panel does not show its inventory (panel %d); not run", Side(), (UINT16)pSoldier->ubID,
					gsCurInterfacePanel );
				guiInvRetries = 0;
				return TRUE;
			}
			if ( !gfSwitchPanel )
			{
				gfSwitchPanel = TRUE;
				gbNewPanel = SM_PANEL;
				gubNewPanelParam = pSoldier->ubID;
			}
			return FALSE;
		}
		guiInvRetries = 0;
		for ( size_t i = 0; i < slots.size(); i++ )
		{
			if ( hows[i] == 4 || hows[i] == 5 )
				gubBoxAnswer = hows[i] == 4 ? MSG_BOX_RETURN_YES : MSG_BOX_RETURN_NO;
			BOOLEAN fOK = InvPanelClickAid( slots[i], hows[i] >= 4 ? 0 : hows[i] );
			if ( hows[i] >= 4 )
			{
				// The box opens on the next frames; the clicks after it wait for it (run again by the next aid).
				Log( "%s: /invclick soldier %u slot %u: clicked, the next message box is answered %s", Side(), (UINT16)pSoldier->ubID,
					slots[i], hows[i] == 4 ? "yes" : "no" );
				ShowStatus( "/invclick: %u clicks.", (UINT32)( i + 1 ) );
				return TRUE;
			}
			OBJECTTYPE &slot = pSoldier->inv[ slots[i] ];
			Log( "%s: /invclick soldier %u slot %u: %s; slot now item %u x%u, cursor %s %u x%u", Side(), (UINT16)pSoldier->ubID, slots[i],
				fOK ? "clicked" : "NOT clicked", slot.usItem, slot.ubNumberOfObjects, gpItemPointer != NULL ? "item" : "empty",
				gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
		}
		ShowStatus( "/invclick: %u clicks.", (UINT32)slots.size() );
		return TRUE;
	}

	static void AidInvSlots( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16];
		int		iUsed = 0, iNext = 0;
		if ( sscanf( sArgs.c_str(), "%63s%n", zWho, &iUsed ) != 1 )
			return ShowStatus( "Usage: /invslots <merc> <slot|hand> [...]" );
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
			return ShowStatus( "/invslots: no merc '%s'.", zWho );
		std::string sSlots;
		for ( const char *p = sArgs.c_str() + iUsed; sscanf( p, "%15s%n", zSlot, &iNext ) == 1; p += iNext )
		{
			UINT8 ubSlot;
			if ( !AidSlot( pSoldier, zSlot, ubSlot ) )
				return ShowStatus( "/invslots: no slot '%s'.", zSlot );
			OBJECTTYPE &slot = pSoldier->inv[ ubSlot ];
			char z[64];
			_snprintf( z, sizeof(z) - 1, "%s%u item %u x%u hash %08x", sSlots.empty() ? "" : ", ", ubSlot, slot.usItem, slot.ubNumberOfObjects,
				GroupsObjectHash( slot ) );
			z[ sizeof(z) - 1 ] = '\0';
			sSlots += z;
		}
		Log( "%s: /invslots soldier %u: %s; cursor %s %u x%u", Side(), (UINT16)pSoldier->ubID, sSlots.c_str(), gpItemPointer != NULL ? "item" : "empty",
			gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
		ShowStatus( "/invslots: %s logged.", Name( pSoldier ).c_str() );
	}

	static BOOLEAN RunAid( const std::string &sText )
	{
		size_t uiSpace = sText.find( ' ' );
		std::string sCmd = sText.substr( 0, uiSpace ), sArgs = uiSpace == std::string::npos ? "" : sText.substr( uiSpace + 1 );
		if ( gubBoxAnswer != 0 )
		{
			Log( "%s: the message box the aid was to answer did not open; the answer is dropped", Side() );
			gubBoxAnswer = 0;
		}
		if ( sCmd == "/invclick" )
			return AidInvClick( sArgs );
		if ( sCmd == "/ring" )
			return AidRing( sArgs );
		if ( sCmd == "/desc" )
			return AidDesc( sArgs );
		if ( sCmd == "/reload" )
			AidReload( sArgs );
		if ( sCmd == "/care" )
			AidCare( sArgs );
		if ( sCmd == "/invslots" )
			AidInvSlots( sArgs );
		if ( sCmd == "/split" )
		{
			// the description box's money split of that slot (RemoveMoney with that amount): the money onto the cursor.
			char zWho[64], zSlot[16];
			unsigned int uiAmount = 0;
			SOLDIERTYPE *pSoldier = sscanf( sArgs.c_str(), "%63s %15s %u", zWho, zSlot, &uiAmount ) == 3 ? AidMerc( zWho ) : NULL;
			UINT8 ubSlot = 0;
			BOOLEAN fAccount = !_stricmp( zSlot, "account" );		// the money button's account box
			if ( pSoldier != NULL && fAccount )
			{
				BOOLEAN fOK = MoneyAccountAid( pSoldier, uiAmount );
				Log( "%s: /split soldier %u account amount %u: %s; balance %d, cursor %s item %u (money %u)", Side(), (UINT16)pSoldier->ubID, uiAmount,
					fOK ? "split" : "NOT split", LaptopSaveInfo.iCurrentBalance, gpItemPointer != NULL ? "holds" : "empty,",
					gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL && gpItemPointer->usItem == MONEY ? (*gpItemPointer)[0]->data.money.uiMoneyAmount : 0 );
			}
			else if ( pSoldier == NULL || !AidSlot( pSoldier, zSlot, ubSlot ) )
				ShowStatus( "Usage: /split <merc> <slot|account> <amount>" );
			else
			{
				BOOLEAN fOK = MoneySplitAid( pSoldier, ubSlot, uiAmount );
				Log( "%s: /split soldier %u slot %u amount %u: %s; slot now item %u (money %u), cursor %s item %u (money %u)", Side(), (UINT16)pSoldier->ubID,
					ubSlot, uiAmount, fOK ? "split" : "NOT split", pSoldier->inv[ ubSlot ].usItem,
					pSoldier->inv[ ubSlot ].exists() && pSoldier->inv[ ubSlot ].usItem == MONEY ? pSoldier->inv[ ubSlot ][0]->data.money.uiMoneyAmount : 0,
					gpItemPointer != NULL ? "holds" : "empty,", gpItemPointer != NULL ? gpItemPointer->usItem : 0,
					gpItemPointer != NULL && gpItemPointer->usItem == MONEY ? (*gpItemPointer)[0]->data.money.uiMoneyAmount : 0 );
			}
		}
		if ( sCmd == "/reloadall" )
		{
			// the reload-all key (HandleTBReloadAll) for the selected merc's squad. Part A2 tests: "/reloadall <merc>"
			// selects that merc first (a block's start after a fixture load has no known selection).
			char zWho[64];
			SOLDIERTYPE *pSel = sscanf( sArgs.c_str(), "%63s", zWho ) == 1 ? AidMerc( zWho ) : NULL;
			if ( pSel != NULL )
				SelectSoldier( pSel->ubID, FALSE, TRUE );
			Log( "%s: /reloadall (squad %d, selected soldier %d)", Side(), (INT32)CurrentSquad(), gusSelectedSoldier != NOBODY ? (INT32)(UINT16)gusSelectedSoldier : -1 );
			HandleTBReloadAll();
		}
		if ( sCmd == "/pickup" )
			AidPickup( sArgs );
		else if ( sCmd == "/steal" )
			AidSteal( sArgs );
		else if ( sCmd == "/itemto" )
			AidItemTo( sArgs );
		else if ( sCmd == "/toss" )
			AidToss( sArgs );
		else if ( sCmd == "/cursor" )
			AidCursor( sArgs );
		return TRUE;
	}

	BOOLEAN ItemCmdsChatCommand( const std::string &sText )
	{
		static const char *aNames[] = { "/pickup ", "/steal ", "/itemto ", "/toss ", "/cursor ", "/invclick ", "/invslots ", "/desc ", "/reload ", "/care ",
			"/mapinv ", "/pool ", "/poolclick ", "/popup ", "/split ", "/reloadall", "/ring ", "/spopup ", "/template ", "/pocket " };
		for ( size_t i = 0; i < sizeof( aNames ) / sizeof( aNames[0] ); i++ )
		{
			if ( sText.compare( 0, strlen( aNames[i] ), aNames[i] ) != 0 )
				continue;
			gAids.push_back( sText );
			ShowStatus( "%s: runs in tactical.", aNames[i] );
			return TRUE;
		}
		return FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// client: the stack popup (ItemPopupRegionCallback), the stash view and the map screen's description box

	BOOLEAN UIStackPopup( UINT8 ubWhat, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubObj )
	{
		if ( !ControlHooksOn() || ControlIsApplying() || pSoldier == NULL )
			return FALSE;
		// the sector stack list (its entry is my stash's view entry), host and client. Its
		// Shift+right click unload comes after the engine closed the list (ItemPopupRegionCallback: DeleteItemStackPopup
		// first), so the list's object tells, not InSectorStackPopup.
		if ( ubSlot == 0xFF && IsViewEntry( gpItemPopupObject ) && ( IsClient() || ( IsHost() && SectorInvViewing() ) ) )
		{
			switch ( ubWhat )
			{
				case 0:		return ClientInvOp( INV_OP_STACKPLACE, pSoldier, 0xFF, ubObj, -1, 0, 0, gpItemPopupObject );
				case 1:		return FALSE;		// the engine's take; StackPopupTaken after it
				case 2:		return ClientInvOp( INV_OP_UNLOAD, pSoldier, 0xFF, ubObj, -1, 0, 0, gpItemPopupObject );
				default:	return FALSE;
			}
		}
		if ( !IsClient() )
			return FALSE;
		if ( ubSlot == 0xFF || ubSlot >= pSoldier->inv.size() )
			return ControlClientRefuses( pSoldier, "Using the sector inventory's stack list" );
		switch ( ubWhat )
		{
			case 0:		return UIInvOp( INV_OP_STACKPLACE, pSoldier, ubSlot, ubObj );
			case 1:		ItemPointerBegins( pSoldier, ubSlot );		return FALSE;		// the take runs here; StackPopupTaken after it
			case 2:		return UIInvOp( INV_OP_UNLOAD, pSoldier, ubSlot, ubObj, -1, 0, 0 );
			default:	return FALSE;
		}
	}

	void ItemCmdsWorldItemsChanged()
	{
		// the stash view is built from the host's shared list (SECTOR_LIST), not from the world items.
	}

	// Map screen aids. "/mapinv mark <label>" runs anywhere (the test's block markers).
	static BOOLEAN AidMapInv( const std::string &sArgs )
	{
		char	zWho[64];
		int		iUsed = 0;
		if ( sscanf( sArgs.c_str(), "%63s%n", zWho, &iUsed ) != 1 )
		{
			ShowStatus( "Usage: /mapinv <merc> <slot|cN|uN|face> [...]" );
			return TRUE;
		}
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
		{
			ShowStatus( "/mapinv: no merc '%s'.", zWho );
			return TRUE;
		}
		std::vector<UINT8> slots, hows;
		char zSlot[16];
		int iNext = 0;
		for ( const char *p = sArgs.c_str() + iUsed; sscanf( p, "%15s%n", zSlot, &iNext ) == 1; p += iNext )
		{
			UINT8 ubSlot = 0, ubHow = 0;
			const char *zNum = zSlot;
			if ( !_stricmp( zSlot, "face" ) )
				ubHow = 3;
			else
			{
				if ( zSlot[0] == 'c' ) ubHow = 1;
				else if ( zSlot[0] == 'u' ) ubHow = 2;
				if ( ubHow != 0 )
					zNum = zSlot + 1;
				if ( !AidSlot( pSoldier, zNum, ubSlot ) )
				{
					ShowStatus( "/mapinv: no slot '%s'.", zSlot );
					return TRUE;
				}
			}
			slots.push_back( ubSlot );
			hows.push_back( ubHow );
		}
		for ( size_t i = 0; i < slots.size(); i++ )
		{
			INT8 bOK = MapInvClickAid( pSoldier, slots[i], hows[i] );
			if ( bOK == 0 && i == 0 && guiInvRetries++ < 40 )
				return FALSE;		// the panel shows that merc's inventory from the next frame
			guiInvRetries = 0;
			OBJECTTYPE &slot = pSoldier->inv[ slots[i] ];
			Log( "%s: /mapinv soldier %u slot %u how %u: %s; slot now item %u x%u, cursor %s %u x%u", Side(), (UINT16)pSoldier->ubID, slots[i], hows[i],
				bOK > 0 ? "clicked" : "NOT clicked", slot.usItem, slot.ubNumberOfObjects, gpItemPointer != NULL ? "item" : "empty",
				gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
			if ( bOK <= 0 )
				break;
		}
		ShowStatus( "/mapinv: %u clicks.", (UINT32)slots.size() );
		return TRUE;
	}

	static void AidPoolLog( const char *pWhy )
	{
		std::string sList;
		UINT32 uiCount = 0;
		for ( size_t i = 0; i < pInventoryPoolList.size(); i++ )
		{
			WORLDITEM &w = pInventoryPoolList[i];
			if ( !w.fExists || !w.object.exists() )
				continue;
			char z[48];
			_snprintf( z, sizeof(z) - 1, "%s%u:%u x%u at %d%s", uiCount ? ", " : "", (UINT32)i, w.object.usItem, w.object.ubNumberOfObjects, w.sGridNo,
				( w.usFlags & WORLD_ITEM_REACHABLE ) ? "" : " unreachable" );
			z[ sizeof(z) - 1 ] = '\0';
			sList += z;
			uiCount++;
		}
		Log( "%s: /pool %s: %u entries [%s]; cursor %s %u x%u", Side(), pWhy, uiCount, sList.c_str(), gpItemPointer != NULL ? "item" : "empty",
			gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
	}

	static void AidPool( const std::string &sArgs )
	{
		int iX = 0, iY = 0, iZ = 0;
		if ( sscanf( sArgs.c_str(), "sort %d", &iX ) == 1 && iX >= 0 && iX < SORT_OPS )		// a sort button (SORT_*)
		{
			Log( "%s: /pool sort %d: %s", Side(), iX, UIPoolSort( (UINT8)iX ) ? "asked" : "NOT asked" );
			return;
		}
		if ( sscanf( sArgs.c_str(), "open %d %d %d", &iX, &iY, &iZ ) == 3 )
		{
			// another sector's inventory (the test of its shared list).
			INT8 bOK = MapPoolAid( 3, iX + 100 * iY + 10000 * iZ, 0 );
			Log( "%s: /pool open %d %d %d: %s", Side(), iX, iY, iZ, bOK > 0 ? "done" : "NOT done" );
			return;
		}
		if ( sArgs == "open" || sArgs == "close" )
		{
			INT8 bOK = MapPoolAid( sArgs == "open" ? 0 : 1, 0, 0 );
			Log( "%s: /pool %s: %s", Side(), sArgs.c_str(), bOK > 0 ? "done" : "NOT done" );
			if ( sArgs == "open" && bOK > 0 )
				AidPoolLog( "opened" );
			return;
		}
		AidPoolLog( "log" );
		SectorInvLog( Side() );		// the shared list as I have it
	}

	static void AidPoolClick( const std::string &sArgs )
	{
		char	zWhat[32] = "", zHow[16] = "";
		sscanf( sArgs.c_str(), "%31s %15s", zWhat, zHow );
		INT32 iIndex = -1;
		if ( !strncmp( zWhat, "item:", 5 ) )
		{
			UINT16 usItem = (UINT16)atoi( zWhat + 5 );
			for ( size_t i = 0; i < pInventoryPoolList.size() && iIndex < 0; i++ )
				if ( pInventoryPoolList[i].fExists && pInventoryPoolList[i].object.exists() && pInventoryPoolList[i].object.usItem == usItem )
					iIndex = (INT32)i;
		}
		else if ( !strcmp( zWhat, "empty" ) )
		{
			for ( size_t i = 0; i < pInventoryPoolList.size() && iIndex < 0; i++ )
				if ( !pInventoryPoolList[i].object.exists() )
					iIndex = (INT32)i;
		}
		else if ( zWhat[0] >= '0' && zWhat[0] <= '9' )
			iIndex = atoi( zWhat );
		if ( iIndex < 0 || iIndex >= (INT32)pInventoryPoolList.size() )
		{
			Log( "%s: /poolclick %s: no such entry; NOT clicked", Side(), zWhat );
			ShowStatus( "/poolclick: no entry '%s'.", zWhat );
			return;
		}
		// shift, ctrl, ctrlshift, right, rightshift, rightctrl (the keys and the button)
		UINT8 ubHow = ( strstr( zHow, "shift" ) ? 1 : 0 ) | ( strstr( zHow, "ctrl" ) ? 2 : 0 ) | ( !strncmp( zHow, "right", 5 ) ? 4 : 0 );
		INT8 bOK = MapPoolAid( 2, iIndex, ubHow );
		Log( "%s: /poolclick %s: entry %d %s; entry now item %u x%u, cursor %s %u x%u", Side(), zWhat, iIndex, bOK > 0 ? "clicked" : "NOT clicked",
			pInventoryPoolList[ iIndex ].object.usItem, pInventoryPoolList[ iIndex ].object.ubNumberOfObjects, gpItemPointer != NULL ? "item" : "empty",
			gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
	}

	// "/spopup <obj> [take|box|unload]": a click on the open sector stack list (SectorPopupAid).
	static void AidSectorPopup( const std::string &sArgs )
	{
		char	zHow[16] = "take";
		int		iObj = 0;
		sscanf( sArgs.c_str(), "%d %15s", &iObj, zHow );
		UINT8	ubHow = !strcmp( zHow, "box" ) ? 1 : !strcmp( zHow, "unload" ) ? 2 : 0;
		INT8	bOK = iObj >= 0 && iObj < 256 ? SectorPopupAid( (UINT8)iObj, ubHow ) : -1;
		Log( "%s: /spopup object %d %s: %s; box %s, cursor %s %u x%u", Side(), iObj, zHow, bOK > 0 ? "clicked" : "NOT clicked (no sector stack list)",
			InItemDescriptionBox() ? "open" : "closed", gpItemPointer != NULL ? "item" : "empty", gpItemPointer != NULL ? gpItemPointer->usItem : 0,
			gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
	}

	// "/template write|read <merc> <name>": the stash's template buttons (WriteEquipmentTemplate
	// writes <name>.txt from the merc's slots; ReadEquipmentTable reads it, as the menu's choice does).
	static void AidTemplate( const std::string &sArgs )
	{
		char	zHow[16], zWho[64], zName[64];
		if ( sscanf( sArgs.c_str(), "%15s %63s %63s", zHow, zWho, zName ) < 3 )
		{
			ShowStatus( "Usage: /template write|read <merc> <name>" );
			return;
		}
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		if ( pSoldier == NULL )
		{
			ShowStatus( "/template: no merc '%s' here.", zWho );
			return;
		}
		if ( !_stricmp( zHow, "write" ) )
		{
			CHAR16 wzName[64];
			swprintf( wzName, L"%S", zName );
			WriteEquipmentTemplate( pSoldier, wzName );
		}
		else
			ReadEquipmentTable( pSoldier, std::string( zName ) + ".txt" );
		Log( "%s: /template %s soldier %u %s: done", Side(), zHow, (UINT32)pSoldier->ubID, zName );
	}

	// "/pocket <merc> <slot> <item> [ammo]": the pocket popup's option (PocketPopupAid).
	static void AidPocket( const std::string &sArgs )
	{
		char	zWho[64], zSlot[16], zHow[16] = "";
		int		iItem = 0;
		if ( sscanf( sArgs.c_str(), "%63s %15s %d %15s", zWho, zSlot, &iItem, zHow ) < 3 )
		{
			ShowStatus( "Usage: /pocket <merc> <slot> <item> [ammo]" );
			return;
		}
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		UINT8 ubSlot = 0;
		if ( pSoldier == NULL || !AidSlot( pSoldier, zSlot, ubSlot ) )
		{
			ShowStatus( "/pocket: no merc '%s' or slot '%s'.", zWho, zSlot );
			return;
		}
		BOOLEAN fOK = PocketPopupAid( pSoldier, ubSlot, (UINT16)iItem, !strcmp( zHow, "ammo" ) );
		Log( "%s: /pocket soldier %u slot %u item %d%s: %s; slot now item %u x%u", Side(), (UINT32)pSoldier->ubID, ubSlot, iItem,
			!strcmp( zHow, "ammo" ) ? " ammo" : "", fOK ? "chosen" : "NOT chosen", pSoldier->inv[ ubSlot ].usItem, pSoldier->inv[ ubSlot ].ubNumberOfObjects );
	}

	static UINT32	guiPopupRetries = 0;
	static BOOLEAN AidPopup( const std::string &sArgs )		// FALSE: again next frame
	{
		char	zWho[64], zSlot[16], zHow[16] = "take";
		int		iObj = 0;
		if ( sscanf( sArgs.c_str(), "%63s %15s %d %15s", zWho, zSlot, &iObj, zHow ) < 3 )
			return ShowStatus( "Usage: /popup <merc> <slot> <obj> [take|place|unload]" ), TRUE;
		SOLDIERTYPE *pSoldier = AidMerc( zWho );
		UINT8 ubSlot = 0;
		if ( pSoldier == NULL || !AidSlot( pSoldier, zSlot, ubSlot ) || iObj < 0 || iObj > 255 )
			return ShowStatus( "/popup: no merc '%s' or slot '%s'.", zWho, zSlot ), TRUE;
		UINT8 ubHow = !strcmp( zHow, "place" ) ? 1 : !strcmp( zHow, "unload" ) ? 2 : 0;
		INT8 bOK = StackPopupAid( pSoldier, ubSlot, (UINT8)iObj, ubHow );
		if ( bOK == 0 && guiPopupRetries++ < 40 )
			return FALSE;		// the merc's inventory is being shown: again next frame
		guiPopupRetries = 0;
		OBJECTTYPE &slot = pSoldier->inv[ ubSlot ];
		Log( "%s: /popup soldier %u slot %u object %d %s: %s; slot now item %u x%u, cursor %s %u x%u", Side(), (UINT16)pSoldier->ubID, ubSlot, iObj, zHow,
			bOK > 0 ? "clicked" : "NOT clicked", slot.usItem, slot.ubNumberOfObjects, gpItemPointer != NULL ? "item" : "empty",
			gpItemPointer != NULL ? gpItemPointer->usItem : 0, gpItemPointer != NULL ? gpItemPointer->ubNumberOfObjects : 0 );
		return TRUE;
	}

	// The map screen's aids; FALSE: run again next frame.
	static BOOLEAN RunMapAid( const std::string &sText )
	{
		size_t uiSpace = sText.find( ' ' );
		std::string sCmd = sText.substr( 0, uiSpace ), sArgs = uiSpace == std::string::npos ? "" : sText.substr( uiSpace + 1 );
		if ( sCmd == "/mapinv" )
			return AidMapInv( sArgs );
		if ( sCmd == "/pool" )
			AidPool( sArgs );
		else if ( sCmd == "/poolclick" )
			AidPoolClick( sArgs );
		else if ( sCmd == "/spopup" )
			AidSectorPopup( sArgs );
		else if ( sCmd == "/template" )
			AidTemplate( sArgs );
		else if ( sCmd == "/pocket" )
			AidPocket( sArgs );
		else if ( sCmd == "/popup" )
			return AidPopup( sArgs );
		else if ( sCmd == "/invslots" )
			AidInvSlots( sArgs );
		else if ( sCmd == "/care" )
			AidCare( sArgs );
		else if ( sCmd == "/desc" )
			return AidDesc( sArgs );		// Part A2 tests: the map panel's box
		else
			return FALSE;		// a tactical aid: waits for tactical
		return TRUE;
	}

	void ItemCmdsUpdate()
	{
		MenuWatch();			// a menu whose merc or target changed closes
		TrapBoxUpdate();		// my trap boxes (client)
		UnderBoxUpdate();		// the game under a box
		SectorInvUpdate();		// the host's lists, my stash view
		if ( IsClient() )
			BoxRefresh();
		else if ( IsHost() && IsActive() )
		{
			HostWatchHolders();
			if ( gBoxWait.fSector )
				BoxRefresh();		// my own box of a sector entry, after my own action
		}
		// "/mapinv mark <label>": the test's block marker, on any screen.
		if ( !gAids.empty() && gAids.front().compare( 0, 13, "/mapinv mark " ) == 0 )
		{
			Log( "%s: /mapinv mark %s", Side(), gAids.front().substr( 13 ).c_str() );
			gAids.erase( gAids.begin() );
			return;
		}
		if ( guiCurrentScreen == MAP_SCREEN )
		{
			// a client's attach, detach or ammo click closed the description box (tactical's HandleItemDescriptionBox
			// does this there; the map screen has no such step).
			if ( gfMapBoxClose )
			{
				gfMapBoxClose = FALSE;
				fItemDescDelete = FALSE;
				if ( InItemDescriptionBox() )
				{
					DeleteItemDescriptionBox();
					fTeamPanelDirty = TRUE;
					fMapPanelDirty = TRUE;
				}
			}
			if ( !gAids.empty() && RunMapAid( gAids.front() ) )
				gAids.erase( gAids.begin() );
			return;
		}
		if ( guiCurrentScreen != GAME_SCREEN || !gfWorldLoaded )
			return;
		// The answer set by "/pickup ... menu": once that merc's menu is open here (a client: the host's menu).
		if ( gAutoMenu.fActive )
		{
			SOLDIERTYPE	*pMenu = NULL, *pOpp = NULL;
			INT32		sMenuGridNo = 0;
			ITEM_POOL	*pMenuPool = NULL;
			if ( ItemPickupMenuState( &pMenu, &sMenuGridNo, &pOpp, &pMenuPool ) && pMenu != NULL && (UINT16)pMenu->ubID == gAutoMenu.usID )
			{
				// The rows: a steal menu's pool lists the target's slots; a pickup menu counts its own (ItemPickupMenuCount).
				std::vector<UINT16> rowItems;
				if ( pOpp != NULL )
					for ( ITEM_POOL *p = pMenuPool; p != NULL; p = p->pNext )
						rowItems.push_back( pOpp->inv[ p->iItemIndex ].usItem );
				UINT8 ubTotal = pOpp != NULL ? (UINT8)rowItems.size() : ItemPickupMenuCount();
				if ( !gAutoMenu.fSeen )
				{
					gAutoMenu.fSeen = TRUE;
					gAutoMenu.uiSeen = GetTickCount();
					Log( "%s: /%s menu of soldier %u open: %u rows, answer in %u ms", Side(), pOpp != NULL ? "steal" : "pickup",
						(UINT16)pMenu->ubID, ubTotal, gAutoMenu.uiAfter );
				}
				if ( GetTickCount() - gAutoMenu.uiSeen >= gAutoMenu.uiAfter )
				{
					std::vector<UINT8> positions = gAutoMenu.positions;
					if ( gAutoMenu.fAll )
						for ( UINT8 i = 0; i < ubTotal; i++ )
							positions.push_back( i );
					for ( size_t i = 0; i < rowItems.size(); i++ )
						if ( std::find( gAutoMenu.items.begin(), gAutoMenu.items.end(), rowItems[i] ) != gAutoMenu.items.end() )
							positions.push_back( (UINT8)i );
					std::vector<UINT32> shown( positions.begin(), positions.end() );
					gAutoMenu.fActive = FALSE;
					BOOLEAN fOK = pOpp != NULL ? ItemPickupMenuStealAnswer( positions.empty() ? NULL : positions.data(), (UINT8)positions.size() )
						: ItemPickupMenuAnswer( positions.empty() ? NULL : positions.data(), (UINT8)positions.size() );
					Log( "%s: /%s menu of soldier %u answered: positions [%s] of %u%s", Side(), pOpp != NULL ? "steal" : "pickup",
						(UINT16)pMenu->ubID, ListText( shown ).c_str(), ubTotal, fOK ? "" : " (not taken)" );
				}
			}
		}
		if ( gAids.empty() || gfInItemPickupMenu )
			return;
		std::string sText = gAids.front();
		if ( RunAid( sText ) )
			gAids.erase( gAids.begin() );
	}

	void ItemCmdsStop()
	{
		gDrag.fActive = FALSE;
		gInFlight.clear();
		gfBeginPending = FALSE;
		gPickupOrders.clear();
		gHostMenus.clear();
		gClientMenu = CLIENT_MENU();
		gAids.clear();
		gAutoMenu = AUTO_MENU();
		gHolders.clear();
		gHolder = CLIENT_HOLDER();
		gPlace.fValid = FALSE;
		guiLastMoveSeq = guiLastMoveAnswered = 0;
		guiInvRetries = 0;
		gubBoxAnswer = 0;
		gPool = POOL_DRAG();
		gfPoolBeginPending = FALSE;
		gHostPool = HOST_POOL();
		SectorInvStop();
		gfKeyBeginPending = FALSE;
		gBoxWait = BOX_WAIT();
	}

	BOOLEAN ReloadAllSkips( SOLDIERTYPE *pSoldier )
	{
		if ( !IsHost() || pSoldier == NULL )
			return FALSE;
		if ( ControlOwnerOf( pSoldier ) == gubReloadAllPlayer )
			return FALSE;
		Log( "host: reload all for player %u skips soldier %u (%s, player %u's)", gubReloadAllPlayer, (UINT16)pSoldier->ubID,
			Name( pSoldier ).c_str(), ControlOwnerOf( pSoldier ) );
		return TRUE;
	}

	// reload all (HandleTBReloadAll, the reload-all key) for my squad: a command (CMD_ITEM_OP reloadall).
	BOOLEAN UIReloadAll( INT8 bSquad )
	{
		if ( !IsClient() || !ControlHooksOn() || ControlIsApplying() )
			return FALSE;
		SOLDIERTYPE *pSoldier = NULL;
		if ( gusSelectedSoldier != NOBODY )
			pSoldier = gusSelectedSoldier;
		if ( pSoldier == NULL || ControlOwnerOf( pSoldier ) != LocalPlayerID() )
			return ControlClientRefuses( pSoldier, "Reloading all without a merc of yours selected" );
		return UIInvOp( INV_OP_RELOADALL, pSoldier, 0xFF, 0, -1, 0, (UINT8)bSquad );
	}
}
