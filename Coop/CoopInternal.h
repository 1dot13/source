#ifndef __COOP_INTERNAL_H
#define __COOP_INTERNAL_H

// Shared between the files of the Coop module only. The engine includes Coop.h, never this.

#include <functional>
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "types.h"
#include "Coop.h"
#include "CoopMsg.h"

extern INT8 gbExitingMapScreenToWhere;	// Strategic/Map Screen Interface Bottom.cpp (its header declares it for UB only)

class OBJECTTYPE;
class WORLDITEM;

struct path;		// Soldier Control.h

namespace coop
{
	UINT8	FixtureSlot( const std::string &sName );	// CoopSync.cpp: the save slot of fixture fix-<name>.sav
	struct COOP_SETTINGS
	{
		Mode			eMode;
		std::string		sAddress;		// client: host to connect to (no relay)
		UINT16			usPort;
		std::string		sRelay;			// relay server "name[:port]"; empty: direct connection
		std::string		sRoom;			// client with relay: the host's room code
		std::string		sRelayKey;		// relay access key, if the relay has one
		BOOLEAN			fDirect;		// with a relay: may connect directly (the others learn my address)
		UINT32			uiDebugDirectBlock;	// test aid: drop direct datagrams (1 always, N > 1 after N s)
		std::string		sName;			// player name shown to the others
		UINT32			uiMaxPlayers;	// host: players including the host
		BOOLEAN			fLetEveryoneIn;	// host: a join needs no Let in on the Co-op site (COOP_LET_EVERYONE_IN)
		std::string		sDebugChat;		// test aid: chat line sent once the first connection is up
		UINT32			uiDebugResync;	// test aid, host: send the game to every client every N s (0: off)
		UINT32			uiDebugLoadDelay;	// test aid, client: a sync load takes N ms longer (a slow computer)
		BOOLEAN			fDebugTiles;		// test aid: log every tile a soldier reaches, with its walking state
		BOOLEAN			fDebugRandom;		// test aid: log the engine's Random() calls per caller (CoopDesync.cpp)
		BOOLEAN			fDebugKeys;			// test aid: every key message to coop-keys.log (DebugKey)
	};

	const COOP_SETTINGS &GetSettings();
	COOP_SETTINGS		&EditSettings();				// the co-op screen, before SessionOpen
	void				SaveUserSettings();				// name, relay, address and port into Coop.ini

	// Coop.cpp: co-op opened and closed during play.
	BOOLEAN	SessionOpen( Mode eMode );					// from off; FALSE: could not start (error shown)
	void	SessionClose( const char *pWhy );			// back to off; the host tells the clients first

	// CoopIdentity.cpp: what host and client must have the same of. Computed once, on first use.
	UINT64	ExeHash();		// the running exe file
	UINT64	DataHash();		// the files the started game uses (CoopIdentity.cpp)
	const std::map<std::string, UINT64> &DataGroups();	// the same by folder: which part differs

	// CoopSession.cpp: connections, players, sending.
	BOOLEAN		SessionStart();					// FALSE: failed at once (error shown)
	void		SessionStop();
	void		SessionSendClosed( const char *pWhy );		// host
	// the host's Co-op site: joins waiting for Let in (peer, name); let in or refuse one; remove a player.
	std::vector<std::pair<UINT32, std::string> >	SessionWaitingJoins();
	void		SessionLetIn( UINT32 uiPeer, BOOLEAN fLetIn );
	void		SessionKick( UINT8 ubPlayer );
	BOOLEAN		SessionEnded();					// client: refused, disconnected or closed by the host
	const std::string &SessionEndReason();
	void		SessionSetEndReason( const std::string &sReason );	// client: ends the session with that reason
	std::string	SessionStateText();
	std::vector<std::string>	PlayerNames();
	std::vector<UINT8>			PlayerIDs();			// the host's (0) included
	void		SessionUpdate();
	BOOLEAN		SessionIsConnected();			// host: hosting; client: joined
	UINT32		NextSeq();
	void		SendToHost( const CoopWriter &msg );
	void		SendToClients( const CoopWriter &msg );
	void		SendToPlayer( UINT8 ubPlayer, const CoopWriter &msg );		// host
	std::vector<UINT8>	ClientPlayerIDs();						// host: joined clients
	// While a savegame loads, that game's loop stands still: wait longer before calling the link lost.
	// Host: the link to that player; client: the link to the host (ubPlayer unused).
	void		SetLoadPatience( UINT8 ubPlayer, BOOLEAN fLong );
	UINT8		LocalPlayerID();				// host = 0
	std::string	PlayerName( UINT8 ubPlayer );
	UINT32		HostRoundTrip();				// client: ms; host: 0
	std::string	PlayerNameAtPeerPort( UINT16 usPort );	// host: the joined player whose ENet peer has that port
	void		SessionShowNet();				// "/net": each connection's path (relay or direct) and round trip

	// CoopRelay.cpp: meeting through a relay server instead of a direct connection (see the file).
	enum RelayState
	{
		RELAY_OFF = 0,
		RELAY_HANDSHAKE,		// talking to the relay
		RELAY_READY,			// host: room open; client: in the room, ENet may connect
		RELAY_FAILED,			// error shown; nothing more happens
		RELAY_CLOSED,			// client: the host closed the room
	};

	// Host: after NetStartHost on loopback, usEnetPort = NetLocalPort(). Client: before NetStartClient.
	BOOLEAN		RelayStart( const std::string &sRelay, const std::string &sRoom, const std::string &sKey,
					UINT16 usEnetPort, UINT8 ubMaxClients );
	void		RelayStop();
	void		RelayPump();					// moves datagrams between ENet and the relay; never blocks
	RelayState	RelayGetState();
	BOOLEAN		RelayIsUsed();
	UINT16		RelayHostStandInPort();			// client: loopback port ENet connects to
	std::string	RelayRoomCode();
	// How one connection runs (for "/net"): host: the link ENet's peer at usEnetPort talks through; client: the host's.
	std::string	RelayPathText( UINT16 usEnetPort );

	// CoopChat.cpp: chat and messages to the player.
	void	ChatSend( const std::string &sText );
	void	ChatReceived( UINT8 ubFromPlayer, CoopReader &msg );		// host: from a client
	void	ChatReceivedFromHost( CoopReader &msg );					// client
	void	ShowStatus( const char *pFormat, ... );		// on screen (chat log) and in coop.log
	void	ShowError( const char *pFormat, ... );
	void	ShowPendingLines();							// from the game loop: the UI is ready now
	const std::string	&LastError();						// the last ShowError line
	// The newest status and error lines (for the co-op screen); uiVersion changes with every new line.
	void	RecentLines( std::vector<std::string> &lines, UINT32 &uiVersion );
	void	ClearRecentLines();

	// CoopUI.cpp: open / close / leave (the Co-op site's button), the main menu button, a client's way back to the main menu.
	std::string	UiRoomText();								// the Co-op site's connection line
	// CoopLobby.cpp: test aids "/site", "/askgive" and the "/site" frame work (from UiUpdate).
	BOOLEAN	LobbyChatCommand( const std::string &sText );
	void	LobbyFrame();
	void	UiAskOpenOrClose();								// asks, then opens (off), closes (host) or leaves (client)
	BOOLEAN	UiChatCommand( const std::string &sText );		// "/leave"; TRUE: was it
	void	UiUpdate();									// every frame, co-op on or off
	BOOLEAN	UiClientLoadPending();						// client: the host's game is ready to load

	// CoopSync.cpp: join by savegame, full resync.
	void	SyncUpdate();
	void	SyncStop();
	void	SyncPlayerJoined( UINT8 ubPlayer );					// host
	void	SyncRepair( UINT8 ubPlayer, const char *pWhy );		// host: a full resync of that player (counted as a repair)
	void	SyncPlayerLeft( UINT8 ubPlayer );					// host
	void	SyncRequestAll();									// host: send the game to every client
	void	SyncRequestFromHost();								// client: ask for the game again
	void	SyncHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: SYNC_ACK, SYNC_LOADED, SYNC_REQUEST
	void	SyncClientReceived( CoopReader &msg );				// client: SYNC_BEGIN, SYNC_CHUNK

	BOOLEAN	SyncClientHasGame();								// client: loaded a sync of this session
	BOOLEAN	SyncClientBusy();									// client: a sync is arriving or loading
	BOOLEAN	SyncClientLoadPending();							// client: a sync is written, waiting for a screen to load it
	// Sector change as a planned load: host: TRUE for a tactical world event while a sector load is under way
	// (not sent; counted). Client: TRUE (and a line for the player) while the host's new sector is on its way: no command.
	BOOLEAN	SyncHostHoldsWorldEvent( const CoopWriter &msg );
	BOOLEAN	SyncHoldsCommand( const char *pWhat );
	BOOLEAN	SyncClientSectorLoading();						// client: from SECTOR_LOADING until the sync after it is loaded
	void	SyncHostPlannedForAll( const std::string &sWhy );	// host: a planned sync for every client (a meanwhile's return)
	BOOLEAN	SyncHostHolding();								// host: a client loads the game: everything stands still
	void	SyncHostStopWaiting();							// host: /nowait
	BOOLEAN	SyncChatCommand( const std::string &sText );	// "/late", "/holdorders" (test aids)
	BOOLEAN	SyncAidHoldsOrders();							// host
	BOOLEAN	SyncHostSectorLoading();							// host: a sector change's world events are held (until the sync's save)
	// One soldier as the savegame stores it (for SOLDIER_NEW, later the partial resync).
	BOOLEAN		SyncSoldierToBytes( SOLDIERTYPE *pSoldier, std::vector<UINT8> &data );	// host
	SOLDIERTYPE	*SyncSoldierFromBytes( const UINT8 *pData, UINT32 uiLength );			// client: made, not yet placed in the world
	BOOLEAN		SyncObjectToBytes( OBJECTTYPE &obj, std::vector<UINT8> &data );				// host: one item (an inventory slot)
	BOOLEAN		SyncObjectFromBytes( const UINT8 *pData, UINT32 uiLength, OBJECTTYPE &obj );	// client
	// one merc profile as the savegame stores it (MERCPROFILESTRUCT::Save / Load), sent with MERC_NEW.
	BOOLEAN		SyncProfileToBytes( UINT8 ubProfile, std::vector<UINT8> &data );			// host
	BOOLEAN		SyncProfileFromBytes( UINT8 ubProfile, const UINT8 *pData, UINT32 uiLength );	// client: replaces the profile

	// CoopControl.cpp: who controls which merc; move and stance commands and their results.
	void	ControlUpdate();
	void	ControlStop();
	void	ControlPlayerJoined( UINT8 ubPlayer );				// host: send the table
	void	ControlPlayerLeft( UINT8 ubPlayer, const std::string &sName );	// host: that player's mercs go back to the host (sName: it is no longer in the player list)
	void	ControlHostReceived( UINT8 ubPlayer, const std::vector<UINT8> &data );	// host: CMD_MOVE, _STANCE, _TURN, _ATTACK
	void	ControlClientReceived( const std::vector<UINT8> &data );	// client: CONTROL, NOTICE and the host's results
	void	ControlSyncLoaded( UINT32 uiSeq, UINT32 uiTac );	// client: a sync taken at seq uiSeq, tactical time uiTac, is loaded
	std::string	ControlQueuedText();							// client: the queued host results by type ("ANIM 3, STRAT 2")
	BOOLEAN	ControlChatCommand( const std::string &sText );		// "/give", "/mercs"; TRUE: was one of them
	void	SendNotice( UINT8 ubPlayer, const char *pFormat, ... );	// host: a status line for that player
	void	SendAlert( UINT8 ubPlayer, const std::string &sText );	// a notice that shows on the laptop too (its alert strip)
	BOOLEAN	ControlHostInPath( UINT16 usID );					// host: that soldier's path call (sent as MOVE) runs now
	void	ControlAnimInPath( UINT16 usID );					// host: its animation changed in that call (ANIM after the MOVE)
	void	ControlClientPathGone( UINT16 usID );				// client: that soldier's path is no longer the host's MOVE
	BOOLEAN	ControlClientPathFrom( SOLDIERTYPE *pSoldier, INT32 sTile );	// client, TILE snap: on along the host's path from there
	UINT8	ControlOwnerOf( SOLDIERTYPE *pSoldier );				// the player who controls that merc (0: the host)
	void	ControlClientBackInTactical();						// client: back from the map screen or laptop while the host plays tactical
	std::string	ControlMapItemsRefusal( SOLDIERTYPE *pSoldier, UINT8 ubPlayer );	// "" or why another player's merc's items are not free on the map screen
	void	ControlSetOwner( UINT8 ubProfile, UINT8 ubPlayer );		// host: that player controls the merc (sends the table)
	// the Co-op site's "Give to": the host any merc, a client its own; the host checks (CMD_CONTROL).
	std::string	ControlGive( UINT8 ubAsker, UINT8 ubProfile, UINT8 ubTo );	// host: "" done, else why not
	void	ControlHostGiveReceived( UINT8 ubPlayer, CoopReader &msg );	// host: CMD_CONTROL
	void	ControlRequestGive( UINT8 ubProfile, UINT8 ubTo );		// the site's click (host: at once; client: CMD_CONTROL)
	UINT8	ControlOwnerOfProfile( UINT8 ubProfile );				// 0: the host
	void	ControlClientAttackOver( BOOLEAN fTurnEnded );		// client: the host's attack busy ended, or the players' turn
	// what the item commands (CoopItemCmds.cpp) share with the other commands.
	SOLDIERTYPE	*ControlCommandSoldier( UINT8 ubPlayer, UINT16 usID, UINT32 uiUnique, const char *pWhat, std::string &sWhy );	// host
	// host: the same for a merc of any player (the map screen's item commands: another player's merc's items are free
	// there)
	std::string	ControlAwayMercRefusal( SOLDIERTYPE *p );		// a merc outside the loaded sector: may the map screen change its items? Empty: yes
	SOLDIERTYPE	*ControlCommandSoldierAnyOwner( UINT8 ubPlayer, UINT16 usID, UINT32 uiUnique, const char *pWhat, std::string &sWhy );
	std::string	ControlTurnRefusal( SOLDIERTYPE *pSoldier );	// host: turn-based combat: why that merc may not act ("": it may)
	void	ControlApplying( INT32 iDelta );					// +1 / -1 around engine calls that run an approved command
	BOOLEAN	ControlIsApplying();
	BOOLEAN	ControlHostRunningCommand();		// host: a client's command runs now (its lines go to that player)
	BOOLEAN	ControlHooksOn();
	void	ControlShowRefused( SOLDIERTYPE *pSoldier );		// "not your merc"
	BOOLEAN	ControlClientRefuses( SOLDIERTYPE *pSoldier, const char *pWhat );	// client: "... is not possible for clients yet"
	BOOLEAN	ControlInTurnBasedCombat();

	// CoopModes.cpp: stealth, scope, weapon mode, barrels and grenade delay of the players' mercs (CMD_MODES, group "modes").
	void	ModesFields( SOLDIERTYPE *pSoldier, std::vector<struct GROUP_FIELD> &f );
	void	ModesApply( SOLDIERTYPE *pSoldier, const std::vector<struct GROUP_FIELD> &f, UINT32 uiSeq );
	void	ModesClientScan( BOOLEAN fSend );					// client: my player's changes to the host; FALSE: only take them as known
	void	ModesClientAnswered( UINT16 usID, UINT32 uiSeq, UINT32 uiOrder );	// client: CMD_RESULT (not "queued") for my order uiOrder, in the host's message uiSeq
	void	ModesSyncLoaded();
	void	ModesStop();
	BOOLEAN	ModesChatCommand( const std::string &sText );		// "/modes"; TRUE: was it
	BOOLEAN	ModesHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy );

	// CoopItemCmds.cpp: a client's pick up (with the pickup menu), drop, give and throw as commands.
	BOOLEAN	ItemCmdsHostRun( UINT8 ubPlayer, UINT16 usCmd, CoopReader &msg, UINT16 &usID, std::string &sWhy );	// FALSE: refused
	void	ItemCmdsHostRefusedEarly( UINT8 ubPlayer, UINT16 usCmd, UINT32 uiSeq );	// host: refused before ItemCmdsHostRun (Part A2)
	BOOLEAN	ItemCmdsIsCommand( UINT16 usCmd );
	void	ItemCmdsHostOtherCommand( UINT16 usCmd, UINT16 usID );	// host: a new order for that merc drops its open menu
	BOOLEAN	ItemCmdsClientApply( CoopReader &msg );				// client: PICKUP_MENU; FALSE: not one
	void	ItemCmdsClientResult( UINT16 usCmd, UINT16 usID, BOOLEAN fDone, UINT32 uiOrder );	// client: a CMD_RESULT of mine
	void	ItemCmdsPlayerLeft( UINT8 ubPlayer );				// host: that player's open menus close; its holder's item is placed
	void	ItemCmdsHostSyncBegun( UINT8 ubPlayer );			// host: after a sync's begin, that player's holder again
	void	ItemCmdsMsgBoxFrame();						// a message box frame (a test aid's answer to the merge question)

	// CoopBox.cpp: the other boxes whose answer needs the state at the open (the callback
	// audit). A kind's state is saved at DoMessageBox and checked and put back at the answer.
	struct BOX_REF
	{
		UINT16	usID;
		UINT32	uiUnique;
		INT32	sGridNo;
		INT8	bLevel;
		UINT8	ubDirection;
	};
	struct BOX_STATE
	{
		BOX_REF		merc;				// the merc the box is about (usID NOBODY: none)
		BOX_REF		other;				// a target, a civilian, an enemy
		INT32		sGridNo;
		INT8		bLevel;
		INT32		iA, iB, iC, iD;
		UINT16		usItem, usItem2;
		const void	*pA, *pB;			// compared only (item description object, cursor object)
		INT16		sX, sY;
		INT8		bZ;
		INT8		bBoxing;
		std::vector<INT16>	nums;
	};
	INT32		BoxKindOf( void (*pCallback)( UINT8 ) );		// -1: not a kind
	const char	*BoxKindName( INT32 iKind );
	void		(*BoxKindCallback( INT32 iKind ))( UINT8 );
	void		BoxKindCapture( INT32 iKind, BOX_STATE &s );
	SOLDIERTYPE	*BoxKindMerc( INT32 iKind, const BOX_STATE &s );	// whose box it is (NULL: no merc)
	BOOLEAN		BoxKindLocalOnly( INT32 iKind );				// dropdowns: never sent to a player
	std::string	BoxKindRestore( INT32 iKind, const BOX_STATE &s );	// "" = still valid, the globals put back
	UINT8		ControlHostRunningFor();						// host: the player whose tactical command runs (gfCapturing)

	// CoopTrapBox.cpp: trap and mine boxes go to the merc's owner.
	BOOLEAN	TrapBoxIsCommand( UINT16 usCmd );
	BOOLEAN	TrapBoxHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy );	// host: CMD_BOX_ANSWER
	BOOLEAN	TrapBoxClientApply( CoopReader &msg );				// client: PLAYER_BOX; FALSE: not one
	// CoopHeli.cpp: base JA2's helicopter arrival on clients.
	void	HeliUpdate();										// each frame (host: HELI start and end; client: a stale display)
	BOOLEAN	HeliClientApply( CoopReader &msg );				// client: HELI; FALSE: not one
	void	HeliStop();
	BOOLEAN	SoundsClientApply( CoopReader &msg );				// client: WORLD_SOUND; FALSE: not one (CoopSounds.cpp)
	void	SoundsStop();
	// CoopMeanwhile.cpp: base JA2's meanwhile scenes.
	void	MeanwhileUpdate();									// each frame (client: the camera on the scene after a load)
	void	MeanwhileSyncLoaded();								// client
	void	TrapBoxUpdate();									// each frame (client: show the next box)
	void	UnderBoxUpdate();									// each frame: the end of a run under a box
	void	BoxesBeforeLoad();									// a sync or game load: waiting boxes drop
	void	TrapBoxMsgBoxFrame();								// a message box frame (the test aid's answer)
	void	TrapBoxPlayerLeft( UINT8 ubPlayer );				// host
	BOOLEAN	TrapBoxIsLocalAnswer( void (*pCallback)( UINT8 ) );	// my checked box's callback
	void	TrapBoxLocalDropped();							// a waiting box of mine dropped before it opened
	void	BoxAidMsgBoxFrame();								// /okbox closes itself
	BOOLEAN	BoxChatCommand( const std::string &sText );			// test aids /okbox, /askattack
	void	TrapBoxClientBeforeLoad();							// client: waiting boxes drop
	BOOLEAN	TrapBoxChatCommand( const std::string &sText );		// test aids /trapbox, /trap, /mine
	void	ItemCmdsClientBeforeLoad();							// client: a sync load starts (from tactical)
	OBJECTTYPE	*ItemCmdsDragOriginal( SOLDIERTYPE *pSoldier, UINT32 uiSlot );	// client: the slot before my drag, or NULL
	BOOLEAN	ItemCmdsSlotChanged( SOLDIERTYPE *pSoldier, UINT8 ubSlot, UINT32 uiSeq, UINT32 uiAnswers );	// client: a SLOT for that slot (answering my command uiAnswers, 0: none); FALSE: not applied (a newer command of mine touches it)
	BOOLEAN	ItemCmdsPending( SOLDIERTYPE *pSoldier );			// client: a command of mine for that soldier's inventory is unanswered
	void	DesyncOwnCommandSent( UINT16 usID, UINT32 uiOrder );				// client: a command of mine that changes that soldier here at once
	void	DesyncOwnCommandAnswered( UINT16 usID, UINT32 uiSeq, UINT32 uiOrder );	// client: the host answered it in its message uiSeq
	BOOLEAN	ItemCmdsChatCommand( const std::string &sText );	// "/pickup", "/itemto", "/toss", "/cursor"
	void	ItemCmdsUpdate();									// the aids, from tactical's frame
	void	ItemCmdsStop();
	void	ItemCmdsWorldItemsChanged();						// client: a host change to the world items (the stash view is built again)
	// the shared sector list (CoopSectorInv.cpp). Slots are the shared list's (0xFFFFFFFF: the first empty one).
	void	SectorInvHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: CMD_SECTOR_VIEW
	BOOLEAN	SectorInvClientApply( CoopReader &msg );			// client: SECTOR_LIST
	void	SectorInvPlayerLeft( UINT8 ubPlayer );				// host
	void	SectorInvUpdate();									// each frame (ItemCmdsUpdate)
	void	SectorInvStop();
	void	SectorInvWorldAdded( INT32 iIndex );				// host: the world item hooks
	void	SectorInvWorldRemoved( INT32 iIndex );
	BOOLEAN	SectorInvHostHasSession( INT16 sX, INT16 sY, INT8 bZ );
	BOOLEAN	SectorInvHostTakeCheck( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT16 usItem, UINT8 ubCount, UINT32 uiBeforeHash,
		UINT8 ubCursorCount, UINT32 uiCursorHash, OBJECTTYPE &taken, std::string &sWhy );
	BOOLEAN	SectorInvHostSlotItem( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, INT32 &sGridNo, UINT8 &ubLevel );
	BOOLEAN	SectorInvHostDestMatches( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT16 usItem, UINT8 ubCount, UINT32 uiHash );
	void	SectorInvHostApplyTake( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT8 ubCount );
	UINT32	SectorInvHostApplyPlace( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, OBJECTTYPE &obj, INT32 sGridNo, UINT8 ubLevel );	// the slot used
	void	SectorInvHostPublish();								// host: the changed slots to the viewers now
	UINT32	SectorInvViewToShared( INT32 iIndex );				// my stash's entry -> the shared slot
	INT32	SectorInvRebuildViewFor( UINT32 uiSlot );			// my view built again now; the view entry of that shared slot (-1: none)
	BOOLEAN	SectorInvViewedSector( INT16 &sX, INT16 &sY, INT8 &bZ );
	BOOLEAN	SectorInvSharedEntry( UINT32 uiSlot, WORLDITEM &w );	// the shared list as I have it; FALSE: not here (yet)
	void	SectorInvViewDirty();
	void	SectorInvLog( const char *pSide );					// "/pool log"
	BOOLEAN	SectorInvCloseView();								// the stash's close: TRUE: it was a co-op view (nothing written back)
	void	UiHostWanted( BOOLEAN fNewGame );					// the co-op screen: host the next game (CoopUI.cpp)
	SOLDIERTYPE	*SectorInvSelectedMerc();						// the map screen's selected merc, or NULL
	UINT32	SectorInvSlotHash( WORLDITEM &w );					// a shared entry's hash (CMD_SECTOR_FLAGS checks it)
	// Host: a sort button as pMerc in that sector, on the entries uiFilter shows; TAB flags on a slot.
	BOOLEAN	SectorInvHostSort( INT16 sX, INT16 sY, INT8 bZ, UINT8 ubOp, UINT32 uiFilter, SOLDIERTYPE *pMerc, std::string &sWhy );
	BOOLEAN	SectorInvHostTabFlags( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT32 uiHash, BOOLEAN fCtrl, std::string &sWhy );
	// engine code on a working copy of one shared entry (uiSlot; fn gets its object) or of the
	// entries uiFilter shows (uiSlot SLOT_NONE 0xFFFFFFFF; fn gets NULL), as pMerc in that sector; then merged back.
	BOOLEAN	SectorInvHostRun( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT16 usItem, UINT8 ubCount, UINT32 uiHash, UINT32 uiFilter,
		SOLDIERTYPE *pMerc, const std::function<BOOLEAN( OBJECTTYPE * )> &fn, std::string &sWhy );
	BOOLEAN	SectorInvHostTakeAtCheck( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT8 ubObj, UINT16 usItem, UINT8 ubCount, UINT32 uiBeforeHash,
		UINT32 uiCursorHash, OBJECTTYPE &taken, std::string &sWhy );	// object ubObj of a shared slot (the sector stack list)
	void	SectorInvHostApplyTakeAt( INT16 sX, INT16 sY, INT8 bZ, UINT32 uiSlot, UINT8 ubObj );

	void	GroupsHostGameLoads();			// host: a saved game is loaded: what the clients have of mercs in other sectors comes with their sync
	void	GroupsVitalsAgain( UINT16 usID );	// host: a strategic merc entry with its life and breath went out: tactical's vitals go again
	void	ControlHostGameLoads();			// host: a saved game is loaded: the orders held for the old one are refused
	void	MapCmdsHostGameLoads();			// the same for the map screen's
	void	ShopHostGameLoads();			// host: a client's open shop was the old game's
	void	MilitiaMapHostGameLoads();		// host: the groups clients draw for were the old game's
	BOOLEAN	SyncHostOldGame( UINT8 ubPlayer );	// host: that player has not loaded the saved game the host loaded
	void	ItemCmdsHostGameLoads();		// host: a saved game is loaded: the held items were the old game's
	void	ItemCmdsHostPlaceHolders( const char *pWhy );		// host: every player's held item back into its merc, else the ground (a real save)
	BOOLEAN	ItemCmdsKeyRingOriginal( SOLDIERTYPE *pSoldier, UINT32 uiPos, UINT8 &ubKeyID, UINT8 &ubNumber );	// client: the ring position before my drag
	// The general turn-based UI lock (CoopControl.cpp): a client locks its UI as single player does for its
	// order, the host tells it when its own lock for that merc ends (UI_FREE) or that there is none (CMD_RESULT).
	void	ControlClientCommandSent( const std::vector<UINT8> &data );	// client: a message to the host went out (SendToHost)
	BOOLEAN	ControlClientApplyUIFree( CoopReader &msg );			// client: UI_FREE; FALSE: not one
	void	ControlClientUILockEnds( const char *pWhy );			// client: a sync load, the end of the turn or of combat

	// HandleItem for a client's item use (first aid, fence cut), wrapped as HostCmdAttack wraps it (CoopControl.cpp).
	INT32	ControlRunHandleItem( SOLDIERTYPE *pSoldier, INT32 sTarget, INT8 bTargetLevel, UINT16 usItem, INT32 sMapPos, INT8 bInterfaceLevel );
	std::string	ControlHandleItemFailure( SOLDIERTYPE *pSoldier, INT32 iResult );	// HandleItem's negative result in words
	// CoopWorldCmds.cpp: a client's doors and containers (with the door menu), switches, climbs, fence cuts and
	// first aid as commands.
	BOOLEAN	WorldCmdsHostRun( UINT8 ubPlayer, UINT16 usCmd, CoopReader &msg, UINT16 &usID, std::string &sWhy );	// FALSE: refused
	BOOLEAN	WorldCmdsIsCommand( UINT16 usCmd );
	void	WorldCmdsHostOtherCommand( UINT16 usCmd, UINT16 usID );	// host: a new order for that merc drops its door menu
	BOOLEAN	WorldCmdsClientApply( CoopReader &msg );			// client: DOOR_MENU; FALSE: not one
	void	WorldCmdsPlayerLeft( UINT8 ubPlayer );				// host: that player's door menus are dropped
	void	WorldCmdsClientBeforeLoad();						// client: a sync load starts (from tactical): my door menu closes
	// CoopHandUse.cpp: the item in hand on a place or a person
	const char	*HandUseName( SOLDIERTYPE *pSoldier, UINT16 usItem, INT32 sTile, INT8 bLevel );	// HandleItem's branch; NULL: an attack or nothing
	BOOLEAN	HandItemFights( UINT16 usItem );
	void	HandUseOrderShift( BOOLEAN fShift );
	BOOLEAN	HandUseLine( UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText );	// host: TRUE: sent to the acting merc's player
	void	HandUseStop();
	void	MarksFields( SOLDIERTYPE *pSoldier, std::vector<struct GROUP_FIELD> &f );
	void	MarksApply( SOLDIERTYPE *pSoldier, const std::vector<struct GROUP_FIELD> &f, UINT32 uiSeq );
	// CoopSkills.cpp: the skill menu
	BOOLEAN	SkillsHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy );
	void	SkillsFields( SOLDIERTYPE *pSoldier, std::vector<struct GROUP_FIELD> &f );
	void	SkillsApply( SOLDIERTYPE *pSoldier, const std::vector<struct GROUP_FIELD> &f, UINT32 uiSeq );
	BOOLEAN	SkillsIsDragged( SOLDIERTYPE *pSoldier );
	void	SkillsDragFollows( SOLDIERTYPE *pSoldier, INT32 sFrom );	// client: a merc put at the host's position (from that tile) pulls who it drags
	void	SkillsSyncLoaded();			// client: after a load
	BOOLEAN	SkillsChatCommand( const std::string &sText );
	// CoopMilitia.cpp: orders to militia
	BOOLEAN	MilitiaHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy );
	BOOLEAN	MilitiaChatCommand( const std::string &sText );		// "/militiaman", "/order"
	// CoopInvKeys.cpp: the inventory's keys and buttons, the backpack
	struct KeysFor		// host: while one lives, KeySkipsMerc is for that player's mercs
	{
		KeysFor( UINT8 ubPlayer );
		~KeysFor();
		BOOLEAN	fOld;
		UINT8	ubOld;
	};
	BOOLEAN	InvKeysHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy );
	BOOLEAN	InvKeysChatCommand( const std::string &sText );		// "/pack"
	void	PackFields( SOLDIERTYPE *pSoldier, std::vector<struct GROUP_FIELD> &f );
	void	PackApply( SOLDIERTYPE *pSoldier, const std::vector<struct GROUP_FIELD> &f, UINT32 uiSeq );
	BOOLEAN	PackTaken( SOLDIERTYPE *pSoldier, UINT8 ubSlot, std::string &sWhy );		// host; FALSE: refused
	BOOLEAN	PackPlaced( SOLDIERTYPE *pSoldier, UINT8 ubSlot, std::string &sWhy );
	BOOLEAN	PackStopsMove( SOLDIERTYPE *pSoldier, std::string &sWhy );
	void	GroundAdded( INT32 iItemIndex );
	std::string	ItemCmdsSectorRefusal( UINT8 ubPlayer, SOLDIERTYPE *pMerc, INT16 sX, INT16 sY, INT8 bZ );	// empty: that merc may use that sector's items
	BOOLEAN	SectorInvHostTemp( INT16 sX, INT16 sY, INT8 bZ, BOOLEAN fOpen );
	BOOLEAN	ItemsHostCorpse( UINT32 uiLocal, UINT32 &uiHost );		// CoopItems.cpp; client
	const char	*ControlModeRefusal( UINT8 ubTurnBased );				// CoopWorldCmds.cpp; NULL: the order's mode is the host's
	void	WorldBoxLineTo( UINT8 ubPlayer, UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText );
	BOOLEAN	WorldCmdsUIItemUse( SOLDIERTYPE *pSoldier, SOLDIERTYPE *pTarget, INT32 sTargetGridNo, INT8 bTargetLevel, INT32 usMapPos,
		UINT16 usItem );										// client, from UIAttack: TRUE: first aid or a fence cut, handled
	BOOLEAN	WorldCmdsChatCommand( const std::string &sText );	// "/interact", "/doormenu", "/climb", "/use", "/fence", "/vitals"
	void	WorldCmdsUpdate();									// the aids, from tactical's frame
	void	WorldCmdsStop();

	// CoopWorld.cpp: the host's results for the clients (tiles, stops, sight, clock, combat).
	void	WorldUpdate();
	void	WorldStop();
	BOOLEAN	WorldClientApply( CoopReader &msg );				// client: TILE, STOP, SIGHT, CLOCK; FALSE: not one
	BOOLEAN	WorldChatCommand( const std::string &sText );		// "/soldiers"; TRUE: was it
	SOLDIERTYPE	*WorldSoldier( UINT16 usID, UINT32 uiUnique );		// any soldier in the loaded sector, or NULL
	SOLDIERTYPE	*TeamMerc( UINT16 usID, UINT32 uiUnique );			// a merc of ours, in whatever sector, or NULL
	BOOLEAN	MercInLoadedSector( SOLDIERTYPE *pSoldier );		// bInSector, and really in the sector that is loaded
	void	WorldPutSoldier( SOLDIERTYPE *pSoldier, INT32 sGridNo );		// client: to that tile, keeps walking if it was
	BOOLEAN	WorldClientPaused();								// client: waiting for the host for a while (it stands still)
	void	WorldFlushSight();
	void	WorldSendSightOf( UINT8 ubPlayer, SOLDIERTYPE *pSoldier );		// host: that soldier's sight now, to that player (repair)									// host: send the sight changes now
	void	WorldFlushClock();									// host: send the clock now if it changed
	void	WorldSetClock( UINT32 uiClock );					// client: the host's game clock (what AdvanceClock sets)
	void	WorldResetPace( UINT16 usID );						// client: new path or stop for that soldier
	void	WorldLogWalk( const char *pWhat, SOLDIERTYPE *pSoldier );	// test aid (COOP_DEBUG_TILES): walking state

	// CoopPlayback.cpp: host and client tactical time, the client's playback point.
	UINT32	PlaybackLocalTac();									// host: Th; client: Tc (message headers)
	UINT32	PlaybackLocalSteps();								// host: Nh; client: Nc (message headers)
	BOOLEAN	PlaybackStepDue();									// client: a delay-0 walker may take a frame in this run
	std::string	PlaybackStepStatus();							// client: diagnostic since the last call ("" if none)
	void	PlaybackFrame();									// every frame, before the network is read
	void	PlaybackHostSample( const CoopReader &msg );		// client: every message from the host
	BOOLEAN	PlaybackOverhead();									// from ExecuteOverhead: FALSE (client): wait for the host
	BOOLEAN	PlaybackClientWaiting( UINT32 uiForMs );			// client: waiting for the host at least that long
	UINT32	PlaybackClientTac();								// client: Tc
	UINT32	PlaybackRate();										// client: % of normal speed (above 100 while catching up)
	void	PlaybackSetClientTac( UINT32 uiTac );				// client: after loading a sync taken at that time
	void	PlaybackJumpToPoint();								// client: back in tactical after being away
	void	PlaybackUpdate();
	void	PlaybackStop();
	std::string	PlaybackStatus();

	// CoopSoldiers.cpp: vitals, soldiers coming and going, the host's noise and spotting feedback.
	void	SoldiersUpdate();
	void	SoldiersStop();
	void	SoldiersHostAnnounce( SOLDIERTYPE *pSoldier );			// host: before a result for it, tell the clients of a new soldier
	BOOLEAN	SoldiersClientApply( CoopReader &msg );				// client: VITALS, SOLDIER_NEW/GONE, NOISE; FALSE: not one
	BOOLEAN	SoldiersChatCommand( const std::string &sText );		// "/pose", "/noise", "/remove"; TRUE: was one of them
	BOOLEAN	SoldiersClientsHave( SOLDIERTYPE *pSoldier );		// host: the clients know this soldier (save or SOLDIER_NEW)
	void	SoldiersFlush();									// host: send soldiers coming and going now

	// CoopAnim.cpp: mirrored animations and facing.
	BOOLEAN	AnimClientApply( CoopReader &msg );					// client: ANIM, DIR; FALSE: not one
	void	AnimUpdate();
	void	AnimSyncLoaded();									// client
	// Client: EVENT_StopMerc without its animation part (the host's ANIM brings that). fHalted: keeps its walking
	// animation, halted (fNoAPToFinishMove) as on the host.
	void	AnimClientStop( SOLDIERTYPE *pSoldier, INT32 sGridNo, INT8 bDirection, BOOLEAN fHalted );
	void	AnimClientHaltFrame( SOLDIERTYPE *pSoldier, UINT16 usAnim, UINT16 usCode, UINT16 usFrame, UINT32 uiSeq );
	// Client: head for the current path step (the display part of HandleGotoNewGridNo's end).
	void	AnimClientStartStep( SOLDIERTYPE *pSoldier, UINT16 usAnim );
	// Client, safety net: show the host's walking animation and start the step (no ANIM will come).
	BOOLEAN	AnimClientWalk( SOLDIERTYPE *pSoldier, UINT16 usAnim );
	void	AnimStop();
	// Client: the host's non-moving animation, facing, position and level, display-only (as a non-moving ANIM).
	// fHostPath: the host's soldier has path left.
	BOOLEAN	AnimClientPlace( SOLDIERTYPE *pSoldier, UINT16 usAnim, UINT16 usCode, UINT8 ubDirection, INT32 sGridNo, INT8 bLevel,
		FLOAT dX, FLOAT dY, BOOLEAN fHostPath, UINT32 uiSeq );

	// CoopDesync.cpp: desync check and partial resync, random-call log.
	void	DesyncUpdate();
	void	DesyncCheckNow( const char *pWhy );					// host: a check now (after an action, a turn change)
	void	DesyncStop();
	BOOLEAN	DesyncClientApply( CoopReader &msg );				// client: DESYNC_CHECK; FALSE: not one
	void	DesyncHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: DESYNC_REPORT
	BOOLEAN	DesyncChatCommand( const std::string &sText );		// "/check", "/corrupt"; TRUE: was one of them
	void	DesyncCountRepair( BOOLEAN fSame );					// client: a group repaired; fSame: matches the host now

	// CoopState.cpp: summary of the game state (clock, sector, money, mercs) and its hash.


	// CoopGroups.cpp: state groups, sent when their hash changes (live groups) and compared by the desync check.
	// A group's named fields (also used by the strategic groups, CoopStratGroups.cpp).
	enum
	{
		GROUP_FIELD_NOHASH = 1,		// sent with the group, not compared
		GROUP_FIELD_NOCHECK = 2,	// strategic groups: sent when it changes, not compared by the check (local UI changes it too)
	};
	struct GROUP_FIELD
	{
		const char	*pName;
		INT32		iValue;
		UINT8		ubSize;		// bytes on the wire: 1, 2 or 4 (signed)
		UINT8		ubFlags;
	};
	typedef std::vector<GROUP_FIELD> GROUP_FIELDS;
	void		GroupFieldAdd( GROUP_FIELDS &f, const char *pName, INT32 iValue, UINT8 ubSize, UINT8 ubFlags = 0 );
	UINT64		GroupFieldsHash( const GROUP_FIELDS &f );					// FNV-1a 64 of the hashed fields
	void		GroupFieldsWrite( const GROUP_FIELDS &f, std::vector<UINT8> &bytes );
	BOOLEAN		GroupFieldsRead( GROUP_FIELDS &f, const UINT8 *pData, UINT32 uiLength );	// into the template; FALSE: sizes differ
	std::string	GroupFieldsText( const GROUP_FIELDS &f );

	enum GroupID
	{
		GROUP_VITALS = 1,
		GROUP_STATS,
		GROUP_SIGHT,
		GROUP_PLACE,
		GROUP_INVENTORY,
		GROUP_IDENTITY,
		GROUP_SIDE,
		GROUP_CARE,			// camouflage, smell, food and drink, drugs (what an item used on a merc changes)
		GROUP_KEYRING,		// the key ring (key and count per position)
		GROUP_CLOTHES,		// clothes and disguise (vest and pants palettes, their flags)
		GROUP_MORALE,		// morale, compared by the check as information only (logged, no repair)
		GROUP_WORK,			// the multi-turn action (kind, tile, APs still owed; the face's work icon)
		GROUP_MODES,		// stealth, scope, weapon mode, barrels, grenade delay (CoopModes.cpp)
		GROUP_MARKS,		// handcuffed, X-rayed, diseases and splints (CoopHandUse.cpp)
		GROUP_SKILLS,		// turncoat, radio, focus, spotter, dragging (CoopSkills.cpp)
		GROUP_PACK,			// the backpack's zipper and "dropped" (CoopInvKeys.cpp)
	};
	enum GroupRepair
	{
		REPAIR_STATE = 1,		// STATE marked as repair
		REPAIR_SIGHT,			// that soldier's SIGHT row
		REPAIR_INVENTORY,		// the differing slots (SLOT)
		REPAIR_FULL,			// the full resync
	};
	// fMoving: the host's soldier walks (place not compared). Pairs of group and hash.
	void	GroupsCheckHashes( SOLDIERTYPE *pSoldier, BOOLEAN fMoving, std::vector< std::pair<UINT8, UINT32> > &hashes );
	UINT32	GroupsHashOf( SOLDIERTYPE *pSoldier, UINT8 ubGroup );
	UINT32	GroupsObjectHash( OBJECTTYPE &obj );				// a slot's hash of any object (0: empty)
	void	GroupsSendSlotTo( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, UINT8 ubSlot, const char *pWhy, UINT32 uiAnswers = 0 );	// host: that slot, to that player (answering that player's command uiAnswers)
	void	GroupsSendAllSlots( SOLDIERTYPE *pSoldier, const char *pWhy );	// host: every slot of that soldier, to every client
	void	GroupsCheckValues( SOLDIERTYPE *pSoldier, UINT8 ubGroup, std::vector<INT32> &values, std::vector<std::string> *pNames );
	const char	*GroupsName( UINT8 ubGroup );
	BOOLEAN		GroupsIsInfo( UINT8 ubGroup );		// compared as information only (its "hash" is its value)
	UINT8	GroupsRepairKind( UINT8 ubGroup );
	void	GroupsSendRepair( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, UINT8 ubGroup );	// host: STATE repair to that player
	// Host: the slots that differ from the client's inventory values (its report), as SLOT to that player.
	void	GroupsSendInventoryRepair( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, const std::vector<INT32> &clientValues );
	void	GroupsUpdate();
	void	GroupsStop();
	void	GroupsFlush( const char *pBefore );				// host: send changed groups now, before that event
	void	GroupsTakeAsSent( SOLDIERTYPE *pSoldier );			// host: the clients got the whole soldier (SOLDIER_NEW)
	BOOLEAN	GroupsClientApply( CoopReader &msg );				// client: STATE; FALSE: not one

	// CoopItems.cpp: world item and corpse index maps.
	void	ItemsHostIndex( std::vector<UINT8> &bytes );		// host: right after the sync's save
	BOOLEAN	ItemsClientBuildMap( const std::vector<UINT8> &bytes );	// client: after loading the sync; FALSE: no pairing
	void	ItemsCheckHashes( UINT32 &uiItems, UINT32 &uiCorpses );	// both: in the host's index order
	UINT32	ItemsCountText( std::string &sText );				// "n world items, m corpses"
	void	ItemsStop();
	BOOLEAN	ItemsClientApply( CoopReader &msg );				// client: ITEM_ADD, ITEM_REMOVE, CORPSE, CORPSE_GONE; FALSE: not one
	BOOLEAN	ItemsHostIndexOf( UINT32 uiClient, UINT32 &uiHost );	// client: FALSE: not paired
	BOOLEAN	ItemsClientIndexOf( UINT32 uiHost, UINT32 &uiClient );
	void	ItemsUpdate();										// host: sends the corpses made last frame
	void	ItemsFlush();										// host: before another event, the corpses made so far
	// item visibility (ITEM_VIS)
	void	ItemsVisFlush();									// host: before a desync check
	void	ItemsVisResend( const char *pWhy );					// host: every item's values again (a check differed)
	UINT32	ItemsVisHash();										// both: the desync check's value
	void	ItemsSendRepair( UINT8 ubPlayer, BOOLEAN fItems, BOOLEAN fCorpses );	// host: that client's tables, ITEMS_REPAIR
	BOOLEAN	ItemsCorrupt( const std::string &sKind, INT32 sGridNo );	// client test aid: items, vis, corpse

	// CoopMapState.cpp: doors (DOOR) and map change records (MAP_CHANGE) of the host's sector
	void		MapStateUpdate();								// host: scan the doors
	void		MapStateFlush();								// host: before a desync check
	void		MapStateSyncTaken();							// host: right after a sync's save (from ItemsHostIndex)
	void		MapStateResendDoors( const char *pWhy );		// host: every door again as a full list
	UINT32		MapStateDoorHash();								// both: the desync check's value
	std::string	MapStateDoorText();								// both: counts, for the log
	void		MapStateMapValues( UINT32 &uiCount, UINT32 &uiHash );	// both: records sent / applied and their hash
	void		MapChangesSyncValues( UINT32 &uiCount, UINT64 &uiHash );	// host: for the sync's world index
	void		MapChangesSyncLoaded( UINT32 uiCount, UINT64 uiHash );		// client: from the sync's world index
	void		MapStateMissing( UINT32 uiHostCount, std::vector<UINT32> &missing );	// client: the host's records not here
	BOOLEAN		MapStateSendFix( UINT8 ubPlayer, const std::vector<UINT32> &missing );	// host: MAP_FIX; FALSE: the full resync
	BOOLEAN		MapStateCorrupt( const std::string &sKind, INT32 sGridNo );	// client test aid: door, map
	void		MapStateStop();
	BOOLEAN		MapStateClientApply( CoopReader &msg );			// client: DOOR, MAP_CHANGE; FALSE: not one
	// CoopEffects.cpp: throws (THROW, THROW_END), explosions (EXPLOSION) and the state groups SMOKE, LIGHTS and
	// STRUCT_STATE (group 0, 1, 2)
	void		EffectsUpdate();									// host: scan the groups
	void		EffectsFlush();									// host: before a desync check
	void		EffectsSyncTaken();								// host: right after a sync's save (from ItemsHostIndex)
	void		EffectsResend( UINT8 ubGroup, const char *pWhy );	// host: that group again as a full list
	UINT32		EffectsHash( UINT8 ubGroup );					// both: the desync check's value
	std::string	EffectsText();									// both: counts and hashes (log, "/fx")
	BOOLEAN		EffectsCorrupt( const std::string &sKind, INT32 sGridNo );	// client test aid: smoke, light, struct
	void		EffectsStop();
	BOOLEAN		EffectsClientApply( CoopReader &msg );			// client: the six messages; FALSE: not one
	// CoopAttack.cpp: attack results.
	BOOLEAN	AttackClientApply( CoopReader &msg );				// client: DEATH, HIT, MAP_MARK, BULLET, BULLET_END, SHOT_SOUND, WINDOW_HIT; FALSE: not one
	BOOLEAN	AttackChatCommand( const std::string &sText );		// "/kill", "/shoot"; TRUE: was one of them
	void	AttackUpdate();										// host: a "/shoot" waiting for tactical's frame

	// CoopCombat.cpp
	void	CombatUpdate();
	void	CombatStop();
	void	CombatFlush();										// host: send the combat state now if it changed
	BOOLEAN	CombatClientApply( CoopReader &msg );				// client: COMBAT; FALSE: not one
	void	CombatSyncLoaded();									// client
	void	CombatSyncTaken();									// host: after taking a sync
	BOOLEAN	CombatTacticalKey( UINT16 usEvent, UINT32 usParam, UINT16 usKeyState );	// client: Ctrl+T, Ctrl+X refused
	void	CombatHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: CMD_END_TURN
	void	CombatClientMusic( const char *pWhy );			// client: the music from the combat state
	void	CombatClientVotes( CoopReader &msg );				// client: END_TURN_VOTES (the end-turn button's look)
	void	PingReceived( UINT8 ubFromPlayer, CoopReader &msg );	// host: a client's PING (CoopPing.cpp)
	void	PingReceivedFromHost( CoopReader &msg );			// client: a player's PING
	BOOLEAN	PingChatCommand( const std::string &sText );		// "/ping", "/pingmap" (test aids)

	// CoopPlacement.cpp: per-player merc placement.
	void	PlacementHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: a client's CMD_PLACE
	void	PlacementClientReceived( CoopReader &msg );				// client: PLACEMENT, on arrival
	void	PlacementPlayerSynced( UINT8 ubPlayer );					// host: after its SYNC_LOADED: every piece again
	void	PlacementPlayerLeft( UINT8 ubPlayer );					// host
	BOOLEAN	PlacementChatCommand( const std::string &sText );		// "/place", "/placedone", "/placeclear", "/placelog"
	void	WorldCmdsClientMinigame( CoopReader &msg );		// client: MINIGAME (CoopWorldCmds.cpp)
	void	WorldCmdsClientFortPlan( CoopReader &msg );		// client: FORT_PLAN (CoopWorldCmds.cpp)
	void	FortPlanPlayerSynced( UINT8 ubPlayer );				// host: that player loaded a sync: the plan again
	void	CombatOrderGiven( UINT8 ubPlayer );					// host: that player's order was done; their end-turn vote is withdrawn
	BOOLEAN	CombatChatCommand( const std::string &sText );		// "/endturn"; TRUE: was it

	// CoopQuotes.cpp: merc quotes and battle sounds from the host
	void	QuotesUpdate();										// host: send the quotes queued this frame
	void	QuotesStop();
	BOOLEAN	QuotesClientApply( CoopReader &msg );				// client: QUOTE, BATTLE_SOUND; FALSE: not one
	BOOLEAN	QuotesAllowOne( BOOLEAN fStart );					// client: TRUE before a host line's push; FALSE after it: was it pushed

	// CoopShop.cpp: trading for clients
	void	ShopUpdate();
	void	ShopStop();
	BOOLEAN	ShopIsCommand( UINT16 usCmd );						// host: CMD_SHOP
	BOOLEAN	ShopHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy );
	BOOLEAN	ShopClientApply( CoopReader &msg );					// client: SHOP; FALSE: not one
	void	ShopPlayerLeft( UINT8 ubPlayer );
	void	ShopHostPlayerSynced( UINT8 ubPlayer );
	void	ShopHostBeforeSave();		// host, before a save: what lies only on a client's shop table back to its merc
	void	ShopClientSyncLoaded();
	void	ShopClientHostGameLoads();
	BOOLEAN	ShopLends( SOLDIERTYPE *pSoldier );					// host: that merc's slots are its trading player's now
	std::string	ShopLentText();
	std::string	ShopBusyText();									// host: who trades; empty: nobody
	BOOLEAN	ShopHoldsDealer( SOLDIERTYPE *pSoldier );			// host: the dealer of an open shop stands still
	BOOLEAN	ShopKeepsSlot( SOLDIERTYPE *pSoldier, UINT8 ubSlot, OBJECTTYPE &obj );	// client: a SLOT not to apply
	BOOLEAN	ShopSlotRefused( SOLDIERTYPE *pSoldier, UINT8 ubSlot, INT32 iReason );
	BOOLEAN	ShopKeepsInTactical();
	BOOLEAN	LateMoveChatCommand( const std::string &sText );	// test aid "/latemove" (CoopControl.cpp)
	BOOLEAN	ShopChatCommand( const std::string &sText );		// test aids "/shop..."
	UINT16	TalkMerc();											// host: the talking merc (CoopTalk.cpp)
	BOOLEAN	TalkAwayDrops( const std::vector<UINT8> &data );	// client away: a line, not state
	void	StrategicOwnAway( const char *pWhy );				// client: left tactical on its own (CoopStrategic.cpp)
	void	GroupsSendAllSlotsTo( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, const char *pWhy );

	// CoopTalk.cpp: NPC talk
	void	TalkUpdate();										// each frame (host: ends, scripted lock, over; client: a pending close)
	void	TalkStop();
	BOOLEAN	TalkIsCommand( UINT16 usCmd );						// host: CMD_TALK
	BOOLEAN	TalkHostRun( UINT8 ubPlayer, CoopReader &msg, UINT16 &usID, std::string &sWhy );
	BOOLEAN	TalkClientApply( CoopReader &msg );					// client: TALK; FALSE: not one
	void	TalkPlayerLeft( UINT8 ubPlayer );					// host: its talk ends
	void	TalkHostPlayerSynced( UINT8 ubPlayer );				// host: that player loaded a sync: OPEN again
	BOOLEAN	TalkClientLinesLeft();								// client: dialogue still to be heard: a load waits for it
	void	TalkClientSyncLoaded();								// client: a sync was loaded: my panel closes
	BOOLEAN	TalkChatCommand( const std::string &sText );
	BOOLEAN	TalkHostGiveAllowed( std::string &sWhy );			// host: no conversation runs (a client's give to an NPC)
	void	TalkHostGiveStarts( SOLDIERTYPE *pMerc, SOLDIERTYPE *pNPC );	// host: that give started: the client's talk		// test aids "/npc", "/talk", "/approach", "/talkdone"

	// CoopEnv.cpp: light, temperature, weather and lamps of the host's sector
	void		EnvUpdate();									// host: send ENV when it changed
	void		EnvFlush();										// host: before a desync check
	void		EnvResend( const char *pWhy );					// host: send ENV again at the next update
	UINT32		EnvHash();										// both: the desync check's value
	std::string	EnvText();										// both: the values, for the log
	BOOLEAN		EnvClientApply( CoopReader &msg );				// client: ENV; FALSE: not one

	// CoopStrategic.cpp: clients follow the host's screen mode; strategic test aids
	void		StrategicUpdate();
	void		StrategicStop();
	void		StrategicSyncTaken();							// host: send the mode again
	void		StrategicSyncLoaded();							// client: the load set the screen; follow the next SCREEN
	BOOLEAN		StrategicClientApply( CoopReader &msg );		// client: SCREEN; FALSE: not one
	BOOLEAN		StrategicChatCommand( const std::string &sText );	// "/quest", "/money", "/contract", "/militia", "/fact", "/sectorinfo"; TRUE: was one
	std::string	StrategicOpenProblem();							// "" or why co-op cannot open (or sync) in this game state
	BOOLEAN		StrategicAppliesOnArrival();					// client: off tactical, not following the host back: no playback
	BOOLEAN		StrategicHostInStrategic();						// host: its screen mode is strategic (map screen, laptop)
	void		ExitHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: CMD_SECTOR_EXIT, CMD_EXIT_VOTE (CoopExit.cpp)
	void		ExitClientReceived( CoopReader &msg );				// client: EXIT_VOTE
	void		ExitUpdate();
	void		ExitStop();
	void		BandageBackground();								// host: from HostBackgroundTick (CoopBandage.cpp)
	void		BandageHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: CMD_BANDAGE_END
	void		BandageClientReceived( CoopReader &msg );			// client: BANDAGE
	BOOLEAN		BandageKeepsHostAway();							// host: from MapExitRefused
	void		BandagePlayerLeft( UINT8 ubPlayer );				// host
	void		BandageStepSent( const char *pStep );				// host: from AutoBandageStep
	BOOLEAN		ExitChatCommand( const std::string &sText );		// "/sectorexit" (test aid)										// host: voters who left
	BOOLEAN		LaptopClockRuns();								// host: on the laptop, the clock and the sector running
	void		LaptopMustLeave( const char *pWhy );				// host: a world box or panel takes it to the map screen
	BOOLEAN		WorldBoxScopeNow();								// a box opened now is the world's (game events, a world box's callback)
	void		WorldBoxForceScope( BOOLEAN fOn );				// a world box that waited opens now (CoopBox.cpp)
	BOOLEAN		StrategicHostBackground();						// host: on strategic, the loaded sector runs for others
	// The away host: while it lives, the loaded sector's sounds are not played on the host
	// (the clients get them as before; music and the host's own clicks outside the scope play).
	BOOLEAN		HostAwayMenuRefused( SOLDIERTYPE *pSoldier, const char *pMenu );	// item 3: the away host's own merc's menu (CoopItemCmds.cpp)
	struct HostMuteScope
	{
		BOOLEAN fWas;
		HostMuteScope();
		~HostMuteScope();
	};
	// clients on the map screen and laptop while the host plays tactical.
	#define COOP_MODE_TACTICAL	1
	#define COOP_MODE_STRATEGIC	2
	UINT8		StrategicLocalMode();							// this game's mode: COOP_MODE_*, 0 not known
	BOOLEAN		StrategicHostInTactical();						// the host's mode is tactical (client: from its last SCREEN)
	BOOLEAN		StrategicClientAway();							// client: off tactical while the host plays tactical
	void		StrategicAlert( const char *pFormat, ... );		// a line, a sound and the laptop's alert strip
	void		StrategicPulledIn( const char *pWhy );				// client: a battle or the start took it to strategic (it follows the host back)
	std::string	StrategicSectorText( INT16 sX, INT16 sY, INT8 bZ );	// "H10", "H10 level 1"

	// CoopStratGroups.cpp: strategic state groups (STRAT), their check (STRAT_CHECK) and repair
	void		StratGroupsUpdate();							// host: scan every 250 ms and check every 2 s while in strategic
	void		StratGroupsStop();
	void		StratGroupsFlush( const char *pBefore );		// host: send the changed entries now, before that message
	void		StratGroupsFlushMoney( const char *pBefore );	// host: the same for the balance only (tactical's DESYNC_CHECK)
	void		StratGroupsFlushTeam( const char *pBefore );	// host: the same for the team's kinds (groups, squads, mercs, vehicles, paths)
	void		StratGroupsSyncTaken( BOOLEAN fEveryClient );		// host: right after a sync's save (fEveryClient: every client gets it)
	BOOLEAN		StratGroupsMercKnown( SOLDIERTYPE *pSoldier );		// host: the clients have that merc (its merc entry was sent)
	BOOLEAN		StratGroupsClientApply( CoopReader &msg );		// client: STRAT, STRAT_CHECK; FALSE: not one
	void		StratGroupsHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: STRAT_REPORT

	// CoopTime.cpp: time votes, busy players, pause by anyone
	void		TimeUpdate();
	void		TimeStop();
	void		TimeHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: CMD_TIME, CMD_PAUSE, PLAYER_STATE
	// The "vote" kind of the strategic groups (CoopStratGroups.cpp): host: its table; client: the host's, mirrored.
	#define TIME_VOTE_VALUES	5			// wish, next hour, screen, busy, mode (COOP_MODE_*)
	void		TimeVoteKeys( std::vector<UINT8> &players );
	BOOLEAN		TimeVoteGet( UINT8 ubPlayer, INT32 *piValues );
	void		TimeVoteSet( UINT8 ubPlayer, const INT32 *piValues );	// client
	void		TimeVoteRemove( UINT8 ubPlayer );						// client
	UINT8		TimePausedBy();									// the player who paused (TIME_NOBODY: nobody)
	void		TimeSetPausedBy( UINT8 ubPlayer );					// client
	BOOLEAN		TimePlayerInTactical( UINT8 ubPlayer );				// that player's mode is tactical
	BOOLEAN		TimeOthersInTactical();							// host: a player other than this one is in tactical
	BOOLEAN		TalkKeepsInTactical();							// client: its own talk is open (CoopTalk.cpp)
	UINT8		TimeFirstOtherInTactical();						// host: the first other player in tactical (0: none)
	std::string	TimePlayerAwayText( UINT8 ubPlayer );				// " (on the laptop)", " (on the map screen)" or ""
	#define TIME_NOBODY			0xFF
	// CoopSync.cpp: client, TRUE while the engine's fade-in after a sync load runs (DoneFadeInForSaveLoadScreen).
	BOOLEAN		SyncInLoadFadeIn();

	// CoopMapCmds.cpp: map screen commands (routes, assignments, squads, contracts, dismissal,
	// militia training) from a client, run by the host on its map screen frame.
	void		MapCmdsUpdate();
	void		MapCmdsStop();
	void		MapCmdsHostReceived( UINT8 ubPlayer, const std::vector<UINT8> &data );	// host: CMD_ROUTE ... CMD_MILITIA_TRAIN
	BOOLEAN		MapCmdsChatCommand( const std::string &sText );	// "/cmd ..." (both); TRUE: was one
	BOOLEAN		MapCmdsClientPlotting();					// client: a route is being plotted (its live paths are local now)
	void		MapCmdsSubmit( CoopWriter &msg, UINT16 usType, const std::string &sWhat );	// client: send (held during a sync); host: queue as its own

	BOOLEAN		MapCmdsRouteStep( UINT16 usFrom, UINT16 usTo, UINT8 ubGroup );	// host: that group can go from one sector to the next

	BOOLEAN		TravelHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText );	// CMD_TRAVEL
	void		SkyriderClientLine( CoopReader &msg );		// client: SKYRIDER_LINE
	void		SkyriderHostLine( UINT16 usQuote );			// host: a line of his was queued here
	struct ::path	**HeliPathHeld();						// client: the helicopter's path on the host while this player draws its route, else NULL
	void		HeliMapSyncLoaded();						// client

	// CoopMilitiaMap.cpp: the militia town box and militia routes.
	BOOLEAN		MilitiaMapHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText );	// CMD_MILITIA_MAP
	void		MilitiaMapPlayerLeft( UINT8 ubPlayer );		// host: its group goes back or on its way
	void		MilitiaMapHostPlayerSynced( UINT8 ubPlayer );	// host: the same after its load
	void		MilitiaMapClientPlot( CoopReader &msg );	// client: MILITIA_PLOT (on arrival)
	void		MilitiaMapClientResult( UINT16 usCmd, BOOLEAN fDone, UINT32 uiOrder );
	void		MilitiaMapClientSyncLoaded();
	void		MilitiaMapUpdate();
	void		MilitiaMapStop();
	BOOLEAN		MilitiaMapChatCommand( const std::string &sText );	// "/milcmd" (aid)
	void		MilitiaBoxGarrisonRead( UINT32 uiSector, UINT16 *pusMen );				// the open box's sector: the host's garrison
	void		MilitiaBoxGarrisonWritten( UINT32 uiSector, const UINT16 *pusPlanned );	// client: the host's sector was written
	struct ::path	**MilitiaPathOfSlot( INT32 iSlot );			// gMilitiaPath's, or the host's kept while this client draws

	// CoopLaptop.cpp: hiring, email opened, the new merc on clients, aids.
	BOOLEAN		LaptopCmdIs( UINT16 usType );				// CMD_HIRE, CMD_EMAIL_OPENED; the CoopSites.cpp orders
	void		LaptopClientResult( UINT16 usCmd, UINT16 usID, BOOLEAN fDone );	// client: the host's answer to a laptop order
	// CoopLaptop.cpp: a profile's gear (the kit writes it; not mirrored): keep it once, put it back, forget it.
	void		LaptopGearKeep( UINT8 ubProfile );			// client
	void		LaptopGearKeepHost( UINT8 ubProfile );		// host, before it applies a client's kit
	void		LaptopGearPutBack( UINT8 ubProfile, const char *pWhy );
	void		LaptopGearForget( UINT8 ubProfile );
	// CoopSites.cpp: M.E.R.C., Bobby Ray, insurance, florist, the A.I.M. call's effects.
	BOOLEAN		SitesCmdIs( UINT16 usType );
	BOOLEAN		SitesHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText );
	BOOLEAN		SitesHostMercHire( UINT8 ubPlayer, UINT8 ubProfile, BOOLEAN fBuy, UINT8 ubKit, INT32 iShown, std::string &sText );	// CMD_HIRE, site M.E.R.C.
	void		SitesClientResult( UINT16 usCmd, UINT16 usID, BOOLEAN fDone );
	BOOLEAN		SitesChatCommand( const std::string &sText );
	void		SitesStop();
	// CoopWebSites.cpp: WHO, PMC, factories, militia roster.
	BOOLEAN		WebSitesHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText );
	void		WebSitesClientResult( BOOLEAN fDone );
	void		WebSitesPageRedraw( UINT32 uiFirstMode, UINT32 uiLastMode );	// this side shows one of these laptop pages: draw it again
	void		WebSitesMilitiaRedraw();
	BOOLEAN		WebSitesChatCommand( const std::string &sText );
	void		WebSiteSend( UINT8 ubOp, UINT32 uiA, UINT32 uiB, UINT32 uiC, UINT32 uiD, const std::string &sWhat );	// CMD_WEBSITE
	// CoopArc.cpp: the intel market and A.R.C. (CMD_WEBSITE's ops from WEB_ARC_FIRST on).
	#define		WEB_ARC_FIRST		16
	BOOLEAN		ArcHostRun( UINT8 ubPlayer, UINT8 ubOp, const UINT32 *puiArgs, std::string &sText );
	BOOLEAN		ArcChatCommand( const std::string &sText );
	void		ArcStateRead( std::vector<UINT8> &bytes );			// the strategic kinds arc and intel (CoopStratGroups.cpp)
	void		ArcStateWrite( const UINT8 *pBytes, UINT32 uiLength );
	void		IntelStateRead( std::vector<UINT8> &bytes );
	void		IntelStateWrite( const UINT8 *pBytes, UINT32 uiLength );
	BOOLEAN		SitesOnAimSite( UINT8 ubProfile );			// CoopLaptop.cpp: on the A.I.M. site's list
	std::string	SitesAimCallRefusal( UINT8 ubProfile, BOOLEAN fMessage );	// CoopLaptop.cpp: "" when the call or message can happen
	BOOLEAN		LaptopHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText );	// host: on its map screen or laptop frame
	void		LaptopSendNewMerc( SOLDIERTYPE *pSoldier );	// host: MERC_NEW before the merc's first STRAT entries
	BOOLEAN		LaptopClientApply( CoopReader &msg );		// client: MERC_NEW; FALSE: not one
	BOOLEAN		LaptopChatCommand( const std::string &sText );	// "/hirable", "/hire", "/email" (aids); TRUE: was one
	void		LaptopStop();
	// CoopImp.cpp: IMP creation from the pages' finished values (CMD_IMP).
	BOOLEAN		ImpHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText );	// host: CMD_IMP on its map screen or laptop frame
	void		ImpClientResult( BOOLEAN fDone );			// client: the host's answer to its CMD_IMP
	void		ImpClientNewMerc( SOLDIERTYPE *pSoldier );	// client: after MERC_NEW (its own IMP: the IMP files written here)
	BOOLEAN		ImpChatCommand( const std::string &sText );	// "/imp ..." (aids); TRUE: was one
	void		ImpStop();
	void		MapCmdsClientPathApplied( UINT16 usSoldier );	// client: the host's path of that soldier was just applied
	BOOLEAN		MapCmdsHostRunning();						// host: running a client's map or laptop command now
	UINT8		MapCmdsHostRunningFor();					// host: whose command that is
	// CoopWorldBox.cpp: world-event boxes (read-only on clients), map messages, aids.
	void		WorldBoxUpdate();
	void		WorldBoxStop();
	void		WorldBoxClientReceived( CoopReader &msg );		// client: WORLD_BOX, WORLD_BOX_CLOSE (on arrival)
	std::string	WorldBoxCannotShow();								// client: why no box or panel can open here now; empty: it can
	// CoopAutoResolve.cpp
	void		AutoResolveUpdate();
	void		AutoResolveStop();
	void		AutoResolveClientReceived( CoopReader &msg );	// client: AUTORESOLVE (on arrival)
	BOOLEAN		WorldBoxClientApply( CoopReader &msg );			// client: MAP_MESSAGE; FALSE: not one
	void		WorldBoxScreenMsg( UINT16 usColor, UINT8 ubPriority, const CHAR16 *pText );	// host: a line, maybe the world's
	void		WorldBoxContractChoice( SOLDIERTYPE *pSoldier, const char *pChoice );	// host: the renewal menu's answer
	void		WorldBoxPlayerSynced( UINT8 ubPlayer );			// host: the open boxes again after that player's sync
	BOOLEAN		WorldBoxChatCommand( const std::string &sText );	// "/pbi", "/renewal" (aids); TRUE: was one
	// CoopWorldAids.cpp: test aids "/item", "/ground", "/items", "/door", "/throw", "/explode"; TRUE: was one
	BOOLEAN		WorldAidsChatCommand( const std::string &sText );
	// a box of a client's command goes to that player, the renewal menu to the merc's owner.
	void		WorldBoxHostReceived( UINT8 ubPlayer, CoopReader &msg );	// host: WORLD_BOX_ANSWER
	BOOLEAN		WorldBoxHostRenewal( UINT8 ubPlayer, SOLDIERTYPE *pSoldier, CoopReader &msg, std::string &sText );	// CMD_RENEWAL
	void		WorldBoxPlayerLeft( UINT8 ubPlayer );			// host: its open boxes fall to the host
	// CoopControl.cpp: one CMD_RESULT to that player (done or refused, with the text).
	void		ControlSendResult( UINT8 ubPlayer, UINT16 usCmd, UINT32 uiSeq, UINT16 usID, BOOLEAN fDone, const std::string &sText );

	// CoopInterrupt.cpp
	void		InterruptUpdate();								// host: options check, lock and display of players' interrupts
	void		InterruptStop();
	void		InterruptListApplied();							// client: after COMBAT set the out-of-turn list
	BOOLEAN		InterruptLocksMe();								// a players' interrupt without a merc of mine
	std::string	InterruptOptionsProblem();						// "" or why co-op cannot run with these options
	BOOLEAN		InterruptChatCommand( const std::string &sText );	// "/intcount"; TRUE: was it

	std::string	StateSummary( UINT64 &uiHash );

	std::string		WideToUtf8( const wchar_t *pText );
	std::wstring	Utf8ToWide( const std::string &sText );
}

#endif
