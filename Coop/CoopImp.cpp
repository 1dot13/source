#include "CoopInternal.h"
#include "CoopLog.h"

#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "types.h"
#include "CharProfile.h"
#include "email.h"
#include "finances.h"
#include "FileMan.h"
#include "Game Clock.h"
#include "GameSettings.h"
#include "GameVersion.h"
#include "history.h"
#include "IMP Confirm.h"
#include "IMP Gear.h"
#include "IMP MainPage.h"
#include "Interface.h"
#include "Item Types.h"
#include "Items.h"
#include "laptop.h"
#include "LaptopSave.h"
#include "Merc Hiring.h"
#include "Overhead.h"
#include "screenids.h"
#include "Soldier Control.h"
#include "Soldier Create.h"
#include "Soldier Profile.h"
#include "Text.h"

extern BOOLEAN	fReBuildCharacterList;		// mapscreen.cpp
extern BOOLEAN	fLoadingCharacterForPreviousImpProfile;	// IMP Confirm.cpp
void	ResetActivationStringTextBox( void );	// IMP HomePage.cpp
void	DistributeInitialGear( MERCPROFILESTRUCT *pProfile );	// IMP Confirm.cpp
INT32	GetEquippedGearCost( MERCPROFILESTRUCT *pProfile );
BOOLEAN	LoadImpCharacter( STR nickName );
extern UINT32	guiCurrentSaveGameVersion;	// SaveLoadGame.cpp
#define IMP_FILE_MAX	65536				// bytes; a file is about 8000
#define IMP_FILE_TEMP	"CoopImp.tmp"		// host: a client's file, for the engine's own reader

// IMP creation.
//
// A client builds its IMP on its own laptop pages (local UI: every page global is this side's). At the final confirm
// (BtnIMPConfirmYes, after its balance check) the hook sends the pages' finished values (IMP_CREATE_VALUES, filled by
// ImpValuesFromPages) and the price the page charges (GetProfileCost) in one CMD_IMP, and creates nothing. The host
// runs it on its map screen or laptop frame (CoopMapCmds.cpp queue): it repeats what the pages check only in their UI
// (a free IMP slot, the team size, voices, the price and the balance, and that the values are ones the pages can
// produce: name lengths, attribute ranges and points, starting level, traits, voice, portrait, body, colours, gear),
// then creates the IMP with the engine's own steps over the values (CreateACharacterFromValues,
// AddCharacterToPlayersTeamWith: the same functions the page's own path calls), never with its own page globals.
// Players are equal: both may make IMPs, paid from the shared balance; the first order wins a limited resource. The
// hiring player controls the IMP; MERC_NEW (with the profile) makes it on the clients; the creator's machine writes
// the IMP files (IMP.dat2, <nickname>.dat2: LoadImpCharacter reads them in a later game).
// Chat aids (both sides; the host's own orders go through the same queue and checks, as player 0):
//   "/imp <nickname> [male|female [gun]]" (gun: the gear page's gun and magazines) sends CMD_IMP with a fixed valid value set (the current trait system), "/imp bad"
//   a set the pages cannot produce (every attribute and skill at the maximum: more points than the page gives),
//   "/imp load <nickname> [cut]" (cut: a broken file) loads that saved IMP as the home page does (LoadImpCharacter); "/imp show <nickname>" (both) logs its profiles;
//   "/imp info" logs the free IMP slots, the price, the balance and the team size.

namespace coop
{
	static BOOLEAN	gfImpOut = FALSE;		// client: a CMD_IMP waits for the host's answer
	static BOOLEAN	gfImpCut = FALSE;		// test aid: half the file goes
	static BOOLEAN	gfImpLoad = FALSE;		// client: that order is a saved IMP's file
	static BOOLEAN	gfImpFromPage = FALSE;	// client: that order came from the confirm page (not an aid)
	static BOOLEAN	gfImpMade = FALSE;		// client: its order was done; the next own IMP's MERC_NEW writes the files

	static std::string Nick( const IMP_CREATE_VALUES &v )
	{
		return WideToUtf8( v.zNickname );
	}

	static std::string ValuesText( const IMP_CREATE_VALUES &v )
	{
		char z[600];
		std::string sTraits;
		for ( UINT8 i = 0; i < v.ubTraits && i < ATTITUDE_LIST_SIZE; i++ )
			sTraits += ( i ? " " : "" ) + std::to_string( v.iTraits[i] );
		_snprintf( z, sizeof(z), "%s ('%s', %s): hlt %d agi %d str %d dex %d wis %d ldr %d, mrk %d med %d mec %d exp %d, level %d, "
			"traits [%s] (old pair %d %d), disability %d, attitude %d, background %u, voice %u, portrait %d, big %d badass %d, "
			"colours %d/%d/%d/%d, gear %s (%u items)", Nick( v ).c_str(), WideToUtf8( v.zName ).c_str(), v.fMale ? "male" : "female",
			v.iHealth, v.iAgility, v.iStrength, v.iDexterity, v.iWisdom, v.iLeadership, v.iMarksmanship, v.iMedical, v.iMechanical,
			v.iExplosives, v.bStartingLevel, sTraits.c_str(), v.iSkillA, v.iSkillB, v.iPersonality, v.iAttitude, (UINT32)v.usBackground,
			v.uiVoiceSet, v.iPortrait, v.fBigBody ? 1 : 0, v.fBadAss ? 1 : 0, v.bSkin, v.bHair, v.bShirt, v.bPants,
			v.fGear ? "chosen" : "random", (UINT32)v.ubGear );
		z[ sizeof(z) - 1 ] = '\0';
		return z;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The message

	enum ImpOrder { IMP_ORDER_VALUES = 0, IMP_ORDER_FILE };		// the pages' values; a saved IMP's file (its bytes)

	static void WriteValues( CoopWriter &msg, const IMP_CREATE_VALUES &v, INT32 iShown )
	{
		msg.U16( 0xFFFF );		// the CMD_RESULT's first field (no profile before the creation)
		msg.U8( IMP_ORDER_VALUES );
		msg.U32( (UINT32)iShown );
		msg.Str( WideToUtf8( v.zName ), 128 );
		msg.Str( WideToUtf8( v.zNickname ), 64 );
		msg.U8( v.fMale ? 1 : 0 );
		const INT32 aiStats[10] = { v.iHealth, v.iAgility, v.iStrength, v.iDexterity, v.iWisdom, v.iLeadership, v.iMarksmanship,
			v.iMedical, v.iMechanical, v.iExplosives };
		for ( int i = 0; i < 10; i++ )
			msg.U8( (UINT8)aiStats[i] );
		msg.U8( (UINT8)v.iPersonality );
		msg.U8( (UINT8)v.iAttitude );
		msg.U16( v.usBackground );
		msg.U8( (UINT8)v.bRace );
		msg.U8( (UINT8)v.bNationality );
		msg.U8( (UINT8)v.bAppearance );
		msg.U8( (UINT8)v.bAppearanceCareLevel );
		msg.U8( (UINT8)v.bRefinement );
		msg.U8( (UINT8)v.bRefinementCareLevel );
		msg.U8( (UINT8)v.bHatedNationality );
		msg.U8( (UINT8)v.bHatedNationalityCareLevel );
		msg.U8( (UINT8)v.bRacist );
		msg.U8( v.bSexist );
		msg.U32( v.uiVoiceSet );
		msg.U32( (UINT32)v.iPortrait );
		msg.U8( (UINT8)v.bStartingLevel );
		msg.U8( v.fBigBody ? 1 : 0 );
		msg.U8( v.fBadAss ? 1 : 0 );
		msg.U8( (UINT8)v.bSkin );
		msg.U8( (UINT8)v.bHair );
		msg.U8( (UINT8)v.bShirt );
		msg.U8( (UINT8)v.bPants );
		UINT8 ubTraits = v.ubTraits < ATTITUDE_LIST_SIZE ? v.ubTraits : ATTITUDE_LIST_SIZE;
		msg.U8( ubTraits );
		for ( UINT8 i = 0; i < ubTraits; i++ )
			msg.U8( (UINT8)v.iTraits[i] );
		msg.U8( (UINT8)v.iSkillA );
		msg.U8( (UINT8)v.iSkillB );
		msg.U8( v.fGear ? 1 : 0 );
		UINT8 ubGear = v.ubGear < IMP_VALUES_MAX_GEAR ? v.ubGear : IMP_VALUES_MAX_GEAR;
		msg.U8( ubGear );
		for ( UINT8 i = 0; i < ubGear; i++ )
		{
			msg.U16( v.usGearItem[i] );
			msg.U8( v.ubGearNumber[i] );
		}
	}

	static BOOLEAN ReadValues( CoopReader &msg, IMP_CREATE_VALUES &v, INT32 &iShown )
	{
		memset( &v, 0, sizeof(v) );
		iShown = (INT32)msg.U32();
		std::wstring sName = Utf8ToWide( msg.Str( 128 ) );
		std::wstring sNick = Utf8ToWide( msg.Str( 64 ) );
		if ( sName.size() > 31 || sNick.size() > 31 )
			return FALSE;
		wcsncpy( v.zName, sName.c_str(), 31 );
		wcsncpy( v.zNickname, sNick.c_str(), 31 );
		v.fMale = msg.U8() ? TRUE : FALSE;
		INT32 *apiStats[10] = { &v.iHealth, &v.iAgility, &v.iStrength, &v.iDexterity, &v.iWisdom, &v.iLeadership, &v.iMarksmanship,
			&v.iMedical, &v.iMechanical, &v.iExplosives };
		for ( int i = 0; i < 10; i++ )
			*apiStats[i] = msg.U8();
		v.iPersonality = msg.U8();
		v.iAttitude = msg.U8();
		v.usBackground = msg.U16();
		v.bRace = (INT8)msg.U8();
		v.bNationality = (INT8)msg.U8();
		v.bAppearance = (INT8)msg.U8();
		v.bAppearanceCareLevel = (INT8)msg.U8();
		v.bRefinement = (INT8)msg.U8();
		v.bRefinementCareLevel = (INT8)msg.U8();
		v.bHatedNationality = (INT8)msg.U8();
		v.bHatedNationalityCareLevel = (INT8)msg.U8();
		v.bRacist = (INT8)msg.U8();
		v.bSexist = msg.U8();
		v.uiVoiceSet = msg.U32();
		v.iPortrait = (INT32)msg.U32();
		v.bStartingLevel = (INT8)msg.U8();
		v.fBigBody = msg.U8() ? TRUE : FALSE;
		v.fBadAss = msg.U8() ? TRUE : FALSE;
		v.bSkin = (INT8)msg.U8();
		v.bHair = (INT8)msg.U8();
		v.bShirt = (INT8)msg.U8();
		v.bPants = (INT8)msg.U8();
		v.ubTraits = msg.U8();
		if ( v.ubTraits > ATTITUDE_LIST_SIZE )
			return FALSE;
		for ( UINT8 i = 0; i < v.ubTraits; i++ )
			v.iTraits[i] = msg.U8();
		v.iSkillA = msg.U8();
		v.iSkillB = msg.U8();
		v.fGear = msg.U8() ? TRUE : FALSE;
		v.ubGear = msg.U8();
		if ( v.ubGear > IMP_VALUES_MAX_GEAR )
			return FALSE;
		for ( UINT8 i = 0; i < v.ubGear; i++ )
		{
			v.usGearItem[i] = msg.U16();
			v.ubGearNumber[i] = msg.U8();
		}
		return msg.OK();
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// The pages' rules (what a page lets a player choose; the host refuses values no page could produce)

	// The traits the skill pages add to the list (AddSelectedSkillsToSkillsList, AddSelectedMinorTraitsToSkillsList).
	static BOOLEAN NewMajor( INT32 t )	{ return ( t >= AUTO_WEAPONS_NT && t <= DOCTOR_NT ) || t == COVERT_NT; }
	static BOOLEAN NewMinor( INT32 t )	{ return ( t >= AMBIDEXTROUS_NT && t <= SCOUTING_NT ) || t == RADIO_OPERATOR_NT || t == SURVIVAL_NT; }
	static BOOLEAN OldTrait( INT32 t )	{ return t >= LOCKPICKING_OT && t <= CAMOUFLAGED_OT && t != THIEF_OT; }

	// AddItemCategoryToPossibleGear's items: in an IMP item choice list and legal (IMP Gear.cpp).
	static BOOLEAN GearChoice( UINT16 usItem )
	{
		if ( usItem == 0 || !ItemIsLegal( usItem ) )
			return FALSE;
		for ( int c = 0; c < MAX_IMP_ITEM_TYPES; c++ )
			for ( int j = 0; j < 50; j++ )
				if ( gIMPItemChoices[c].bItemNo[j] == usItem )
					return TRUE;
		return FALSE;
	}

	// The magazines the page puts into the pockets for a chosen gun (IMP Gear.cpp IMPGearDisplay: every magazine of the
	// gun's calibre and size, "Add default magazine for pockets"); they are not in the item choice lists. usItem fits one
	// of the order's guns.
	static BOOLEAN GearMagazine( const IMP_CREATE_VALUES &v, UINT16 usItem )
	{
		if ( usItem == 0 || usItem >= gMAXITEMS_READ || !( Item[ usItem ].usItemClass & IC_AMMO ) )
			return FALSE;
		const MAGTYPE &mag = Magazine[ Item[ usItem ].ubClassIndex ];
		for ( UINT8 i = 0; i < v.ubGear; i++ )
		{
			UINT16 usGun = v.usGearItem[i];
			if ( GearChoice( usGun ) && ( Item[ usGun ].usItemClass & IC_GUN ) && Weapon[ usGun ].ubCalibre == mag.ubCalibre &&
				Weapon[ usGun ].ubMagSize == mag.ubMagSize )
				return TRUE;
		}
		return FALSE;
	}

	static BOOLEAN VoiceOK( UINT32 uiVoice, BOOLEAN fMale )
	{
		// IMP Voices.cpp: the page offers "gIMPVoice[i].exists && !fCharacterIsMale == gIMPVoice[i].bSex" and takes its voiceset.
		for ( size_t i = 0; i < gIMPVoice.size(); i++ )
			if ( gIMPVoice[i].exists && !fMale == gIMPVoice[i].bSex && gIMPVoice[i].voiceset == uiVoice )
				return TRUE;
		return FALSE;
	}

	static BOOLEAN PortraitOK( INT32 iPortrait, BOOLEAN fMale )
	{
		// IMP Portraits.cpp: the page steps over "gIMPValues[i].uiIndex == i && gIMPValues[i].PortraitId != 0" (else back to
		// 0), skips "gIMPValues[i].bSex == fCharacterIsMale", and takes "iPortraitNumber = gIMPValues[iCurrentPortrait].uiIndex".
		if ( iPortrait < 0 || iPortrait >= MAX_NEW_IMP_PORTRAITS )
			return FALSE;
		if ( iPortrait != 0 && ( gIMPValues[iPortrait].uiIndex != iPortrait || gIMPValues[iPortrait].PortraitId == 0 ) )
			return FALSE;
		return gIMPValues[iPortrait].bSex != fMale;
	}

	// The points the pages give and what the values spend (IMP Attribute Selection.cpp SetAttributes, IncrementStat,
	// DecrementStat, the level buttons; IMP Skill Trait.cpp DoesPlayerHaveExtraAttibutePointsToDistributeBasedOnSkillSelection;
	// IMP Disability Trait.cpp iPlayersAttributePointsBonusForDisabilitySelected).
	static void Points( const IMP_CREATE_VALUES &v, INT32 &iSpent, INT32 &iPool )
	{
		const INT32 iMin = gGameExternalOptions.iMinAttribute;
		const INT32 iZero = gGameExternalOptions.iMaxZeroBonus;
		iSpent = v.iHealth + v.iAgility + v.iStrength + v.iDexterity + v.iWisdom;
		const INT32 aiZeroable[5] = { v.iLeadership, v.iMarksmanship, v.iMedical, v.iMechanical, v.iExplosives };
		for ( int i = 0; i < 5; i++ )
			iSpent += aiZeroable[i] == 0 ? 0 : aiZeroable[i] - iMin + iZero;
		for ( INT32 l = 2; l <= v.bStartingLevel; l++ )
			iSpent += l * gGameExternalOptions.iIMPStartingLevelCostMultiplier;
		iPool = gGameExternalOptions.iImpAttributePoints;
		if ( v.iPersonality > 0 && v.iPersonality <= NUM_DISABILITIES )
			iPool += gGameExternalOptions.iBonusPointsForDisability;
		iPool += max( 0, ( gGameOptions.fNewTraitSystem ? 3 : 2 ) - (INT32)v.ubTraits ) * gGameExternalOptions.iBonusPointsPerSkillNotTaken;
	}

	// "" when the pages could have produced the values, else why not.
	static std::string ValuesRefusal( const IMP_CREATE_VALUES &v )
	{
		const INT32 iMin = gGameExternalOptions.iMinAttribute, iMax = gGameExternalOptions.iMaxAttribute;
		char z[200];
		// The begin page: MAX_FULL_NAME 29, MAX_NICK_NAME 8, the full name must not start with a space (IMP Begin Screen.cpp).
		size_t uiName = wcslen( v.zName ), uiNick = wcslen( v.zNickname );
		if ( uiName == 0 || uiName > 29 || v.zName[0] == L' ' )
			return "The full name is not one the I.M.P. page takes (1-29 characters).";
		if ( uiNick == 0 || uiNick > 8 || v.zNickname[0] == L' ' )
			return "The nickname is not one the I.M.P. page takes (1-8 characters).";
		// The attribute page: iMinAttribute .. iMaxAttribute; only leadership and the four skills may be 0; health at least OKLIFE.
		const char *apNames[10] = { "Health", "Agility", "Strength", "Dexterity", "Wisdom", "Leadership", "Marksmanship", "Medical",
			"Mechanical", "Explosives" };
		const INT32 aiStats[10] = { v.iHealth, v.iAgility, v.iStrength, v.iDexterity, v.iWisdom, v.iLeadership, v.iMarksmanship,
			v.iMedical, v.iMechanical, v.iExplosives };
		for ( int i = 0; i < 10; i++ )
		{
			if ( ( aiStats[i] == 0 && i >= 5 ) || ( aiStats[i] >= iMin && aiStats[i] <= iMax ) )
				continue;
			_snprintf( z, sizeof(z), "%s %d is outside what the I.M.P. page allows (%d-%d%s).", apNames[i], aiStats[i], iMin, iMax, i >= 5 ? " or 0" : "" );
			z[ sizeof(z) - 1 ] = '\0';
			return z;
		}
		if ( v.iHealth < OKLIFE )
			return "Health is below what the I.M.P. page allows.";
		if ( v.bStartingLevel < 1 || v.bStartingLevel > 10 )
			return "The starting level is outside 1-10.";
		// The skill pages: new traits: at most NUMBER_OF_MAJOR_TRAITS_ALLOWED_FOR_IMP major entries (an expert counts twice,
		// CountNumSkillTraitsSelected), at most MAX_NUMBER_OF_TRAITS_FOR_IMP in all, a minor once; old traits: two at most,
		// no martial arts for women and big bodies (ShouldTraitBeSkipped).
		if ( gGameOptions.fNewTraitSystem )
		{
			UINT8 ubMajors = 0;
			for ( UINT8 i = 0; i < v.ubTraits; i++ )
			{
				INT32 t = v.iTraits[i];
				UINT8 ubSame = 0;
				for ( UINT8 j = 0; j < v.ubTraits; j++ )
					ubSame += v.iTraits[j] == t ? 1 : 0;
				if ( NewMajor( t ) )
					ubMajors++;
				if ( ( !NewMajor( t ) && !NewMinor( t ) ) || ( NewMajor( t ) && ubSame > 2 ) || ( NewMinor( t ) && ubSame > 1 ) )
					return "Trait " + std::to_string( t ) + " is not one the I.M.P. skill pages give (or too often).";
			}
			if ( ubMajors > gSkillTraitValues.ubNumberOfMajorTraitsAllowedForIMP || v.ubTraits > gSkillTraitValues.ubMaxNumberOfTraitsForIMP )
				return "More traits than the I.M.P. skill pages allow (" + std::to_string( (UINT32)v.ubTraits ) + ").";
		}
		else
		{
			if ( v.ubTraits > 2 )
				return "More traits than the I.M.P. skill page allows (" + std::to_string( (UINT32)v.ubTraits ) + ").";
			for ( UINT8 i = 0; i < v.ubTraits; i++ )
			{
				if ( !OldTrait( v.iTraits[i] ) || ( v.iTraits[i] == MARTIALARTS_OT && ( !v.fMale || v.fBigBody ) ) )
					return "Trait " + std::to_string( v.iTraits[i] ) + " is not one the I.M.P. skill page gives.";
			}
			if ( ( v.iSkillA != 0 && !OldTrait( v.iSkillA ) ) || ( v.iSkillB != 0 && !OldTrait( v.iSkillB ) ) )
				return "The old trait pair is not one the I.M.P. pages give.";
		}
		INT32 iSpent = 0, iPool = 0;
		Points( v, iSpent, iPool );
		if ( iSpent > iPool )
		{
			_snprintf( z, sizeof(z), "The attributes, skills and level need %d points; the I.M.P. pages give %d.", iSpent, iPool );
			z[ sizeof(z) - 1 ] = '\0';
			return z;
		}
		if ( v.iPersonality < 0 || v.iPersonality >= NUM_DISABILITIES )
			return "The disability is not one the I.M.P. page offers.";
		if ( v.iAttitude < 0 || v.iAttitude >= ( gGameOptions.fNewTraitSystem ? NUM_CHAR_TRAITS : NUM_ATTITUDES ) )
			return "The character trait is not one the I.M.P. page offers.";
		// The background page (IMP Background.cpp IsBackGroundAllowed: the gender flags and the alternative creation flag;
		// its trait rules are not repeated here).
		if ( v.usBackground != 0 )
		{
			if ( v.usBackground >= NUM_BACKGROUND || zBackground[ v.usBackground ].szName[0] == 0 ||
				( v.fMale && ( zBackground[ v.usBackground ].uiFlags & BACKGROUND_NO_MALE ) ) ||
				( !v.fMale && ( zBackground[ v.usBackground ].uiFlags & BACKGROUND_NO_FEMALE ) ) ||
				( !gGameExternalOptions.fAltIMPCreation && ( zBackground[ v.usBackground ].uiFlags & BACKGROUND_ALT_IMP_CREATION ) ) )
				return "The background is not one the I.M.P. page offers.";
		}
		// The prejudice page's lists (IMP Prejudice.cpp: each from 0 to its count; the hated nationality also -1).
		if ( v.bRace < 0 || v.bRace >= NUM_RACES || v.bNationality < 0 || v.bNationality >= NUM_NATIONALITIES ||
			v.bAppearance < 0 || v.bAppearance >= NUM_APPEARANCES || v.bAppearanceCareLevel < 0 || v.bAppearanceCareLevel >= NUM_CARELEVELS ||
			v.bRefinement < 0 || v.bRefinement >= NUM_REFINEMENT || v.bRefinementCareLevel < 0 || v.bRefinementCareLevel >= NUM_CARELEVELS ||
			v.bHatedNationality < -1 || v.bHatedNationality >= NUM_NATIONALITIES || v.bHatedNationalityCareLevel < 0 ||
			v.bHatedNationalityCareLevel >= NUM_CARELEVELS || v.bRacist < 0 || v.bRacist >= NUM_RACIST || v.bSexist >= NUM_SEXIST )
			return "A prejudice value is not one the I.M.P. page offers.";
		if ( !VoiceOK( v.uiVoiceSet, v.fMale ) )
			return "The voice is not one the I.M.P. page offers for that sex.";
		if ( !PortraitOK( v.iPortrait, v.fMale ) )
			return "The portrait is not one the I.M.P. page offers for that sex.";
		// The colour page: bBigBodySelected and bBadAssSelected are FALSE for women, bad ass needs the big body; iChosenSkin ...
		// return 0 .. NUMSKINS-1 (IMP Color Choosing.cpp).
		if ( ( v.fBigBody && !v.fMale ) || ( v.fBadAss && ( !v.fMale || !v.fBigBody ) ) )
			return "The body type is not one the I.M.P. page offers.";
		if ( v.bSkin < 0 || v.bSkin >= NUMSKINS || v.bHair < 0 || v.bHair >= NUMHEADS || v.bShirt < 0 || v.bShirt >= NUMSHIRTS ||
			v.bPants < 0 || v.bPants >= NUMPANTS )
			return "A colour is not one the I.M.P. page offers.";
		// The gear page: items from the IMP item choice lists, legal (AddItemCategoryToPossibleGear), and the chosen guns' magazines; at least 1 each
		// (StoreSelectedIMPGear). The page's per-trait choice of lists is not repeated here.
		if ( !v.fGear && v.ubGear != 0 )
			return "Gear items without the gear page.";
		for ( UINT8 i = 0; i < v.ubGear; i++ )
		{
			if ( ( !GearChoice( v.usGearItem[i] ) && !GearMagazine( v, v.usGearItem[i] ) ) || v.ubGearNumber[i] == 0 )
				return "Gear item " + std::to_string( (UINT32)v.usGearItem[i] ) + " is not one the I.M.P. gear page offers.";
		}
		return "";
	}

	// The price the confirm page charges for these values (BtnIMPConfirmYes: GetProfileCost( TRUE, FALSE ) with the gear
	// page's extra cost, GetIMPGearCost).
	static INT32 PriceOf( const IMP_CREATE_VALUES &v )
	{
		return GetProfileCostFor( v.fGear ? IMPGearCostOf( v.usGearItem, v.ubGearNumber, v.ubGear ) : 0, FALSE );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Client: the order

	static void SendImp( const IMP_CREATE_VALUES &v, INT32 iShown, const char *pFrom )
	{
		CoopWriter msg( COOP_MSG_CMD_IMP, NextSeq() );
		WriteValues( msg, v, iShown );
		MapCmdsSubmit( msg, COOP_MSG_CMD_IMP, ValuesText( v ) + ", price shown $" + std::to_string( iShown ) + " (" + pFrom + ")" );
	}

	BOOLEAN ImpRequest( const IMP_CREATE_VALUES *pValues, INT32 iPriceShown )
	{
		if ( !IsClient() || !SessionIsConnected() )
			return FALSE;
		if ( gfImpOut )
		{
			ShowStatus( "Co-op: your I.M.P. waits for the host's answer." );
			return TRUE;
		}
		if ( SyncHoldsCommand( "CMD_IMP" ) )
			return TRUE;
		SendImp( *pValues, iPriceShown, "the confirm page" );
		gfImpOut = TRUE;
		gfImpFromPage = TRUE;
		ShowStatus( "Co-op: your I.M.P. %s went to the host ($%d).", Nick( *pValues ).c_str(), iPriceShown );
		return TRUE;
	}

	// The file is this player's: the host has no copy. New kind (.dat2) first, then the old one, as LoadImpCharacter.
	BOOLEAN ImpLoadRequest( const char *pName )
	{
		if ( !IsClient() || !SessionIsConnected() )
			return FALSE;
		if ( gfImpOut )
			return ShowStatus( "Co-op: your I.M.P. waits for the host's answer." ), TRUE;
		if ( SyncHoldsCommand( "CMD_IMP" ) )
			return TRUE;
		std::vector<UINT8> data;
		const char *pSuffix[2] = { ".dat2", ".dat" };
		for ( int i = 0; i < 2 && data.empty(); i++ )
		{
			std::string sFile = std::string( pName ) + pSuffix[i];
			HWFILE hFile = FileOpen( (STR)sFile.c_str(), FILE_ACCESS_READ, FALSE );
			if ( !hFile )
				continue;
			UINT32 uiSize = FileGetSize( hFile ), uiRead = 0;
			if ( uiSize > 0 && uiSize <= IMP_FILE_MAX )
			{
				data.resize( uiSize );
				if ( !FileRead( hFile, &data[0], uiSize, &uiRead ) || uiRead != uiSize )
					data.clear();
			}
			FileClose( hFile );
		}
		if ( data.empty() )
		{
			Log( "client: no saved I.M.P. '%s' could be read", pName );
			ShowStatus( "Co-op: the saved I.M.P. '%s' could not be read.", pName );
			return TRUE;
		}
		if ( gfImpCut )
			data.resize( data.size() / 2 );
		CoopWriter msg( COOP_MSG_CMD_IMP, NextSeq() );
		msg.U16( 0xFFFF );
		msg.U8( IMP_ORDER_FILE );
		msg.Bytes( &data[0], (UINT32)data.size() );
		MapCmdsSubmit( msg, COOP_MSG_CMD_IMP, std::string( "the saved I.M.P. " ) + pName + ", " + std::to_string( (UINT32)data.size() ) + " bytes" );
		gfImpOut = TRUE;
		gfImpLoad = TRUE;
		ShowStatus( "Co-op: your saved I.M.P. went to the host." );
		return TRUE;
	}

	// The host's answer. Done: as the page after its own creation (BtnIMPConfirmYes: ResetCharacterStats, back to the IMP
	// home page), if the player is still on the confirm page or away from the IMP site. Refused: the values stay.
	void ImpClientResult( BOOLEAN fDone )
	{
		BOOLEAN fFromPage = gfImpFromPage;
		BOOLEAN fLoad = gfImpLoad;
		gfImpOut = FALSE;
		gfImpLoad = FALSE;
		gfImpFromPage = FALSE;
		if ( !fDone )
			return;
		if ( fLoad )		// as the home page after LoadImpCharacter; the files stay as they are
		{
			if ( guiCurrentScreen == LAPTOP_SCREEN && guiCurrentLaptopMode == LAPTOP_MODE_CHAR_PROFILE && iCurrentImpPage == IMP_HOME_PAGE )
				ResetActivationStringTextBox();
			return;
		}
		gfImpMade = TRUE;
		if ( !fFromPage )
			return;
		BOOLEAN fOnSite = guiCurrentScreen == LAPTOP_SCREEN && guiCurrentLaptopMode == LAPTOP_MODE_CHAR_PROFILE;
		if ( fOnSite && iCurrentImpPage != IMP_CONFIRM )
			return;		// the player went on to another IMP page meanwhile
		ResetCharacterStats();
		if ( fOnSite )
			fButtonPendingFlag = TRUE;
		iCurrentImpPage = IMP_HOME_PAGE;
		Log( "client: I.M.P. pages reset after the host's creation" );
	}

	// After MERC_NEW: this player's IMP just made by the host (its order was done): the IMP files are written here, as the
	// page writes them after its own creation (WriteOutCurrentImpCharacter; the portrait is the profile's ubFaceIndex).
	void ImpClientNewMerc( SOLDIERTYPE *pSoldier )
	{
		if ( !gfImpMade || pSoldier == NULL || pSoldier->ubProfile >= NUM_PROFILES )
			return;
		MERCPROFILESTRUCT &m = gMercProfiles[ pSoldier->ubProfile ];
		if ( m.Type != PROFILETYPE_IMP || ControlOwnerOf( pSoldier ) != LocalPlayerID() )
			return;
		gfImpMade = FALSE;
		WriteOutImpCharacterFilesAs( pSoldier->ubProfile, m.ubFaceIndex );
		Log( "client: I.M.P. files of %s written (IMP.dat2, %s.dat2; profile %u, portrait %u)", WideToUtf8( m.zNickname ).c_str(),
			WideToUtf8( m.zNickname ).c_str(), (UINT32)pSoldier->ubProfile, (UINT32)m.ubFaceIndex );
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Host

	// What the creation and a loaded IMP share, once it is on the team: whose it is, the results mail, the answer.
	static BOOLEAN HostNewImp( UINT8 ubPlayer, UINT8 ubProfile, INT32 iCost, const char *pHow, std::string &sText )
	{
		AddEmail( IMP_EMAIL_PROFILE_RESULTS, IMP_EMAIL_PROFILE_RESULTS_LENGTH, IMP_PROFILE_RESULTS, GetWorldTotalMin( ), LaptopSaveInfo.iIMPIndex, -1, TYPE_EMAIL_EMAIL_EDT );
		LaptopSaveInfo.sLastHiredMerc.iIdOfMerc = -1;		// as the page: no "arrives" popup for it on this side
		SOLDIERTYPE *pSoldier = FindSoldierByProfileID( ubProfile, TRUE );
		if ( pSoldier == NULL )
		{
			sText = WideToUtf8( gMercProfiles[ ubProfile ].zNickname ) + " was " + pHow + " (profile " + std::to_string( (UINT32)ubProfile ) +
				", $" + std::to_string( iCost ) + " paid) but not hired.";
			return FALSE;
		}
		ControlSetOwner( ubProfile, ubPlayer );		// the hiring player controls the IMP
		fReBuildCharacterList = TRUE;		// the host stays on its map screen: its team list is rebuilt only on entry (mapscreen.cpp)
		StopTimeCompression();
		UINT32 uiArrive = pSoldier->uiTimeSoldierWillArrive;
		char z[220];
		_snprintf( z, sizeof(z), "%s (I.M.P., profile %u) %s for $%d; arrives on day %u at %02u:%02u.",
			WideToUtf8( gMercProfiles[ ubProfile ].zNickname ).c_str(), (UINT32)ubProfile, pHow, iCost, uiArrive / 1440, ( uiArrive / 60 ) % 24, uiArrive % 60 );
		z[ sizeof(z) - 1 ] = '\0';
		sText = z;
		return TRUE;
	}

	// LoadImpCharacter's reading: the header (new kind: 9999, the version, then the profile's number), the portrait, the profile.
	static BOOLEAN ReadImpFile( INT32 &iPortrait, INT32 &iProfile, std::string &sText )
	{
		sText = "The saved I.M.P. could not be read.";
		HWFILE hFile = FileOpen( IMP_FILE_TEMP, FILE_ACCESS_READ, FALSE );
		if ( !hFile )
			return FALSE;
		UINT32 uiRead = 0;
		INT32 iSlot = 0, iVersion = SAVE_GAME_VERSION;
		BOOLEAN fOK = FileRead( hFile, &iSlot, sizeof(iSlot), &uiRead );
		bool fOld = iSlot != 9999;
		if ( fOK && !fOld )
			fOK = FileRead( hFile, &iVersion, sizeof(iVersion), &uiRead ) && FileRead( hFile, &iSlot, sizeof(iSlot), &uiRead );
		fOK = fOK && FileRead( hFile, &iPortrait, sizeof(iPortrait), &uiRead ) && iPortrait >= 0 && iPortrait < MAX_NEW_IMP_PORTRAITS;
		if ( fOK && iVersion > SAVE_GAME_VERSION )
		{
			sText = "The saved I.M.P. is from a newer version of the game.";
			fOK = FALSE;
		}
		iProfile = fOK ? GetFreeIMPSlot( iSlot ) : -1;
		if ( fOK && iProfile == -1 )
		{
			sText = "No I.M.P. slot is free.";
			fOK = FALSE;
		}
		if ( fOK )
		{
			MERCPROFILESTRUCT &m = gMercProfiles[ iProfile ];
			guiCurrentSaveGameVersion = iVersion;
			fOK = m.Load( hFile, fOld, false, false );
			if ( guiCurrentSaveGameVersion < SEPARATE_VOICESETS )
				m.usVoiceIndex = iProfile;
			if ( guiCurrentSaveGameVersion < PROFILETYPE_STORED )
				m.Type = gProfileType[ iProfile ];
			guiCurrentSaveGameVersion = SAVE_GAME_VERSION;
			// A file of another mod: its items do not exist here.
			for ( size_t i = 0; fOK && i < m.inv.size(); i++ )
				if ( m.inv[i] < 0 || m.inv[i] >= (INT32)gMAXITEMS_READ )
				{
					sText = "The saved I.M.P. has items this game does not know.";
					fOK = FALSE;
				}
			if ( fOK && ( m.Type != PROFILETYPE_IMP || m.zNickname[0] == 0 ) )
				fOK = FALSE;
		}
		FileClose( hFile );
		return fOK;
	}

	static BOOLEAN HostLoadImp( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		UINT32 uiLength = 0, uiWritten = 0;
		const UINT8 *pData = msg.Bytes( uiLength, IMP_FILE_MAX );
		if ( !msg.OK() || pData == NULL || uiLength == 0 )
		{
			sText = "The host could not read the I.M.P. order.";
			return FALSE;
		}
		if ( NumberOfMercsOnPlayerTeam() >= OUR_TEAM_SIZE_NO_VEHICLE )
		{
			sText = WideToUtf8( AimPopUpText[ AIM_MEMBER_ALREADY_HAVE_MAX_MERCS ] );
			return FALSE;
		}
		HWFILE hFile = FileOpen( IMP_FILE_TEMP, FILE_ACCESS_WRITE | FILE_CREATE_ALWAYS, FALSE );
		BOOLEAN fWritten = hFile && FileWrite( hFile, pData, uiLength, &uiWritten );
		if ( hFile )
			FileClose( hFile );
		if ( !fWritten )
		{
			FileDelete( IMP_FILE_TEMP );
			sText = "The host could not store the saved I.M.P.";
			return FALSE;
		}
		// The slot is written by the reading: any refusal after it puts the free slot back (LoadImpCharacter leaves it taken).
		std::vector<MERCPROFILESTRUCT> before( gMercProfiles, gMercProfiles + NUM_PROFILES );
		INT32 iPortrait = 0, iProfile = -1;
		BOOLEAN fOK = ReadImpFile( iPortrait, iProfile, sText );
		FileDelete( IMP_FILE_TEMP );
		if ( !fOK )
		{
			if ( iProfile != -1 )
				gMercProfiles[ iProfile ] = before[ iProfile ];
			return FALSE;
		}
		MERCPROFILESTRUCT &m = gMercProfiles[ iProfile ];
		DistributeInitialGear( &m );
		INT32 iCost = GetProfileCost( FALSE, TRUE ) + max( 0, GetEquippedGearCost( &m ) - gGameExternalOptions.iIMPProfileCost );
		if ( LaptopSaveInfo.iCurrentBalance < iCost )
		{
			sText = "The I.M.P. costs $" + std::to_string( iCost ) + "; the balance is $" + std::to_string( LaptopSaveInfo.iCurrentBalance ) + ".";
			m = before[ iProfile ];
			return FALSE;
		}
		LaptopSaveInfo.iIMPIndex = iProfile;
		AddTransactionToPlayersBook( IMP_PROFILE, 0, GetWorldTotalMin( ), -( iCost ) );
		AddHistoryToPlayersLog( HISTORY_CHARACTER_GENERATED, 0, GetWorldTotalMin( ), -1, -1 );
		IMP_CREATE_VALUES v;
		memset( &v, 0, sizeof(v) );
		v.iPortrait = iPortrait;
		v.fMale = m.bSex == MALE;
		fLoadingCharacterForPreviousImpProfile = TRUE;
		AddCharacterToPlayersTeamWith( &v );
		fLoadingCharacterForPreviousImpProfile = FALSE;
		LaptopSaveInfo.fIMPCompletedFlag = TRUE;
		return HostNewImp( ubPlayer, (UINT8)iProfile, iCost, "loaded", sText );
	}

	BOOLEAN ImpHostRun( UINT8 ubPlayer, CoopReader &msg, std::string &sText )
	{
		msg.U16();
		UINT8 ubOrder = msg.U8();
		if ( msg.OK() && ubOrder == IMP_ORDER_FILE )
			return HostLoadImp( ubPlayer, msg, sText );
		IMP_CREATE_VALUES v;
		INT32 iShown = 0;
		if ( !ReadValues( msg, v, iShown ) )
		{
			sText = "The host could not read the I.M.P. order.";
			return FALSE;
		}
		Log( "host: CMD_IMP from %s: %s, price shown $%d", PlayerName( ubPlayer ).c_str(), ValuesText( v ).c_str(), iShown );
		sText = ValuesRefusal( v );
		if ( !sText.empty() )
			return FALSE;
		// The IMP home page's checks (IMP HomePage.cpp ProcessPlayerInputActivationString: the team size, voices, a free
		// IMP slot; CreateACharacterFromValues takes GetFreeIMPSlot( -1 ) unchecked).
		if ( NumberOfMercsOnPlayerTeam() >= OUR_TEAM_SIZE_NO_VEHICLE )
		{
			sText = WideToUtf8( AimPopUpText[ AIM_MEMBER_ALREADY_HAVE_MAX_MERCS ] );
			return FALSE;
		}
		if ( gIMPVoice.empty() )
		{
			sText = "The game has no I.M.P. voices.";
			return FALSE;
		}
		if ( GetFreeIMPSlot( -1 ) == -1 )
		{
			sText = "No I.M.P. slot is free.";
			return FALSE;
		}
		// The confirm page's price and balance check (BtnIMPConfirmYes).
		INT32 iCost = PriceOf( v );
		if ( iCost != iShown )
		{
			sText = "The I.M.P. costs $" + std::to_string( iCost ) + " now, not the $" + std::to_string( iShown ) + " shown.";
			return FALSE;
		}
		if ( LaptopSaveInfo.iCurrentBalance < iCost )
		{
			sText = "The I.M.P. costs $" + std::to_string( iCost ) + "; the balance is $" + std::to_string( LaptopSaveInfo.iCurrentBalance ) + ".";
			return FALSE;
		}
		// BtnIMPConfirmYes's creation over the values (not the host's pages; no ResetCharacterStats, no page change).
		CreateACharacterFromValues( &v );
		UINT8 ubProfile = (UINT8)LaptopSaveInfo.iIMPIndex;
		LaptopSaveInfo.fIMPCompletedFlag = TRUE;
		AddTransactionToPlayersBook( IMP_PROFILE, ubProfile, GetWorldTotalMin( ), -( iCost ) );
		AddHistoryToPlayersLog( HISTORY_CHARACTER_GENERATED, 0, GetWorldTotalMin( ), -1, -1 );
		AddCharacterToPlayersTeamWith( &v );
		if ( ubPlayer == LocalPlayerID() )
			WriteOutImpCharacterFilesAs( ubProfile, v.iPortrait );		// the creator's machine writes the IMP files
		return HostNewImp( ubPlayer, ubProfile, iCost, "created", sText );
	}

	void ImpStop()
	{
		gfImpOut = FALSE;
		gfImpLoad = FALSE;
		gfImpFromPage = FALSE;
		gfImpMade = FALSE;
	}

	////////////////////////////////////////////////////////////////////////////////////////////////////////
	// Chat aids

	// A value set the pages can produce with the current options (attributes near the minimum, one major and, with the new
	// traits, one minor trait; the first voice and portrait the pages offer for that sex; the random gear).
	static BOOLEAN AidValues( IMP_CREATE_VALUES &v, const std::string &sNick, BOOLEAN fMale )
	{
		memset( &v, 0, sizeof(v) );
		std::wstring sWide = Utf8ToWide( sNick.substr( 0, 8 ) );
		wcsncpy( v.zNickname, sWide.c_str(), 8 );
		std::wstring sFull = sWide + L" Coop";
		wcsncpy( v.zName, sFull.c_str(), 29 );
		v.fMale = fMale;
		const INT32 iMin = gGameExternalOptions.iMinAttribute, iMax = gGameExternalOptions.iMaxAttribute;
		INT32 iMore = min( iMax, iMin + 15 );
		v.iHealth = max( iMore, (INT32)OKLIFE );
		v.iAgility = iMore;
		v.iStrength = iMin;
		v.iDexterity = iMore;
		v.iWisdom = iMore;
		v.iLeadership = iMin;
		v.iMarksmanship = iMore;
		v.iMedical = iMin;
		v.iMechanical = 0;
		v.iExplosives = iMin;
		v.bStartingLevel = 1;
		v.bHatedNationality = -1;
		if ( gGameOptions.fNewTraitSystem )
		{
			v.iTraits[0] = AUTO_WEAPONS_NT;
			v.iTraits[1] = ATHLETICS_NT;
			v.ubTraits = 2;
		}
		else
		{
			v.iTraits[0] = AUTO_WEAPS_OT;
			v.ubTraits = 1;
		}
		BOOLEAN fVoice = FALSE;
		for ( size_t i = 0; i < gIMPVoice.size() && !fVoice; i++ )
		{
			if ( gIMPVoice[i].exists && !fMale == gIMPVoice[i].bSex )
			{
				v.uiVoiceSet = gIMPVoice[i].voiceset;
				fVoice = TRUE;
			}
		}
		BOOLEAN fPortrait = FALSE;
		for ( INT32 i = 0; i < MAX_NEW_IMP_PORTRAITS && !fPortrait; i++ )
		{
			if ( PortraitOK( i, fMale ) )
			{
				v.iPortrait = i;
				fPortrait = TRUE;
			}
		}
		return fVoice && fPortrait;
	}

	// The gear page's choice for the first gun of the lists: the gun and two of its magazines 
	// (a client's order with magazines was refused).
	static BOOLEAN AidGear( IMP_CREATE_VALUES &v )
	{
		for ( int c = 0; c < MAX_IMP_ITEM_TYPES; c++ )
			for ( int j = 0; j < 50; j++ )
			{
				UINT16 usGun = gIMPItemChoices[c].bItemNo[j];
				if ( !GearChoice( usGun ) || !( Item[ usGun ].usItemClass & IC_GUN ) )
					continue;
				for ( UINT16 m = 0; Magazine[m].ubCalibre != NOAMMO; m++ )
					if ( Magazine[m].ubCalibre == Weapon[ usGun ].ubCalibre && Magazine[m].ubMagSize == Weapon[ usGun ].ubMagSize )
					{
						v.fGear = TRUE;
						v.ubGear = 2;
						v.usGearItem[0] = usGun;
						v.ubGearNumber[0] = 1;
						v.usGearItem[1] = MagazineClassIndexToItemType( m );
						v.ubGearNumber[1] = 2;
						return TRUE;
					}
			}
		return FALSE;
	}

	BOOLEAN ImpChatCommand( const std::string &sText )
	{
		if ( sText != "/imp" && sText.compare( 0, 5, "/imp " ) != 0 )
			return FALSE;
		const char *pSide = IsHost() ? "host" : "client";
		char zArg[64] = "", zSex[16] = "", zGear[16] = "";
		int n = sscanf( sText.c_str() + ( sText.size() > 4 ? 5 : 4 ), "%63s %15s %15s", zArg, zSex, zGear );
		std::string sArg = n >= 1 ? zArg : "";
		if ( sArg == "info" )
		{
			INT32 iFree = GetFreeIMPSlot( -1 );
			Log( "%s: imp info: %d free I.M.P. slots (first %d), price $%d, balance $%d, team %u of %d, new traits %d, voices %u",
				pSide, CountEmptyIMPSlots(), iFree, GetProfileCostFor( 0, FALSE ), LaptopSaveInfo.iCurrentBalance,
				(UINT32)NumberOfMercsOnPlayerTeam(), (INT32)OUR_TEAM_SIZE_NO_VEHICLE, gGameOptions.fNewTraitSystem ? 1 : 0, (UINT32)gIMPVoice.size() );
			ShowStatus( "/imp info: %d free I.M.P. slots, price $%d (see coop.log).", CountEmptyIMPSlots(), GetProfileCostFor( 0, FALSE ) );
			return TRUE;
		}
		if ( sArg == "load" && n >= 2 )
		{
			char zName[16];
			strcpy( zName, zSex );
			if ( !( IsHost() || IsClient() ) || !SessionIsConnected() )
				return ShowStatus( "/imp: co-op is not running." ), TRUE;
			gfImpCut = strcmp( zGear, "cut" ) == 0;
			BOOLEAN fDone = LoadImpCharacter( zName );
			gfImpCut = FALSE;
			Log( "%s: /imp load %s: %d", pSide, zName, fDone );
			return TRUE;
		}
		if ( sArg == "show" && n >= 2 )
		{
			std::wstring sWide = Utf8ToWide( zSex );
			std::string sAll;
			for ( UINT32 i = 0; i < NUM_PROFILES; i++ )
			{
				MERCPROFILESTRUCT &m = gMercProfiles[i];
				if ( m.Type != PROFILETYPE_IMP || _wcsicmp( m.zNickname, sWide.c_str() ) != 0 )
					continue;
				SOLDIERTYPE *p = FindSoldierByProfileID( (UINT8)i, TRUE );
				INT32 iItems = 0, iWorn = 0;
				for ( size_t s = 0; s < m.inv.size(); s++ )
					iItems += m.inv[s] * m.bInvNumber[s];
				for ( UINT32 s = 0; p != NULL && s < p->inv.size(); s++ )
					iWorn += p->inv[s].exists() ? p->inv[s].usItem * p->inv[s].ubNumberOfObjects : 0;
				char z[260];
				_snprintf( z, sizeof(z), " [profile %u stats %d %d %d %d %d %d %d %d %d %d level %d traits %d %d %d voice %u background %u type %u face %u items %d, merc %d owner %d carries %d]",
					i, m.bLifeMax, m.bAgility, m.bStrength, m.bDexterity, m.bWisdom, m.bLeadership, m.bMarksmanship, m.bMedical, m.bMechanical,
					m.bExplosive, m.bExpLevel, m.bSkillTraits[0], m.bSkillTraits[1], m.bSkillTraits[2], (UINT32)m.usVoiceIndex, (UINT32)m.usBackground, (UINT32)m.Type, (UINT32)m.ubFaceIndex,
					iItems, p != NULL ? (INT32)(UINT16)p->ubID : -1, p != NULL ? (INT32)ControlOwnerOf( p ) : -1, iWorn );
				z[ sizeof(z) - 1 ] = '\0';
				sAll += z;
			}
			Log( "%s: /imp show %s:%s", pSide, zSex, sAll.c_str() );
			ShowStatus( "/imp show: see the log." );
			return TRUE;
		}
		std::string sSex = n >= 2 ? zSex : "male";
		if ( sArg.empty() || ( sSex != "male" && sSex != "female" ) )
			return ShowStatus( "Usage: /imp <nickname> [male|female [gun]] | /imp bad | /imp info" ), TRUE;
		if ( !( IsHost() || IsClient() ) || !SessionIsConnected() )
			return ShowStatus( "/imp: co-op is not running." ), TRUE;
		IMP_CREATE_VALUES v;
		BOOLEAN fBad = sArg == "bad";
		if ( !AidValues( v, fBad ? "Superman" : sArg, sSex == "male" ) )
			return ShowStatus( "/imp: no voice or portrait for that sex." ), TRUE;
		if ( n >= 3 && strcmp( zGear, "gun" ) == 0 && !AidGear( v ) )
			return ShowStatus( "/imp: no gun with a magazine in the I.M.P. item lists." ), TRUE;
		if ( fBad )
		{
			// More points than the pages give: every attribute and skill at the maximum.
			INT32 *apiStats[10] = { &v.iHealth, &v.iAgility, &v.iStrength, &v.iDexterity, &v.iWisdom, &v.iLeadership, &v.iMarksmanship,
				&v.iMedical, &v.iMechanical, &v.iExplosives };
			for ( int i = 0; i < 10; i++ )
				*apiStats[i] = gGameExternalOptions.iMaxAttribute;
		}
		INT32 iSpent = 0, iPool = 0;
		Points( v, iSpent, iPool );
		Log( "%s: /imp %s: points %d of %d", pSide, sArg.c_str(), iSpent, iPool );
		if ( IsClient() )
		{
			if ( gfImpOut )
				return ShowStatus( "/imp: an I.M.P. order waits for the host's answer." ), TRUE;
			if ( SyncHoldsCommand( "CMD_IMP" ) )
				return TRUE;
			gfImpOut = TRUE;
			gfImpFromPage = FALSE;
		}
		SendImp( v, PriceOf( v ), "aid" );
		return TRUE;
	}
}
