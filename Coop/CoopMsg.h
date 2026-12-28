#ifndef __COOP_MSG_H
#define __COOP_MSG_H

// Co-op messages. Every message starts with a header: UINT16 type, UINT32 sequence number (counted per sender),
// UINT32 the sender's real time (GetTickCount), UINT32 its tactical time and UINT32 its overhead run count when sent
// (CoopPlayback.cpp).
// Numbers are little-endian, strings UTF-8 with a UINT16 length. A reader never reads past the end: after a
// short or bad message OK() is FALSE and every value read is 0 / empty.

#include <string>
#include <vector>

#include "types.h"

// Raise on every change to a message layout. Host and client must match.
#define COOP_PROTOCOL_VERSION		100		// 100: CMD_MOVE carries the driver's Shift key. 99: CMD_RESULT and MILITIA_PLOT name the order they answer. 98: HELLO carries the data hash of each folder (the refusal names what differs). 97: AUTORESOLVE (the host's autoresolve screen on the clients). 96: the strategic kind time carries the map's battle mark. 95: CMD_WEBSITE's orders of the intel market and A.R.C.; strategic kinds arc and intel. 94: CMD_IMP carries a kind (the pages' values, a saved file), hours on a mini event, learned traits and stat changes of a profile. 93: CMD_TRAVEL (arrival sector, helicopter route), SKYRIDER_LINE; the kind heli has the arrival sector and Skyrider's balance. 92: CMD_MILITIA_MAP, MILITIA_PLOT and the strategic kind milpath (militia town box, militia routes). 91: CMD_ASSIGN carries a kind (facility work, interrogation, snitch, facility debt, escort) and the surgery answer; more fields in the strategic kinds merc, money, profile; CMD_SKILL conceal and gather intel. 90: CMD_WEBSITE (WHO, PMC, factories, militia roster); strategic kinds campaign, opinion, luafacts, pmc, militia. 89: CMD_MOVE's kind (a stopped walk goes on), STOP's destination. 88: CMD_SLEEP. 87: CMD_MILITIA_ORDER, TALK op MENU, CMD_CLIMB with a target (jump), CMD_SKILL "function box". 86: CMD_INV_KEY and the state group "pack". 85: CMD_SKILL and the state group "skills"; CMD_ITEM_USE "hand item" with Shift and aim, MINE_FLAGS, the state group "marks", boxes with 8 and 16 button texts. 84: CMD_MODES and the state group "modes" (stealth, scope, weapon mode); launchers in CMD_ATTACK. 83: TALK LINE carries a number, CMD_TALK LINE_OVER replaces SKIP (the conversation waits for the talker's line, the host hears it at its own pace). 82: SHOP, CMD_SHOP (trading for clients). 81: BANDAGE, CMD_BANDAGE_END (auto bandage with its panel at a client while the host is away; CoopBandage.cpp). 80: CMD_SECTOR_EXIT, EXIT_VOTE, CMD_EXIT_VOTE (any player leaves a sector, the owners vote). 79: FORT_PLAN (the host's fortification plan on clients), ITEM_DATA (an explosion's damage to an item on the ground). 78: PLAYER_STATE carries the player's mode, the vote kind a "mode" field (clients on strategic while the host plays tactical). 77: CMD_SWAP (a client's exchange of places); the host takes CMD_ITEM_MOVE and CMD_ITEM_OP with the map screen flag for any player's merc (another player's merc's items: free on the map screen, protected in tactical). 76: an item's hash leaves out the LBE node id and covers an active node's contents (both sides must agree). 75: PLACEMENT, CMD_PLACE (per-player merc placement); SYNC_BEGIN carries the placement flag; WORLD_BOX carries the pre-battle panel's inputs. 74: CMD_ITEM_USE kinds build/remove and interactive action; CMD_FORT_PLAN; MINIGAME; state group work. 73: PING (a place flashed for every player). 72: CMD_END_TURN carries its kind (0 the button or key: a toggle, 1 the turn time limit: a vote); END_TURN_VOTES (the end-turn button shows the player's vote). 71: SYNC_BEGIN carries the host's meanwhile flag (the client's load picks the same map file). 70: strategic kind "names" (the NPC names the players know). 69: TALK op JERRY (UB: Jerry's map screen lines on clients). 68: TALK, CMD_TALK (NPC talk: clients talk, everyone listens). 67: VEHICLE_SEAT, CMD_VEHICLE (vehicle entry, seat swap, exit on clients); strategic kinds underground (UNDERGROUND_SECTORINFO list), vehicle (pVehicleList entries and their movement groups), heli (Skyrider's globals). 66: HELI (base JA2's helicopter arrival shown on clients), WORLD_SOUND (door, container and item sounds for every player), COMBAT carries fEnemyInSector, the battle mark and the tactical music. 65: CMD_ITEM_USE carries the surgery answer (0 none, 1 surgery, 2 with a blood bag; the host uses the bag); HIT_HEAL (a heal's number); vitals carry the healable injury. 64: PLAYER_BOX carries the two user button texts; CMD_BOX_ANSWER may have no merc (NOBODY: a box of the world). 63: the laptop kind carries gfAtLeastOneMercWasHired ("hired"). 62: PLAYER_BOX, CMD_BOX_ANSWER (trap and mine boxes go to the merc's owner). 61: steal on clients (CMD_STEAL, STEAL_MENU, CMD_STEAL_CHOICE); the menus do not pause. 60: the sector inventory's limits (CMD_ITEM_OP's sector target and source, INV_OP_AUTOPLACE, INV_OP_CLEANSTACK, CMD_SECTOR_TEMPLATE replaces CMD_SECTOR_ITEM_OP, a sector stack object in CMD_ITEM_MOVE). 59: item transformations on clients (INV_OP_ITEMDESC, CMD_SECTOR_ITEM_OP, CMD_RESULT's box). 58: MERC_PLACED (a player merc the host's engine put into the loaded sector). 57: the laptop kind carries gfNewGameLaptop ("newgame"; the joint start). 56: MOVE carries the path only (plus the host's next tile and walking flag); its animation as ANIM. 55: CMD_MOVE carries the client's run flag; in real time the host picks the move from its own stance. 54: CMD_CONTROL (the Co-op site's Give to). 53: CMD_HAND_ANIM (a client's hand item change: the host plays the same animation). 52: CAMERA (the host's automatic camera moves in another team's turn). 51: ANIM carries the burst rounds. 50: option A step 8 (CMD_SECTOR_SORT, CMD_SECTOR_FLAGS). 49: the shared sector list (CMD_SECTOR_VIEW, SECTOR_LIST, CMD_ITEM_MOVE's shared slots). 48: key ring group with found days. 47: P3-7b (item command sources, key ring, UI_FREE, ITEM_LOCATOR, CMD_RESULT busy, BATTLE_SOUND kind)

#define COOP_MAX_NAME_LENGTH		32		// bytes (UTF-8)
#define COOP_MAX_DATA_GROUP_LENGTH	64		// bytes, a data folder's name in HELLO
#define COOP_MAX_CHAT_LENGTH		400		// bytes (UTF-8)
#define COOP_MAX_TEXT_LENGTH		400		// bytes (UTF-8), other texts

namespace coop
{
	enum CoopMsgType
	{
		COOP_MSG_HELLO = 1,			// client -> host: protocol version, exe hash, data hash, name
		COOP_MSG_WELCOME,			// host -> client: your player id, all players (id, name)
		COOP_MSG_REFUSE,			// host -> client: reason text; the host disconnects afterwards
		COOP_MSG_PLAYER_JOINED,		// host -> clients: id, name
		COOP_MSG_PLAYER_LEFT,		// host -> clients: id
		COOP_MSG_CHAT,				// client -> host: text. host -> clients: sender id, text
		COOP_MSG_SYNC_BEGIN,		// host -> client: a savegame follows (CoopSync.cpp)
		COOP_MSG_SYNC_CHUNK,		// host -> client: sync id, offset, bytes
		COOP_MSG_SYNC_ACK,			// client -> host: sync id, bytes received
		COOP_MSG_SYNC_LOADED,		// client -> host: sync id, result, state summary
		COOP_MSG_SYNC_REQUEST,		// client -> host: please send me the game again
		COOP_MSG_NOTICE,			// host -> client: text for that player (e.g. why a command was refused)
		COOP_MSG_CONTROL,			// host -> clients: who controls which merc (CoopControl.cpp)
		COOP_MSG_CMD_MOVE,			// client -> host: move a merc (soldier, destination, movement)
		COOP_MSG_CMD_STANCE,		// client -> host: change a merc's stance
		COOP_MSG_MOVE,				// host -> clients: a soldier got a new path (the path only; its animation follows as ANIM)
		COOP_MSG_STANCE_UNUSED,		// was STANCE: the result comes as ANIM now
		COOP_MSG_TILE,				// host -> clients: a soldier reached a tile (CoopWorld.cpp)
		COOP_MSG_STOP,				// host -> clients: a soldier stopped
		COOP_MSG_SIGHT,				// host -> clients: changes in who sees whom (visibility, opplists)
		COOP_MSG_CLOCK,				// host -> clients: the game clock
		COOP_MSG_POSE_UNUSED,		// was POSE: ANIM and DIR replaced it
		COOP_MSG_SOLDIER_NEW,		// host -> clients: a soldier came into the sector (the savegame's data of it)
		COOP_MSG_SOLDIER_GONE,		// host -> clients: a soldier left the sector or was removed
		COOP_MSG_NOISE,				// host -> clients: a merc heard a noise (the message and quote)
		COOP_MSG_SEEN_QUOTE_UNUSED,	// was SEEN_QUOTE: QUOTE sends every tactical quote now
		COOP_MSG_CMD_TURN,			// client -> host: turn a merc towards a tile, or ready its weapon (CoopControl.cpp)
		COOP_MSG_TURN_UNUSED,		// was TURN: the result comes as DIR / ANIM now
		COOP_MSG_TICK,				// host -> clients: header only, the host's times (CoopPlayback.cpp)
		COOP_MSG_VITALS_UNUSED,		// was VITALS: the vitals group of STATE now
		COOP_MSG_ANIM,				// host -> clients: a soldier's animation changed (CoopAnim.cpp)
		COOP_MSG_DIR,				// host -> clients: a soldier's facing changed
		COOP_MSG_DESYNC_CHECK,		// host -> clients: checkpoint, a hash per soldier (CoopDesync.cpp)
		COOP_MSG_DESYNC_REPORT,		// client -> host: soldiers that differ, with the client's field values
		COOP_MSG_RESYNC_SOLDIER_UNUSED,	// was RESYNC_SOLDIER: repairs are per group now (STATE, SLOT, SIGHT)
		COOP_MSG_SESSION_CLOSED,	// host -> clients: the host closes co-op (reason text); back to the main menu
		COOP_MSG_COMBAT,			// host -> clients: combat flags, current team, turn bar, who may not act (CoopCombat.cpp)
		COOP_MSG_CMD_RESULT,		// host -> client: a command of that player done or refused, with the reason (CoopControl.cpp)
		COOP_MSG_CMD_END_TURN,		// client -> host: this player ends the players' turn (a vote, CoopCombat.cpp)
		COOP_MSG_STATE,				// host -> clients: a state group of soldiers whose values changed (CoopGroups.cpp)
		COOP_MSG_SLOT,				// host -> clients: inventory slots of a soldier that changed, or a repair (CoopGroups.cpp)
		COOP_MSG_ITEM_ADD,			// host -> clients: a world item was added (host index, place, the item; CoopItems.cpp)
		COOP_MSG_ITEM_REMOVE,		// host -> clients: a world item went (host index)
		COOP_MSG_CORPSE,			// host -> clients: a corpse was made (host index, its definition)
		COOP_MSG_CORPSE_GONE,		// host -> clients: a corpse went (host index)
		COOP_MSG_DEATH,				// host -> clients: a soldier died (the display part; CoopAttack.cpp)
		COOP_MSG_HIT,				// host -> clients: a soldier was hit (sounds, damage number)
		COOP_MSG_MAP_MARK,			// host -> clients: blood on the floor or on a wall
		COOP_MSG_BULLET,			// host -> clients: a bullet was fired (its line; the client shows a copy that hits nothing)
		COOP_MSG_BULLET_END,		// host -> clients: that bullet ended
		COOP_MSG_SHOT_SOUND,		// host -> clients: a shot's sound (PlayWeaponSound's inputs)
		COOP_MSG_WINDOW_HIT,		// host -> clients: a window was hit (WindowHit's arguments, the window by tile and kind)
		COOP_MSG_BULLET_STEPS,		// host -> clients: once per host frame, the step count of each bullet in flight
		COOP_MSG_CMD_ATTACK,		// client -> host: a merc attacks (gun or melee; the UI's targeting values, CoopControl.cpp)
		COOP_MSG_QUOTE,				// host -> clients: a merc's quote the host queued (CoopQuotes.cpp)
		COOP_MSG_BATTLE_SOUND,		// host -> clients: a soldier's battle sound (grunt, scream, curse; CoopQuotes.cpp)
		COOP_MSG_ENV,				// host -> clients: light, temperature, weather and lamps of the sector (CoopEnv.cpp)
		COOP_MSG_SCREEN,			// host -> clients: the host's screen mode (tactical / strategic) and sector (CoopStrategic.cpp)
		COOP_MSG_STRAT,				// host -> clients: strategic state group entries that changed, removals, repairs (CoopStratGroups.cpp)
		COOP_MSG_STRAT_CHECK,		// host -> clients: one hash per strategic group kind
		COOP_MSG_STRAT_REPORT,		// client -> host: the entity hashes of the kinds that differ
		COOP_MSG_CMD_TIME,			// client -> host: a time compression request of that player (CoopTime.cpp: toggle, more, less, hour)
		COOP_MSG_CMD_PAUSE,			// client -> host: pause, end the pause, or toggle it (tactical)
		COOP_MSG_PLAYER_STATE,		// client -> host: its screen and whether it is busy (holds time compression), with the reason
		COOP_MSG_SECTOR_LOADING,	// host -> clients: the host loads a new sector (target, why); its game follows as a planned sync (CoopSync.cpp)
		COOP_MSG_CMD_ROUTE,			// client -> host: a group's new strategic route (a merc of it, the route it had, the plotted one; CoopMapCmds.cpp)
		COOP_MSG_CMD_ROUTE_CANCEL,	// client -> host: cancel a group's route (a merc of it, the route it had)
		COOP_MSG_CMD_ASSIGN,		// client -> host: a merc's assignment (assignment, three parameters as SetSoldierAssignment)
		COOP_MSG_CMD_SQUAD,			// client -> host: a merc into a squad
		COOP_MSG_CMD_CONTRACT,		// client -> host: extend a merc's contract (day, week, two weeks)
		COOP_MSG_CMD_DISMISS,		// client -> host: dismiss a merc
		COOP_MSG_CMD_MILITIA_TRAIN,	// client -> host: mercs train town militia (the price the client's cost box showed)
		COOP_MSG_MERC_NEW,			// host -> clients: a merc joined the player team (the whole soldier; CoopLaptop.cpp)
		COOP_MSG_CMD_HIRE,			// client -> host: hire a merc (profile, site, contract, gear, the price shown)
		COOP_MSG_CMD_EMAIL_OPENED,	// client -> host: the player opened an email (read for everyone, its events run once)
		COOP_MSG_CMD_MERC_ACCOUNT,	// client -> host: open the M.E.R.C. account or pay it (the total shown; CoopSites.cpp)
		COOP_MSG_CMD_BOBBYR_ORDER,	// client -> host: a Bobby Ray order (cart lines, destination, speed, the total shown)
		COOP_MSG_CMD_INSURANCE,		// client -> host: buy or extend a merc's life insurance (length, the price shown)
		COOP_MSG_CMD_FLOWERS,		// client -> host: send flowers (flower, destination, delivery, extras, the price shown)
		COOP_MSG_CMD_AIM_CALL,		// client -> host: an A.I.M. call's effect (the merc hung up annoyed, a message left)
		COOP_MSG_CMD_IMP,			// client -> host: create an IMP from the pages' finished values, the price shown (CoopImp.cpp)
		COOP_MSG_WORLD_BOX,			// host -> clients: a world-event box opened on the host (id, kind, flags, text; CoopWorldBox.cpp)
		COOP_MSG_WORLD_BOX_CLOSE,	// host -> clients: that box closed on the host (id, exit code, the choice)
		COOP_MSG_MAP_MESSAGE,		// host -> clients: a message line of the host's game events (color, priority, text)
		COOP_MSG_WORLD_BOX_ANSWER,	// client -> host: the deciding player's button on a host box (id, exit code)
		COOP_MSG_CMD_RENEWAL,		// client -> host: a click on the renewal contract menu of its own merc (box id, menu line)
		COOP_MSG_ITEM_VIS,			// host -> clients: world item visibility that changed (host index, item and pool value; CoopItems.cpp)
		COOP_MSG_DOOR,				// host -> clients: door status flags and lock entries that changed, by tile (CoopMapState.cpp)
		COOP_MSG_MAP_CHANGE,		// host -> clients: one live map change record of the host's sector (MODIFY_MAP)
		COOP_MSG_THROW,				// host -> clients: a real physics object was made (CreatePhysicalObject's arguments; CoopEffects.cpp)
		COOP_MSG_THROW_END,			// host -> clients: that object ended (where), before its impact
		COOP_MSG_EXPLOSION,			// host -> clients: an explosion's parameters (the client plays the display part)
		COOP_MSG_SMOKE,				// host -> clients: smoke and gas tiles that changed (flags and animation, by tile and level)
		COOP_MSG_LIGHTS,			// host -> clients: light effects (flares, fire) that changed, by tile (radius)
		COOP_MSG_STRUCT_STATE,		// host -> clients: structure hit points and decal flags that changed (structure key)
		COOP_MSG_CMD_PICKUP,		// client -> host: a merc picks up at a tile (host item index or none, tile, z level; CoopItemCmds.cpp)
		COOP_MSG_PICKUP_MENU,		// host -> client: that player's merc reached a pile: show the pickup menu (menu id, tile, host item indices)
		COOP_MSG_CMD_PICKUP_CHOICE,	// client -> host: the menu's answer (menu id, the chosen host item indices; none: cancel)
		COOP_MSG_CMD_ITEM_DROP,		// client -> host: drop the item on the cursor (source slot, the slot's and the cursor's hash, tile)
		COOP_MSG_CMD_ITEM_GIVE,		// client -> host: pass it to a merc nearby, or give it (the same, a soldier)
		COOP_MSG_CMD_THROW,			// client -> host: toss it to a tile or to a merc who catches (the same, tile, level, soldier)
		COOP_MSG_CMD_INTERACT,		// client -> host: open or close a door, container or switch (tile, base tile, open flag; CoopWorldCmds.cpp)
		COOP_MSG_DOOR_MENU,			// host -> client: that player's merc reached a locked door or container: show the door menu (menu id, tile)
		COOP_MSG_CMD_DOOR,			// client -> host: the door menu's choice (menu id, the button; none: closed without a choice)
		COOP_MSG_CMD_CLIMB,			// client -> host: climb a roof up or down, hop a fence, jump through a window, climb a wall
		COOP_MSG_CMD_ITEM_USE,		// client -> host: first aid with the med kit in hand, or cut a wire fence with the wire cutters
		COOP_MSG_CMD_ITEM_MOVE,		// client -> host: the inventory panel's placement (from a slot or the player's cursor holder, to a slot; CoopItemCmds.cpp)
		COOP_MSG_HOLDER,			// host -> client: that player's cursor holder (the item a swap left on its cursor; empty: none)
		COOP_MSG_CMD_ITEM_OP,		// client -> host: an inventory action that rolls or changes the soldier (sort, Ctrl, merge, attach, detach, unload, reload, apply, reload key)
		COOP_MSG_ITEMS_REPAIR,		// host -> client: all the host's world items or corpses (in parts) after a check found them different (CoopItems.cpp)
		COOP_MSG_MAP_FIX,			// host -> client: the map change records that client misses (host record number, record; CoopMapState.cpp)
		COOP_MSG_REVEAL,			// host -> clients: map tiles the team saw for the first time (runs; roofs, fog; CoopMapState.cpp)
		COOP_MSG_UI_FREE,			// host -> client: the host's UnSetUIBusy for that player's merc (the turn-based UI lock ends)
		COOP_MSG_ITEM_LOCATOR,		// host -> clients: an item pool's locator (found items shown; tile, level; CoopItems.cpp)
		COOP_MSG_CMD_SECTOR_VIEW,	// client -> host: I view that sector's inventory (open) or not any more (close) (CoopSectorInv.cpp)
		COOP_MSG_SECTOR_LIST,		// host -> client: the shared list of a sector's inventory (whole, or the changed slots; in parts)
		COOP_MSG_CMD_SECTOR_SORT,	// client -> host: a sort button of the sector inventory on the shared list, as my filter shows it
		COOP_MSG_CMD_SECTOR_FLAGS,	// client -> host: TAB / Ctrl+TAB on a shared slot (militia taboo, move assignment ignore)
		COOP_MSG_CAMERA,			// host -> clients: an engine camera move in another team's turn (kind, soldier, tile, flag; CoopAnim.cpp)
		COOP_MSG_CMD_HAND_ANIM,		// client -> host: my UI changed this merc's hand item: its animation (soldier, unique id, old item, new item)
		COOP_MSG_CMD_CONTROL,		// client -> host: the Co-op site's "Give to" (profile, player; CoopLobby.cpp)
		COOP_MSG_MERC_PLACED,		// host -> clients: a player merc came into the loaded sector on this tile (CoopSoldiers.cpp)
		COOP_MSG_CMD_SECTOR_TEMPLATE,	// client -> host: an equipment template on a merc from the shared list (was 59's CMD_SECTOR_ITEM_OP)
		COOP_MSG_CMD_STEAL,			// client -> host: the hand cursor's steal at a soldier (soldier, unique id, turn-based, target, its unique id)
		COOP_MSG_STEAL_MENU,		// host -> client: that player's merc's steal found two items or more: show the steal menu (menu id, target, its slots with objects)
		COOP_MSG_CMD_STEAL_CHOICE,	// client -> host: the steal menu's answer (menu id, the chosen slots; none: cancel)
		COOP_MSG_PLAYER_BOX,		// host -> client: a trap or mine box of that player's merc (box id, soldier, tile, style, flags, text, buttons; CoopTrapBox.cpp)
		COOP_MSG_CMD_BOX_ANSWER,	// client -> host: that box's answer (soldier, unique id, box id, exit code)
		COOP_MSG_WORLD_SOUND,		// host -> clients: a world or item sound (sample, base volume, tile, place; CoopSounds.cpp)
		COOP_MSG_HELI,				// host -> clients: the host's helicopter arrival starts (sector, drop tile, direction, first run, seats) or ends (CoopHeli.cpp)
		COOP_MSG_VEHICLE_SEAT,		// host -> clients: a player merc got into a vehicle seat or out of one (soldier, unique, vehicle or -1, seat, driver, tile, level, direction; CoopSoldiers.cpp)
		COOP_MSG_CMD_VEHICLE,		// client -> host: get into a vehicle (merc, unique, vehicle soldier, seat) or out of one (CoopSoldiers.cpp)
		COOP_MSG_TALK,				// host -> clients: NPC talk (open, line, close, over, lock, give panel, civilian quote; CoopTalk.cpp)
		COOP_MSG_CMD_TALK,			// client -> host: talk to a soldier, a panel answer, done, skip (merc, unique, op, data)
		COOP_MSG_END_TURN_VOTES,	// host -> clients: the players whose end-turn vote stands (bit per player; CoopCombat.cpp)
		COOP_MSG_PING,				// both ways: a ping (client -> host: kind, sector, tile, level; host -> clients: player first; CoopPing.cpp)
		COOP_MSG_CMD_FORT_PLAN,		// client -> host: a fortification plan node (no soldier, sector, tile, level, add, structure, tile index; CoopWorldCmds.cpp)
		COOP_MSG_MINIGAME,			// host -> client: show a minigame or a picture (that player's merc used the spot; CoopWorldCmds.cpp)
		COOP_MSG_PLACEMENT,			// host -> clients: the merc placement (a piece, the Done votes, the end; CoopPlacement.cpp)
		COOP_MSG_CMD_PLACE,			// client -> host: a piece of that player's merc put down or picked up, its Done vote
		COOP_MSG_CMD_SWAP,			// client -> host: exchange places (merc, unique, other soldier, unique, kind: the X key or a click, turn-based)
		COOP_MSG_FORT_PLAN,			// host -> clients: the host's fortification plan of a sector (sector, count, nodes; CoopWorldCmds.cpp)
		COOP_MSG_CMD_SECTOR_EXIT,	// client -> host: leave the sector (merc, unique, squad, direction, exit grid data, flags 1 all 2 Go to sector; CoopExit.cpp)
		COOP_MSG_EXIT_VOTE,			// host -> a voter: agree to another player's exit (vote id, text)
		COOP_MSG_CMD_EXIT_VOTE,		// voter -> host: the answer (vote id, yes)
		COOP_MSG_BANDAGE,			// host -> the bandager: auto bandage op (0 begins, 1 complete, 2 ends; CoopBandage.cpp)
		COOP_MSG_CMD_BANDAGE_END,	// the bandager -> host: end the auto bandage (ESC, Enter, Space, Done)
		COOP_MSG_ITEM_DATA,			// host -> clients: a world item's new data in place (host index, the item; an explosion's damage; CoopItems.cpp)
		COOP_MSG_SHOP,				// host -> client: that player's shop (open, a deal's result, end, closed; CoopShop.cpp)
		COOP_MSG_CMD_SHOP,			// client -> host: a deal, or the shop's close (merc, unique, op, data)
		COOP_MSG_CMD_MODES,			// client -> host: stealth, scope, weapon mode, barrels, grenade delay of its merc (CoopModes.cpp)
		COOP_MSG_MINE_FLAGS,		// host -> clients: tiles whose "a mine the players know" flag changed (CoopMapState.cpp)
		COOP_MSG_CMD_SKILL,			// client -> host: a skill menu choice, the window or drag key, the end of a drag (CoopSkills.cpp)
		COOP_MSG_CMD_INV_KEY,		// client -> host: an inventory key or button: hands, goggles, backpack, ground items, sector keys (CoopInvKeys.cpp)
		COOP_MSG_CMD_SLEEP,			// client -> host: a merc to sleep or awake (CoopMapCmds.cpp)
		COOP_MSG_CMD_MILITIA_ORDER,	// client -> host: a line of the militia order menu, or the place of "move to" (CoopMilitia.cpp)
		COOP_MSG_CMD_WEBSITE,		// client -> host: an order of the WHO, PMC, factory, militia roster (CoopWebSites.cpp), intel or A.R.C. page (CoopArc.cpp)
		COOP_MSG_CMD_MILITIA_MAP,	// client -> host: the militia town box's result, a militia group's men or route (CoopMilitiaMap.cpp)
		COOP_MSG_MILITIA_PLOT,		// host -> client: the militia group to draw a route for
		COOP_MSG_CMD_TRAVEL,		// client -> host: the arrival sector, the helicopter's route or its cancel (CoopMapCmds.cpp)
		COOP_MSG_SKYRIDER_LINE,		// host -> clients: a line of Skyrider's about the flight (CoopMapCmds.cpp)
		COOP_MSG_AUTORESOLVE,		// host -> clients: the host's autoresolve opens, changes, closes (CoopAutoResolve.cpp)


	};

	const char *MsgTypeName( UINT16 usType );

	class CoopWriter
	{
	public:
		CoopWriter( UINT16 usType, UINT32 uiSeq );

		void U8( UINT8 ubValue );
		void U16( UINT16 usValue );
		void U32( UINT32 uiValue );
		void U64( UINT64 uiValue );
		void Str( const std::string &sValue, size_t uiMaxLength );
		void Bytes( const UINT8 *pData, UINT32 uiLength );		// UINT32 length, then the bytes

		const std::vector<UINT8> &Data() const	{ return m_data; }

	private:
		std::vector<UINT8> m_data;
	};

	class CoopReader
	{
	public:
		explicit CoopReader( const std::vector<UINT8> &data );

		UINT16	Type() const		{ return m_usType; }
		UINT32	Seq() const			{ return m_uiSeq; }
		UINT32	RealTime() const	{ return m_uiRealTime; }	// the sender's GetTickCount when sent
		UINT32	TacTime() const		{ return m_uiTacTime; }		// the sender's tactical time when sent
		UINT32	Steps() const		{ return m_uiSteps; }		// the sender's ExecuteOverhead runs when sent
		BOOLEAN	OK() const			{ return m_fOK; }
		const std::vector<UINT8>	&Data() const	{ return m_data; }

		UINT8		U8();
		UINT16		U16();
		UINT32		U32();
		UINT64		U64();
		std::string	Str( size_t uiMaxLength );
		// Points into the message (valid while it lives); NULL and length 0 after an error.
		const UINT8	*Bytes( UINT32 &uiLength, UINT32 uiMaxLength );

	private:
		BOOLEAN	Take( size_t uiBytes, const UINT8 **ppData );

		const std::vector<UINT8>	&m_data;
		size_t						m_uiPos;
		BOOLEAN						m_fOK;
		UINT16						m_usType;
		UINT32						m_uiSeq;
		UINT32						m_uiRealTime;
		UINT32						m_uiTacTime;
		UINT32						m_uiSteps;
	};
}

#endif
