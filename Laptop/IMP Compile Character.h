#ifndef __IMP_COMPILE_H
#define __IMP_COMPILE_H

#define PLAYER_GENERATED_CHARACTER_ID 51
#define ATTITUDE_LIST_SIZE 30
#define NUMBER_OF_PLAYER_PORTRAITS 50 //16

void AddAnAttitudeToAttitudeList( INT8 bAttitude );
void CreatePlayerAttitude( void );
void CreateACharacterFromPlayerEnteredStats( void );
void CreatePlayerSkills( void );
void CreatePlayersPersonalitySkillsAndAttitude( void );
void AddAPersonalityToPersonalityList( INT8 bPersonlity );
void CreatePlayerPersonality( void );
void AddSkillToSkillList( INT8 bSkill );
void ResetSkillsAttributesAndPersonality( void );
void ResetIncrementCharacterAttributes( void );
void HandleMercStatsForChangesInFace( void );
void ClearAllSkillsList( void );

extern STR8 pPlayerSelectedFaceFileNames[ NUMBER_OF_PLAYER_PORTRAITS ];
extern STR8 pPlayerSelectedBigFaceFileNames[ NUMBER_OF_PLAYER_PORTRAITS ];

// coop: the finished values of the IMP pages. The creation (CreateACharacterFromValues,
// AddCharacterToPlayersTeamWith in IMP Confirm.cpp) reads these instead of the page globals, so the co-op host can
// create a client's IMP from its CMD_IMP without touching its own pages. The laptop's own path fills them from its
// page globals (ImpValuesFromPages) and calls the same functions.
#define IMP_VALUES_MAX_GEAR		64
typedef struct IMP_CREATE_VALUES
{
	CHAR16	zName[ 32 ];						// pFullName
	CHAR16	zNickname[ 32 ];					// pNickName
	BOOLEAN	fMale;								// fCharacterIsMale
	INT32	iHealth, iAgility, iStrength, iDexterity, iWisdom, iLeadership;	// the attribute page (iHealth ...)
	INT32	iMarksmanship, iMedical, iMechanical, iExplosives;
	INT32	iPersonality;						// disability: iChosenDisabilityTrait()
	INT32	iAttitude;							// character trait (new traits) or attitude: iChosenCharacterTrait()
	UINT16	usBackground;
	INT8	bRace, bNationality, bAppearance, bAppearanceCareLevel, bRefinement, bRefinementCareLevel;	// the prejudice page
	INT8	bHatedNationality, bHatedNationalityCareLevel, bRacist;
	UINT8	bSexist;
	UINT32	uiVoiceSet;							// iSelectedIMPVoiceSet
	INT32	iPortrait;							// iPortraitNumber
	INT8	bStartingLevel;						// StartingLevelChosen()
	BOOLEAN	fBigBody, fBadAss;					// bBigBodySelected(), bBadAssSelected()
	INT8	bSkin, bHair, bShirt, bPants;		// iChosenSkin() ...
	UINT8	ubTraits;							// the skills list (AddSelectedSkillsToSkillsList, AddSelectedMinorTraitsToSkillsList)
	INT32	iTraits[ ATTITUDE_LIST_SIZE ];
	INT32	iSkillA, iSkillB;					// old traits: the page's values, kept when the list is shorter
	BOOLEAN	fGear;								// IsIMPGearUsed(): the gear page's choice, not the random gear
	UINT8	ubGear;								// gIMPGearSelectedItems
	UINT16	usGearItem[ IMP_VALUES_MAX_GEAR ];
	UINT8	ubGearNumber[ IMP_VALUES_MAX_GEAR ];
} IMP_CREATE_VALUES;

void	ImpValuesFromPages( IMP_CREATE_VALUES *pValues );
void	CreateACharacterFromValues( const IMP_CREATE_VALUES *pValues );
void	HandleMercStatsForChangesInFaceWith( const IMP_CREATE_VALUES *pValues );
#endif
