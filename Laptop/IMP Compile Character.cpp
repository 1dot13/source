	#include "laptop.h"
	#include "CharProfile.h"
	#include "Utilities.h"
	#include "DEBUG.H"
	#include "WordWrap.h"
	#include "Encrypted File.h"
	#include "GameSettings.h"
	#include "IMPVideoObjects.h"
	#include "IMP MainPage.h"
	#include "IMP Personality Entrance.h"
	#include "IMP Skill Trait.h"
	#include "IMP Attribute Selection.h"
	#include "IMP Portraits.h"
	#include "IMP Compile Character.h"
	#include "soldier profile type.h"
	#include "Soldier Profile.h"
	#include "Animation Data.h"
	#include "random.h"
	#include "LaptopSave.h"
	// These 4 added - SANDRO
	#include "IMP Character Trait.h"
	#include "IMP Disability Trait.h"
	#include "IMP Color Choosing.h"
	#include "IMP Minor Trait.h"
	#include "IMP Voices.h"

#include "IMP Confirm.h"
#include "IMP Gear.h"				// coop: ImpValuesFromPages
#include "IMP Gear Entrance.h"

// how many times should a 'die' be rolled for skills of the same type?

#define HOW_MANY_ROLLS_FOR_SAME_SKILL_CHECK 20
#define IMP_NEED_FOR_SLEEP	7

INT32 AttitudeList[ ATTITUDE_LIST_SIZE ];
INT32 iLastElementInAttitudeList = 0;

INT32 SkillsList[ ATTITUDE_LIST_SIZE ];
INT32 BackupSkillsList[ ATTITUDE_LIST_SIZE ];
INT32 iLastElementInSkillsList = 0;

INT32 PersonalityList[ ATTITUDE_LIST_SIZE ];
INT32 iLastElementInPersonalityList = 0;

extern BOOLEAN fLoadingCharacterForPreviousImpProfile;

// positions of the face x and y for eyes and mouth for the 10 portraits

INT16 sFacePositions[ NUMBER_OF_PLAYER_PORTRAITS ][ 4 ];
/*{
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
	{0,0,0,0},
};

STR8 pPlayerSelectedFaceFileNames[ NUMBER_OF_PLAYER_PORTRAITS ]=
{
	"Faces\\200.sti",
	"Faces\\201.sti",
	"Faces\\202.sti",
	"Faces\\203.sti",
	"Faces\\204.sti",
	"Faces\\205.sti",
	"Faces\\206.sti",
	"Faces\\207.sti",
	"Faces\\208.sti",
	"Faces\\209.sti",
	"Faces\\210.sti",
	"Faces\\211.sti",
	"Faces\\212.sti",
	"Faces\\213.sti",
	"Faces\\214.sti",
	"Faces\\215.sti",
};

STR8 pPlayerSelectedBigFaceFileNames[ NUMBER_OF_PLAYER_PORTRAITS ]=
{
	"Faces\\BigFaces\\200.sti",
	"Faces\\BigFaces\\201.sti",
	"Faces\\BigFaces\\202.sti",
	"Faces\\BigFaces\\203.sti",
	"Faces\\BigFaces\\204.sti",
	"Faces\\BigFaces\\205.sti",
	"Faces\\BigFaces\\206.sti",
	"Faces\\BigFaces\\207.sti",
	"Faces\\BigFaces\\208.sti",
	"Faces\\BigFaces\\209.sti",
	"Faces\\BigFaces\\210.sti",
	"Faces\\BigFaces\\211.sti",
	"Faces\\BigFaces\\212.sti",
	"Faces\\BigFaces\\213.sti",
	"Faces\\BigFaces\\214.sti",
	"Faces\\BigFaces\\215.sti",
};
*/

// function declarations
void SelectMercFace( const IMP_CREATE_VALUES *pValues );				// coop: the values, not the page globals
void SetMercSkinAndHairColors( const IMP_CREATE_VALUES *pValues );
static void ValidateSkillsList( const IMP_CREATE_VALUES *pValues );
void CreatePlayerSkillsWith( const IMP_CREATE_VALUES *pValues, INT32 *piSkillA, INT32 *piSkillB );
BOOLEAN ShouldThisMercHaveABigBody( void );


void CreateACharacterFromPlayerEnteredStats( void )
{
	// coop: the pages' finished values (ImpValuesFromPages runs CreatePlayersPersonalitySkillsAndAttitude
	// first, as this function did), then the creation from them.
	IMP_CREATE_VALUES values;
	ImpValuesFromPages( &values );
	CreateACharacterFromValues( &values );
}

// coop: CreateACharacterFromPlayerEnteredStats's lines with the page globals replaced by the values.
void CreateACharacterFromValues( const IMP_CREATE_VALUES *pValues )
{
	LaptopSaveInfo.iIMPIndex = GetFreeIMPSlot( -1 );

	//shadooow: fixes many old values and items remaining when replacing dead/pow IMP
	gMercProfiles[LaptopSaveInfo.iIMPIndex].initialize();

	// copy over full name
	wcscpy( gMercProfiles[ LaptopSaveInfo.iIMPIndex ].zName, pValues->zName );

	// the nickname
	wcscpy( gMercProfiles[ LaptopSaveInfo.iIMPIndex ].zNickname, pValues->zNickname );

	// gender
	if ( pValues->fMale == TRUE )
	{
		// male
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bSex = MALE;
	}
	else
	{
		// female
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bSex = FEMALE;
	}
	
	// attributes
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bLifeMax		= ( INT8 )pValues->iHealth;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bLife		= ( INT8 )pValues->iHealth;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bAgility	= ( INT8 )pValues->iAgility;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bStrength	= ( INT8 )pValues->iStrength;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bDexterity	= ( INT8 )pValues->iDexterity;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bWisdom	 = ( INT8 )pValues->iWisdom;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bLeadership = ( INT8 )pValues->iLeadership;
	
		// skills
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bMarksmanship = ( INT8 )pValues->iMarksmanship;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bMedical		= ( INT8 )pValues->iMedical;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bMechanical	= ( INT8 )pValues->iMechanical;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bExplosive	= ( INT8 )pValues->iExplosives;
	
	// personality
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bDisability = ( INT8 )pValues->iPersonality;

	// attitude
	// SANDRO - decide here, if we use the default attitude or the new so called Character Trait for new traits
	if ( gGameOptions.fNewTraitSystem)
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bCharacterTrait = ( INT8 )pValues->iAttitude;
	else
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bAttitude = ( INT8 )pValues->iAttitude;

	// Flugente: background
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].usBackground = pValues->usBackground;

	// Flugente: sexism, racism etc.
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bRace							= ( INT8 )pValues->bRace;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bNationality					= ( INT8 )pValues->bNationality;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bAppearance					= ( INT8 )pValues->bAppearance;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bAppearanceCareLevel			= ( INT8 )pValues->bAppearanceCareLevel;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bRefinement					= ( INT8 )pValues->bRefinement;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bRefinementCareLevel			= ( INT8 )pValues->bRefinementCareLevel;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bHatedNationality				= ( INT8 )pValues->bHatedNationality;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bHatedNationalityCareLevel	= ( INT8 )pValues->bHatedNationalityCareLevel;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bRacist						= ( INT8 )pValues->bRacist;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bSexist						= ( UINT8 )pValues->bSexist;

	// Flugente: voice set used
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usVoiceIndex = pValues->uiVoiceSet;

	gMercProfiles[LaptopSaveInfo.iIMPIndex].Type = PROFILETYPE_IMP;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].ubNeedForSleep = IMP_NEED_FOR_SLEEP;
		
	// WDS: Advanced start 
	//gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bExpLevel = gGameExternalOptions.ubIMPStartingLevel;
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bExpLevel = pValues->bStartingLevel; // We now choose the starting level on IMP creation - SANDRO

	// set time away
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bMercStatus = 0;

	// face
	SelectMercFace( pValues );

	//  Option for badass added - SANDRO
	if (pValues->fBadAss)
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].uiBodyTypeSubFlags = 1;

	gMercProfiles[LaptopSaveInfo.iIMPIndex].usApproachFactor[0] = 100;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usApproachFactor[1] = 100;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usApproachFactor[2] = 100;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usApproachFactor[3] = 100;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].uiBlinkFrequency = 3000;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].uiExpressionFrequency = 2000;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bBuddy[0] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bBuddy[1] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bBuddy[2] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bBuddy[3] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bBuddy[4] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bLearnToLike = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bHated[0] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bHated[1] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bHated[2] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bHated[3] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bHated[4] = 255;
	gMercProfiles[LaptopSaveInfo.iIMPIndex].bLearnToHate = 255;
}

void CreatePlayerAttitude( void )
{
	// DLETED UNUSED PART OF THE CODE - SANDRO

	iAttitude =	iChosenCharacterTrait();
}


void AddAnAttitudeToAttitudeList( INT8 bAttitude )
{
	// adds an attitude to attitude list

	if( iLastElementInAttitudeList < ATTITUDE_LIST_SIZE)
	{
		// add element
		AttitudeList[ iLastElementInAttitudeList ] = ( INT32 )bAttitude;

		// increment attitude list counter
		iLastElementInAttitudeList++;
	}
}


void AddSkillToSkillList( INT8 bSkill )
{
	// adds a skill to skills list

	if( iLastElementInSkillsList < ATTITUDE_LIST_SIZE)
	{
		// add element
		SkillsList[ iLastElementInSkillsList ] = ( INT32 )bSkill;

		// increment attitude list counter
		++iLastElementInSkillsList;
	}
}

// Kaiden : Added to clear the list when first visiting the IMP homepage,
// Or for each visit there after.
void ClearAllSkillsList( void )
{
	for ( INT32 iLoop = 0; iLoop < ATTITUDE_LIST_SIZE; ++iLoop ) // SANDRO - better clear everything to be sure
	{
		SkillsList[ iLoop ] = 0;
	}

	iLastElementInSkillsList = 0;
}

void RemoveSkillFromSkillsList( INT32 iIndex )
{
	INT32		iLoop;

	// remove a skill from the index given and shorten the list
	if ( iIndex < iLastElementInSkillsList )
	{
		memset( BackupSkillsList, 0, ATTITUDE_LIST_SIZE * sizeof( INT32 ) );

		// use the backup array to create a version of the array without
		// this index
		for ( iLoop = 0; iLoop < iIndex; iLoop++ )
		{
			BackupSkillsList[ iLoop ] = SkillsList[ iLoop ];
		}
		for ( iLoop = iIndex + 1; iLoop < iLastElementInSkillsList; iLoop++ )
		{
			BackupSkillsList[ iLoop - 1 ] = SkillsList[ iLoop ];
		}
		// now copy this over to the skills list
		memcpy( SkillsList, BackupSkillsList, ATTITUDE_LIST_SIZE * sizeof( INT32 ) );

		// reduce recorded size by 1
		iLastElementInSkillsList--;
	}
}

INT32	FindSkillInSkillsList( INT32 iSkill )
{
	for ( INT32 iLoop = 0; iLoop < iLastElementInSkillsList; iLoop++ )
	{
		if ( SkillsList[ iLoop ] == iSkill )
		{
			return( iLoop );
		}
	}

	return( -1 );
}

// coop: FindSkillInSkillsList over the values' list.
static INT32 FindSkillInValues( const IMP_CREATE_VALUES *pValues, INT32 iSkill )
{
	for ( INT32 iLoop = 0; iLoop < pValues->ubTraits; iLoop++ )
	{
		if ( pValues->iTraits[ iLoop ] == iSkill )
		{
			return( iLoop );
		}
	}

	return( -1 );
}

static void ValidateSkillsList( const IMP_CREATE_VALUES *pValues )		// coop: the values' skills list
{
	INT32	iIndex;//, iValue;
	MERCPROFILESTRUCT * pProfile;

	// remove from the generated traits list any traits that don't match
	// the character's skills
	pProfile = &(gMercProfiles[ LaptopSaveInfo.iIMPIndex ]);
	if ( pProfile->bMechanical == 0 )
	{
		// without mechanical, electronics is useless
		// Electronics/Technician check - SANDRO
		if ( gGameOptions.fNewTraitSystem )
		{
			iIndex = FindSkillInValues( pValues, TECHNICIAN_NT ); 
			if ( iIndex != -1 )
				pProfile->bMechanical = 1;
		}
		else
		{
			iIndex = FindSkillInValues( pValues, ELECTRONICS_OT );
			if ( iIndex != -1 )
				pProfile->bMechanical = 1;
			
			iIndex = FindSkillInValues( pValues, LOCKPICKING_OT );
			if ( iIndex != -1 )
				pProfile->bMechanical = 1;
		}
	}

	// SANDRO - added to give 1 medical skill to doctors
	if ( pProfile->bMedical == 0 && gGameOptions.fNewTraitSystem )
	{
		// without medical, Doctor trait is useless
		iIndex = FindSkillInValues( pValues, DOCTOR_NT ); 
		if ( iIndex != -1 )
			pProfile->bMedical = 1;
	}

	// SANDRO - added to give 1 explosive skill to dmolitions
	if ( pProfile->bExplosive == 0 && gGameOptions.fNewTraitSystem )
	{
		iIndex = FindSkillInValues( pValues, DEMOLITIONS_NT ); 
		if ( iIndex != -1 )
			pProfile->bExplosive = 1;
	}

	// SANDRO - added to give 1 Leadership skill to Squadleaders
	if ( pProfile->bLeadership == 0 && gGameOptions.fNewTraitSystem )
	{
		// without medical, Doctor trait is useless
		iIndex = FindSkillInValues( pValues, SQUADLEADER_NT ); 
		if ( iIndex != -1 )
			pProfile->bLeadership = 1;
	}

	if ( pProfile->bMarksmanship == 0 )
	{
		// without marksmanship, the following traits are useless:
		// auto weapons, heavy weapons, sniper, ranger, gunslinger

		if ( gGameOptions.fNewTraitSystem ) // old/new traits - SANDRO 
		{
			iIndex = FindSkillInValues( pValues, AUTO_WEAPONS_NT );
			if( iIndex != -1 )
				pProfile->bMarksmanship = 1;

			iIndex = FindSkillInValues( pValues, HEAVY_WEAPONS_NT );
			if( iIndex != -1 )
				pProfile->bMarksmanship = 1;

			iIndex = FindSkillInValues( pValues, SNIPER_NT );
			if( iIndex != -1 )
				pProfile->bMarksmanship = 1;

			iIndex = FindSkillInValues( pValues, RANGER_NT );
			if( iIndex != -1 )
				pProfile->bMarksmanship = 1;

			iIndex = FindSkillInValues( pValues, GUNSLINGER_NT );
			if( iIndex != -1 )
				pProfile->bMarksmanship = 1;
		}
		else
		{
			iIndex = FindSkillInValues( pValues, AUTO_WEAPS_OT );
			if( iIndex != -1 )
			{
				//RemoveSkillFromSkillsList( iIndex );
				//iIndex = FindSkillInSkillsList( AUTO_WEAPS_OT );
				pProfile->bMarksmanship = 1;
			}
			iIndex = FindSkillInValues( pValues, HEAVY_WEAPS_OT );
			if( iIndex != -1 )
			{
				//RemoveSkillFromSkillsList( iIndex );
				//iIndex = FindSkillInSkillsList( HEAVY_WEAPONS_NT );
				pProfile->bMarksmanship = 1;
			}
		}
	}
}

void CreatePlayerSkills( void )
{
	// coop: the pages' values, then CreatePlayerSkillsWith (the page globals iSkillA, iSkillB get the result as before)
	IMP_CREATE_VALUES values;
	ImpValuesFromPages( &values );
	CreatePlayerSkillsWith( &values, &iSkillA, &iSkillB );
}

// coop: CreatePlayerSkills's lines over the values' skills list.
void CreatePlayerSkillsWith( const IMP_CREATE_VALUES *pValues, INT32 *piSkillA, INT32 *piSkillB )
{
	ValidateSkillsList( pValues );

	// Kaiden: This section was added in it's place:
	// SANDRO - Note: this is actually used only for old trait system
	if( pValues->ubTraits > 0 )
	{
		*piSkillA = pValues->iTraits[ 0 ];
	}
	if( pValues->ubTraits > 1 )
	{
		*piSkillB = pValues->iTraits[ 1 ];
	}
}


void AddAPersonalityToPersonalityList( INT8 bPersonlity )
{
	// CJC, Oct 26 98: prevent personality list from being generated
	// because no dialogue was written to support PC personality quotes

	// BUT we can manage this for PSYCHO okay

	//Kaiden: But we're going to try it anyway screw dialoge.
	// Commenting out the below if test

	//if ( bPersonlity != PSYCHO )
	//{
	//	return;
	//}

	// will add a persoanlity to persoanlity list
	if( iLastElementInPersonalityList < ATTITUDE_LIST_SIZE)
	{
		// add element
		PersonalityList[ iLastElementInPersonalityList ] = ( INT32 )bPersonlity;

		// increment attitude list counter
		iLastElementInPersonalityList++;
	}
}

void CreatePlayerPersonality( void )
{
	// DELETED UNUSED PART OF THE CODE - SANDRO

	iPersonality = iChosenDisabilityTrait();
}

void CreatePlayersPersonalitySkillsAndAttitude( void )
{
	// creates personality, skills and attitudes from curretly built list

	// personality
	CreatePlayerPersonality( );

	// skills are now created later after stats have been chosen
	//CreatePlayerSkills( );

	// attitude
	CreatePlayerAttitude( );
}

void ResetSkillsAttributesAndPersonality( void )
{
	// reset count of skills attributes and personality

	iLastElementInPersonalityList = 0;

	iLastElementInSkillsList = 0;

	iLastElementInAttitudeList = 0;
}

void ResetIncrementCharacterAttributes( void )
{
	// this resets any increments due to character generation

	// attributes
	iAddStrength = 0;
	iAddDexterity = 0;
	iAddWisdom = 0;
	iAddAgility = 0;
	iAddHealth = 0;
	iAddLeadership = 0;

	// skills
	iAddMarksmanship = 0;
	iAddExplosives = 0;
	iAddMedical = 0;
	iAddMechanical = 0;
}

void SelectMercFace( const IMP_CREATE_VALUES *pValues )		// coop: the values' portrait
{
/*
UINT32 cnt;
		
		for ( cnt = 0; cnt < MAX_NEW_IMP_PORTRAITS; cnt++ )
		{
			sFacePositions[ cnt ][ 0 ] = 0;
			sFacePositions[ cnt ][ 1 ] = 0;
			sFacePositions[ cnt ][ 2 ] = 0;
			sFacePositions[ cnt ][ 3 ] = 0;
		}
		*/
	// this procedure will select the approriate face for the merc and save offsets

	// grab face filename
//	strcpy( gMercProfiles[ LaptopSaveInfo.iIMPIndex ].ubUnusedFaceFileName , pPlayerSelectedFaceFileNames[ iPortraitNumber ]);

	gMercProfiles[LaptopSaveInfo.iIMPIndex].ubFaceIndex = (UINT8)pValues->iPortrait;

	// eyes
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usEyesX = sFacePositions[gIMPValues[pValues->iPortrait].uiEyeXPositions][0];
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usEyesY = sFacePositions[gIMPValues[pValues->iPortrait].uiEyeYPositions][1];

	// mouth
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usMouthX = sFacePositions[gIMPValues[pValues->iPortrait].uiMouthXPositions][2];
	gMercProfiles[LaptopSaveInfo.iIMPIndex].usMouthY = sFacePositions[gIMPValues[pValues->iPortrait].uiMouthYPositions][3];

	// now the offsets
	/*
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].ubFaceIndex = 200 + ( UINT8 )iPortraitNumber;

	// eyes
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].usEyesX = sFacePositions[ iPortraitNumber ][ 0 ];
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].usEyesY = sFacePositions[ iPortraitNumber ][ 1 ];

	// mouth
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].usMouthX = sFacePositions[ iPortraitNumber ][ 2 ];
	gMercProfiles[ LaptopSaveInfo.iIMPIndex ].usMouthY = sFacePositions[ iPortraitNumber ][ 3 ];
	*/
	// set merc skins and hair color
	SetMercSkinAndHairColors( pValues );
}

void SetMercSkinAndHairColors( const IMP_CREATE_VALUES *pValues )		// coop: the values' colours
{
	// DELETED UNUSED PART OF THE CODE - SANDRO

	// skin strings
	STR sSkinStrings[]={
		"PINKSKIN",
		"TANSKIN",
		"DARKSKIN",
		"BLACKSKIN",
	};

	// the hair colors
	STR sHairStrings[]={
		"BROWNHEAD",
		"BLACKHEAD",
		"WHITEHEAD",
		"BLONDHEAD",
		"REDHEAD",
	};

	// shirts
	STR sShirtStrings[]={
		"WHITEVEST",
		"GYELLOWSHIRT",
		"YELLOWVEST",
		"greyVEST",
		"BROWNVEST",
		"PURPLESHIRT",
		"BLUEVEST",
		"JEANVEST",
		"GREENVEST",
		"REDVEST",
		"BLACKSHIRT",
	};//shirts


	// shirts
	STR sPantStrings[]={
		"BLUEPANTS",
		"BLACKPANTS",
		"JEANPANTS",
		"TANPANTS",
		"BEIGEPANTS",
		"GREENPANTS",
	};//pants

	// DELETED UNUSED PART OF THE CODE - SANDRO

	strcpy( gMercProfiles[ LaptopSaveInfo.iIMPIndex ].HAIR, sHairStrings[ pValues->bHair ] );
	strcpy( gMercProfiles[ LaptopSaveInfo.iIMPIndex ].SKIN, sSkinStrings[ pValues->bSkin ] );
	strcpy( gMercProfiles[ LaptopSaveInfo.iIMPIndex ].PANTS, sPantStrings[ pValues->bPants ] );
	strcpy( gMercProfiles[ LaptopSaveInfo.iIMPIndex ].VEST, sShirtStrings[ pValues->bShirt ] );
}


void HandleMercStatsForChangesInFace( )
{
	// coop: the pages' values, then the same steps from them
	IMP_CREATE_VALUES values;
	ImpValuesFromPages( &values );
	HandleMercStatsForChangesInFaceWith( &values );
}

void HandleMercStatsForChangesInFaceWith( const IMP_CREATE_VALUES *pValues )
{
	if ( fLoadingCharacterForPreviousImpProfile )
	{
		return;
	}

	// coop: the skills list came with the values (ImpValuesFromPages added the selected major and minor traits as
	// this function did). The old trait pair is local: the page globals iSkillA and iSkillB are not touched.
	INT32 iSkillA = pValues->iSkillA;
	INT32 iSkillB = pValues->iSkillB;

	// now figure out skills
	CreatePlayerSkillsWith( pValues, &iSkillA, &iSkillB );

	// body type
	if ( pValues->fMale	)
	{
	// male
		// big or regular
		// Madd - don't override the skills - override the body type instead
		// this should not happen any more, we don't even offer the martial arts to big mercs - SANDRO
		//if( ShouldThisMercHaveABigBody() && iSkillA != MARTIALARTS_OT && iSkillB != MARTIALARTS_OT )
		if( pValues->fBigBody ) // still added a safety check - SANDRO
		{
			if (!gGameOptions.fNewTraitSystem) // SANDRO - traits
			{
				if (iSkillA == MARTIALARTS_OT )
					iSkillA = HANDTOHAND_OT;
				if (iSkillB == MARTIALARTS_OT )
					iSkillB = HANDTOHAND_OT;
			}

			gMercProfiles[ LaptopSaveInfo.iIMPIndex ].ubBodyType = BIGMALE;
		}
		else
		{
			gMercProfiles[ LaptopSaveInfo.iIMPIndex ].ubBodyType = REGMALE;
		}
	}
	else
	{
		// female
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].ubBodyType = REGFEMALE;

		if (!gGameOptions.fNewTraitSystem) // SANDRO - traits
		{
			if( iSkillA == MARTIALARTS_OT )
				iSkillA = HANDTOHAND_OT;
			if( iSkillB == MARTIALARTS_OT )
				iSkillB = HANDTOHAND_OT;
		}
	}

	if (gGameOptions.fNewTraitSystem)
	{
		for ( UINT8 ubCnt = 0; ubCnt < gSkillTraitValues.ubMaxNumberOfTraitsForIMP; ubCnt++ )
		{
			gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bSkillTraits[ ubCnt ] = ( INT8 )pValues->iTraits[ ubCnt ];
		}
	}
	else
	{
		// skill trait
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bSkillTraits[0] =	( INT8 )iSkillA;
		gMercProfiles[ LaptopSaveInfo.iIMPIndex ].bSkillTraits[1] = ( INT8 )iSkillB;
	}
}

BOOLEAN ShouldThisMercHaveABigBody( void )
{
	// We can now choose this ourselves - SANDRO
	return( bBigBodySelected() );
}
// coop: the IMP pages' finished values, read where the creation read the page globals. The steps
// that built values at the confirm click run here as they did there (CreatePlayersPersonalitySkillsAndAttitude in
// CreateACharacterFromPlayerEnteredStats; the skills list in HandleMercStatsForChangesInFace), not while a saved IMP
// is loaded (HandleMercStatsForChangesInFace returned at once then). The skills list's length is put back afterwards
// (only these values keep the list), so building the values twice gives the same list.
void ImpValuesFromPages( IMP_CREATE_VALUES *pValues )
{
	memset( pValues, 0, sizeof( IMP_CREATE_VALUES ) );

	INT32 iListBefore = iLastElementInSkillsList;
	if ( !fLoadingCharacterForPreviousImpProfile )
	{
		// Kaiden: Seems like as good a place as any to stash this function call to
		// ensure that these lists don't get overwritten or Nulled due to the amount
		// of changes and revisions that have been made to personalities and attitudes.
		CreatePlayersPersonalitySkillsAndAttitude();

		//add the skills (major) to the skills list
		AddSelectedSkillsToSkillsList();

		if ( gGameOptions.fNewTraitSystem ) // SANDRO - add also minor traits
			AddSelectedMinorTraitsToSkillsList();
	}
	pValues->ubTraits = (UINT8)iLastElementInSkillsList;		// at most ATTITUDE_LIST_SIZE (AddSkillToSkillList)
	memcpy( pValues->iTraits, SkillsList, sizeof( pValues->iTraits ) );
	iLastElementInSkillsList = iListBefore;

	wcsncpy( pValues->zName, pFullName, 31 );
	wcsncpy( pValues->zNickname, pNickName, 31 );
	pValues->fMale = fCharacterIsMale;
	pValues->iHealth = iHealth;
	pValues->iAgility = iAgility;
	pValues->iStrength = iStrength;
	pValues->iDexterity = iDexterity;
	pValues->iWisdom = iWisdom;
	pValues->iLeadership = iLeadership;
	pValues->iMarksmanship = iMarksmanship;
	pValues->iMedical = iMedical;
	pValues->iMechanical = iMechanical;
	pValues->iExplosives = iExplosives;
	pValues->iPersonality = iPersonality;
	pValues->iAttitude = iAttitude;
	pValues->usBackground = usBackground;
	pValues->bRace = bRace;
	pValues->bNationality = bNationality;
	pValues->bAppearance = bAppearance;
	pValues->bAppearanceCareLevel = bAppearanceCareLevel;
	pValues->bRefinement = bRefinement;
	pValues->bRefinementCareLevel = bRefinementCareLevel;
	pValues->bHatedNationality = bHatedNationality;
	pValues->bHatedNationalityCareLevel = bHatedNationalityCareLevel;
	pValues->bRacist = bRacist;
	pValues->bSexist = bSexist;
	pValues->uiVoiceSet = iSelectedIMPVoiceSet;
	pValues->iPortrait = iPortraitNumber;
	pValues->bStartingLevel = StartingLevelChosen();
	pValues->fBigBody = ShouldThisMercHaveABigBody();
	pValues->fBadAss = bBadAssSelected();
	pValues->bSkin = iChosenSkin();
	pValues->bHair = iChosenHair();
	pValues->bShirt = iChosenShirt();
	pValues->bPants = iChosenPants();
	pValues->iSkillA = iSkillA;
	pValues->iSkillB = iSkillB;
	pValues->fGear = IsIMPGearUsed();
	pValues->ubGear = IMPGearSelectedList( pValues->usGearItem, pValues->ubGearNumber, IMP_VALUES_MAX_GEAR );
}
