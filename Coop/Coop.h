#ifndef __COOP_H
#define __COOP_H

// Campaign co-op: one host simulates the game, clients send commands and show the host's results.
// Separate from the 1.13 multiplayer in Multiplayer/: co-op never sets is_networked, is_client or
// is_server, and with co-op off every hook does nothing. Engine hooks into this module are marked "// coop".
//
// Settings: Coop.ini, section [Coop]; each key can be given on the command line too (-COOP_MODE=host).

#include <string>
#include <utility>
#include <vector>

#include "types.h"

class SOLDIERTYPE;
class OBJECTTYPE;
struct TAG_STRUCTURE;		// STRUCTURE (Structure Internals.h)
struct TAG_ITEM_POOL;		// ITEM_POOL (Handle Items.h)
struct IMP_CREATE_VALUES;
class REAL_OBJECT;

namespace coop
{
	enum Mode
	{
		MODE_OFF = 0,
		MODE_HOST,
		MODE_CLIENT,
	};

	// Once, from InitializeGame().
	void Init();
	// Once, from ShutdownGame().
	void Shutdown();
	// Every frame, from GameLoop().
	void Update();

	Mode GetMode();

	inline bool IsActive()	{ return GetMode() != MODE_OFF; }
	inline bool IsHost()	{ return GetMode() == MODE_HOST; }
	inline bool IsClient()	{ return GetMode() == MODE_CLIENT; }

	// Chat box (the 1.13 one). Does nothing unless co-op is on and connected.
	void OpenChat();
	// Tactical keys co-op uses (Y = chat; on a client Ctrl+T and Ctrl+X, the turn mode, are refused). TRUE: the key was
	// used, skip it.
	BOOLEAN HandleTacticalKey( UINT16 usEvent, UINT32 usParam, UINT16 usKeyState );

	// From CreateSavedGameFileNameFromNumber: the co-op sync slot gets a file name of its own while co-op is on.
	// TRUE: pName (MAX_PATH bytes) is set.
	BOOLEAN SaveFileName( UINT8 ubSlot, const char *pSaveDir, char *pName );
	// From LoadSavedGame: co-op's own slots, past the load screen's (they can be loaded, but are never the "last saved" one).
	BOOLEAN SaveSlotIsCoop( UINT8 ubSlot );
	// From HandleDialogue: a battle sound held while its merc talked comes out of the dialogue queue (log only).
	void HeldSoundPlays( SOLDIERTYPE *pSoldier, UINT32 uiSound );
	// From the main menu's loop: TRUE once when a client should open the load screen to load the host's game.
	BOOLEAN MainMenuWantsLoad();

	// Control of the player's mercs (CoopControl.cpp). Each merc belongs to one player; only that player may
	// select and order it. A client's orders go to the host as commands; the host runs them and sends the
	// result to every client: a path as MOVE (path only), its animation as ANIM. A client never searches for a path.
	//
	// From SOLDIERTYPE::EVENT_InternalGetNewSoldierPath, before anything else. TRUE: handled, return fResult.
	// From ContinueMercMovement (a click on the portrait of a merc that stopped on its way), before it locks the UI. TRUE: a
	// client's order went to the host (CMD_MOVE), or it is another player's merc (refused).
	BOOLEAN UIContinueMove( SOLDIERTYPE *pSoldier, INT32 sDestGridNo );
	BOOLEAN NewPath( SOLDIERTYPE *pSoldier, INT32 sDestGridNo, UINT16 usMovementAnim, BOOLEAN fFromUI,
		BOOLEAN fForceRestart, BOOLEAN &fResult, void *pCaller );
	// From UIHandleSoldierStanceChange, before anything else. TRUE: handled, return.
	BOOLEAN UIStanceChange( UINT16 usSoldierID, INT8 bNewStance );
	// From MakeSoldierTurn (the UI's look command: turn towards a tile, or ready the weapon if already facing it),
	// before anything else. TRUE: handled, return fResult.
	BOOLEAN UITurn( SOLDIERTYPE *pSoldier, INT16 sXPos, INT16 sYPos, BOOLEAN &fResult );
	// From InternalSelectSoldier. FALSE: this player may not select that soldier.
	BOOLEAN MaySelect( UINT16 usSoldierID, BOOLEAN fFromUI );

	// Vehicles: the driver's Shift key (through obstacles), and whether this player's view follows that merc.
	BOOLEAN VehicleRams( SOLDIERTYPE *pVehicle );
	BOOLEAN MyView( SOLDIERTYPE *pSoldier );
	// From ScreenMsg, once the line is made. TRUE (host, running a client's command): the line is that player's (why
	// the engine refused it), sent back with the command's result; do not show it here. Else a host line of the game
	// events goes to every client as MAP_MESSAGE and is shown here too (FALSE).
	BOOLEAN ScreenMsgCaptured( UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText );
	// From HandleItemPointerClick, before anything else. TRUE (client) only for another player's merc: refused,
	// return; the click goes on to its own checks and to UIItemPointerClick.
	BOOLEAN UIItemPointerRefused( SOLDIERTYPE *pSoldier );
	// CoopItemCmds.cpp: a client's pick up, drop, give and throw are commands to the host.
	// From HandleItemPointerClick once its own checks passed, where it picks its branch: pGiveTo = the talkable
	// soldier under the cursor (its give branch), pTarget = the soldier under the cursor (or NULL), sDist = the
	// distance it measured. TRUE (client): handled (sent, or refused with a line), return fResult.
	BOOLEAN UIItemPointerClick( SOLDIERTYPE *pSoldier, INT32 usMapPos, SOLDIERTYPE *pGiveTo, SOLDIERTYPE *pTarget, INT16 sDist,
		BOOLEAN &fResult );
	// From BeginItemPointer before its move to the cursor, and after it: a client keeps the slot as it was (the drag
	// is local until the drop's command names it).
	void ItemPointerBegins( SOLDIERTYPE *pSoldier, UINT8 ubSlot );
	void ItemPointerBegun( SOLDIERTYPE *pSoldier, UINT8 ubSlot );
	// From SoldierPickupItem, first. TRUE: handled, return. Client: the order of the player's merc goes to the host
	// (CMD_PICKUP). Host: a client's merc's pickup outside a command (the walk's re-order) ran inside, as a command.
	BOOLEAN SoldierPickup( SOLDIERTYPE *pSoldier, INT32 iItemIndex, INT32 sGridNo, INT8 bZLevel );
	// From SoldierGetItemFromWorld, first. TRUE (client): handled, return: the pickup menu's choice goes to the host;
	// anything else is refused.
	BOOLEAN PickupFromWorld( SOLDIERTYPE *pSoldier, INT32 iItemIndex, INT32 sGridNo, INT8 bZLevel, BOOLEAN *pfSelectionList );
	// From HandleSoldierPickupItem where the pickup menu opens (the soldier frozen already). TRUE (host, a client's
	// merc): the menu went to that player as PICKUP_MENU; return.
	BOOLEAN PickupMenuToPlayer( SOLDIERTYPE *pSoldier, INT32 sGridNo, INT8 bZLevel );
	// From HandleSoldierPickupItem where the merc finds nothing to take: host: after an order at items, "the item is
	// gone" to that merc's player.
	void PickupFoundNothing( SOLDIERTYPE *pSoldier, INT32 sGridNo );
	// From HandleAutoPlaceFail (fPickup) and ReturnItemToPlayerIfNecessary, where an item that does not fit would go
	// onto the host player's cursor. 0: not a client's merc (as before); 1 (host, a client's merc whose player
	// holds an item already): the item goes to the ground; 2 (host, a client's merc): it went to that player's cursor
	// holder and cursor (HOLDER).
	INT8 ItemToPlayerCursor( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, BOOLEAN fPickup );
	// CoopItemCmds.cpp: a client's inventory panel placement is a command (CMD_ITEM_MOVE); what a swap leaves on
	// the cursor is that player's cursor holder on the host. From SMInvClickCallback with an item on the cursor, once
	// its action point check passed, before its own branches. TRUE (client): refused with a line, return.
	BOOLEAN UIInvPlaceBegins( SOLDIERTYPE *pDest, UINT8 ubSlot );
	// From SMInvClickCallback once UIHandleItemPlacement placed it: a client sends the move (shown here at once).
	void UIInvPlaced( SOLDIERTYPE *pDest, UINT8 ubSlot );
	// From SMInvClickCallback's Ctrl branches and before the merge question. TRUE (client): refused ("... is not
	// possible for clients yet"), return.
	BOOLEAN UIInvRefused( SOLDIERTYPE *pSoldier, const char *pWhat );
	// CoopItemCmds.cpp: the inventory actions that roll or change the soldier are commands (CMD_ITEM_OP), run
	// on the host with the engine's own code; nothing changes here until the host's SLOT, HOLDER and state groups.
	enum InvOp
	{
		INV_OP_SORT = 0,		// Ctrl+click on a slot, no item on the cursor: CleanUpStack( slot, NULL )
		INV_OP_CTRL,			// Ctrl+click with an item on the cursor: CleanUpStack with it, else attach each object
		INV_OP_MERGE,			// the merge question answered "yes": AttachObject (MergeMessageBoxCallBack)
		INV_OP_ATTACH,			// the description box: the cursor item into an attachment slot (DoAttachment)
		INV_OP_DETACH,			// the description box: an attachment onto the cursor (RemoveAttachment)
		INV_OP_UNLOAD,			// Shift+right click on a gun (the panel) or the box's ammo button: the magazine onto the cursor
		INV_OP_RELOAD,			// the box's ammo button with ammo on the cursor (EmptyWeaponMagazine, ReloadGun)
		INV_OP_APPLY,			// the cursor item on the merc's body (SMInvClickCamoCallback: ApplyConsumable)
		INV_OP_AUTORELOAD,		// the reload key or click (AutoReload)
		INV_OP_STACKPLACE,		// the stack popup, the cursor item on object ubSub of a slot's stack (ReloadGun, PlaceObjectAtObjectIndex)
		INV_OP_RELOADALL,		// reload all of a squad (HandleTBReloadAll; ubFlag: the squad)
		INV_OP_ACCOUNTMONEY,	// money from the account onto an empty cursor (RemoveMoney; iPos: the amount)
		INV_OP_MONEYADD,		// a split while holding money adds to it (from slot ubSlot; the account's box needs an empty cursor)
		INV_OP_ITEMDESC,		// a transformation menu option. ubFlag: TF_*; ubSub: the stack object (an attachment: its
								// parent's); iPos: the argument (bits 0-15), the attachment's index + 1 (bits 16-23, 0: none), the
								// client's screen (bits 24-31); usAttach: the attachment's item
		INV_OP_AUTOPLACE,		// Ctrl+click on a sector item: it into the merc (BeginInventoryPoolPtr's Ctrl
								// branch; ubFlag 1: Shift, the whole stack, a rest back into its slot)
		INV_OP_CLEANSTACK,		// Ctrl+click with the cursor's item on a sector item (CleanUpStack)
		INV_OP_POCKETFILL,		// the pocket popup's stash item into pocket iPos (PocketPlaceFromStack; sector target)
		INV_OP_POCKETAMMO,		// the pocket popup's magazines usAttach from a stash crate into pocket iPos
								// (PocketAmmoFromCrate; the crate is the sector target)
		INV_OP_LAST = INV_OP_POCKETAMMO
	};
	// the transformation menu's options (Interface Items.cpp), run on the host by ItemDescHeadlessRun.
	enum TransformKind
	{
		TF_TRANSFORM = 0,		// a Transform[] entry (argument: its index); TransformFromItemDescBox
		TF_CRATE_POOL,			// an ammo crate in the sector inventory into magazines (argument: the magazine item)
		TF_CRATE_INV,			// an ammo crate in a merc's slot into the merc's pockets
		TF_BLOWUP,				// a grenade blown up in the inventory
		TF_ARM,					// a bomb armed (argument: the timer or frequency box's answer)
		TF_DISARM,				// an armed bomb disarmed (the yes)
		TF_GRENADEMODE,			// delayed grenade explosion on or off
		TF_KINDS
	};
	// From ItemDescTransformRegionCallback's left click: TRUE (client): refused with a line (another player's merc, an
	// item in no slot), return.
	BOOLEAN UITransformMenuRefused();
	// From each option's action, after the client's own boxes answered, before the engine's work: TRUE (client): sent to
	// the host as a command (CMD_ITEM_OP; a sector item or its attachment as its sector target) or refused; TRUE (host):
	// a sector item's option ran on the shared list; the caller returns.
	BOOLEAN UITransformOp( UINT8 ubKind, INT32 iArg );
	// From TransformObject's "dropped to the sector inventory" box: TRUE (host, running a client's command): it opens on
	// that client (with the command's result), not here.
	BOOLEAN HostResultBox( const CHAR16 *pText );
	// From AutoPlaceObjectToWorld: TRUE (host, running a client's command): the item went into the merc's sector (the
	// shared list if a player views it, else the world or the other sector's items); fPlaced: the function's result.
	BOOLEAN HostCmdPlaceToWorld( SOLDIERTYPE *pSoldier, OBJECTTYPE *pObj, INT32 sGridNo, INT8 bLevel, BOOLEAN &fPlaced );
	// From AddItemToPool, first. TRUE: the item was dropped off a merc in another sector and is in that sector now.
	BOOLEAN AwayItemToPool( OBJECTTYPE *pObj );
	// From the UI site of that action (Interface Panels.cpp, Interface Items.cpp), after the engine's own checks of that
	// site, before its call. ubSlot: the slot it works on (0xFF: none); ubSub, iPos: the object in the stack and the
	// attachment position (the description box); usAttach: the attachment's item (detach); ubFlag: AutoReload's "even
	// if not empty", for an unload 1 = the description box's button. TRUE (client): sent or refused; the caller returns.
	BOOLEAN UIInvOp( UINT8 ubOp, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubSub = 0, INT32 iPos = -1, UINT16 usAttach = 0, UINT8 ubFlag = 0 );
	// From MergeMessageBoxCallBack's "no" once UIHandleItemPlacement placed it: the placement the click approved.
	void UIInvMergeDeclined( SOLDIERTYPE *pDest, UINT8 ubSlot );
	// around BeginKeyRingItemPointer's take (before it; after it once the cursor holds the keys): a client's drag
	// from that key ring position.
	void KeyRingPointerBegins( SOLDIERTYPE *pSoldier, UINT8 ubPos );
	void KeyRingPointerBegun( SOLDIERTYPE *pSoldier, UINT8 ubPos );
	// From KeyRingSlotInvClickCallback with a key on the cursor, after its point checks. TRUE (client): sent as a move to
	// the key ring (or refused), return.
	BOOLEAN UIKeyRingPlace( SOLDIERTYPE *pRingOwner, UINT8 ubPos );
	// From RemoveMoney (the description box's money split) once the engine's own cursor check passed. TRUE (client):
	// refused, return (the caller resets the amounts). UIMoneySplitDone after the split: the drag with its amount.
	// money from the account and a split while holding money are commands (TRUE: sent or refused).
	BOOLEAN UIMoneySplitRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot, BOOLEAN fFromAccount, UINT32 uiAmount );
	void UIMoneySplitDone( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT32 uiAmount );
	// From HandleTBReloadAll: TRUE (client): sent as a command (or refused), return.
	BOOLEAN UIReloadAll( INT8 bSquad );
	// from the three merc loops of HandleTBReloadAllForSquad: TRUE (host): the merc belongs to another
	// player than the one who ordered the reload all (the host's own key: the host), skip it.
	BOOLEAN ReloadAllSkips( SOLDIERTYPE *pSoldier );
	// CoopItemCmds.cpp: the map screen's inventory and the sector inventory of the loaded sector use the same
	// commands (CMD_ITEM_MOVE with a sector end, CMD_ITEM_OP). From MAPInvClickCallback's pick-up, after
	// MAPBeginItemPointer (ItemPointerBegins before it): the drag from that slot.
	void MapItemPointerBegun( SOLDIERTYPE *pSoldier, UINT8 ubSlot );
	// From MAPBeginItemPointer's Ctrl branch (the item into the sector) once CanPlayerUseSectorInventory allowed it,
	// pObj holding what was taken from the slot. TRUE (client): sent as a move to the sector, pObj emptied.
	BOOLEAN UIMapSlotToSector( SOLDIERTYPE *pSoldier, UINT8 ubSlot, OBJECTTYPE *pObj );
	// from MAPInvClickCallback's pick-up before anything changes (the zipper, the
	// take): a client's Ctrl+click of another player's merc or of a merc outside the loaded sector. TRUE: refused, return.
	BOOLEAN UIMapCtrlPickupRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot );
	// From SMInvClickCallback and KeyRingItemPanelButtonCallback (tactical), first, host and client: another player's
	// merc's items stay with it in tactical (the map screen allows it). TRUE: refused (a line says
	// whose merc it is), return. Only a left click that puts the cursor's item into an empty slot (a give) goes on.
	BOOLEAN TacticalSlotRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot, INT32 iReason );
	// From MapInvenPoolSlots' left click (not the zoom input) on stash entry iIndex. TRUE (client): refused with a line
	// (another sector than the loaded one, delete, the militia and move flags, Ctrl and Alt, a swap with a sector item).
	BOOLEAN UIPoolClickRefused( INT32 iIndex );
	// Around BeginInventoryPoolPtr (stash entry iIndex): a client keeps the world item it came from.
	void UIPoolBegins( INT32 iIndex );
	void UIPoolBegun( INT32 iIndex );
	// Around PlaceObjectInInventoryStash with the cursor's item: TRUE (client): refused, return; after it placed: a
	// client sends the move to the sector (the cursor from a slot or its holder) or only redraws (from the sector).
	BOOLEAN UIPoolPlaceBegins( INT32 iIndex );
	void UIPoolPlaced( INT32 iIndex );
	// From MapInvenPoolSlots' right click (Alt convert) and the sector inventory's equipment template: TRUE: refused with a line (they change the stash itself).
	BOOLEAN UIPoolActionRefused( const char *pWhat );
	// the sector inventory's sort buttons (instead of the engine's sort function) and its two TAB
	// branches (fCtrl: Ctrl+TAB, the move assignment's ignore flag; else TAB, the militia taboo): TRUE: done in co-op
	// (the host ran it on the shared list, or the client sent it as a command, or it was refused with a line).
	enum { SORT_AMMO = 0, SORT_AMMO_BOXES, SORT_STACK_MERGE, SORT_ATTACHMENTS, SORT_EMPTY_LBE, SORT_EJECT_AMMO, SORT_OPS };
	BOOLEAN UIPoolSort( UINT8 ubOp );
	BOOLEAN UIPoolTabFlags( INT32 iIndex, BOOLEAN fCtrl );
	// From AutoPlaceObjectToWorld: TRUE while the host runs a sort on a working copy of a shared list (the new items go
	// into that copy, AutoPlaceObjectInInventoryStash; not into the world, no map screen change).
	BOOLEAN SectorInvSortPlacing();
	// From CreateDestroyMapInventoryPoolButtons' close: TRUE: the stash was a co-op view of the shared list,
	// not saved back (the host changed the world at each command; SaveSeenAndUnseenItems would rebuild it).
	BOOLEAN SectorInvCloseSkipsSave();
	// from BuildStashForSelectedSector and RefreshSeenAndUnseenPools: TRUE: the stash is built as my view of
	// the shared list (the engine skips its own). SectorInvViewing: the open stash is such a view (the engine skips
	// the open's cool-down on it: the host's list had it).
	BOOLEAN SectorInvBuildView( INT16 sMapX, INT16 sMapY, INT16 sMapZ );
	BOOLEAN SectorInvRefreshView();
	BOOLEAN SectorInvViewing();
	// CoopItemCmds.cpp: the stash's own actions as host code on the shared list (a client's
	// command, the host's own run). TRUE: done in co-op, return. UIPoolUnload: MapInvenPoolSlots' Shift+right click
	// unload, before EmptyWeaponMagazine. UIPoolCtrlToMerc: its left click's take with Ctrl (client), before
	// BeginInventoryPoolPtr. UIPoolCleanStack: its Ctrl+click with the cursor's item, before CleanUpStack. UIQuickAttach:
	// popupCallbackItem (the box's attachment list from the stash), before its take: object ubObj of pStack (0xFF: all)
	// into position iPos of the box's object ubStatus.
	BOOLEAN UIPoolUnload( OBJECTTYPE *pEntry, SOLDIERTYPE *pSelected );
	BOOLEAN UIPoolCtrlToMerc( INT32 iIndex );
	BOOLEAN UIPoolCleanStack( INT32 iIndex );
	BOOLEAN UIQuickAttach( OBJECTTYPE *pStack, UINT8 ubObj, UINT8 ubStatus, INT32 iPos );
	// ReadEquipmentTable once its checks passed and the template file is read (pFlat: ApplyEquipmentTemplateFlat's
	// list): a client sends it (CMD_SECTOR_TEMPLATE), the host runs it on the shared list. TRUE: return.
	BOOLEAN UITemplate( SOLDIERTYPE *pSoldier, const UINT16 *pFlat, UINT32 uiCount );
	// The pocket popup's options (an empty pocket's click with the stash shown, Interface Items.cpp), before their work:
	// UIPocketFill a stash entry into the pocket, UIPocketAmmo magazines from a stash crate. TRUE: done in co-op.
	BOOLEAN UIPocketFill( OBJECTTYPE *pEntry, UINT16 usPocket, SOLDIERTYPE *pSoldier );
	BOOLEAN UIPocketAmmo( UINT16 usItem, UINT16 usPocket, SOLDIERTYPE *pSoldier );
	// From ItemPopupRegionCallback (the stack popup, tactical and map screen; ubSlot: the popup's slot, 0xFF: the sector
	// inventory's popup). ubWhat 0: the cursor item clicked on object ubObj; 1: object ubObj taken (empty cursor),
	// before the take; 2: Shift+right click unload of object ubObj. TRUE (client): sent or refused, return.
	BOOLEAN UIStackPopup( UINT8 ubWhat, SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubObj );
	// After the popup's take put object ubObj of that slot onto the cursor: the drag (with its stack index).
	void StackPopupTaken( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT8 ubObj );
	// From RemoveItemPickupMenu as the menu closes: a client cancels a host menu it did not answer.
	void PickupMenuClosed( SOLDIERTYPE *pSoldier );
	// Co-op does not pause. TRUE while co-op is on: the pickup, steal and door menus stop
	// neither the clock nor the timers, and the merc is not frozen meanwhile (InitializeItemPickupMenu,
	// InitializeStealItemPickupMenu, InitDoorOpenMenu, HandleSoldierPickupItem, StealItems).
	BOOLEAN GameRunsUnderMenus();
	// Step 2 (CoopTrapBox.cpp): the stop-time quotes and their trap and mine boxes. Co-op on: from
	// SetStopTimeQuoteCallback, TRUE: the callback is kept for gpBoobyTrapSoldier with the trap state (the engine's
	// global stays unset). From the quote's end (FACE_MODAL), TRUE: that merc's kept callback ran (no EndModalTactical).
	BOOLEAN StopTimeQuoteSet( void (*pCallback)( void ) );
	BOOLEAN StopTimeQuoteEnded( UINT16 usSoldierID );
	// From DoMessageBox, first. TRUE (host, a client's merc): a trap or mine box went to its owner; return. For the
	// host's own merc the callback is swapped for one that checks the answer is still valid (FALSE: open it).
	BOOLEAN TrapBoxOpening( UINT8 ubStyle, const CHAR16 *pText, UINT32 uiFlags, void (*&pCallback)( UINT8 ), UINT8 ubDefaultButton );
	// Step 3 (CoopBox.cpp): from MessageBoxScreenHandle and MPChatScreenHandle each frame, before the box draws: in
	// co-op, a box over tactical runs MainGameScreenHandle first (the world and its picture, no local input).
	void GameFrameUnderBox( UINT32 uiExitScreen );
	// Host, from MapScreenHandle: the loaded sector's tactical runs while the host is on its map screen and another
	// player is in tactical.
	BOOLEAN SectorExitChosen( UINT8 ubDir, INT32 sAdd, BOOLEAN fAll, BOOLEAN fSingle, BOOLEAN fGoto );	// the exit window's OK; TRUE: co-op took it
	BOOLEAN LaptopFrame();		// host, each laptop frame: the clock running under it; TRUE: go to the map screen
	void LaptopLeft();			// host: the laptop closes
	void HostBackgroundTick();
	// The timer callback: the soldiers' timers run on the map screen too (the host's background tactical).
	BOOLEAN BackgroundTimers();
	// TRUE inside that call (MainGameScreenHandle skips input, new boxes and screen moves).
	BOOLEAN UnderBox();
	// From DoMessageBox, after TrapBoxOpening. TRUE (co-op, a box or the chat box open, or boxes waiting): the box waits
	// in order and opens once the screen is free; return.
	BOOLEAN BoxMustWait( UINT8 ubStyle, const CHAR16 *pText, UINT32 uiExitScreen, UINT32 uiFlags, void (*pCallback)( UINT8 ),
		const SGPRect *pRect, UINT8 ubDefault );
	// TRUE: co-op is on and that merc is a client's (the host's UI does not lock or move the camera for it).
	BOOLEAN TrapMercIsClients( SOLDIERTYPE *pSoldier );
	// Using the item in hand (CoopHandUse.cpp). gfShiftBombPlant per merc: from HandleItem where it is set (a client's
	// order: that player's key), and before each later read (the global is the newest HandleItem's, of any merc).
	void ShiftKeySet( SOLDIERTYPE *pSoldier, BOOLEAN &fShift );
	void ShiftKeyOf( SOLDIERTYPE *pSoldier, BOOLEAN &fShift );
	// gubLastTripwire per player: the box's answer, and before its read.
	void TripwireChosen( SOLDIERTYPE *pSoldier, UINT8 ubNetwork );
	void TripwireLast( SOLDIERTYPE *pSoldier, UINT8 &ubNetwork );
	// The skill menu's choices, the \\ key and ESC on a drag (CoopSkills.cpp). TRUE (client): sent as CMD_SKILL or refused.
	enum SkillOp
	{
		SKILL_USE = 0,			// UseSkill: id = the soldier, or NOBODY + the corpse
		SKILL_ARTILLERY,		// OrderArtilleryStrike: id = the team, and the sector
		SKILL_REINFORCE,		// RadioCallReinforcements: id = the number, and the sector
		SKILL_TURNCOAT,			// the turncoat box's answer: id = the approach
		SKILL_STOP_DRAG,
		SKILL_WINDOW_OR_DRAG,
		SKILL_FUNCTION,			// the Ctrl+. box (TacticalFunctionSelectionMessageBoxCallBack): id = its button
		SKILL_OPS
	};
	BOOLEAN UISkill( SOLDIERTYPE *pSoldier, UINT8 ubOp, UINT8 ubSkill, INT32 sTile, UINT32 uiID, UINT32 uiSector );
	// The inventory's keys and buttons (CoopInvKeys.cpp). TRUE: sent as CMD_INV_KEY (client) or refused: return.
	enum InvKey
	{
		INVKEY_SWAP_HANDS = 0,
		INVKEY_SWITCH_WEAPON,		// value: 0 sling, 1 knife, 2 sidearm
		INVKEY_GOGGLES,				// one merc
		INVKEY_GOGGLES_SQUAD,		// value: the squad
		INVKEY_GOGGLES_ALIKE,		// value: the squad
		INVKEY_GAS_MASKS,
		INVKEY_BACKPACK,			// value: 1 drop, 0 pick up
		INVKEY_ZIPPER,				// value: 1 open, 0 close
		INVKEY_TAKE_APART,
		INVKEY_SORT,				// value: 1 merges ammo only
		INVKEY_CRATES,				// value: AMMO_CRATE or AMMO_BOX
		INVKEY_GATHER,
		INVKEY_STORE,
		INVKEY_TAKE,				// value: HandleTacticalTakeInvItem's
		INVKEY_DROP,				// value: the slot
		INVKEY_TRANSFORM,			// value: 0 the item, 1 scope, 2 laser, 3 stock, 4 flashlight
		// With the sector inventory (UISectorKey; the host's own keys too)
		INVKEY_ITEMS_TO_SECTOR,
		INVKEY_PACK_TO_SECTOR,
		INVKEY_ALL_TO_SECTOR,
		INVKEY_SECTOR_TO_MERC,
		INVKEY_SELL_ALL,
		INVKEY_DELETE_ALL,
		INVKEY_OPS
	};
	BOOLEAN UIInvKey( UINT8 ubOp, SOLDIERTYPE *pSoldier, INT32 iArg );
	BOOLEAN UIInvKeySelected( UINT8 ubOp, INT32 iArg );		// the selected merc
	BOOLEAN UISectorKey( UINT8 ubOp );						// the map screen's selected merc and sector
	BOOLEAN KeySkipsMerc( SOLDIERTYPE *pSoldier );			// a key for several mercs: not the ordering player's, skip it
	BOOLEAN KeyRefused( SOLDIERTYPE *pSoldier );			// the same for one merc, with the line
	INT32 KeySquad( INT32 iSquad );							// the ordering player's squad, else iSquad
	// While one lives (host): ground items the engine changes in place are sent at its end.
	struct GroundChanges
	{
		GroundChanges();
		~GroundChanges();
	};
	BOOLEAN UISkillTurncoat( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, INT16 sApproach );
	INT16 TurncoatApproach( INT16 sSelected );		// host: the approach of a client's order, else the box's own
	// While one lives (host): the engine's lines are that merc's action's: a client's merc's go to its player only.
	struct MercLines
	{
		MercLines( SOLDIERTYPE *pSoldier );
		~MercLines();
		SOLDIERTYPE *pOld;
	};
	// A box with only OK about that merc. TRUE (host, a client's merc): it opens on that player.
	BOOLEAN PlayerOKBox( SOLDIERTYPE *pSoldier, const CHAR16 *pText );
	// TRUE: the same player controls both (always TRUE with co-op off).
	BOOLEAN SameOwner( SOLDIERTYPE *pA, SOLDIERTYPE *pB );
	// From MercStealFromMerc, first. TRUE (client, the player's own order): sent as CMD_STEAL (or refused), return.
	BOOLEAN StealOrder( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget );
	// From StealItems where the steal menu opens (two items or more; the pool is the temporary one of slot indices).
	// TRUE (host, a client's merc): the menu went to that player as STEAL_MENU and the pool is freed; return.
	BOOLEAN StealMenuToPlayer( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pOpponent, TAG_ITEM_POOL *pItemPool );
	// From ItemPickupOK's steal branch, first. TRUE (client): the choice went to the host as CMD_STEAL_CHOICE; the menu
	// frees its pool and closes as usual.
	BOOLEAN StealChoice( SOLDIERTYPE *pSoldier, TAG_ITEM_POOL *pItemPool, BOOLEAN *pfSelectionList );
	// From LoadItemCursorFromSavedGame once the block is read. TRUE (client, a sync): the cursor stays empty.
	BOOLEAN ClientSkipsSavedCursor( UINT16 usItem, BOOLEAN fActive );
	// CoopWorldCmds.cpp: a client's doors, containers, switches, climbs, fence cuts and first aid are commands.
	// From UIHandleCMoveMerc's interactive tile branch (a door, container or switch under the cursor), first. TRUE
	// (client): handled (sent as CMD_INTERACT, or refused with a line), return.
	BOOLEAN UIInteract( SOLDIERTYPE *pSoldier, INT32 sIntTileGridNo, TAG_STRUCTURE *pStructure );
	// From InitDoorOpenMenu after its auto-bandage check. TRUE: no menu here, return. Host: a client's merc's menu went
	// to that player (DOOR_MENU). Client: a menu the host did not ask for is not opened.
	BOOLEAN DoorMenuOpens( SOLDIERTYPE *pSoldier, TAG_STRUCTURE *pStructure, UINT8 ubDirection, BOOLEAN fClosingDoor );
	// From the door menu's button press (iIcon: OPEN_DOOR_ICON ... CANCEL_ICON). TRUE (client): the choice went to the
	// host as CMD_DOOR; the menu closes without running it.
	BOOLEAN DoorMenuChoice( SOLDIERTYPE *pSoldier, INT32 iIcon );
	// From PopDownOpenDoorMenu while the menu is still up: a client's host menu closed without a choice tells the host.
	void DoorMenuClosed( SOLDIERTYPE *pSoldier );
	// From the five SOLDIERTYPE::BeginSoldierClimb... functions (roof up and down, fence, window, wall), first. TRUE
	// (client, the player's own order): sent as CMD_CLIMB (or refused), return. Not inside a walk (WalkClimb).
	enum ClimbKind { CLIMB_ROOF_UP = 0, CLIMB_ROOF_DOWN, CLIMB_FENCE, CLIMB_WINDOW, CLIMB_WALL, CLIMB_JUMP, NUM_CLIMB_KINDS };
	BOOLEAN UIClimb( SOLDIERTYPE *pSoldier, UINT8 ubKind, INT32 sTarget = -1 );		// sTarget: where a jump lands
	BOOLEAN JumpIsClients();		// host: a client's jump is checked (Shift and Alt are not this keyboard's)
	// Orders to militia (CoopMilitia.cpp). TRUE (client): sent as CMD_MILITIA_ORDER or refused.
	BOOLEAN UIMilitiaOrder( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pMilitia, INT32 iOrder, BOOLEAN fCanCommunicate, BOOLEAN fAllowSectorOrder );
	BOOLEAN UIMilitiaMove( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pMilitia, INT32 sTile );
	BOOLEAN MilitiaOrderIsClients();	// host: a client's order runs

	// The map screen's arrival sector and helicopter (CoopMapCmds.cpp). TRUE: done here (client: sent; host: refused).
	BOOLEAN ArrivalSectorRequest( INT16 sX, INT16 sY );
	BOOLEAN HeliRouteConfirm();
	BOOLEAN HeliRouteCancel( INT32 iVehicle );		// inside a drawing

	// Militia on the map screen (CoopMilitiaMap.cpp). The town box: a client plans on its own copy, the plan goes to the host when
	// the box closes. Disband: TRUE (client): done there.
	void	MilitiaBoxOpened( INT16 sTown );
	void	MilitiaBoxClosed();
	BOOLEAN MilitiaBoxDisband();
	// Militia routes. TRUE (client): sent to the host, or nothing to do here.
	BOOLEAN MilitiaPlotOpen( INT16 sX, INT16 sY );
	BOOLEAN MilitiaRouteConfirm();
	BOOLEAN MilitiaRouteCancel( UINT8 ubGroup );
	BOOLEAN MilitiaPlotAborted();
	BOOLEAN MilitiaPlotCompleted();
	BOOLEAN MilitiaGroupMen( UINT8 ubGroup, UINT8 ubRank, BOOLEAN fIntoGroup );
	BOOLEAN MilitiaGroupInUse( UINT8 ubGroup );		// host: TRUE: a client draws for it now (a line says so)
	// A menu the engine opens at the end of a talk click (CoopTalk.cpp). TRUE (host, a client's merc): its player opens it.
	enum TalkMenu { TALKMENU_MILITIA = 0, TALKMENU_TURNCOAT };
	BOOLEAN TalkMenuToPlayer( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, UINT8 ubMenu );
	// While one lives (host, a client's merc): the engine finds that merc selected.
	struct ActsAsSelected
	{
		ActsAsSelected( SOLDIERTYPE *pSoldier );
		~ActsAsSelected();
		BOOLEAN	fOn;
		UINT16	usMerc, usOld;
	};
	// From the two UI sites of SwapMercPositions (the X key, ubKind 0, with its action points; a move-mode click on a
	// teammate or civilian, ubKind 1, without), first. TRUE (client): sent as CMD_SWAP (or refused), skip the swap.
	enum SwapKind { SWAP_KEY = 0, SWAP_CLICK = 1 };
	BOOLEAN UISwap( SOLDIERTYPE *pSoldier1, SOLDIERTYPE *pSoldier2, UINT8 ubKind );
	// From SwapMercPositions, last: the host tells the clients both soldiers' tiles (its own X key, the engine's swap of
	// a walk blocked by a teammate, a client's CMD_SWAP; before, only the desync repair moved them).
	void MercsSwapped( SOLDIERTYPE *pSoldier1, SOLDIERTYPE *pSoldier2 );
	// Marks the fence hop a walk makes on its path (HandleGotoNewGridNo): each side plays it as part of the walk.
	// Engine use: { coop::WalkClimb coopWalk; ... }
	struct WalkClimb
	{
		WalkClimb();
		~WalkClimb();
	};
	// From HandleGotoNewGridNo after the combat camera. TRUE (client): the walk's step was handled here (no engine
	// decision: the host's are mirrored), return fResult (CoopAnim.cpp).
	BOOLEAN ClientWalkStep( SOLDIERTYPE *pSoldier, BOOLEAN *pfKeepMoving, BOOLEAN fInitialMove, UINT16 usAnimState, BOOLEAN &fResult );
	// From UIHandleJumpOver once the jump is valid. TRUE (client): refused ("not possible for clients yet"), return.
	// From BeginAutoBandage, first. TRUE (client): refused with a line (the host starts it), return.
	BOOLEAN ClientRefusesAutoBandage();
	// From AutoBandage (start, end) and SetAutoBandageComplete: a log line ("begins", "complete", "ends").
	void AutoBandageStep( const char *pStep );
	// Auto bandage run by a client while the host is away (CoopBandage.cpp). From AutoBandage( TRUE ), first.
	void BandageBegins();
	// FALSE: the host is away and the panel is a client's (no screen lock, mouse region or tactical UI call here).
	BOOLEAN BandageLocalUI();
	// FALSE on a client: the medics' logic, the pause and the time warp are the host's.
	BOOLEAN BandageLogicHere();
	// From AutoBandage( FALSE ), first. TRUE (the client's panel, its own ESC, Enter, Space or Done): sent to the host, return.
	BOOLEAN BandageEndRequest();
	// From AutoBandage( FALSE ) before the "could not be bandaged" box. TRUE: it went to the bandager as a line.
	BOOLEAN BandageFailedNotice( const CHAR16 *pText );
	// From InitSectorExitMenu, first (map edges, exit grids, stairs, the mine warp). TRUE (client): refused with a line
	// (sector exits are the host's for now), return FALSE.
	BOOLEAN ClientRefusesSectorExit( UINT8 ubDirection );
	// Vehicles (CMD_VEHICLE, CoopWorldCmds.cpp). TRUE (client): sent to the host (or refused with a line); return as the
	// engine's own branch would after its action. From CheckForAndHandleHandleVehicleInteractiveClick and
	// VehicleSelection::Functions after their action point check (enter, swap), the team panel's exit button (exit).
	enum { VEHICLE_OP_ENTER = 0, VEHICLE_OP_SWAP, VEHICLE_OP_EXIT };
	BOOLEAN UIVehicle( SOLDIERTYPE *pSoldier, UINT8 ubOp, SOLDIERTYPE *pVehicle, UINT8 ubSeat );
	// From UIHandleMercAttack, before its HandleItem call, with that call's arguments and the soldier under the cursor.
	// On a client the attack of the player's merc goes to the host as a command (CMD_ATTACK);
	// what a client may not attack with yet (throws, launchers, first aid, ...) is refused there. In real time the host
	// also runs the UI's real-time part (NPCFirstDraw is skipped on a client). TRUE: handled, return.
	BOOLEAN UIAttack( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTargetSoldier, INT32 sTargetGridNo, INT8 bTargetLevel, INT32 usMapPos, UINT16 usItem,
		BOOLEAN fCubeLevel2 );
	// From HandleItem while the host runs a client's attack: TRUE then. The host's cursor tile is not the client's
	// (the interactive tile next to the merc is skipped), and the mouse tile becomes the client's click (AttackMapPos).
	BOOLEAN HostRunsClientAttack();
	void AttackMapPos( INT32 &sMapPos );
	// From UIHandleEndTurn (end-turn button, key, turn time limit), before anything else. In the players' turn with
	// co-op on this is a vote (CoopCombat.cpp): a client sends it, the host counts it and ends the turn once every
	// player has voted. TRUE: handled, return. A second press withdraws the player's vote (the
	// button is a toggle); the turn time limit only votes (EndTurnByTimeLimit around its call).
	BOOLEAN UIEndTurn();
	void EndTurnByTimeLimit( BOOLEAN fOn );
	// From RenderSMPanel and RenderTEAMPanel (every frame the panel is shown): the end-turn button looks pressed while
	// this player's end-turn vote stands.
	void EndTurnButtonLook( INT32 iButton );

	// The host runs the game logic; a client in the host's game shows the host's results (CoopWorld.cpp).
	//
	// TRUE on a client in the host's game: AI, sight, noise, the clock and timers are the host's, so the hooked
	// functions return at once.
	BOOLEAN ClientSkipsHostLogic();
	// From ReduceAttackBusyCount and FreeUpAttacker. TRUE on a client in the host's game: the attack busy count is the
	// host's (a value in COMBAT); the call is logged (it should not happen) and returns at once.
	BOOLEAN ClientAttackBusyCall( const char *pWhat );
	// From HandleAtNewGridNo, before the tile's logic: the host tells the clients. TRUE (client): skip the logic.
	BOOLEAN AtNewGridNo( SOLDIERTYPE *pSoldier );

	// Interrupts (CoopInterrupt.cpp): the host keeps the improved interrupt system's pending
	// interrupt per soldier, not one for everyone.
	// From DeductPoints, after it set gTacticalStatus.ubInterruptPending: whose it is.
	void InterruptPendingSet( SOLDIERTYPE *pSoldier, UINT8 ubType );
	// From the engine's resets of gTacticalStatus.ubInterruptPending (turn starts, combat start): every soldier's.
	void InterruptPendingCleared();
	// From ResolvePendingInterrupt, first: -1: go on; 0 or 1: return that (co-op ran it with that soldier's own type).
	INT8 InterruptResolve( SOLDIERTYPE *pSoldier, UINT8 ubType );
	// From ExecuteOverhead's UNDEFINED interrupt check: the soldier to check. Single player: the selected one; co-op host:
	// the player merc with an UNDEFINED interrupt pending. FALSE: none.
	BOOLEAN InterruptUndefinedSoldier( SOLDIERTYPE **ppSoldier, UINT16 usSelected );
	// From HandleAtNewGridNo, before its interrupt stop: TRUE: stop this walker here (host: a player merc still walking
	// while another team acts in turn-based combat).
	BOOLEAN InterruptHaltsWalker( SOLDIERTYPE *pSoldier );
	// From ExecuteOverhead (moves every soldier), after its timer check. Host: counts its tactical time.
	// Client: FALSE while it has reached the host's tactical time being played (CoopPlayback.cpp): return.
	BOOLEAN OverheadRuns();
	// From AdjustAniSpeed, last: the animation delay to use. On a client a walking soldier that is behind the host's
	// pace walks a little faster, one ahead a little slower (CoopWorld.cpp).
	INT16 AniDelay( SOLDIERTYPE *pSoldier, INT16 sDelay );
	// From ExecuteOverhead, with the check whether a soldier's animation frame is due. FALSE (client): a soldier
	// walking with delay 0 (unseen, turn-based) waits for the host's next overhead run (CoopPlayback.cpp).
	BOOLEAN SoldierFrameDue( SOLDIERTYPE *pSoldier );
	// From the timer thread, before it counts down the soldiers' animation timers. TRUE (client): they stand still,
	// as in the engine's pause: the client waits for the host, its soldiers must not gain a frame meanwhile.
	BOOLEAN AnimTimersFrozen();
	// From SetFastForwardMode, first (fNow: the mode now). TRUE (client): return; the host's mode comes with COMBAT.
	BOOLEAN FastForwardRefused( BOOLEAN fEnable, BOOLEAN fNow );
	// Attack results (CoopItems.cpp, CoopAttack.cpp). The host tells the clients, which make the
	// same change with the host's values; on a client these changes come only from the host (a local one is logged).
	// From AddItemToWorld once the item is in the table, and from RemoveItemFromWorld before it goes.
	void WorldItemAdded( INT32 iItemIndex );
	void WorldItemRemoved( INT32 iItemIndex );
	// From the explosion's damage to an item on the ground that stays (Explosion Control.cpp): ITEM_DATA.
	void WorldItemChanged( INT32 iItemIndex );
	// From AddRottingCorpse once the corpse is made, and from RemoveCorpse before it goes.
	void CorpseAdded( INT32 iCorpseID );
	void CorpseRemoved( INT32 iCorpseID );
	// From HandleSoldierDeath when a soldier dies, before its corpse is made.
	void SoldierDied( SOLDIERTYPE *pSoldier );
	// From EVENT_SoldierGotHit before its impact sound (the damage is applied by then): the host sends the display
	// part (sounds, damage number).
	void HitShown( SOLDIERTYPE *pSoldier, UINT16 usWeaponIndex );
	void HealShown( SOLDIERTYPE *pSoldier );		// a heal's number over the soldier, to clients
	// From InternalDropBlood, before anything else. The host sends it; TRUE (a client, not from the host): return.
	BOOLEAN BloodDropped( INT32 sGridNo, INT8 bLevel, UINT8 ubType, UINT8 ubStrength, INT8 bVisible );
	// Bullets: the host sends each real bullet (from FireBullet, once it is set up) and its end (from
	// RemoveBullet). A client shows a display-only copy: ClientMoveBullet (from MoveBullet, first) moves it along the
	// host's line and hits nothing (TRUE: it was one, return); it never counts attack busy (BulletIsDisplayOnly, from
	// RemoveBullet's ReduceAttackBusyCount).
	void BulletFired( INT32 iBullet );
	void BulletRemoved( INT32 iBullet );
	BOOLEAN ClientMoveBullet( INT32 iBullet );
	BOOLEAN BulletIsDisplayOnly( INT32 iBullet );
	// From PlayWeaponSound, first: the host sends the shot sound's inputs; the client plays it the same way.
	void WeaponSound( SOLDIERTYPE *pSoldier, UINT16 usUBItem );
	// From WindowHit, before anything else. The host sends it (the window by tile, type, wall side and level); TRUE (a
	// client, not from the host): return.
	BOOLEAN WindowHitHook( INT32 sGridNo, UINT16 usStructureID, BOOLEAN fBlowWindowSouth, BOOLEAN fLargeForce );
	// From SaveModifiedMapStructToMapTempFile, for a live record of the loaded sector (a MODIFY_MAP of uiSize bytes):
	// the host sends it (CoopMapState.cpp); on a client a record not from the host is logged.
	void MapChangeRecorded( const void *pRecord, UINT32 uiSize );
	// CoopEffects.cpp: throws and explosions. From CreatePhysicalObject for a real object (its arguments): the
	// host sends THROW. From PhysicsUpdateLife where a real object ends, before its impact: the host sends THROW_END;
	// TRUE (a client's display copy): end it there (no impact, item, noise or attack busy). From PhysicsDeleteObject:
	// the host's THROW_END if not sent yet; a client forgets its copy. PhysicsDisplayCopy: TRUE for a client's copy
	// (the soldier hit, the catch and the water explosion are the host's). From GenerateExplosion once the slot is set
	// up: the host sends EXPLOSION (the client plays it display only).
	void PhysicsObjectCreated( REAL_OBJECT *pObject, float xPos, float yPos, float zPos, float xForce, float yForce, float zForce );
	BOOLEAN PhysicsObjectEnds( REAL_OBJECT *pObject );
	void PhysicsObjectDeleted( REAL_OBJECT *pObject );
	BOOLEAN PhysicsDisplayCopy( REAL_OBJECT *pObject );
	void ExplosionGenerated( INT32 iExplosion );
	// After the blood decal flag is set on a wall in BulletHitMerc: the host sends it.
	void WallBlood( struct TAG_STRUCTURE *pStructure );
	// From SOLDIERTYPE::EVENT_StopMerc: the host tells the clients.
	void StopMerc( SOLDIERTYPE *pSoldier, INT32 sGridNo, INT8 bDirection, void *pCaller );
	void PathWatch( SOLDIERTYPE *pSoldier, const char *pWhere );	// diagnostic (COOP_DEBUG_TILES): a client path change
	// From TellPlayerAboutNoise, before anything else: the host tells the clients, which replay it (CoopSoldiers.cpp).
	void HeardNoise( SOLDIERTYPE *pSoldier, UINT16 usNoiseMaker, INT32 sGridNo, INT8 bLevel, UINT8 ubVolume, UINT8 ubNoiseType,
		UINT8 ubNoiseDir, const CHAR16 *pMessage );

	// Merc quotes (CoopQuotes.cpp). From the six functions of Tactical/Dialogue Control.cpp that push on the dialogue
	// queue, before the push. FALSE: do not queue it (on a client, its own quotes: they come from the host).
	BOOLEAN DialogueQueued( const char *pFunction, UINT8 ubCharacterNum, UINT16 usQuoteNum, INT32 iFaceIndex,
		UINT8 bUIHandlerID, BOOLEAN fFromSoldier, BOOLEAN fDelayed, UINT32 uiSpecialEventFlag, UINT32 uiData1 = 0, UINT32 uiData2 = 0 );
	// From SOLDIERTYPE::DoMercBattleSound, before anything else: the host sends the sound (BATTLE_SOUND); a client
	// plays only the host's. FALSE: do not play it (a client's own).
	BOOLEAN BattleSound( SOLDIERTYPE *pSoldier, UINT8 ubBattleSoundID );
	// Marks battle sounds each side plays itself (UI acknowledgements, animation sound codes that run on a client):
	// the host does not send them, a client does not refuse them. Engine use: { coop::LocalSound coopLocal; ... }
	struct LocalSound
	{
		LocalSound();
		~LocalSound();
	};

	// Mirrored animations and facing (CoopAnim.cpp). The host sends every animation change and
	// facing change; a client shows them display-only and never starts an animation of its own.
	//
	// From SOLDIERTYPE::EVENT_InitNewSoldierAnim, after the new state is set, before the first script step.
	void AnimChanged( SOLDIERTYPE *pSoldier );
	// From SOLDIERTYPE::EVENT_SetSoldierDirection, when the facing changed.
	void DirectionChanged( SOLDIERTYPE *pSoldier );
	// From AdjustToNextAnimationFrame, for each script code before the engine handles it. On a client the host's
	// logic and flow codes hold the soldier on its frame until the host's next animation.
	enum ScriptResult
	{
		SCRIPT_ENGINE = 0,		// the engine handles the code as usual
		SCRIPT_HOLD,			// return TRUE at once (the code stays the next one)
		SCRIPT_NEXT,			// co-op handled it: go on with the next code
	};
	INT32 ScriptCode( SOLDIERTYPE *pSoldier, UINT16 usCode );

	// Opening and closing co-op during play (CoopUI.cpp, CoopScreen.cpp).
	//
	// Test aid: COOP_DEBUG_KEYS = TRUE writes every key message (WM_KEYDOWN/UP/CHAR: code, lParam) to
	// coop-keys.log in the game folder (Wine's Wayland driver typed "5" for every key on the co-op screen).
	void DebugKey( UINT32 uiMessage, UINT32 uiWParam, UINT32 uiLParam );

	// the laptop's Co-op site (CoopLobby.cpp) opens and closes co-op, shows the players and who
	// controls which merc. From the laptop's mode switches (Laptop/laptop.cpp, LAPTOP_MODE_COOP):
	void LobbyEnter();
	void LobbyRender();
	void LobbyHandle();
	void LobbyExit();
	// The bookmark list: COOP_BOOKMARK's text (others: pStrings[id]), its help text, the title bar text.
	CHAR16 *LobbyBookmarkText( INT32 iBookmark, CHAR16 **pStrings );
	CHAR16 *LobbyBookmarkHelp();
	CHAR16 *LobbyTitle();
	// SaveLaptopInfoToSavedGame: the list as saved, without COOP_BOOKMARK (the list stays packed, -1 at the end).
	void LobbyBookmarksForSave( INT32 *pList, INT32 iCount );
	// From the main menu's loop: the co-op screen's Host New Game / Load Game, once (the menu runs its own new game or
	// load path; the session opens as host once that game reaches the map screen or tactical, UiUpdate).
	enum { MENU_WANTS_NOTHING = 0, MENU_WANTS_NEW_GAME, MENU_WANTS_LOAD_GAME };
	UINT8 MainMenuWants();
	// From the main menu's loop: TRUE once when the co-op screen should open (its button, or a client sent back).
	BOOLEAN MainMenuWantsCoopScreen();
	// From MainMenuScreenHandle's entry : the host going back to
	// the main menu closes co-op (the clients are told and go back to theirs); a client with the host's game loaded
	// leaves it. A client in its join (the co-op screen -> main menu -> load) is not touched.
	void HostQuitStarts();				// host: a quit to the main menu was confirmed: co-op closes before the game is wiped
	void MainMenuEntered();
	// COOP_SCREEN: join a host's game.
	UINT32 ScreenInit();
	UINT32 ScreenHandle();
	UINT32 ScreenShutdown();
	// From SaveGame, before anything else. TRUE on a client (one campaign, the host's): do not save.
	BOOLEAN ClientRefusesSave();
	// from SetUIBusy (fBusy) and UnSetUIBusy, first. Host: a client's merc locked or unlocked by the engine (the
	// player gets UI_FREE). TRUE (client, UnSetUIBusy): skipped, the lock of my order waits for the host.
	BOOLEAN UIBusyHook( UINT16 usID, BOOLEAN fBusy );
	// Where the turn-based UI lock begins and ends (Handle UI.cpp), for the log only: a lock that stays is found there.
	void UILockLog( BOOLEAN fLocked );
	// From InternalReduceAttackBusyCount where the attack chain is over: host, idle client mercs' UI locks end.
	void UIAttackOver( UINT16 usAttacker );
	// Host: whose attack it is. The engine ends an attack of the players' team for the selected merc
	// (InternalReduceAttackBusyCount); a client's merc is not selected here. AttackStarts: from the animation change that
	// starts an attack; AttackEnds: the soldier to end it for (pEngine: the engine's choice, kept without co-op).
	void AttackStarts( SOLDIERTYPE *pSoldier );
	SOLDIERTYPE *AttackEnds( SOLDIERTYPE *pEngine );
	// From SetItemPoolLocator(WithCallback): host, the found items' locator goes to the clients (ITEM_LOCATOR).
	void ItemPoolLocator( struct TAG_ITEM_POOL *pItemPool );
	// From SaveGame after the client check: host, a real save (not a sync): every player's held item back into its merc.
	void HostBeforeSave( int iSlot );

	// Screens (CoopStrategic.cpp): only the host switches between tactical and the map screen;
	// clients follow.
	//
	// TRUE on a client in the host's game, for strategic code that changes state: return at once. Logs the first skip
	// of each place (pWhere: a fixed text naming it).
	BOOLEAN ClientSkipsHostLogicAt( const char *pWhere );
	// UB's custom map scan (MakeBadSectorListFromMapsOnHardDrive, after every savegame load and on a laptop request)
	// rewrites SECTORINFO fields from this machine's loaded sector and visits. On a client: Begin keeps a copy, End puts
	// the host's values back (the scan's local sBadSectorsList stays). Nothing on the host or outside co-op.
	void SectorScanBegin();
	void SectorScanEnd();
	// From MainGameScreenHandle, when it would enter the map screen. TRUE (a client's own entry): do not.
	BOOLEAN MapEntryRefused();
	// From RequestTriggerExitFromMapscreen, first. TRUE (a client's own exit to tactical or to load): return.
	BOOLEAN MapExitRefused( INT8 bExitToWhere );
	// From HandleExitsFromMapScreen, before its exit to tactical loads the selected sector: on a client the selected
	// sector becomes the loaded one (a client never loads a sector itself).
	void MapExitToTactical();
	// From DoQuickLoad, first. TRUE on a client: do not load.
	BOOLEAN ClientCannotLoad();		// a client in the host's game: only the host loads
	BOOLEAN ClientRefusesLoad();	// the same, with a line for the player
	void HostDequeGameEvents();		// DequeAllGameEvents( TRUE ), without sounds on the away host

	// Time (CoopTime.cpp): compression only by the vote of every player, at the lowest rate
	// wished; any stop clears the wishes; busy players hold it; anyone pauses and ends a player pause.
	enum TimeRequestKind
	{
		TIME_REQ_TOGGLE = 1,	// the mode text, space (RequestToggleTimeCompression)
		TIME_REQ_MORE,			// "more", '+' (RequestIncreaseInTimeCompression)
		TIME_REQ_LESS,			// "less", '-' (RequestDecreaseInTimeCompression)
		TIME_REQ_HOUR,			// right click on "more": 60 min until the next hour
	};
	// From the three Request...TimeCompression functions and the right click on "more", first. TRUE: the request
	// became this player's wish (host: its vote; client: CMD_TIME to the host); return.
	BOOLEAN TimeRequest( UINT8 ubRequest );
	enum TimeEngineCallKind
	{
		TIME_CALL_STOP = 1,		// StopTimeCompression
		TIME_CALL_START,		// StartTimeCompression
		TIME_CALL_LEVEL,		// SetGameTimeCompressionLevel( uiRate )
	};
	// From StopTimeCompression, StartTimeCompression and SetGameTimeCompressionLevel, first. Host: a stop (or a level
	// of X1 or less) clears every wish; a start or a level from 5 min up outside the vote code is refused (logged; the
	// update box's "continue" becomes the host's wish). Client: TRUE always (its time state is the host's).
	// TRUE: return.
	BOOLEAN TimeEngineCall( UINT8 ubCall, UINT32 uiRate );
	// From AllowedToTimeCompress, after the multiplayer check. Host: TRUE while a client is busy, off the map screen
	// or has not told its state yet (compression is held as by the host's own menus).
	BOOLEAN TimeHeldByPlayers();
	// From HandlePlayerPauseUnPauseOfGame, after its conversation check. Client: TRUE, the pause request went to the
	// host (except the engine's own toggles after a sync load). Host: logs who paused or ended the pause; FALSE.
	BOOLEAN PauseRequest();
	// From DisplayCompressMode (the map screen's label between the compression buttons). TRUE while anyone is in
	// tactical: the label shows "REAL" instead of "Paused".
	BOOLEAN TimeRealLabel();

	// Sector change (CoopSync.cpp): from SetCurrentWorldSector, first in its new-map branch (every
	// load of a new sector goes through it). Host with clients: SECTOR_LOADING to every client, long link patience, the
	// tactical world events of the old sector are not sent any more, and a planned sync ("sector change") is marked:
	// the host's sync loop takes it once the load is over and the game could be saved. Nothing on a client.
	void SectorLoadStarts( INT16 sMapX, INT16 sMapY, INT8 bMapZ );

	// Map screen commands (CoopMapCmds.cpp). Client: where its UI would change strategic state, the
	// hook sends a command to the host and returns TRUE (the engine's own change must not run). Host: its own UI choice
	// for another player's merc is refused (TRUE, shown); else FALSE and the engine goes on. Nothing with co-op off.
	//
	// From CheckIfClickOnLastSectorInPath, merc branch, when the click confirms the plotted route (before
	// RebuildWayPointsForAllSelectedCharsGroups). TRUE: call EndConfirmMapMoveMode and return TRUE.
	BOOLEAN RouteConfirm();
	// From CancelPathsOfAllSelectedCharacters, first (outside a plot only). TRUE: return.
	BOOLEAN RouteCancel();
	// From AssignmentMenuBtnCallback, before its switch: a leaf (an assignment without a submenu) or a submenu. TRUE:
	// close the menu and return.
	BOOLEAN AssignmentMenuClick( SOLDIERTYPE *pSoldier, INT32 iValue, BOOLEAN fEpc );
	// From a submenu's leaf (repair, training stat, training workers, militia drill and doctor), after its own check,
	// before the change: the assignment as SetSoldierAssignment takes it. TRUE: close the menus and return.
	BOOLEAN AssignmentChoice( SOLDIERTYPE *pSoldier, INT8 bAssignment, INT32 iParam1, INT32 iParam2, INT32 iParam3 );
	// From FacilityAssignmentMenuBtnCallback, after its checks (work: FAC_...); from the "yes" of the facility debt's box; from
	// PrisonerMenuBtnCallback (SOLDIER_INTERROGATE_...). TRUE: return (the menus are closed, or the next one opened).
	BOOLEAN FacilityChoice( SOLDIERTYPE *pSoldier, UINT8 ubType, UINT8 ubWork, INT16 sVehicle );
	BOOLEAN FacilityDebtPay( SOLDIERTYPE *pSoldier );
	BOOLEAN InterrogateChoice( SOLDIERTYPE *pSoldier, UINT32 uiFlag );
	// From SnitchToggleMenuBtnCallback (SNITCH_MENU_TOGGLE_...). TRUE: close the menus and return.
	BOOLEAN SnitchChoice( SOLDIERTYPE *pSoldier, INT32 iValue );
	// From SquadMenuBtnCallback, after its cancel branch. TRUE: close the menu and return.
	BOOLEAN SquadChoice( SOLDIERTYPE *pSoldier, INT8 bSquad );
	// From MilitiaMenuBtnCallback's train branch, after its checks. Client: the engine's cost box with the price from its
	// own state (no local change); "yes" sends the order with the price shown. TRUE: close the menu and stop.
	BOOLEAN MilitiaTrainChoice( SOLDIERTYPE *pSoldier );
	// From RebelCommand::CanTrainMilitiaAnywhere and GetMaxTrainersForTrainMilitiaAnywhere, first: the test aid
	// "/cmd trainhere" is on (UB's data allows militia training nowhere). TRUE: "anywhere" (2 trainers).
	BOOLEAN TestTrainMilitiaAnywhere();
	// From MercContractHandling, first. TRUE: return FALSE (not extended here).
	BOOLEAN ContractRequest( SOLDIERTYPE *pSoldier, UINT8 ubAction );
	// From MercDismissConfirmCallBack's "yes", first. TRUE: return.
	BOOLEAN DismissRequest( SOLDIERTYPE *pSoldier );
	// The team list's sleep column: that merc and the selected ones, to the other state. TRUE: sent as CMD_SLEEP (client)
	// or refused (another player's merc).
	BOOLEAN UISleep( SOLDIERTYPE *pSoldier );
	BOOLEAN UISelectWakes( SOLDIERTYPE *pSoldier );		// a sleeper selected in tactical. TRUE (client): the host wakes it
	// Laptop (CoopLaptop.cpp). From AimMemberHireMerc, after its balance check. Client: CMD_HIRE
	// (profile, contract, gear, the kit it chose, the price shown) to the host. TRUE: return FALSE (not hired here; the
	// merc arrives as the host's MERC_NEW). Host and co-op off: FALSE.
	BOOLEAN HireRequest( UINT8 ubProfile, UINT8 ubContractLength, BOOLEAN fBuyEquipment, INT32 iPriceShown );
	// From WeaponKitSelectionUpdate: the gear kit this side chose for that profile (sent with its hire order).
	void AimKitChosen( UINT8 ubProfile, UINT8 ubKit );
	// From DisplayEmailMessage, before it marks the email read. Client: CMD_EMAIL_OPENED (once per email opened); the
	// host marks it read for everyone and runs its events (one shared email state).
	void EmailOpened( INT32 iId );
	// From the laptop's per-frame exit check (laptop.cpp, before LeaveLapTopScreen; every exit way only sets
	// fExitingLaptopFlag). Client in the new-game laptop: the host starts the game, so the exit is refused (clears the
	// flag), unless the host's game is loading. TRUE: do not leave.
	BOOLEAN ClientRefusesLaptopExit();
	// From LaptopScreenHandle, after the task bar is drawn (every frame). Client off tactical: the alert strip
	// (combat, a turn, the host's sector change) at the bottom of the laptop's screen.
	void LaptopAlertDraw();

	// Laptop part 2 (CoopSites.cpp). Each order hook sits where the page would change the state,
	// after the page's own checks. Client: the order goes to the host (nothing changes here), TRUE: the caller returns as
	// noted. Host and co-op off: FALSE (the engine goes on) unless noted.
	// M.E.R.C. account: BtnOpenAccountBoxButtonCallback (op 0) and SettleMercAccounts (op 1, the total the page shows,
	// the page's current merc as the ledger's subject). TRUE: back to the M.E.R.C. home page.
	BOOLEAN MercAccountRequest( UINT8 ubOp, INT32 iShown, UINT8 ubSubject );
	// MercFilesHireMerc after its balance check: CMD_HIRE (site M.E.R.C.) with "buy equipment", the kit and the price
	// shown (MercHireUpFront). TRUE: return FALSE (not hired here).
	BOOLEAN MercHireRequest( UINT8 ubProfile, BOOLEAN fBuyEquipment, UINT8 ubKit, INT32 iPriceShown );
	// MercWeaponKitSelectionUpdate, before the kit writes this side's profile: the profile's gear is kept once (a client
	// puts it back after a refused hire).
	void MercKitChosen( UINT8 ubProfile );
	// HandleMercAttitude's hang-up annoyance (op 0) and the answering machine's message (op 1). Client: CMD_AIM_CALL.
	// TRUE: skip the change here.
	BOOLEAN AimCallRequest( UINT8 ubProfile, UINT8 ubOp );
	// Bobby Ray's accept button, with its other conditions: co-op on, a cart line more than this side's stock now
	// (another player's order took it). TRUE: refused with a line.
	BOOLEAN BobbyRCartShort();
	// PurchaseBobbyOrder, first: CMD_BOBBYR_ORDER (the cart BobbyRayPurchases, the destination id or 0xFFFF, the speed,
	// the total shown). TRUE: return (the cart stays until the host's answer).
	BOOLEAN BobbyROrderRequest( UINT16 usDestinationID, UINT8 ubSpeed, INT32 iTotalShown );
	// Host in co-op: an order takes its items from the stock at once (PurchaseBobbyOrder); the page's removal is off.
	BOOLEAN BobbyRTakesStockAtOnce();
	// PurchaseOrExtendInsuranceForSoldier, first. Client: CMD_INSURANCE (merc, length, the price shown). Host: its own
	// order for another player's merc refused with a line. TRUE: return.
	BOOLEAN InsuranceRequest( SOLDIERTYPE *pSoldier, UINT32 uiLength );
	// The florist's send button: CMD_FLOWERS (flower, destination id, next day, extras bits, the price shown). TRUE:
	// skip the order here (the form is reset as after an order).
	BOOLEAN FlowerOrderRequest( UINT32 uiFlower, UINT16 usDestinationID, BOOLEAN fNextDay, UINT8 ubExtras, UINT32 uiPriceShown );

	// The pages of WHO, the PMC, the factories and the militia roster (CoopWebSites.cpp): CMD_WEBSITE instead of the
	// page's change. TRUE (client): nothing changes here, the host's answer and state follow.
	BOOLEAN WHOSubscribeRequest( BOOLEAN fSubscribe );
	BOOLEAN PMCHireRequest( UINT8 ubRegulars, UINT8 ubVeterans, UINT8 ubSector );
	BOOLEAN FactoryRequest( UINT32 uiSector, UINT32 uiFacility, UINT32 uiLine, BOOLEAN fOn );
	BOOLEAN MilitiaFireRequest( UINT32 uiMilitia );

	// The intel market and A.R.C. (CoopArc.cpp): the same with their pages' changes. TRUE (client): return, the order went
	// to the host (or was refused here with a line).
	BOOLEAN IntelInfoRequest( INT32 iInfo, INT32 iCost );
	BOOLEAN IntelMapRequest( INT16 sRegion, BOOLEAN fAdvanced );
	BOOLEAN IntelPhotoRequest( INT16 sFact );
	BOOLEAN IntelHostOffers( int *piOffers );		// client: the host's offers (INTELINFO_MAXNUMBER)
	BOOLEAN ArcDirectiveRequest( INT32 iDirective );
	BOOLEAN ArcImproveRequest( INT32 iDirective, INT32 iCost );
	BOOLEAN ArcTeamRequest( INT16 sRegion );
	BOOLEAN ArcActionRequest( INT32 iRegion, INT32 iIndex, INT32 iCost );
	BOOLEAN ArcActiveRequest( UINT8 ubRegion, UINT8 ubIndex );		// the other state than now
	BOOLEAN ArcChangeRequest( INT16 sRegion, INT32 iAction, INT32 iCost );
	BOOLEAN ArcMilitiaRequest();
	BOOLEAN ArcMissionRequest( UINT32 uiParam );		// PrepareMission's param; the host rolls the success again
	// The page's agent: another player's merc, or one in a fight. TRUE: refused, sWhy (200 characters) says why.
	BOOLEAN ArcAgentRefused( SOLDIERTYPE *pSoldier, CHAR16 *sWhy );
	void ArcMissionEvents( std::vector< std::pair<UINT32, UINT32> > &missions );		// client: the host's EVENT_REBELCOMMAND
	// PrepareMission's question. While the host runs an order: "yes" at once.
	void ArcMissionBox( UINT8 ubStyle, const STR16 zString, UINT32 uiExitScreen, UINT8 ubFlags, void (*ReturnCallback)( UINT8 ) );
	// Host in co-op: a merc goes away for some hours (a mission, a mini event) or is back. The loaded sector goes on
	// under the other players, so it leaves the tactical world now, and is placed there again.
	void MercSentAway( SOLDIERTYPE *pSoldier );
	void MercCameBack( SOLDIERTYPE *pSoldier );

	// IMP (CoopImp.cpp). From BtnIMPConfirmYes after its balance check, with the pages' finished
	// values (ImpValuesFromPages) and the price the page charges (GetProfileCost). Client: CMD_IMP to the host (an order
	// already out: a line). TRUE: return (nothing is created here; the merc comes as the host's MERC_NEW). Host and co-op
	// off: FALSE (the page creates the IMP as in single player).
	BOOLEAN ImpRequest( const IMP_CREATE_VALUES *pValues, INT32 iPriceShown );
	// From LoadImpCharacter, first (a saved IMP loaded by "90210" or its nickname on the IMP home page), with the file's
	// name without its suffix. Client: the file goes to the host (CMD_IMP), which makes the merc. TRUE: return FALSE.
	BOOLEAN ImpLoadRequest( const char *pName );

	// Client: an action of the map screen not in co-op yet (sector inventory moves, other submenus, removing a merc):
	// TRUE, refused with a line. Host: FALSE.
	BOOLEAN MapActionRefused( const char *pWhat );

	// World-event boxes (CoopWorldBox.cpp: the host answers them all, the others see them
	// read-only). From DoMessageBox, once the box is open: a host box of the world goes to every client.
	void MsgBoxOpened( const CHAR16 *pText, UINT32 uiFlags );
	// UB's antenna popup, a tactical text box: shown to every client until the host clicks it away.
	void WorldTextOpened( const CHAR16 *pText );
	void WorldTextClosed();
	// From ExitMsgBox, before and after the box's callback: the host's close goes to every client.
	void MsgBoxClosing( UINT8 ubExitCode );
	void MsgBoxClosed();
	// From MessageBoxScreenHandle, before it checks gMsgBox.bHandled: on a client the host's box refuses clicks and
	// keys, and closes when the host's did.
	void MsgBoxFrame();
	// The pre-battle panel: opened (end of InitPreBattleInterface), a button's choice (0 autoresolve, 1 go to the
	// sector, 2 retreat; the click branch of its callback), closed (KillPreBattleInterface).
	void PbiOpened();
	void PbiChoice( UINT8 ubChoice );
	void PbiClosed();
	void PbiStartsItself();			// host: only militia fights, the engine presses "autoresolve"

	// CoopAutoResolve.cpp: the host's autoresolve shown on the clients. The engine's side of it: the end of Strategic/Auto Resolve.cpp.
	struct AR_CELL
	{
		UINT32			uiFlags;		// the engine's CELL_ flags of the kind and of a retreat
		UINT8			ubHit;
		UINT16			usFace;
		UINT8			ubProfile, ubTeam;
		INT8			bLife, bLifeMax, bBleeding, bBreathMax, bMorale;
		std::wstring	sName;
	};
	struct AR_VIEW
	{
		UINT8					ubSectorX, ubSectorY, ubCode;
		UINT16					usCount[3], usAlive[3];		// mercs, militia, enemies
		UINT8					ubStatus, ubSurrender, ubSpeed;
		UINT32					uiElapsed;
		std::vector<AR_CELL>	cells;		// mercs, then militia, then enemies
	};
	void AutoResolveOpened();		// host: the window is made
	void AutoResolveSound( UINT32 usNum, const char *pFile, UINT32 uiRate, UINT32 uiVolume, UINT32 uiLoops, UINT32 uiPan );	// host: a sound of the fight
	// From ContractMenuBtnCallback (Assignments.cpp), first: the renewal menu of a merc whose owner is a client 
	// (the owner decides). Client: its click on the menu co-op opened goes to the host (TRUE). Host: its own
	// player's click on that menu is refused (TRUE). FALSE: the engine goes on.
	BOOLEAN ContractMenuClick( struct _MOUSE_REGION *pRegion, INT32 iReason );
	// Test aid "/enemy <x> <y> frozen" (host): a soldier whose AI does nothing (HandleSoldierAI ends its
	// turn at once) and who never gets an interrupt (CalcInterruptDuelPts), for shot tests that run the same each time.
	BOOLEAN AIFrozen( const SOLDIERTYPE *pSoldier );
	// From LocateSoldier, InternalLocateGridNo, SlideTo and SlideToLocation (Overhead.cpp), first: host, a camera move
	// in another team's turn of turn-based combat goes to the clients (CAMERA). The client
	// makes the same call (its own view decides whether the screen moves).
	enum { CAM_LOCATE_SOLDIER = 0, CAM_LOCATE_GRIDNO, CAM_SLIDE_SOLDIER, CAM_SLIDE_GRIDNO };
	// From ReLoadSoldierAnimationDueToHandItemChange (Soldier Control.cpp), first: client, a hand item change its own UI
	// made (a drag out of the hand, a swap, putting it back) goes to the host as CMD_HAND_ANIM, which plays the same
	// animation steps (the aim is lowered on the host too).
	void UIWeaponLowered( SOLDIERTYPE *pSoldier );		// client: my UI lowers a raised weapon
	BOOLEAN NoTacticalPanelNow();		// the map screen or laptop over a running sector: no tactical panel is made
	void HandItemAnim( SOLDIERTYPE *pSoldier, UINT16 usOldItem, UINT16 usNewItem );
	void HostCamera( UINT8 ubKind, UINT16 usSoldier, INT32 sGridNo, UINT8 ubFlag, void *pCaller );
	extern void *gpCameraCaller;		// set by LocateGridNo for the call it makes
	// From the sighting in another team's turn (opplist.cpp): the camera onto our merc that saw the enemy is only for its
	// player; the slide to the enemy after it is everybody's. TRUE: done here (moved, sent to that player, or left out).
	BOOLEAN SeerCamera( SOLDIERTYPE *pMerc, UINT8 ubFlag );
	// From GenerateExplosion: an explosion one of our mercs caused moves only its player's camera (the user, 2026-12-26), in any
	// turn; others (the enemy's, nobody's) everybody's. TRUE: done here (moved or left out).
	BOOLEAN ExplosionCamera( SOLDIERTYPE *pOwner, INT32 sGridNo );
	// Another player's merc of our team, in any turn.
	BOOLEAN AnothersMerc( SOLDIERTYPE *pMerc );
	// From the camera moves one merc's sight causes (items spotted: Dialogue Control.cpp, fov.cpp; an enemy spotted in
	// turn-based combat: opplist.cpp): TRUE, another player's merc: not moved here (the host sends it to that player).
	BOOLEAN MercCamera( SOLDIERTYPE *pMerc, UINT8 ubKind, UINT16 usSoldier, INT32 sGridNo, UINT8 ubFlag );
	// From the camera moves every side makes itself (tracking mode's walk, the shown misses): TRUE, another player's merc in
	// the players' turn: not moved here.
	BOOLEAN OthersMercCamera( SOLDIERTYPE *pMerc );
	// At a UI action with no co-op command yet: client: refused with a line, TRUE. It would change this
	// player's game only.
	BOOLEAN ClientNotYet( const char *pWhat );
	// At a UI action on the whole squad (the squad's stealth key): TRUE, another player's merc: left out.
	BOOLEAN OthersMerc( SOLDIERTYPE *pMerc );



	// Base JA2's helicopter arrival (CoopHeli.cpp). On a client the engine's heli is the host's
	// display only (HELI start): StartHelicopterRun does not pause, HandleHeliDrop places nobody (a seat is down once its
	// MERC_PLACED came), its end does not unpause and runs none of the first drop's logic.
	BOOLEAN	HeliClientDisplay();				// TRUE on a client in the host's game
	BOOLEAN	HostHoldsForLoad();				// host: a client loads the game (the load hold): the heli waits too
	void	HeliClientEnd( const char *pWhy );	// client: end the display now (the host's HELI end, ESC, a sector change)
	void	HeliClientDisplayDone();			// client: the engine's script ended the display itself
	SOLDIERTYPE	*HeliClientSeatToSelect();		// client: the first seat down that this player controls, or NULL
	// Base JA2's meanwhile scenes (CoopMeanwhile.cpp: the host decides and skips).
	void	MeanwhileHostBox();					// host: its "Meanwhile....." box is up: a notice to every client
	BOOLEAN	MeanwhileClientSkipRefused();		// ESC in a scene: TRUE on a client (refused with a line): do not end it
	void	MeanwhileHostReturnNoWorld();		// host: the scene ended with no sector to go back to (TrashWorld)
	void	MercsLeftSectorHost();						// host: a sector exit without a load took mercs out
	void	MercCapturedHost( SOLDIERTYPE *pSoldier );	// host: EnemyCapturesPlayerSoldier took the merc out of the sector
	void	MeanwhileHostEvent( const char *pWhat, UINT8 ubID, UINT32 uiMinute );	// log only (scheduled, begins)
	// World and item sounds (CoopSounds.cpp): from the engine's door, container and item sound calls, first.
	// Host: WORLD_SOUND to the clients (sample, base volume, tile; NOWHERE: not placed), FALSE: play it as usual. Client in
	// the host's game: TRUE: do not play it (the host's comes). Off co-op: FALSE.
	// Sounds the engine plays by file name (CoopSounds.cpp FileSample).
	const UINT32 SAMPLE_CAMERA = 0xFFFF0001;
	const UINT32 SAMPLE_RADIO_JAM = 0xFFFF0002;
	const UINT32 SAMPLE_RADIO_SCAN = 0xFFFF0003;
	const UINT32 SAMPLE_RADIO_ERROR = 0xFFFF0004;
	BOOLEAN	WorldSound( UINT32 uiSample, INT8 bVolume, INT32 sGridNo, const char *pWhere );
	// Trading (CoopShop.cpp): a client's shop screen is its own, its deals run on the host. Off co-op every
	// function is the engine's behaviour.
	BOOLEAN	ShopOpens( INT8 bDealer, UINT16 usCiv, SOLDIERTYPE *pMerc );	// a shop would open: TRUE: a client's, or refused
	BOOLEAN	ShopPauses();						// the screen pauses the game itself
	void	ShopFrame();						// each frame of the screen
	void	ShopLeft();							// the screen is gone
	BOOLEAN	ShopClientOpen();					// client: my shop is open or opens
	BOOLEAN	ShopClientWaits();					// client: the host runs my deal
	void	ShopClientFillTable();				// client: the host's table at the entry
	BOOLEAN	ShopDealGoes( UINT32 uiMoney, UINT32 uiValue, UINT32 uiCost );	// client: the deal goes to the host
	BOOLEAN	ShopClientDrops( OBJECTTYPE *pObject );		// client: for the ground, at the close
	BOOLEAN	ShopMercAllowed( SOLDIERTYPE *pSoldier, BOOLEAN fEngine );	// that merc may trade here
	BOOLEAN	ShopDefersRestock();				// host: a shop is open: the daily restock waits
	BOOLEAN	ShopRefuses( const char *pWhat );	// client in its shop: refused, with a line
	INT32	ShopAidAnswer();					// test aid: the answer to the shop's next box (-1: none)

	// NPC talk (CoopTalk.cpp). The host runs every conversation; a client's panel is its look and
	// clicks. Off co-op every function is the engine's behaviour (the flag, no hiding, nothing sent).
	BOOLEAN	UIInConversation();					// the UI checks of ENGAGED_IN_CONV: this player talks (host: also no talker known)
	BOOLEAN	TalkPanelHidden();					// host: the panel is a client's: not drawn, no regions, the UI free
	BOOLEAN	TalkPanelShown();					// gfInTalkPanel and not hidden (the UI uses of gfInTalkPanel)
	BOOLEAN	ConversationPauses();				// the flag's rise pauses (off co-op, meanwhile)
	BOOLEAN	AIStopsForConversation( SOLDIERTYPE *pSoldier );	// co-op: only neutral soldiers
	void	TalkStarting( SOLDIERTYPE *pSrc, SOLDIERTYPE *pDest );	// host: a conversation starts (its talker)
	void	TalkOpened();						// host: the panel is up and Converse ran: OPEN
	BOOLEAN	TalkLineStarts( UINT8 ubProfile, UINT16 usQuote, INT32 *piFace, INT8 *pbHandler );	// host: LINE; TRUE: a client's talk, the line is held (below)
	// Host, a client's talk: the line is held until the talker's player is done with it; the host hears it from a queue of its own.
	BOOLEAN	TalkHostLineHeld();					// the conversation waits for the talker's line
	BOOLEAN	TalkHostHears();					// the face that talks now is such a line, heard here: the conversation does not wait for it
	BOOLEAN	TalkHostHearsMore();				// the same, or more of them wait
	BOOLEAN	TalkHostNextHeard( UINT8 *pubProfile, UINT16 *pusQuote, INT32 *piFace );	// the next line to hear here (taken from the queue)
	void	TalkHostLinesDropped();				// EmptyDialogueQueue
	void	TalkPanelDeleted();					// both: DeleteTalkingMenu ran
	BOOLEAN	TalkRefusedAway( SOLDIERTYPE *pSrc, SOLDIERTYPE *pDest );	// host: the talker's player is away from tactical
	BOOLEAN	TalkRefusesMapScreen();				// host: another's talk: the first press refused, the second ends it
	BOOLEAN	UITalk( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget );	// HandleTalkInit: TRUE: a client's command or refused
	BOOLEAN	UITalkApproach( UINT8 ubApproach );	// client: a panel button goes to the host
	void TalkClientLineCut();		// client: my talk line is cut by a click
	BOOLEAN	TalkClientEscape();					// client: Done or Esc goes to the host
	void	CivQuoteBegins( SOLDIERTYPE *pCiv, UINT16 usQuoteID, UINT16 usEntry );	// host: TALK CIV
	void	JerryQuoteSaid( UINT16 usQuote );			// host, UB: Jerry's map screen line goes to the clients
	BOOLEAN	TalkListenFace( const void *pFace );		// that face plays a talk's lines for a listener (any side)
	void	RecruitedInTalk( UINT8 ubProfile );		// host: RecruitRPC/RecruitEPC: in a client's talk that player controls it

	// Per-player merc placement and the pre-battle panel on clients (CoopPlacement.cpp).
	BOOLEAN	PlacesHere( SOLDIERTYPE *pSoldier );		// InitTacticalPlacementGUI: this player places that merc (TRUE off co-op)
	void	PlacementPiece( SOLDIERTYPE *pSoldier, BOOLEAN fPlaced );	// Put/PickUpMercPiece: an own piece changed here
	BOOLEAN	PlacementHoldsDone();						// Done or Enter: TRUE: a co-op vote (toggle), do not close
	BOOLEAN	PlacementLocked();							// TRUE: this player's Done vote stands (no changes)
	void	PlacementFrame();							// TacticalPlacementHandle, each frame
	void	PlacementClosing();							// KillTacticalPlacementGUI, before PrepareLoadedSector
	BOOLEAN	PlacementAfterLoad();						// EnterSector: TRUE: a client's sync load; the placement opens after it
	BOOLEAN	PlacementKey( UINT16 usEvent, UINT32 usParam, UINT16 usKeyState );	// TacticalPlacementHandle's keys: TRUE: used (the chat)
	BOOLEAN	PbiDisplayOnly();							// InitPreBattleInterface runs as the client's copy of the host's panel
	void	PbiDisplaySector( UINT8 &ubX, UINT8 &ubY, UINT8 &ubZ );	// that copy: the host's battle sector
	void	PbiDisplayButtons();						// that copy: all three buttons greyed

	// Pings (CoopPing.cpp): Ctrl+Alt+left click flashes a place in the player's colour for everyone.
	// The click hooks run before the engine's left-click code; TRUE: the click (press to release) is the ping's, return.
	// fEngineDown: the engine's own "left button down" flag (a press it saw already stays the engine's).
	BOOLEAN	PingTacticalClick( BOOLEAN fEngineDown );		// QueryTBLeftButton, QueryRTLeftButton
	BOOLEAN	PingMapClick( BOOLEAN fEngineDown );			// PollLeftButtonInMapView
	BOOLEAN	PingRadarClick( struct _MOUSE_REGION *pRegion, INT32 iReason );	// the radar's button and move callbacks
	void	RenderTacticalPings();						// RenderTopmostTacticalInterface, with the viewport overlays
	void	RenderRadarPings( UINT8 *pDestBuf );		// RenderRadarScreen, with its clipping, the buffer locked
	void	RenderMapPings();							// RenderMapCursorsIndexesAnims, before the sector cursors

	// Multi-turn and interactive actions (CoopWorldCmds.cpp).
	// From AddFortificationPlanNode, first: a client's plan node goes to the host (one shared plan). TRUE: return.
	BOOLEAN	UIFortPlanNode( INT32 sGridNo, INT8 sLevel, INT16 sStructure, UINT8 usTileIndex, BOOLEAN fAdd );
	// After the host's plan of the loaded sector changed or was loaded (AddFortificationPlanNode,
	// LoadSectorFortificationPlan): FORT_PLAN to the clients. pWhy for the log.
	void	FortPlanChanged( const char *pWhy );
	// Around LuaHandleInteractiveActionResult's Lua call: the merc whose result runs (NULL after).
	void	InteractiveResultActor( SOLDIERTYPE *pSoldier );
	// From Lua SetPendingNewScreen and DisplayPictureTactical: a client's merc's minigame or picture goes to that
	// player's screen; TRUE: the host's screen stays (return).
	BOOLEAN	ScreenForActingPlayer( UINT32 uiScreen );
	BOOLEAN	PictureForActingPlayer( const char *pPicture, BOOLEAN fStretch );
}

#endif
