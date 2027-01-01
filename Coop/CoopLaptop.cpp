#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "types.h"
#include "worlddef.h"
#include "Map Information.h"
#include "strategic.h"
#include "strategicmap.h"
#include "Soldier Add.h"
#include "Isometric Utils.h"
#include "Overhead.h"
#include "aim.h"
#include "email.h"
#include "Game Clock.h"
#include "LaptopSave.h"
#include "Merc Hiring.h"
#include "Overhead.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Text.h"

// The laptop.
//
// A client's laptop is local over the host's mirrored laptop state (strategic kinds laptop, profile, personnel,
// email, log in CoopStratGroups.cpp). One shared state: what the savegame keeps (email read flags,
// bookmarks) is the host's; only unsaved UI state (page, scroll, the open email) is local. Game-changing actions:
//   - Hire from A.I.M. (CMD_HIRE): the client's page runs as in single player up to "authorize"; there (AimMemberHireMerc,
//     after its own balance check) the hook sends the profile, contract length, "buy equipment", the gear kit this side
//     chose (WeaponKitSelectionUpdate) and the price the page shows (giContractAmount). The host repeats the page's
//     checks with explicit values (WillMercAcceptCall's status rules, CanMercBeHired's decision as AimMercJoinDecision,
//     the price as AimContractAmount, the balance, the team size in HireMerc), then hires with AimHireMercWith (the
//     page's hiring lines). The hiring player controls the merc. First command wins: a second hire of the merc is
//     refused (on the team already). M.E.R.C. hiring uses the same message with site M.E.R.C. (CoopSites.cpp).
//   - The gear kit: a kit choice writes this side's profile gear (WeaponKitApplyToProfile: inv,
//     status, numbers, undroppable, gun and armour attractiveness, usOptionalGearCost), which no strategic kind mirrors
//     (the profile kind leaves the gear out); only a sync load brings the host's gear back. So a client keeps its
//     profile's gear before its first kit write (LaptopGearKeep) and puts it back when the host refuses the hire
//     (LaptopGearPutBack); the host keeps its own before applying a client's kit and puts it back on a refusal.
//   - An email opened (CMD_EMAIL_OPENED): the host marks it read (for everyone) and runs its events
//     (HandleAnySpecialEmailMessageEvents, as DisplayEmailMessage does); the client's own call is gated.
//   - The new merc reaches the clients as MERC_NEW (the whole soldier, the savegame's format), sent by the host's
//     strategic scan before the merc's first STRAT entries.
//   - CoopSites.cpp: M.E.R.C. account and hiring, Bobby Ray, insurance, flowers, the A.I.M. call's effects.
//     Still refused on a client with a line: deleting an email.
//   - CoopImp.cpp: IMP creation (CMD_IMP). MERC_NEW carries the merc's profile too (an IMP's profile exists only on
//     the host after its creation).
// Chat aids (both sides; on the host its own orders go through the same queue and checks, as player 0):
//   "/hirable" logs the A.I.M. mercs the page would let this side hire now (price for a week);
//   "/hire <merc> <days 1|7|14> [kit 1-5 [price shown]]" sends CMD_HIRE as the page would (buy equipment when a kit is
//   given; a price shown given stands for a stale page, to test a refusal after the kit);
//   "/email add" (host) adds UB's "make contact" email (EMAIL_MAKECONTACT); "/email open <id>" sends CMD_EMAIL_OPENED.

// Engine (Laptop/AimMembers.cpp, Laptop/email.cpp) without a header.
INT8	AimHireMercWith( UINT8 ubCurrentSoldier, UINT8 ubContractLength, BOOLEAN fBuyEquipment, INT32 iContractAmount );
void	AimMemberHireDoneByHost( UINT8 ubProfile );
void	MercHireDoneByHost( UINT8 ubProfile );
INT32	AimContractAmount( UINT8 ubProfile, UINT8 ubContractLength, BOOLEAN fBuyEquipment );
BOOLEAN	AimMercJoinDecision( UINT8 ubProfile, INT32 *piQuote, BOOLEAN *pfWait );
void	WeaponKitApplyToProfile( UINT8 ubProfile, UINT8 selectedInventory );
void	HandleAnySpecialEmailMessageEvents( INT32 iMessageId );
extern BOOLEAN	fReBuildCharacterList;
extern UINT32	guiCurrentScreen;
extern BOOLEAN	fExitingLaptopFlag;		// Laptop/laptop.cpp

// AimMembers.cpp's contract lengths (gubContractLength).
#define AIM_LENGTH_DAY		0
#define AIM_LENGTH_WEEK		1
#define AIM_LENGTH_2WEEKS	2
#define SITE_AIM			0
#define SITE_MERC			1
#define NO_KIT				0xFF

namespace coop
{
	static std::map<UINT8, UINT8>	gKits;				// this side: the gear kit last chosen per profile
	static INT32					giLastOpened = -1;	// client: the email last sent as opened

	static std::string ProfileName( UINT8 ubProfile );

	BOOLEAN ClientRefusesLaptopExit()
	{
		static UINT32 uiLastShown = 0;

		if ( !IsClient() || !LaptopSaveInfo.gfNewGameLaptop || SyncClientBusy() )
			return FALSE;
		fExitingLaptopFlag = FALSE;
		if ( GetTickCount() - uiLastShown > 2000 )
		{
			uiLastShown = GetTickCount();
			Log( "client: laptop exit refused (the host starts the game)" );
			ShowStatus( "The host starts the game: the laptop stays open until then." );
		}
		return TRUE;
	}

	// A profile's gear as the kit writes it (WeaponKitApplyToProfile, MercWeaponKitApplyToProfile).
	struct GEAR
	{
		std::vector<int>	inv, status, number;
		UINT8				ubUndroppable;
		INT8				bGun, bArmour;
		UINT16				usCost;
	};
	static std::map<UINT8, GEAR>	gGearKept;			// client: per profile, the gear before its first kit write

	static GEAR GearOf( UINT8 ubProfile )
	{
		MERCPROFILESTRUCT &m = gMercProfiles[ ubProfile ];
		GEAR g;
		g.inv = m.inv;
		g.status = m.bInvStatus;
		g.number = m.bInvNumber;
		g.ubUndroppable = m.ubInvUndroppable;
		g.bGun = m.bMainGunAttractiveness;
		g.bArmour = m.bArmourAttractiveness;
		g.usCost = m.usOptionalGearCost;
		return g;
	}

	static void GearPut( UINT8 ubProfile, const GEAR &g )
	{
		MERCPROFILESTRUCT &m = gMercProfiles[ ubProfile ];
		m.inv = g.inv;
		m.bInvStatus = g.status;
		m.bInvNumber = g.number;
		m.ubInvUndroppable = g.ubUndroppable;
		m.bMainGunAttractiveness = g.bGun;
		m.bArmourAttractiveness = g.bArmour;
		m.usOptionalGearCost = g.usCost;
	}

	void LaptopGearKeep( UINT8 ubProfile )
	{
		if ( !IsClient() || !SessionIsConnected() || ubProfile >= NUM_PROFILES || gGearKept.count( ubProfile ) )
			return;
		gGearKept[ ubProfile ] = GearOf( ubProfile );
	}

	// Host: its own gear before it applies a client's kit (put back when the order is refused).
	void LaptopGearKeepHost( UINT8 ubProfile )
	{
		if ( ubProfile < NUM_PROFILES )
			gGearKept[ ubProfile ] = GearOf( ubProfile );
	}

	void LaptopGearPutBack( UINT8 ubProfile, const char *pWhy )
	{
		std::map<UINT8, GEAR>::iterator it = gGearKept.find( ubProfile );
		if ( it == gGearKept.end() )
			return;
		UINT16 usCost = gMercProfiles[ ubProfile ].usOptionalGearCost;
		GearPut( ubProfile, it->second );
		Log( "%s: profile gear of %s put back (%s): gear cost $%u -> $%u", IsHost() ? "host" : "client", ProfileName( ubProfile ).c_str(), pWhy, usCost,
			it->second.usCost );
		gGearKept.erase( it );
	}

	void LaptopGearForget( UINT8 ubProfile )
	{
		gGearKept.erase( ubProfile );
	}

	static BOOLEAN On()
	{
		return ( IsHost() || IsClient() ) && SessionIsConnected();
	}

	static std::string ProfileName( UINT8 ubProfile )
	{
		return WideToUtf8( gMercProfiles[ ubProfile ].zNickname );
	}

	static UINT8 DaysOf( UINT8 ubLength )
	{
		return ubLength == AIM_LENGTH_DAY ? 1 : ubLength == AIM_LENGTH_WEEK ? 7 : 14;
	}

	BOOLEAN LaptopCmdIs( UINT16 usType )
	{
		return usType == COOP_MSG_CMD_HIRE || usType == COOP_MSG_CMD_EMAIL_OPENED || usType == COOP_MSG_CMD_IMP || SitesCmdIs( usType );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Hiring

	static BOOLEAN OnAimSite( UINT8 ubProfile );
	BOOLEAN SitesOnAimSite( UINT8 ubProfile )
	{
		return OnAimSite( ubProfile );
	}

	static BOOLEAN OnAimSite( UINT8 ubProfile )
	{
		for ( UINT32 i = 0; i < MAX_NUMBER_MERCS && i < NUM_PROFILES; i++ )
		{
			if ( gAimAvailability[ AimMercArray[i] ].ProfilId == ubProfile )
				return TRUE;
		}
		return FALSE;
	}

	// Why the A.I.M. page would not let the merc be hired now ("" when it would): the site's list, the team, then
	// WillMercAcceptCall's status rules (AimMembers.cpp) and CanMercBeHired's decision (AimMercJoinDecision).
	static std::string AimRefusal( UINT8 ubProfile )
	{
		MERCPROFILESTRUCT &m = gMercProfiles[ ubProfile ];
		std::string sName = ProfileName( ubProfile );
		if ( m.Type != PROFILETYPE_AIM || !OnAimSite( ubProfile ) )
			return sName + " is not on the A.I.M. site.";
		if ( FindSoldierByProfileID( ubProfile, TRUE ) != NULL )
			return sName + " is on the team already.";
		if ( m.bMercStatus == MERC_ANNOYED_WONT_CONTACT )
			return sName + " does not take calls.";
		if ( m.bMercStatus > 0 || m.bMercStatus == MERC_HAS_NO_TEXT_FILE || m.bMercStatus == MERC_HIRED_BUT_NOT_ARRIVED_YET )
			return sName + " is under contract (the answering machine picks up).";
		if ( !IsMercHireable( ubProfile ) )
			return sName + " is not available.";
		INT32 iQuote = -1;
		BOOLEAN fWait = FALSE;
		if ( !AimMercJoinDecision( ubProfile, &iQuote, &fWait ) )
			return sName + " refuses to join the team (quote " + std::to_string( iQuote ) + ").";
		return "";
	}

	static void SendHire( UINT8 ubProfile, UINT8 ubLength, BOOLEAN fBuyEquipment, UINT8 ubKit, INT32 iPrice )
	{
		CoopWriter msg( COOP_MSG_CMD_HIRE, NextSeq() );
		msg.U16( ubProfile );
		msg.U8( SITE_AIM );
		msg.U8( ubLength );
		msg.U8( fBuyEquipment ? 1 : 0 );
		msg.U8( ubKit );
		msg.U32( (UINT32)iPrice );
		char zWhat[160];
		_snprintf( zWhat, sizeof(zWhat), "%s (%u), %u days, equipment %d, kit %d, price shown $%d", ProfileName( ubProfile ).c_str(),
			ubProfile, DaysOf( ubLength ), fBuyEquipment ? 1 : 0, ubKit == NO_KIT ? -1 : (INT32)ubKit + 1, iPrice );
		zWhat[ sizeof(zWhat) - 1 ] = '\0';
		MapCmdsSubmit( msg, COOP_MSG_CMD_HIRE, zWhat );
	}

	void AimKitChosen( UINT8 ubProfile, UINT8 ubKit )
	{
		LaptopGearKeep( ubProfile );		// before the page's kit writes the profile
		gKits[ ubProfile ] = ubKit;
	}

	// CMD_AIM_CALL: why the A.I.M. page would not show that effect now ("" when it would). The hang-up happens in
	// a video call: the merc took the call (WillMercAcceptCall, AimMembers.cpp: not MERC_ANNOYED_WONT_CONTACT, and not
	// "bMercStatus > 0 || MERC_HAS_NO_TEXT_FILE || MERC_HIRED_BUT_NOT_ARRIVED_YET", which go to the answering machine);
	// the message is left on the answering machine, so it needs one of those.
	std::string SitesAimCallRefusal( UINT8 ubProfile, BOOLEAN fMessage )
	{
		MERCPROFILESTRUCT &m = gMercProfiles[ ubProfile ];
		std::string sName = ProfileName( ubProfile );
		if ( m.Type != PROFILETYPE_AIM || !OnAimSite( ubProfile ) )
			return sName + " is not on the A.I.M. site.";
		BOOLEAN fMachine = m.bMercStatus > 0 || m.bMercStatus == MERC_HAS_NO_TEXT_FILE || m.bMercStatus == MERC_HIRED_BUT_NOT_ARRIVED_YET;
		if ( !fMessage && m.bMercStatus == MERC_ANNOYED_WONT_CONTACT )
			return sName + " does not take calls.";
		if ( !fMessage && fMachine )
			return sName + "'s answering machine picks up (no video call to hang up).";
		if ( fMessage && !fMachine )
			return sName + " takes calls (no answering machine for a message).";
		return "";
	}

	BOOLEAN HireRequest( UINT8 ubProfile, UINT8 ubContractLength, BOOLEAN fBuyEquipment, INT32 iPriceShown )
	{
		if ( !IsClient() || !SessionIsConnected() )
			return FALSE;
		std::map<UINT8, UINT8>::iterator it = gKits.find( ubProfile );
		SendHire( ubProfile, ubContractLength, fBuyEquipment, it != gKits.end() ? it->second : NO_KIT, iPriceShown );
		ShowStatus( "Co-op: hiring %s sent to the host ($%d).", ProfileName( ubProfile ).c_str(), iPriceShown );
		return TRUE;
	}

	static BOOLEAN HostHire( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		UINT16	usProfile = msg.U16();
		UINT8	ubSite = msg.U8();
		UINT8	ubLength = msg.U8();
		BOOLEAN	fBuy = msg.U8() ? TRUE : FALSE;
		UINT8	ubKit = msg.U8();
		INT32	iShown = (INT32)msg.U32();
		if ( !msg.OK() || usProfile >= NUM_PROFILES || ubLength > AIM_LENGTH_2WEEKS )
		{
			sText = "The host could not read the hire order.";
			return FALSE;
		}
		UINT8 ubProfile = (UINT8)usProfile;
		if ( ubSite == SITE_MERC )
			return SitesHostMercHire( ubPlayer, ubProfile, fBuy, ubKit, iShown, sText );
		if ( ubSite != SITE_AIM )
		{
			sText = "The host does not know that site.";
			return FALSE;
		}
		sText = AimRefusal( ubProfile );
		if ( !sText.empty() )
			return FALSE;
		// The kit the client chose (its page wrote it into its profile; the price and the merc's items come from it).
		// the host's own gear is kept and put back when the order is refused.
		GEAR before = GearOf( ubProfile );
		BOOLEAN fKit = ubKit != NO_KIT && ubKit < NUM_MERCSTARTINGGEAR_KITS;
		if ( fKit )
			WeaponKitApplyToProfile( ubProfile, ubKit );
		INT32 iPrice = AimContractAmount( ubProfile, ubLength, fBuy );
		INT8 bCode = MERC_HIRE_FAILED;
		if ( iPrice != iShown )
			sText = ProfileName( ubProfile ) + " costs $" + std::to_string( iPrice ) + " now, not the $" + std::to_string( iShown ) + " shown.";
		else if ( LaptopSaveInfo.iCurrentBalance < iPrice )
			sText = ProfileName( ubProfile ) + " costs $" + std::to_string( iPrice ) + "; the balance is $" +
				std::to_string( LaptopSaveInfo.iCurrentBalance ) + ".";
		else
		{
			bCode = AimHireMercWith( ubProfile, ubLength, fBuy, iPrice );
			if ( bCode == MERC_HIRE_OVER_PLAYER_LIMIT )
				sText = WideToUtf8( AimPopUpText[ AIM_MEMBER_ALREADY_HAVE_MAX_MERCS ] );
			else if ( bCode != MERC_HIRE_OK )
				sText = ProfileName( ubProfile ) + " could not be hired.";
		}
		if ( bCode != MERC_HIRE_OK )
		{
			if ( fKit )
			{
				Log( "host: profile gear of %s put back (the hire with kit %d refused): gear cost $%u -> $%u", ProfileName( ubProfile ).c_str(),
					(INT32)ubKit + 1, gMercProfiles[ ubProfile ].usOptionalGearCost, before.usCost );
				GearPut( ubProfile, before );
			}
			return FALSE;
		}
		ControlSetOwner( ubProfile, ubPlayer );		// the hiring player controls the merc
		fReBuildCharacterList = TRUE;		// the host stays on its map screen: its team list is rebuilt only on entry (mapscreen.cpp)
		StopTimeCompression();
		SOLDIERTYPE *pSoldier = FindSoldierByProfileID( ubProfile, TRUE );
		UINT32 uiArrive = pSoldier != NULL ? pSoldier->uiTimeSoldierWillArrive : 0;
		char zText[200];
		_snprintf( zText, sizeof(zText), "%s hired for %u days ($%d); arrives on day %u at %02u:%02u.", ProfileName( ubProfile ).c_str(),
			DaysOf( ubLength ), iPrice, uiArrive / 1440, ( uiArrive / 60 ) % 24, uiArrive % 60 );
		zText[ sizeof(zText) - 1 ] = '\0';
		sText = zText;
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Email

	void EmailOpened( INT32 iId )
	{
		if ( !IsClient() || !SessionIsConnected() || iId == giLastOpened )
			return;
		giLastOpened = iId;
		CoopWriter msg( COOP_MSG_CMD_EMAIL_OPENED, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U32( (UINT32)iId );
		MapCmdsSubmit( msg, COOP_MSG_CMD_EMAIL_OPENED, "email " + std::to_string( iId ) );
	}

	static BOOLEAN HostEmailOpened( CoopReader &msg, std::string &sText )
	{
		msg.U16();
		INT32 iId = (INT32)msg.U32();
		EmailPtr pMail = msg.OK() ? GetEmailMessage( iId ) : NULL;
		if ( pMail == NULL )
		{
			sText = "No email " + std::to_string( iId ) + " on the host.";
			return FALSE;
		}
		BOOLEAN fWasRead = pMail->fRead;
		pMail->fRead = TRUE;
		// DisplayEmailMessage's events for the opened email (Laptop/email.cpp: by offset for email.edt mails, by the
		// third data for XML mails).
		INT32 iEvent = -1;
		if ( pMail->EmailVersion == TYPE_EMAIL_EMAIL_EDT )
			iEvent = (INT32)pMail->usOffset;
		else if ( pMail->EmailVersion == TYPE_EMAIL_XML )
			iEvent = pMail->iThirdData;
		if ( iEvent >= 0 )
			HandleAnySpecialEmailMessageEvents( iEvent );
		sText = "Email " + std::to_string( iId ) + ( fWasRead ? " (read before)" : " now read" ) + "; its events ran (" +
			std::to_string( iEvent ) + ").";
		return TRUE;
	}

	BOOLEAN LaptopHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		if ( msg.Type() == COOP_MSG_CMD_HIRE )
			return HostHire( ubPlayer, msg, sText );
		if ( msg.Type() == COOP_MSG_CMD_EMAIL_OPENED )
			return HostEmailOpened( msg, sText );
		if ( SitesCmdIs( msg.Type() ) )
			return SitesHostRun( ubPlayer, msg, sText );
		if ( msg.Type() == COOP_MSG_CMD_IMP )
			return ImpHostRun( ubPlayer, msg, sText );
		sText = "Unknown order.";
		return FALSE;
	}

	// Client: the host's answer to a laptop order. A hire: the kit this side chose is forgotten; refused, the
	// profile's gear is put back as it was before the kit's first write (the host's gear at the last sync).
	void LaptopClientResult( UINT16 usCmd, UINT16 usID, BOOLEAN fDone )
	{
		if ( usCmd == COOP_MSG_CMD_HIRE && usID < NUM_PROFILES )
		{
			UINT8 ubProfile = (UINT8)usID;
			if ( fDone )
			{
				LaptopGearForget( ubProfile );
				AimMemberHireDoneByHost( ubProfile );	// the call window: as a hire in single player
				MercHireDoneByHost( ubProfile );		// M.E.R.C.: Speck's thanks
			}
			else
				LaptopGearPutBack( ubProfile, "the host refused the hire" );
			gKits.erase( ubProfile );
		}
		SitesClientResult( usCmd, usID, fDone );
		if ( usCmd == COOP_MSG_CMD_IMP )
			ImpClientResult( fDone );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The new merc

	void LaptopSendNewMerc( SOLDIERTYPE *pSoldier )
	{
		std::vector<UINT8> data, profile;
		if ( !SyncSoldierToBytes( pSoldier, data ) )
		{
			Log( "host: new merc %u could not be written for the clients", (UINT16)pSoldier->ubID );
			return;
		}
		// the merc's profile too (the host's is the game's; an IMP's exists only here after its creation).
		if ( pSoldier->ubProfile >= NUM_PROFILES || !SyncProfileToBytes( pSoldier->ubProfile, profile ) )
		{
			Log( "host: the profile of new merc %u could not be written for the clients", (UINT16)pSoldier->ubID );
			profile.clear();
		}
		UINT32		uiSeq = NextSeq();
		CoopWriter	msg( COOP_MSG_MERC_NEW, uiSeq );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.Bytes( data.data(), (UINT32)data.size() );
		msg.U16( profile.empty() ? 0xFFFF : (UINT16)pSoldier->ubProfile );
		msg.Bytes( profile.data(), (UINT32)profile.size() );
		SendToClients( msg );
		Log( "host: seq %u MERC_NEW %s (%u), assignment %d, arrives %u, %u bytes, profile %u: %u bytes", uiSeq, WideToUtf8( pSoldier->GetName() ).c_str(),
			(UINT16)pSoldier->ubID, pSoldier->bAssignment, pSoldier->uiTimeSoldierWillArrive, (UINT32)data.size(), (UINT32)pSoldier->ubProfile,
			(UINT32)profile.size() );
	}

	static void ClientApplyNewMerc( CoopReader &msg )
	{
		UINT16		usID = msg.U16();
		UINT32		uiUnique = msg.U32();
		UINT32		uiLength = 0;
		const UINT8	*pData = msg.Bytes( uiLength, 1024 * 1024 );
		UINT16		usProfile = msg.U16();		// the merc's profile (0xFFFF: none)
		UINT32		uiProfileLength = 0;
		const UINT8	*pProfile = msg.Bytes( uiProfileLength, 1024 * 1024 );
		if ( !msg.OK() || usID >= TOTAL_SOLDIERS || pData == NULL )
		{
			Log( "client: bad MERC_NEW from the host" );
			return;
		}
		// the host's profile first (the soldier's face and the IMP pages read it).
		if ( usProfile < NUM_PROFILES && pProfile != NULL && uiProfileLength > 0 )
		{
			if ( SyncProfileFromBytes( (UINT8)usProfile, pProfile, uiProfileLength ) )
				Log( "client: seq %u MERC_NEW: profile %u (%s, type %u) applied, %u bytes", msg.Seq(), usProfile,
					WideToUtf8( gMercProfiles[ usProfile ].zNickname ).c_str(), (UINT32)gMercProfiles[ usProfile ].Type, uiProfileLength );
			else
				Log( "client: seq %u MERC_NEW: profile %u could not be read (%u bytes)", msg.Seq(), usProfile, uiProfileLength );
		}
		SOLDIERTYPE *pOld = MercPtrs[ usID ];
		if ( pOld->bActive && pOld->uiUniqueSoldierIdValue == uiUnique )
		{
			Log( "client: seq %u MERC_NEW %u: already here", msg.Seq(), usID );
			return;
		}
		if ( pOld->bActive )
			Log( "client: seq %u MERC_NEW %u: slot held by %s here, replaced", msg.Seq(), usID, WideToUtf8( pOld->GetName() ).c_str() );
		SOLDIERTYPE *pSoldier = SyncSoldierFromBytes( pData, uiLength );
		if ( pSoldier == NULL )
			return;
		fReBuildCharacterList = TRUE;		// the map screen's team list (Map Screen Interface.cpp, its next frame)
		// A soldier in this game's loaded sector (a recruited NPC, a vehicle taken over): its data says "in
		// the sector", but it is on no tile and in no merc slot here yet. Placed as MERC_PLACED places, by grid number
		// (InternalAddSoldierToSector, Soldier Add.cpp:1134: the merc slot, then for a driver or passenger nothing more,
		// else a search from the insertion tile by what stands in the world); its MERC_PLACED that follows finds it there.
		if ( pSoldier->bInSector && gfWorldLoaded && pSoldier->sSectorX == gWorldSectorX && pSoldier->sSectorY == gWorldSectorY &&
			pSoldier->bSectorZ == gbWorldSectorZ )
		{
			INT32 sHostGridNo = pSoldier->sGridNo;
			pSoldier->bInSector = FALSE;
			pSoldier->sInsertionGridNo = sHostGridNo;
			pSoldier->ubStrategicInsertionCode = INSERTION_CODE_GRIDNO;
			pSoldier->usStrategicInsertionData = (UINT16)sHostGridNo;
			pSoldier->ubInsertionDirection = pSoldier->ubDirection;
			if ( ( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) || !TileIsOutOfBounds( sHostGridNo ) )
			{
				AddSoldierToSectorNoCalculateDirection( pSoldier->ubID );
				Log( "client: seq %u MERC_NEW %s put into the loaded sector at %d (host %d)%s", msg.Seq(),
					WideToUtf8( pSoldier->GetName() ).c_str(), pSoldier->sGridNo, sHostGridNo,
					( pSoldier->flags.uiStatusFlags & ( SOLDIER_DRIVER | SOLDIER_PASSENGER ) ) ? " (in a vehicle)" : "" );
			}
		}
		Log( "client: seq %u MERC_NEW %s (%u, unique %u, host %u), assignment %d, in sector %d, %u bytes", msg.Seq(),
			WideToUtf8( pSoldier->GetName() ).c_str(), (UINT16)pSoldier->ubID, pSoldier->uiUniqueSoldierIdValue, uiUnique,
			pSoldier->bAssignment, pSoldier->bInSector, uiLength );
		ImpClientNewMerc( pSoldier );		// this player's IMP: its files
	}

	BOOLEAN LaptopClientApply( CoopReader &msg )
	{
		if ( msg.Type() != COOP_MSG_MERC_NEW )
			return FALSE;
		ClientApplyNewMerc( msg );
		return TRUE;
	}

	void LaptopStop()
	{
		gKits.clear();
		gGearKept.clear();
		giLastOpened = -1;
		SitesStop();
		ImpStop();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat aids

	static INT32 ProfileByName( const char *pName )
	{
		for ( UINT32 i = 0; i < NUM_PROFILES; i++ )
		{
			if ( _stricmp( ProfileName( (UINT8)i ).c_str(), pName ) == 0 )
				return (INT32)i;
		}
		return -1;
	}

	BOOLEAN LaptopChatCommand( const std::string &sText )
	{
		if ( SitesChatCommand( sText ) )
			return TRUE;
		if ( ImpChatCommand( sText ) )
			return TRUE;
		if ( sText == "/hirable" )
		{
			UINT32 uiCount = 0;
			for ( UINT32 i = 0; i < MAX_NUMBER_MERCS && i < NUM_PROFILES; i++ )
			{
				UINT8 ubProfile = gAimAvailability[ AimMercArray[i] ].ProfilId;
				std::string sWhy = AimRefusal( ubProfile );
				if ( !sWhy.empty() )
					continue;
				Log( "%s: hirable: %s (%u), a week $%d", IsHost() ? "host" : "client", ProfileName( ubProfile ).c_str(), ubProfile,
					AimContractAmount( ubProfile, AIM_LENGTH_WEEK, FALSE ) );
				uiCount++;
			}
			ShowStatus( "/hirable: %u A.I.M. mercs can be hired now (see coop.log).", uiCount );
			return TRUE;
		}
		if ( sText.compare( 0, 6, "/hire " ) == 0 )
		{
			char zName[64] = "";
			int iDays = 0, iKit = 0, iShown = -1;
			int n = sscanf( sText.c_str() + 6, "%63s %d %d %d", zName, &iDays, &iKit, &iShown );
			INT32 iProfile = n >= 2 ? ProfileByName( zName ) : -1;
			if ( n < 2 || iProfile < 0 || ( iDays != 1 && iDays != 7 && iDays != 14 ) || ( n >= 3 && ( iKit < 1 || iKit > NUM_MERCSTARTINGGEAR_KITS ) ) )
				return ShowStatus( "Usage: /hire <merc> <1|7|14> [kit 1-%d [price shown]]", NUM_MERCSTARTINGGEAR_KITS ), TRUE;
			if ( !On() )
				return ShowStatus( "/hire: co-op is not running." ), TRUE;
			UINT8	ubProfile = (UINT8)iProfile;
			UINT8	ubLength = iDays == 1 ? AIM_LENGTH_DAY : iDays == 7 ? AIM_LENGTH_WEEK : AIM_LENGTH_2WEEKS;
			BOOLEAN	fBuy = n >= 3;
			UINT8	ubKit = n >= 3 ? (UINT8)( iKit - 1 ) : NO_KIT;
			// As the page: the kit choice writes this side's profile (WeaponKitSelectionUpdate), the price is the page's.
			if ( ubKit != NO_KIT )
			{
				AimKitChosen( ubProfile, ubKit );		// keeps this side's gear first, as the page's hook
				WeaponKitApplyToProfile( ubProfile, ubKit );
			}
			// a 4th value stands for a stale price on the page (the host refuses it after applying the kit).
			SendHire( ubProfile, ubLength, fBuy, ubKit, n == 4 ? iShown : AimContractAmount( ubProfile, ubLength, fBuy ) );
			return TRUE;
		}
		if ( sText == "/email add" )
		{
			if ( !IsHost() )
				return ShowStatus( "/email add: host only." ), TRUE;
#ifdef JA2UB
			AddEmail( EMAIL_MAKECONTACT, EMAIL_MAKECONTACT_LENGTH, MAIL_ENRICO, GetWorldTotalMin(), -1, -1, TYPE_EMAIL_EMAIL_EDT );
			INT32 iLast = -1;
			for ( EmailPtr p = pEmailList; p != NULL; p = p->Next )
				iLast = p->iId;
			Log( "host: /email add: email %d (make contact, offset %d)", iLast, EMAIL_MAKECONTACT );
			ShowStatus( "/email add: email %d added.", iLast );
#endif
			return TRUE;
		}
		if ( sText.compare( 0, 12, "/email open " ) == 0 )
		{
			int iId = -1;
			if ( sscanf( sText.c_str() + 12, "%d", &iId ) != 1 || iId < 0 )
				return ShowStatus( "Usage: /email open <id>" ), TRUE;
			if ( IsClient() )
				giLastOpened = -1;		// as a new opening
			EmailPtr pMail = GetEmailMessage( iId );
			if ( pMail == NULL )
				return ShowStatus( "/email open: no email %d here.", iId ), TRUE;
			CoopWriter msg( COOP_MSG_CMD_EMAIL_OPENED, NextSeq() );
			msg.U16( 0xFFFF );
			msg.U32( (UINT32)iId );
			MapCmdsSubmit( msg, COOP_MSG_CMD_EMAIL_OPENED, "email " + std::to_string( iId ) + " (aid)" );
			return TRUE;
		}
		return FALSE;
	}
}
