#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>

#include "types.h"
#include "BobbyR.h"
#include "BobbyRGuns.h"
#include "BobbyRMailOrder.h"
#include "Game Clock.h"
#include "GameSettings.h"
#include "insurance.h"
#include "insurance Contract.h"
#include "Insurance Text.h"
#include "laptop.h"
#include "LaptopSave.h"
#include "Merc Hiring.h"
#include "mercs.h"
#include "Overhead.h"
#include "PostalService.h"
#include "screenids.h"
#include "Soldier Add.h"
#include "Soldier Control.h"
#include "Soldier Profile.h"
#include "Text.h"
#ifdef JA2UB
#include "ub_config.h"
#endif

// The laptop, part 2. The pages run
// locally on every side over the host's mirrored state; where a page would change the game, a client's hook sends an
// order and changes nothing. The host runs each order on its map screen or laptop frame (CoopMapCmds.cpp queue) with
// explicit values, repeats the checks the page does only in its UI, never reads or writes its own player's page
// globals, and answers with CMD_RESULT (the reason when refused). Every done order stops time compression.
//   - M.E.R.C.: account opened (CMD_MERC_ACCOUNT op 0: MercOpenAccount), account paid (op 1: MercSettleAccountsWith;
//     UB has no payment button: refused), hiring (CMD_HIRE with site M.E.R.C.: MercHireWith, the kit applied with
//     MercWeaponKitApplyToProfile, the price MercHireUpFront). The hiring player controls the merc.
//   - Bobby Ray (CMD_BOBBYR_ORDER): cart lines (item, quantity, stock slot, used), destination id, speed, the total
//     shown. The host checks each line against its stock, recomputes the total, ships (BobbyRShipOrderWith) and takes
//     the items from the stock at once (BobbyRTakeFromStock; the engine takes them only when its page closes). First
//     order wins: a later order that needs the same last items is refused. The stock and the shipments reach the
//     clients as the bobbyr and shipment kinds (CoopStratGroups.cpp). A client's cart is its page's: it stays as it is
//     when the stock changes; the accept button refuses a cart this side's stock no longer covers, and the
//     host refuses it too; while its order is out the client's accept button is off (gfCanAcceptOrder, as after an
//     order in single player); after a done order the client's cart is cleared (as the confirm graphic's click does).
//   - Insurance (CMD_INSURANCE): merc, length, the price shown; the sender must control the merc (as for a contract).
//   - Florist (CMD_FLOWERS): flower, destination id, next day, extras, the price shown (FlowerOrderPrice,
//     FloristSendOrder). The send button checks the balance (upstream c110e67ec) on the client's side; the host
//     does not check again.
//   - A.I.M. call (CMD_AIM_CALL): the merc hangs up annoyed after the wait (AimMercAnnoyedByWait), a message left on
//     the answering machine (the profile's flag).
// Chat aids (both sides; on the host its own orders go through the same queue and checks, as player 0):
//   "/merchirable", "/merchire <merc> [kit 1-5]", "/mercacct open|pay", "/aimcall <merc> annoyed|message",
//   "/stock <item> [qty]" (both log the new-stock entry; with qty on the host: set it, building the list first if the
//   game has none: UB's default data has no Bobby Ray stock), "/bobbyr <item> <qty> [speed 0-2] [destination id]" (the
//   accept button's order without this side's stock check, so that the host's check is what decides),
//   "/insure <merc> [days]", "/flowers <flower 0-9> [destination id] [next day 0|1] [extras 0-15]",
//   "/sites open" (host, test only: Bobby Ray's site flag on, and UB's insurance link taken as on by the host's check).

// Engine (Laptop/*.cpp) without a header.
void	MercOpenAccount();
INT32	MercSettleAccountsWith( UINT8 ubSubjectMerc, INT32 iTotalContractCharge );
INT32	MercHireUpFront( UINT8 ubMercID, UINT8 ubKit );
INT8	MercHireWith( UINT8 ubMercID, BOOLEAN fBuyEquipment, UINT8 ubKit );
void	MercWeaponKitApplyToProfile( UINT8 ubMercID, UINT8 selectedInventory );
void	AimMercAnnoyedByWait( UINT8 ubProfile );
void	BobbyRShipOrderWith( BobbyRayPurchaseStruct *pPurchases, PDestinationStruct pDestination, UINT8 ubSelectedLight, UINT32 uiPackageWeight,
	UINT32 uiSubTotal, UINT32 uiShippingCost, INT32 iGrandTotal, BOOLEAN fDeferMailPopup );
void	BobbyRTakeFromStock( BobbyRayPurchaseStruct *pPurchases );
UINT32	BobbyRShippingCost( UINT32 uiTotalWeight, UINT16 usDestinationID, UINT8 ubTypeOfService );
UINT32	BobbyRPackageWeight( BobbyRayPurchaseStruct *pPurchases );
BOOLEAN	MercIsInsurable( SOLDIERTYPE *pSoldier );
BOOLEAN	CanSoldierExtendInsuranceContract( SOLDIERTYPE *pSoldier );
INT32	CalculateSoldiersInsuranceContractLength( SOLDIERTYPE *pSoldier );
UINT32	FlowerOrderPrice( UINT32 uiFlower, UINT16 usDestinationID, BOOLEAN fNextDay, UINT8 ubExtras );
void	FloristSendOrder( UINT32 uiFlowerPrice, UINT8 ubLocation, BOOLEAN fNextDay );
extern CPostalService	gPostalService;
extern BOOLEAN			gfCanAcceptOrder;		// BobbyRMailOrder.cpp: the order page's accept button works
extern UINT32			guiCurrentScreen;
extern BOOLEAN			fReBuildCharacterList;	// Map Screen Interface.cpp: rebuild the map screen's team list

#define SITE_MERC				1		// CMD_HIRE's site (CoopLaptop.cpp: 0 = A.I.M.)
#define ACCOUNT_OPEN			0		// CMD_MERC_ACCOUNT ops
#define ACCOUNT_PAY				1
#define CALL_ANNOYED			0		// CMD_AIM_CALL ops
#define CALL_MESSAGE			1
#define CART_LINES				100		// BobbyRayPurchases[ 100 ] (Laptop/BobbyRGuns.cpp:138)
#define MAX_ITEMS_PER_LINE		200		// BOBBY_RAY_MAX_AMOUNT_OF_ITEMS_TO_PURCHASE (Laptop/BobbyRGuns.cpp:122)
#define FLOWERS					10		// FLOR_GALLERY_NUMBER_FLORAL_IMAGES (Laptop/florist Gallery.cpp:28)
#define DELIVERY_SPEEDS			3		// the order page's three lights (CalcCostFromWeightOfPackage: Assert ( ubTypeOfService < 3))

namespace coop
{
	static BOOLEAN	gfTestSitesOpen = FALSE;	// host: "/sites open" (test only)
	static BOOLEAN	gfHostRunsOrder = FALSE;	// host: running an order now (the engine hooks let it through)

	static BOOLEAN On()
	{
		return ( IsHost() || IsClient() ) && SessionIsConnected();
	}

	static BOOLEAN ClientOn()
	{
		return IsClient() && SessionIsConnected();
	}

	static std::string ProfileName( UINT8 ubProfile )
	{
		return WideToUtf8( gMercProfiles[ ubProfile ].zNickname );
	}

	static std::string ItemName( UINT16 usItem )
	{
		return usItem < MAXITEMS ? WideToUtf8( Item[ usItem ].szItemName ) : "item " + std::to_string( usItem );
	}

	static std::string Money( INT32 iAmount )
	{
		return "$" + std::to_string( iAmount );
	}

	static const char *Side()
	{
		return IsHost() ? "host" : "client";
	}

	BOOLEAN SitesCmdIs( UINT16 usType )
	{
		return usType == COOP_MSG_CMD_MERC_ACCOUNT || usType == COOP_MSG_CMD_BOBBYR_ORDER || usType == COOP_MSG_CMD_INSURANCE ||
			usType == COOP_MSG_CMD_FLOWERS || usType == COOP_MSG_CMD_AIM_CALL || usType == COOP_MSG_CMD_WEBSITE ||
			usType == COOP_MSG_CMD_MILITIA_MAP || usType == COOP_MSG_CMD_TRAVEL;
	}

	static INT32 ProfileByName( const char *pName )
	{
		for ( UINT32 i = 0; i < NUM_PROFILES; i++ )
		{
			if ( _stricmp( ProfileName( (UINT8)i ).c_str(), pName ) == 0 )
				return (INT32)i;
		}
		return -1;
	}

	static SOLDIERTYPE *TeamMercByName( const char *pName )
	{
		for ( UINT32 i = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; i <= (UINT32)gTacticalStatus.Team[ OUR_TEAM ].bLastID; i++ )
		{
			SOLDIERTYPE *pSoldier = MercPtrs[ i ];
			if ( pSoldier != NULL && pSoldier->bActive && _stricmp( WideToUtf8( pSoldier->GetName() ).c_str(), pName ) == 0 )
				return pSoldier;
		}
		return NULL;
	}

	// A destination of the postal service by id, and its place in the list (the pages' gDestinationTable index:
	// EnterBobbyR and InitFloristOrderForm build it in the list's order). NULL: no such destination.
	static PDestinationStruct Destination( UINT16 usID, UINT8 *pubIndex )
	{
		UINT8 ubIndex = 0;
		for ( DestinationListIterator dli = gPostalService.LookupDestinationList().begin(); dli != gPostalService.LookupDestinationList().end(); ++dli, ++ubIndex )
		{
			if ( DESTINATION(dli).usID == usID )
			{
				if ( pubIndex != NULL )
					*pubIndex = ubIndex;
				return &DESTINATION(dli);
			}
		}
		return NULL;
	}

	static UINT16 FirstDestination()
	{
		DestinationListIterator dli = gPostalService.LookupDestinationList().begin();
		return dli != gPostalService.LookupDestinationList().end() ? DESTINATION(dli).usID : 0xFFFF;
	}

	static std::string DestinationName( UINT16 usID )
	{
		PDestinationStruct p = Destination( usID, NULL );
		return p != NULL ? WideToUtf8( p->wstrName.c_str() ) : "destination " + std::to_string( usID );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// M.E.R.C.

	// What the M.E.R.C. account page shows as owed (GetNumberOfHiredMercs' lines, mercs Account.cpp: the mercs on the
	// team or with unpaid days, their days times the salary, plus an unpaid gear kit).
	static INT32 MercOwed()
	{
		INT32 iTotal = 0;
		for ( UINT8 i = 0; i <= NUMBER_OF_MERCS - 1; i++ )
		{
			if ( gConditionsForMercAvailability[ i ].Drunk )
				continue;
			UINT8 ubMercID = GetMercIDFromMERCArray( i );
			if ( IsMercOnTeam( ubMercID, FALSE, FALSE ) || gMercProfiles[ ubMercID ].iMercMercContractLength != 0 )
			{
#ifdef JA2UB
				INT32 iCharge = gMercProfiles[ ubMercID ].uiWeeklySalary * gMercProfiles[ ubMercID ].iMercMercContractLength;
#else
				INT32 iCharge = gMercProfiles[ ubMercID ].sSalary * gMercProfiles[ ubMercID ].iMercMercContractLength;
#endif
				if ( gMercProfiles[ ubMercID ].ubMiscFlags2 & PROFILE_MISC_FLAG2_MERC_GEARKIT_UNPAID )
					iCharge += gMercProfiles[ ubMercID ].usOptionalGearCost;
				iTotal += iCharge;
			}
		}
		return iTotal;
	}

	static BOOLEAN OnMercSite( UINT8 ubProfile )
	{
		for ( UINT32 i = 0; i <= LaptopSaveInfo.gubLastMercIndex && i < NUM_PROFILES; i++ )
		{
			if ( GetAvailableMercIDFromMERCArray( (UINT8)i ) == ubProfile )
				return TRUE;
		}
		return FALSE;
	}

	// Why the M.E.R.C. files page would not hire the merc now ("" when it would): the site's list (the page shows
	// GetAvailableMercIDFromMERCArray( 0 .. gubLastMercIndex )), BtnMercHireButtonCallback's suspended account, then
	// MercFilesHireMerc's IsMercHireable and unpaid days.
	static std::string MercRefusal( UINT8 ubProfile )
	{
		MERCPROFILESTRUCT &m = gMercProfiles[ ubProfile ];
		std::string sName = ProfileName( ubProfile );
		if ( m.Type != PROFILETYPE_MERC || !OnMercSite( ubProfile ) )
			return sName + " is not on the M.E.R.C. site.";
		if ( LaptopSaveInfo.gubPlayersMercAccountStatus == MERC_ACCOUNT_SUSPENDED )
			return "The M.E.R.C. account is suspended (Speck sends you back to his home page).";
		if ( FindSoldierByProfileID( ubProfile, TRUE ) != NULL )
			return sName + " is on the team already.";
		if ( !IsMercHireable( ubProfile ) )
			return sName + " is not available (Speck: already hired).";
		if ( m.iMercMercContractLength != 0 )
			return sName + "'s last contract is not paid yet.";
		return "";
	}

	// TryToHireMERC (mercs Files.cpp): a merc whose kit was bought before gets no gear (unless the option keeps kits
	// available).
	static BOOLEAN MercKitBoughtBefore( UINT8 ubProfile )
	{
		return ( gMercProfiles[ ubProfile ].ubMiscFlags & PROFILE_MISC_FLAG_ALREADY_USED_ITEMS ) && !gGameExternalOptions.fGearKitsAlwaysAvailable;
	}

	static void SendMercHire( UINT8 ubProfile, BOOLEAN fBuyEquipment, UINT8 ubKit, INT32 iPrice )
	{
		CoopWriter msg( COOP_MSG_CMD_HIRE, NextSeq() );
		msg.U16( ubProfile );
		msg.U8( SITE_MERC );
		msg.U8( 0 );
		msg.U8( fBuyEquipment ? 1 : 0 );
		msg.U8( ubKit );
		msg.U32( (UINT32)iPrice );
		char zWhat[160];
		_snprintf( zWhat, sizeof(zWhat), "%s (%u) from M.E.R.C., equipment %d, kit %d, price shown $%d", ProfileName( ubProfile ).c_str(), ubProfile,
			fBuyEquipment ? 1 : 0, (INT32)ubKit + 1, iPrice );
		zWhat[ sizeof(zWhat) - 1 ] = '\0';
		MapCmdsSubmit( msg, COOP_MSG_CMD_HIRE, zWhat );
	}

	static void SendMercAccount( UINT8 ubOp, INT32 iShown, UINT8 ubSubject )
	{
		CoopWriter msg( COOP_MSG_CMD_MERC_ACCOUNT, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U8( ubOp );
		msg.U32( (UINT32)iShown );
		msg.U8( ubSubject );
		MapCmdsSubmit( msg, COOP_MSG_CMD_MERC_ACCOUNT, ubOp == ACCOUNT_OPEN ? std::string( "open" ) : "pay, total shown " + Money( iShown ) );
	}

	BOOLEAN MercAccountRequest( UINT8 ubOp, INT32 iShown, UINT8 ubSubject )
	{
		if ( !ClientOn() )
			return FALSE;
		SendMercAccount( ubOp, iShown, ubSubject );
		ShowStatus( "Co-op: %s sent to the host.", ubOp == ACCOUNT_OPEN ? "opening the M.E.R.C. account" : "paying M.E.R.C." );
		return TRUE;
	}

	BOOLEAN MercHireRequest( UINT8 ubProfile, BOOLEAN fBuyEquipment, UINT8 ubKit, INT32 iPriceShown )
	{
		if ( !ClientOn() )
			return FALSE;
		SendMercHire( ubProfile, fBuyEquipment, ubKit, iPriceShown );
		ShowStatus( "Co-op: hiring %s from M.E.R.C. sent to the host ($%d).", ProfileName( ubProfile ).c_str(), iPriceShown );
		return TRUE;
	}

	void MercKitChosen( UINT8 ubProfile )
	{
		LaptopGearKeep( ubProfile );
	}

	static BOOLEAN HostMercAccount( CoopReader &msg, std::string &sText )
	{
		msg.U16();
		UINT8	ubOp = msg.U8();
		INT32	iShown = (INT32)msg.U32();
		UINT8	ubSubject = msg.U8();
		if ( !msg.OK() || ubOp > ACCOUNT_PAY )
		{
			sText = "The host could not read the M.E.R.C. account order.";
			return FALSE;
		}
		if ( ubOp == ACCOUNT_OPEN )
		{
			// The account page with the "open" button is reached only without an account (mercs.cpp:
			// "if( LaptopSaveInfo.gubPlayersMercAccountStatus == MERC_NO_ACCOUNT ) guiCurrentLaptopMode = LAPTOP_MODE_MERC_NO_ACCOUNT;").
			if ( LaptopSaveInfo.gubPlayersMercAccountStatus != MERC_NO_ACCOUNT )
			{
				sText = "There is a M.E.R.C. account already (number " + std::to_string( LaptopSaveInfo.guiPlayersMercAccountNumber ) + ").";
				return FALSE;
			}
			MercOpenAccount();
			StopTimeCompression();
			sText = "M.E.R.C. account " + std::to_string( LaptopSaveInfo.guiPlayersMercAccountNumber ) + " opened.";
			return TRUE;
		}
#ifdef JA2UB
		// UB's account page has no payment button (mercs Account.cpp: "#ifdef JA2UB // not UB #else guiMercAuthorizeBoxButton
		// = CreateIconAndTextButton( ..."): M.E.R.C. bills up front there (MercFilesHireMerc's UB price).
		(void)iShown;
		(void)ubSubject;
		sText = "M.E.R.C. bills up front in Unfinished Business: its account page has no payment button.";
		return FALSE;
#else
		INT32 iOwed = MercOwed();
		// The page disables its button when nothing is owed ("if( giMercTotalContractCharge == 0 ) DisableButton(...)").
		if ( iOwed == 0 )
		{
			sText = "Nothing is owed to M.E.R.C.";
			return FALSE;
		}
		if ( iOwed != iShown )
		{
			sText = "M.E.R.C. is owed " + Money( iOwed ) + " now, not the " + Money( iShown ) + " shown.";
			return FALSE;
		}
		INT32 iPaid = MercSettleAccountsWith( ubSubject, iOwed );
		if ( iPaid == 0 )
		{
			sText = "The balance (" + Money( LaptopSaveInfo.iCurrentBalance ) + ") does not cover any merc's charge.";
			return FALSE;
		}
		StopTimeCompression();
		sText = "Paid " + Money( iPaid ) + " to M.E.R.C. (of " + Money( iOwed ) + " owed).";
		return TRUE;
#endif
	}

	BOOLEAN SitesHostMercHire( UINT8 ubPlayer, UINT8 ubProfile, BOOLEAN fBuy, UINT8 ubKit, INT32 iShown, std::string &sText )
	{
		sText = MercRefusal( ubProfile );
		if ( !sText.empty() )
			return FALSE;
		if ( MercKitBoughtBefore( ubProfile ) )
		{
			fBuy = FALSE;		// TryToHireMERC: "fMercBuyEquipment = 0;"
			ubKit = 0;
		}
		if ( ubKit >= NUM_MERCSTARTINGGEAR_KITS )
			ubKit = 0;
		// The kit the client chose (its page wrote it into its profile); the host's own gear is put back on a refusal.
		LaptopGearKeepHost( ubProfile );
		if ( fBuy )
			MercWeaponKitApplyToProfile( ubProfile, ubKit );
		INT32	iPrice = MercHireUpFront( ubProfile, ubKit );
		INT8	bCode = MERC_HIRE_FAILED;
		if ( iPrice != iShown )
			sText = ProfileName( ubProfile ) + " costs " + Money( iPrice ) + " now, not the " + Money( iShown ) + " shown.";
		else if ( iPrice > LaptopSaveInfo.iCurrentBalance )		// UB's check: "if ( Namount > LaptopSaveInfo.iCurrentBalance )"
			sText = WideToUtf8( gzSkiAtmText[ SKI_ATM_MODE_TEXT_SELECT_INUSUFFICIENT_FUNDS ] ) + " (" + ProfileName( ubProfile ) + ": " +
				Money( iPrice ) + ", balance " + Money( LaptopSaveInfo.iCurrentBalance ) + ")";
		else
		{
			bCode = MercHireWith( ubProfile, fBuy, ubKit );
			if ( bCode == MERC_HIRE_OVER_PLAYER_LIMIT )
				sText = WideToUtf8( AimPopUpText[ AIM_MEMBER_ALREADY_HAVE_MAX_MERCS ] );
			else if ( bCode != MERC_HIRE_OK )
				sText = ProfileName( ubProfile ) + " could not be hired.";
		}
		if ( bCode != MERC_HIRE_OK )
		{
			LaptopGearPutBack( ubProfile, "the M.E.R.C. hire refused" );
			return FALSE;
		}
		LaptopGearForget( ubProfile );
		ControlSetOwner( ubProfile, ubPlayer );		// the hiring player controls the merc
		fReBuildCharacterList = TRUE;		// the host stays on its map screen: its team list is rebuilt only on entry (mapscreen.cpp)
		StopTimeCompression();
		SOLDIERTYPE *pSoldier = FindSoldierByProfileID( ubProfile, TRUE );
		UINT32 uiArrive = pSoldier != NULL ? pSoldier->uiTimeSoldierWillArrive : 0;
		char zText[200];
		_snprintf( zText, sizeof(zText), "%s hired from M.E.R.C. (%s, kit %d); arrives on day %u at %02u:%02u.", ProfileName( ubProfile ).c_str(),
			Money( iPrice ).c_str(), (INT32)ubKit + 1, uiArrive / 1440, ( uiArrive / 60 ) % 24, uiArrive % 60 );
		zText[ sizeof(zText) - 1 ] = '\0';
		sText = zText;
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The A.I.M. call's effects

	BOOLEAN AimCallRequest( UINT8 ubProfile, UINT8 ubOp )
	{
		if ( !ClientOn() )
			return FALSE;
		CoopWriter msg( COOP_MSG_CMD_AIM_CALL, NextSeq() );
		msg.U16( ubProfile );
		msg.U8( ubOp );
		MapCmdsSubmit( msg, COOP_MSG_CMD_AIM_CALL, ProfileName( ubProfile ) + ( ubOp == CALL_ANNOYED ? ", hung up annoyed" : ", message left" ) );
		return TRUE;
	}

	static BOOLEAN HostAimCall( CoopReader &msg, std::string &sText )
	{
		UINT16	usProfile = msg.U16();
		UINT8	ubOp = msg.U8();
		if ( !msg.OK() || usProfile >= NUM_PROFILES || ubOp > CALL_MESSAGE )
		{
			sText = "The host could not read the A.I.M. call.";
			return FALSE;
		}
		UINT8 ubProfile = (UINT8)usProfile;
		sText = SitesAimCallRefusal( ubProfile, ubOp == CALL_MESSAGE );
		if ( !sText.empty() )
			return FALSE;
		INT8 bBefore = gMercProfiles[ ubProfile ].bMercStatus;
		if ( ubOp == CALL_ANNOYED )
		{
			AimMercAnnoyedByWait( ubProfile );
			sText = ProfileName( ubProfile ) + " hung up annoyed: status " + std::to_string( bBefore ) + " -> " +
				std::to_string( gMercProfiles[ ubProfile ].bMercStatus ) + " (reset event queued).";
		}
		else
		{
			// BtnAnsweringMachineButtonCallback: "gMercProfiles[ gbCurrentSoldier ].ubMiscFlags3 |= PROFILE_MISC_FLAG3_PLAYER_LEFT_MSG_FOR_MERC_AT_AIM;"
			gMercProfiles[ ubProfile ].ubMiscFlags3 |= PROFILE_MISC_FLAG3_PLAYER_LEFT_MSG_FOR_MERC_AT_AIM;
			sText = "Message left for " + ProfileName( ubProfile ) + ".";
		}
		StopTimeCompression();
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Bobby Ray

	static STORE_INVENTORY *Stock( BOOLEAN fUsed )
	{
		return fUsed ? LaptopSaveInfo.BobbyRayUsedInventory : LaptopSaveInfo.BobbyRayInventory;
	}

	// The cart's quantity per stock entry (used, slot) against this side's stock: "" or why it is short.
	static std::string CartShort( const BobbyRayPurchaseStruct *pCart )
	{
		std::map<UINT32, UINT32> wanted;
		for ( UINT32 i = 0; i < CART_LINES; i++ )
		{
			if ( pCart[i].ubNumberPurchased )
				wanted[ ( pCart[i].fUsed ? 0x10000 : 0 ) + pCart[i].usBobbyItemIndex ] += pCart[i].ubNumberPurchased;
		}
		for ( std::map<UINT32, UINT32>::iterator it = wanted.begin(); it != wanted.end(); ++it )
		{
			BOOLEAN	fUsed = it->first >= 0x10000;
			UINT16	usSlot = (UINT16)( it->first & 0xFFFF );
			if ( usSlot >= LaptopSaveInfo.usInventoryListLength[ fUsed ? BOBBY_RAY_USED : BOBBY_RAY_NEW ] )
				return "Bobby Ray's " + std::string( fUsed ? "used" : "new" ) + " list has no entry " + std::to_string( usSlot ) + ".";
			STORE_INVENTORY &s = Stock( fUsed )[ usSlot ];
			if ( it->second > s.ubQtyOnHand )
				return "Bobby Ray's has only " + std::to_string( s.ubQtyOnHand ) + " " + ItemName( s.usItemIndex ) + ( fUsed ? " (used)" : "" ) +
					" now, not " + std::to_string( it->second ) + ".";
		}
		return "";
	}

	BOOLEAN BobbyRCartShort()
	{
		if ( !On() )
			return FALSE;
		std::string sWhy = CartShort( BobbyRayPurchases );
		if ( sWhy.empty() )
			return FALSE;
		Log( "%s: Bobby Ray order not accepted here: %s", Side(), sWhy.c_str() );
		ShowStatus( "%s", sWhy.c_str() );
		return TRUE;
	}

	BOOLEAN BobbyRTakesStockAtOnce()
	{
		return IsHost() && SessionIsConnected();
	}

	static void SendBobbyROrder( const BobbyRayPurchaseStruct *pCart, UINT16 usDestination, UINT8 ubSpeed, INT32 iTotal )
	{
		std::vector<const BobbyRayPurchaseStruct *> lines;
		for ( UINT32 i = 0; i < CART_LINES; i++ )
		{
			if ( pCart[i].ubNumberPurchased )
				lines.push_back( &pCart[i] );
		}
		CoopWriter msg( COOP_MSG_CMD_BOBBYR_ORDER, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U16( usDestination );
		msg.U8( ubSpeed );
		msg.U32( (UINT32)iTotal );
		msg.U8( (UINT8)lines.size() );
		std::string sWhat;
		for ( size_t i = 0; i < lines.size(); i++ )
		{
			msg.U16( lines[i]->usItemIndex );
			msg.U8( lines[i]->ubNumberPurchased );
			msg.U16( lines[i]->usBobbyItemIndex );
			msg.U8( lines[i]->fUsed ? 1 : 0 );
			sWhat += ( i ? ", " : "" ) + std::to_string( lines[i]->ubNumberPurchased ) + " x " + ItemName( lines[i]->usItemIndex ) +
				( lines[i]->fUsed ? " (used)" : "" );
		}
		sWhat += " to " + DestinationName( usDestination ) + ", speed " + std::to_string( ubSpeed ) + ", total shown " + Money( iTotal );
		MapCmdsSubmit( msg, COOP_MSG_CMD_BOBBYR_ORDER, sWhat );
	}

	BOOLEAN BobbyROrderRequest( UINT16 usDestinationID, UINT8 ubSpeed, INT32 iTotalShown )
	{
		if ( !ClientOn() )
			return FALSE;
		SendBobbyROrder( BobbyRayPurchases, usDestinationID, ubSpeed, iTotalShown );
		ShowStatus( "Co-op: the Bobby Ray order went to the host ($%d).", iTotalShown );
		return TRUE;
	}

	// The order's total as the order page shows it: DisplayPurchasedItems' lines ("uiTotal = CalcBobbyRayCost(
	// ... ) * pBobbyRayPurchase[i].ubNumberPurchased;" added to guiSubTotal) and DisplayShippingCosts' shipping
	// (CalcCostFromWeightOfPackage = BobbyRShippingCost( CalcPackageTotalWeight(), destination, light )).
	static INT32 CartTotal( BobbyRayPurchaseStruct *pCart, UINT16 usDestination, UINT8 ubSpeed, UINT32 &uiSubTotal, UINT32 &uiShipping, UINT32 &uiWeight )
	{
		uiSubTotal = 0;
		for ( UINT32 i = 0; i < CART_LINES; i++ )
		{
			if ( pCart[i].ubNumberPurchased )
				uiSubTotal += CalcBobbyRayCost( pCart[i].usItemIndex, pCart[i].usBobbyItemIndex, pCart[i].fUsed ) * pCart[i].ubNumberPurchased;
		}
		uiWeight = BobbyRPackageWeight( pCart );
		uiShipping = BobbyRShippingCost( uiWeight, usDestination, ubSpeed );
		return (INT32)( uiSubTotal + uiShipping );
	}

	static BOOLEAN HostBobbyROrder( CoopReader &msg, std::string &sText )
	{
		msg.U16();
		UINT16	usDestination = msg.U16();
		UINT8	ubSpeed = msg.U8();
		INT32	iShown = (INT32)msg.U32();
		UINT8	ubLines = msg.U8();
		BobbyRayPurchaseStruct cart[ CART_LINES ];
		memset( cart, 0, sizeof(cart) );
		UINT32 uiMaxLines = gGameExternalOptions.ubBobbyRayMaxPurchaseAmount < CART_LINES ? gGameExternalOptions.ubBobbyRayMaxPurchaseAmount : CART_LINES;
		for ( UINT32 i = 0; i < ubLines && i < CART_LINES; i++ )
		{
			cart[i].usItemIndex = msg.U16();
			cart[i].ubNumberPurchased = msg.U8();
			cart[i].usBobbyItemIndex = msg.U16();
			cart[i].fUsed = msg.U8() ? TRUE : FALSE;
		}
		if ( !msg.OK() || ubLines == 0 || ubLines > uiMaxLines )
		{
			sText = "The host could not read the Bobby Ray order (" + std::to_string( ubLines ) + " lines, at most " + std::to_string( uiMaxLines ) + ").";
			return FALSE;
		}
		// The site: Bobby Ray's pages show "under construction" without it (BobbyR.cpp: "if( !LaptopSaveInfo.fBobbyRSiteCanBeAccessed )").
		if ( !LaptopSaveInfo.fBobbyRSiteCanBeAccessed )
		{
			sText = "Bobby Ray's site is not open in this game.";
			return FALSE;
		}
		// The destination (the drop-down's cities; the accept button needs one: gfCanAcceptOrder) and the speed (three lights).
		PDestinationStruct pDestination = usDestination != 0xFFFF ? Destination( usDestination, NULL ) : NULL;
		if ( pDestination == NULL || ubSpeed >= DELIVERY_SPEEDS )
		{
			sText = "The order needs a destination and one of the three delivery speeds.";
			return FALSE;
		}
		const DeliveryMethodStruct &method = gPostalService.GetDeliveryMethod( ubSpeed );
		if ( method.pDestinationDeliveryInfos == NULL || usDestination >= method.pDestinationDeliveryInfos->size() )
		{
			sText = "Bobby Ray does not deliver to " + DestinationName( usDestination ) + " that way.";
			return FALSE;
		}
		// Each line as PurchaseBobbyRayItem builds it: the stock entry's item, at most BOBBY_RAY_MAX_AMOUNT_OF_ITEMS_TO_PURCHASE,
		// quality 100 for new items ("bItemQuality = 100;") and the stock's for used ones ("bItemQuality =
		// LaptopSaveInfo.BobbyRayUsedInventory[ usItemNumber ].ubItemQuality;"); then the quantities against the stock.
		for ( UINT32 i = 0; i < ubLines; i++ )
		{
			UINT16 usLength = LaptopSaveInfo.usInventoryListLength[ cart[i].fUsed ? BOBBY_RAY_USED : BOBBY_RAY_NEW ];
			if ( cart[i].usBobbyItemIndex >= usLength || Stock( cart[i].fUsed )[ cart[i].usBobbyItemIndex ].usItemIndex != cart[i].usItemIndex ||
				cart[i].ubNumberPurchased == 0 || cart[i].ubNumberPurchased > MAX_ITEMS_PER_LINE )
			{
				sText = "Bobby Ray's list has no entry " + std::to_string( cart[i].usBobbyItemIndex ) + " for " + ItemName( cart[i].usItemIndex ) + ".";
				return FALSE;
			}
			cart[i].bItemQuality = cart[i].fUsed ? (INT8)Stock( TRUE )[ cart[i].usBobbyItemIndex ].ubItemQuality : 100;
		}
		sText = CartShort( cart );
		if ( !sText.empty() )
			return FALSE;
		UINT32 uiSubTotal = 0, uiShipping = 0, uiWeight = 0;
		INT32 iTotal = CartTotal( cart, usDestination, ubSpeed, uiSubTotal, uiShipping, uiWeight );
		if ( iTotal != iShown )
		{
			sText = "The order costs " + Money( iTotal ) + " now, not the " + Money( iShown ) + " shown.";
			return FALSE;
		}
		// The accept button: "if( LaptopSaveInfo.iCurrentBalance < giGrandTotal )" -> BOBBYR_CANT_AFFORD_PURCHASE.
		if ( LaptopSaveInfo.iCurrentBalance < iTotal )
		{
			sText = WideToUtf8( BobbyROrderFormText[ BOBBYR_CANT_AFFORD_PURCHASE ] ) + " (" + Money( iTotal ) + ", balance " +
				Money( LaptopSaveInfo.iCurrentBalance ) + ")";
			return FALSE;
		}
		BobbyRShipOrderWith( cart, pDestination, ubSpeed, uiWeight, uiSubTotal, uiShipping, iTotal, FALSE );
		BobbyRTakeFromStock( cart );
		StopTimeCompression();
		std::string sLines;
		for ( UINT32 i = 0; i < ubLines; i++ )
			sLines += ( i ? ", " : "" ) + std::to_string( cart[i].ubNumberPurchased ) + " x " + ItemName( cart[i].usItemIndex ) + " (" +
				std::to_string( Stock( cart[i].fUsed )[ cart[i].usBobbyItemIndex ].ubQtyOnHand ) + " left)";
		sText = "Bobby Ray ships " + sLines + " to " + DestinationName( usDestination ) + ", speed " + std::to_string( ubSpeed ) + " (" +
			Money( iTotal ) + ": " + Money( uiSubTotal ) + " + " + Money( uiShipping ) + " shipping); shipments now " +
			std::to_string( gPostalService.LookupShipmentList().size() ) + ".";
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Insurance

	static void SendInsurance( SOLDIERTYPE *pSoldier, UINT32 uiLength, INT32 iCost )
	{
		CoopWriter msg( COOP_MSG_CMD_INSURANCE, NextSeq() );
		msg.U16( (UINT16)pSoldier->ubID );
		msg.U32( pSoldier->uiUniqueSoldierIdValue );
		msg.U32( uiLength );
		msg.U32( (UINT32)iCost );
		MapCmdsSubmit( msg, COOP_MSG_CMD_INSURANCE, WideToUtf8( pSoldier->GetName() ) + ", " + std::to_string( uiLength ) + " days, price shown " + Money( iCost ) );
	}

	BOOLEAN InsuranceRequest( SOLDIERTYPE *pSoldier, UINT32 uiLength )
	{
		if ( !On() || gfHostRunsOrder || pSoldier == NULL )
			return FALSE;
		if ( IsClient() )
		{
			INT32 iCost = CalculateInsuranceContractCost( (INT32)uiLength, pSoldier->ubProfile );
			SendInsurance( pSoldier, uiLength, iCost );
			ShowStatus( "Co-op: insurance for %s sent to the host ($%d).", WideToUtf8( pSoldier->GetName() ).c_str(), iCost );
			return TRUE;
		}
		// The host's own insurance form: the same control rule as a client's order ("the same rules hold for the host's
		// own UI"). The contract renewal's insurance box (ExtendMercInsuranceContractCallBack, map screen) is let through: it
		// follows a contract order of the merc's player and opens on the host (world-event boxes as questions).
		if ( guiCurrentScreen == LAPTOP_SCREEN && ControlOwnerOf( pSoldier ) != LocalPlayerID() )
		{
			std::string sWhy = WideToUtf8( pSoldier->GetName() ) + " is " + PlayerName( ControlOwnerOf( pSoldier ) ) + "'s merc.";
			Log( "host: my insurance order refused: %s", sWhy.c_str() );
			ShowStatus( "%s", sWhy.c_str() );
			return TRUE;
		}
		return FALSE;
	}

	static BOOLEAN HostInsurance( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		UINT16	usID = msg.U16();
		UINT32	uiUnique = msg.U32();
		UINT32	uiLength = msg.U32();
		INT32	iShown = (INT32)msg.U32();
		SOLDIERTYPE *pSoldier = msg.OK() && usID < TOTAL_SOLDIERS ? (SOLDIERTYPE *)MercPtrs[ usID ] : NULL;
		if ( pSoldier == NULL || !pSoldier->bActive || pSoldier->bTeam != OUR_TEAM || pSoldier->uiUniqueSoldierIdValue != uiUnique )
		{
			sText = "That merc is not on the host's team.";
			return FALSE;
		}
		std::string sName = WideToUtf8( pSoldier->GetName() );
		if ( ControlOwnerOf( pSoldier ) != ubPlayer )
		{
			sText = sName + " is " + PlayerName( ControlOwnerOf( pSoldier ) ) + "'s merc.";
			return FALSE;
		}
#ifdef JA2UB
		// UB shows the insurance site only with LINK_INSURANCE (laptop.cpp: "if (gGameUBOptions.LaptopLinkInsurance == TRUE )
		// RenderInsurance();"; UB_Options.INI: LINK_INSURANCE = FALSE).
		if ( !gGameUBOptions.LaptopLinkInsurance && !gfTestSitesOpen )
		{
			sText = "The insurance site is not in this game (UB: LINK_INSURANCE is off).";
			return FALSE;
		}
#endif
		// The contract form: only insurable mercs get a form (RenderInsuranceContract: "MercIsInsurable( ID )"); its accept
		// button is enabled when "CanSoldierExtendInsuranceContract" and disabled for a dead merc
		// (EnableDisableIndividualInsuranceContractButton); HandleAcceptButton buys CalculateSoldiersInsuranceContractLength days.
		if ( IsMercDead( pSoldier->ubProfile ) || !MercIsInsurable( pSoldier ) )
		{
			sText = sName + " cannot be insured (A.I.M. mercs with two days of contract left, not captured, alive).";
			return FALSE;
		}
		if ( !CanSoldierExtendInsuranceContract( pSoldier ) )
		{
			sText = sName + "'s insurance cannot be extended now.";
			return FALSE;
		}
		INT32 iDays = CalculateSoldiersInsuranceContractLength( pSoldier );
		if ( uiLength == 0 || (INT32)uiLength > iDays )
		{
			sText = "The form offers " + std::to_string( iDays ) + " days for " + sName + " now, not " + std::to_string( uiLength ) + ".";
			return FALSE;
		}
		INT32 iCost = CalculateInsuranceContractCost( (INT32)uiLength, pSoldier->ubProfile );
		if ( iCost != iShown )
		{
			sText = sName + "'s insurance costs " + Money( iCost ) + " now, not the " + Money( iShown ) + " shown.";
			return FALSE;
		}
		BOOLEAN fNew = !pSoldier->usLifeInsurance;
		// PurchaseOrExtendInsuranceForSoldier: a new policy needs the money ("if( LaptopSaveInfo.iCurrentBalance <
		// iAmountOfMoneyTransfer )" -> INS_MLTI_NOT_ENOUGH_FUNDS, and it still adds the days: checked here first); an
		// extension is charged without a check but must cost something ("if( iAmountOfMoneyTransfer > 0 ) ... else Assert(0);").
		if ( fNew && LaptopSaveInfo.iCurrentBalance < iCost )
		{
			CHAR16 sFunds[800];
			GetInsuranceText( INS_MLTI_NOT_ENOUGH_FUNDS, sFunds );
			sText = WideToUtf8( sFunds ) + " (" + Money( iCost ) + ", balance " + Money( LaptopSaveInfo.iCurrentBalance ) + ")";
			return FALSE;
		}
		if ( !fNew && iCost <= 0 )
		{
			sText = sName + "'s insurance extension would cost nothing.";
			return FALSE;
		}
		gfHostRunsOrder = TRUE;
		PurchaseOrExtendInsuranceForSoldier( pSoldier, uiLength );
		gfHostRunsOrder = FALSE;
		StopTimeCompression();
		sText = sName + ( fNew ? " insured for " : "'s insurance extended by " ) + std::to_string( uiLength ) + " days (" + Money( iCost ) +
			"); insured days now " + std::to_string( pSoldier->iTotalLengthOfInsuranceContract ) + ".";
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Florist

	static void SendFlowers( UINT32 uiFlower, UINT16 usDestination, BOOLEAN fNextDay, UINT8 ubExtras, UINT32 uiPrice )
	{
		CoopWriter msg( COOP_MSG_CMD_FLOWERS, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U32( uiFlower );
		msg.U16( usDestination );
		msg.U8( fNextDay ? 1 : 0 );
		msg.U8( ubExtras );
		msg.U32( uiPrice );
		MapCmdsSubmit( msg, COOP_MSG_CMD_FLOWERS, "flower " + std::to_string( uiFlower ) + " to " + DestinationName( usDestination ) +
			( fNextDay ? ", next day" : "" ) + ", extras " + std::to_string( ubExtras ) + ", price shown " + Money( (INT32)uiPrice ) );
	}

	BOOLEAN FlowerOrderRequest( UINT32 uiFlower, UINT16 usDestinationID, BOOLEAN fNextDay, UINT8 ubExtras, UINT32 uiPriceShown )
	{
		if ( !ClientOn() )
			return FALSE;
		SendFlowers( uiFlower, usDestinationID, fNextDay, ubExtras, uiPriceShown );
		ShowStatus( "Co-op: the flower order went to the host ($%u).", uiPriceShown );
		return TRUE;
	}

	static BOOLEAN HostFlowers( CoopReader &msg, std::string &sText )
	{
		msg.U16();
		UINT32	uiFlower = msg.U32();
		UINT16	usDestination = msg.U16();
		BOOLEAN	fNextDay = msg.U8() ? TRUE : FALSE;
		UINT8	ubExtras = msg.U8();
		UINT32	uiShown = msg.U32();
		UINT8	ubLocation = 0;
		PDestinationStruct pDestination = msg.OK() ? Destination( usDestination, &ubLocation ) : NULL;
		if ( pDestination == NULL || uiFlower >= FLOWERS || ( ubExtras & ~0x0F ) )
		{
			sText = "The host could not read the flower order (flower " + std::to_string( uiFlower ) + ", " + DestinationName( usDestination ) + ").";
			return FALSE;
		}
		UINT32 uiPrice = FlowerOrderPrice( uiFlower, usDestination, fNextDay, ubExtras );
		if ( uiPrice != uiShown )
		{
			sText = "The flowers cost " + Money( (INT32)uiPrice ) + " now, not the " + Money( (INT32)uiShown ) + " shown.";
			return FALSE;
		}
		UINT32 uiBefore = LaptopSaveInfo.uiFlowerOrderNumber;
		FloristSendOrder( uiPrice, ubLocation, fNextDay );
		StopTimeCompression();
		sText = "Flowers sent to " + DestinationName( usDestination ) + " (" + Money( (INT32)uiPrice ) + "); order number " +
			std::to_string( uiBefore ) + " -> " + std::to_string( LaptopSaveInfo.uiFlowerOrderNumber ) + ".";
		return TRUE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host and client

	BOOLEAN SitesHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		switch ( msg.Type() )
		{
			case COOP_MSG_CMD_MERC_ACCOUNT:	return HostMercAccount( msg, sText );
			case COOP_MSG_CMD_BOBBYR_ORDER:	return HostBobbyROrder( msg, sText );
			case COOP_MSG_CMD_INSURANCE:	return HostInsurance( ubPlayer, msg, sText );
			case COOP_MSG_CMD_FLOWERS:		return HostFlowers( msg, sText );
			case COOP_MSG_CMD_AIM_CALL:		return HostAimCall( msg, sText );
			case COOP_MSG_CMD_WEBSITE:		return WebSitesHostRun( ubPlayer, msg, sText );
			case COOP_MSG_CMD_MILITIA_MAP:	return MilitiaMapHostRun( ubPlayer, msg, sText );
			case COOP_MSG_CMD_TRAVEL:		return TravelHostRun( ubPlayer, msg, sText );
		}
		sText = "Unknown order.";
		return FALSE;
	}

	// Client: a done Bobby Ray order clears the cart and leaves the order page, as the confirm graphic's click does
	// (SelectConfirmOrderRegionCallBack: "memset(&BobbyRayPurchases, 0, ...)", "guiCurrentLaptopMode = LAPTOP_MODE_BOBBY_R;").
	// A refused one keeps the cart.
	void SitesClientResult( UINT16 usCmd, UINT16 /*usID*/, BOOLEAN fDone )
	{
		if ( usCmd == COOP_MSG_CMD_WEBSITE )
			WebSitesClientResult( fDone );
		if ( usCmd != COOP_MSG_CMD_BOBBYR_ORDER )
			return;
		if ( !fDone )
		{
			gfCanAcceptOrder = TRUE;	// PurchaseBobbyOrder's hook disabled the accept button while the order was out
			return;
		}
		memset( BobbyRayPurchases, 0, sizeof(BobbyRayPurchaseStruct) * CART_LINES );
		if ( guiCurrentLaptopMode == LAPTOP_MODE_BOBBY_R_MAILORDER )
			guiCurrentLaptopMode = LAPTOP_MODE_BOBBY_R;
		Log( "client: Bobby Ray cart cleared after the host's shipment" );
	}

	void SitesStop()
	{
		gfTestSitesOpen = FALSE;
		gfHostRunsOrder = FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat aids

	static void LogStock( UINT16 usItem )
	{
		if ( LaptopSaveInfo.usInventoryListLength[ BOBBY_RAY_NEW ] == 0 )
		{
			Log( "%s: stock: %s (%u): no Bobby Ray list in this game", Side(), ItemName( usItem ).c_str(), usItem );
			return;
		}
		INT16 sSlot = GetInventorySlotForItem( LaptopSaveInfo.BobbyRayInventory, usItem, BOBBY_RAY_NEW );
		if ( sSlot < 0 )
		{
			Log( "%s: stock: %s (%u): not in the list", Side(), ItemName( usItem ).c_str(), usItem );
			return;
		}
		STORE_INVENTORY &s = LaptopSaveInfo.BobbyRayInventory[ sSlot ];
		Log( "%s: stock: %s (%u): slot %d, on hand %u, on order %u, quality %u; site %d", Side(), ItemName( usItem ).c_str(), usItem, sSlot,
			s.ubQtyOnHand, s.ubQtyOnOrder, s.ubItemQuality, LaptopSaveInfo.fBobbyRSiteCanBeAccessed );
		ShowStatus( "/stock: %s: %u on hand.", ItemName( usItem ).c_str(), s.ubQtyOnHand );
	}

	BOOLEAN SitesChatCommand( const std::string &sText )
	{
		if ( MilitiaMapChatCommand( sText ) || WebSitesChatCommand( sText ) )
			return TRUE;
		if ( sText == "/merchirable" )
		{
			UINT32 uiCount = 0;
			for ( UINT32 i = 0; i <= LaptopSaveInfo.gubLastMercIndex && i < NUM_PROFILES; i++ )
			{
				UINT8 ubProfile = GetAvailableMercIDFromMERCArray( (UINT8)i );
				if ( !MercRefusal( ubProfile ).empty() )
					continue;
				Log( "%s: merc hirable: %s (%u), up front $%d, account %u", Side(), ProfileName( ubProfile ).c_str(), ubProfile,
					MercHireUpFront( ubProfile, 0 ), LaptopSaveInfo.gubPlayersMercAccountStatus );
				uiCount++;
			}
			ShowStatus( "/merchirable: %u M.E.R.C. mercs can be hired now (see coop.log).", uiCount );
			return TRUE;
		}
		if ( sText.compare( 0, 10, "/merchire " ) == 0 )
		{
			char zName[64] = "";
			int iKit = 1;
			int n = sscanf( sText.c_str() + 10, "%63s %d", zName, &iKit );
			INT32 iProfile = n >= 1 ? ProfileByName( zName ) : -1;
			if ( iProfile < 0 || iKit < 1 || iKit > NUM_MERCSTARTINGGEAR_KITS )
				return ShowStatus( "Usage: /merchire <merc> [kit 1-%d]", NUM_MERCSTARTINGGEAR_KITS ), TRUE;
			if ( !On() )
				return ShowStatus( "/merchire: co-op is not running." ), TRUE;
			UINT8 ubProfile = (UINT8)iProfile;
			UINT8 ubKit = (UINT8)( iKit - 1 );
			// As the files page: the kit writes this side's profile (MercWeaponKitSelectionUpdate); TryToHireMERC's
			// "buy equipment" (UB: always, kit 1 being free; outside UB: when a kit was given; never for a kit bought before).
#ifdef JA2UB
			BOOLEAN fBuy = TRUE;
#else
			BOOLEAN fBuy = n >= 2;
#endif
			if ( MercKitBoughtBefore( ubProfile ) )
			{
				fBuy = FALSE;
				ubKit = 0;
			}
			MercKitChosen( ubProfile );
			MercWeaponKitApplyToProfile( ubProfile, ubKit );
			SendMercHire( ubProfile, fBuy, ubKit, MercHireUpFront( ubProfile, ubKit ) );
			return TRUE;
		}
		if ( sText == "/mercacct open" || sText == "/mercacct pay" )
		{
			if ( !On() )
				return ShowStatus( "/mercacct: co-op is not running." ), TRUE;
			if ( sText == "/mercacct open" )
				SendMercAccount( ACCOUNT_OPEN, 0, 0 );
			else
				SendMercAccount( ACCOUNT_PAY, MercOwed(), GetMercIDFromMERCArray( 0 ) );
			return TRUE;
		}
		if ( sText.compare( 0, 9, "/aimcall " ) == 0 )
		{
			char zName[64] = "", zWhat[16] = "";
			int n = sscanf( sText.c_str() + 9, "%63s %15s", zName, zWhat );
			INT32 iProfile = n == 2 ? ProfileByName( zName ) : -1;
			BOOLEAN fAnnoyed = strcmp( zWhat, "annoyed" ) == 0;
			if ( iProfile < 0 || ( !fAnnoyed && strcmp( zWhat, "message" ) != 0 ) )
				return ShowStatus( "Usage: /aimcall <merc> annoyed|message" ), TRUE;
			if ( !On() )
				return ShowStatus( "/aimcall: co-op is not running." ), TRUE;
			CoopWriter msg( COOP_MSG_CMD_AIM_CALL, NextSeq() );
			msg.U16( (UINT16)iProfile );
			msg.U8( fAnnoyed ? CALL_ANNOYED : CALL_MESSAGE );
			MapCmdsSubmit( msg, COOP_MSG_CMD_AIM_CALL, std::string( zName ) + ( fAnnoyed ? ", hung up annoyed" : ", message left" ) + " (aid)" );
			return TRUE;
		}
		if ( sText == "/sites open" )
		{
			if ( !IsHost() )
				return ShowStatus( "/sites open: host only." ), TRUE;
			LaptopSaveInfo.fBobbyRSiteCanBeAccessed = TRUE;
			gfTestSitesOpen = TRUE;
			Log( "host: /sites open: Bobby Ray's site flag on; UB's insurance link taken as on by the host's checks (test aid)" );
			ShowStatus( "/sites open: done (test aid)." );
			return TRUE;
		}
		if ( sText.compare( 0, 7, "/stock " ) == 0 )
		{
			int iItem = -1, iQty = -1;
			int n = sscanf( sText.c_str() + 7, "%d %d", &iItem, &iQty );
			if ( n < 1 || iItem <= 0 || iItem >= MAXITEMS || ( n == 2 && ( iQty < 0 || iQty > 255 ) ) )
				return ShowStatus( "Usage: /stock <item> [quantity 0-255]" ), TRUE;
			if ( n == 2 )
			{
				if ( !IsHost() )
					return ShowStatus( "/stock: only the host sets the stock." ), TRUE;
				if ( LaptopSaveInfo.usInventoryListLength[ BOBBY_RAY_NEW ] == 0 )
				{
					InitBobbyRayNewInventory();		// the list without quantities (SetupStoreInventory is not run)
					Log( "host: /stock: Bobby Ray's new list built (%u entries, every quantity 0)", LaptopSaveInfo.usInventoryListLength[ BOBBY_RAY_NEW ] );
				}
				INT16 sSlot = GetInventorySlotForItem( LaptopSaveInfo.BobbyRayInventory, (UINT16)iItem, BOBBY_RAY_NEW );
				if ( sSlot >= 0 )
				{
					LaptopSaveInfo.BobbyRayInventory[ sSlot ].ubQtyOnHand = (UINT8)iQty;
					LaptopSaveInfo.BobbyRayInventory[ sSlot ].ubItemQuality = 100;
				}
			}
			LogStock( (UINT16)iItem );
			return TRUE;
		}
		if ( sText.compare( 0, 8, "/bobbyr " ) == 0 )
		{
			int iItem = -1, iQty = 0, iSpeed = 0, iDest = FirstDestination();
			int n = sscanf( sText.c_str() + 8, "%d %d %d %d", &iItem, &iQty, &iSpeed, &iDest );
			if ( n < 2 || iItem <= 0 || iItem >= MAXITEMS || iQty < 1 || iQty > MAX_ITEMS_PER_LINE || iSpeed < 0 || iSpeed >= DELIVERY_SPEEDS || iDest < 0 )
				return ShowStatus( "Usage: /bobbyr <item> <quantity> [speed 0-2] [destination id]" ), TRUE;
			if ( !On() )
				return ShowStatus( "/bobbyr: co-op is not running." ), TRUE;
			INT16 sSlot = LaptopSaveInfo.usInventoryListLength[ BOBBY_RAY_NEW ] ? GetInventorySlotForItem( LaptopSaveInfo.BobbyRayInventory, (UINT16)iItem, BOBBY_RAY_NEW ) : -1;
			if ( sSlot < 0 || Destination( (UINT16)iDest, NULL ) == NULL )
				return ShowStatus( "/bobbyr: no stock entry for item %d or no destination %d here.", iItem, iDest ), TRUE;
			// The cart line as PurchaseBobbyRayItem makes it (new items), the total as the order page shows it.
			BobbyRayPurchaseStruct cart[ CART_LINES ];
			memset( cart, 0, sizeof(cart) );
			cart[0].usItemIndex = (UINT16)iItem;
			cart[0].ubNumberPurchased = (UINT8)iQty;
			cart[0].bItemQuality = 100;
			cart[0].usBobbyItemIndex = (UINT16)sSlot;
			cart[0].fUsed = FALSE;
			UINT32 uiSubTotal = 0, uiShipping = 0, uiWeight = 0;
			INT32 iTotal = CartTotal( cart, (UINT16)iDest, (UINT8)iSpeed, uiSubTotal, uiShipping, uiWeight );
			Log( "%s: /bobbyr: %d x %s, weight %u, %s + %s shipping = %s; on hand here %u", Side(), iQty, ItemName( (UINT16)iItem ).c_str(), uiWeight,
				Money( uiSubTotal ).c_str(), Money( uiShipping ).c_str(), Money( iTotal ).c_str(), LaptopSaveInfo.BobbyRayInventory[ sSlot ].ubQtyOnHand );
			SendBobbyROrder( cart, (UINT16)iDest, (UINT8)iSpeed, iTotal );
			return TRUE;
		}
		if ( sText.compare( 0, 8, "/insure " ) == 0 )
		{
			char zName[64] = "";
			int iDays = -1;
			int n = sscanf( sText.c_str() + 8, "%63s %d", zName, &iDays );
			SOLDIERTYPE *pSoldier = n >= 1 ? TeamMercByName( zName ) : NULL;
			if ( pSoldier == NULL )
				return ShowStatus( "Usage: /insure <merc of the team> [days]" ), TRUE;
			if ( !On() )
				return ShowStatus( "/insure: co-op is not running." ), TRUE;
			// HandleAcceptButton's length: CalculateSoldiersInsuranceContractLength.
			if ( n < 2 )
				iDays = CalculateSoldiersInsuranceContractLength( pSoldier );
			INT32 iCost = CalculateInsuranceContractCost( iDays, pSoldier->ubProfile );
			Log( "%s: /insure %s: %d days, $%d; insurable %d, can extend %d, insured %u", Side(), zName, iDays, iCost, MercIsInsurable( pSoldier ),
				CanSoldierExtendInsuranceContract( pSoldier ), pSoldier->usLifeInsurance );
			SendInsurance( pSoldier, (UINT32)( iDays < 0 ? 0 : iDays ), iCost );
			return TRUE;
		}
		if ( sText.compare( 0, 9, "/flowers " ) == 0 )
		{
			int iFlower = -1, iDest = FirstDestination(), iNext = 0, iExtras = 0;
			int n = sscanf( sText.c_str() + 9, "%d %d %d %d", &iFlower, &iDest, &iNext, &iExtras );
			if ( n < 1 || iFlower < 0 || iFlower >= FLOWERS || iDest < 0 || iExtras < 0 || iExtras > 15 || Destination( (UINT16)iDest, NULL ) == NULL )
				return ShowStatus( "Usage: /flowers <flower 0-%d> [destination id] [next day 0|1] [extras 0-15]", FLOWERS - 1 ), TRUE;
			if ( !On() )
				return ShowStatus( "/flowers: co-op is not running." ), TRUE;
			UINT32 uiPrice = FlowerOrderPrice( (UINT32)iFlower, (UINT16)iDest, iNext ? TRUE : FALSE, (UINT8)iExtras );
			Log( "%s: /flowers: flower %d to %s, price %u, order number here %u", Side(), iFlower, DestinationName( (UINT16)iDest ).c_str(), uiPrice,
				LaptopSaveInfo.uiFlowerOrderNumber );
			SendFlowers( (UINT32)iFlower, (UINT16)iDest, iNext ? TRUE : FALSE, (UINT8)iExtras, uiPrice );
			return TRUE;
		}
		return FALSE;
	}
}
