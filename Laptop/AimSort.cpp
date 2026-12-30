	#include "laptop.h"
	#include "AimSort.h"
	#include "aim.h"
	#include "WCheck.h"
	#include "Utilities.h"
	#include "WordWrap.h"
	#include "Soldier Profile.h"
	#include "stdlib.h"
	#include "Text.h"
	#include "Multi Language Graphic Utils.h"
	#include "english.h"
	#include "sysutil.h"

//#define

#define		AIM_SORT_FONT_TITLE								FONT14ARIAL
#define		AIM_SORT_FONT_SORT_TEXT							FONT10ARIAL

#define		AIM_SORT_COLOR_SORT_TEXT						AIM_FONT_MCOLOR_WHITE
#define		AIM_SORT_SORT_BY_COLOR							146
#define		AIM_SORT_LINK_TEXT_COLOR						146

#define		AIM_SORT_GAP_BN_ICONS						60
#define		AIM_SORT_CHECKBOX_SIZE						10
#define		AIM_SORT_ON									0
#define		AIM_SORT_OFF								1

#define		AIM_SORT_TO_MUGSHOTS_X				IMAGE_OFFSET_X + 89
#define		AIM_SORT_TO_MUGSHOTS_Y				IMAGE_OFFSET_Y + 184
#define		AIM_SORT_TO_MUGSHOTS_SIZE			54

#define		AIM_SORT_TO_STATS_X					AIM_SORT_TO_MUGSHOTS_X
#define		AIM_SORT_TO_STATS_Y					AIM_SORT_TO_MUGSHOTS_Y + AIM_SORT_GAP_BN_ICONS
#define		AIM_SORT_TO_STATS_SIZE				AIM_SORT_TO_MUGSHOTS_SIZE

#define		AIM_SORT_TO_ALUMNI_X				AIM_SORT_TO_MUGSHOTS_X
#define		AIM_SORT_TO_ALUMNI_Y				AIM_SORT_TO_STATS_Y + AIM_SORT_GAP_BN_ICONS
#define		AIM_SORT_TO_ALUMNI_SIZE				AIM_SORT_TO_MUGSHOTS_SIZE

#define		AIM_SORT_AIM_MEMBER_X				AIM_SORT_SORT_BY_X
#define		AIM_SORT_AIM_MEMBER_Y					iScreenHeightOffset + 105 + LAPTOP_SCREEN_WEB_DELTA_Y
#define		AIM_SORT_AIM_MEMBER_WIDTH			AIM_SORT_SORT_BY_WIDTH

#define		AIM_SORT_SORT_BY_TEXT_X				AIM_SORT_SORT_BY_X + 9
#define		AIM_SORT_SORT_BY_TEXT_Y				AIM_SORT_SORT_BY_Y + 8

#define		AIM_SORT_ASC_DESC_WIDTH				100

#define		AIM_SORT_MUGSHOT_TEXT_X				iScreenWidthOffset + 266
#define		AIM_SORT_MUGSHOT_TEXT_Y				iScreenHeightOffset + 230 + LAPTOP_SCREEN_WEB_DELTA_Y

#define		AIM_SORT_MERC_STATS_TEXT_X			AIM_SORT_MUGSHOT_TEXT_X
#define		AIM_SORT_MERC_STATS_TEXT_Y			iScreenHeightOffset + 293 + LAPTOP_SCREEN_WEB_DELTA_Y

#define		AIM_SORT_ALUMNI_TEXT_X				AIM_SORT_MUGSHOT_TEXT_X
#define		AIM_SORT_ALUMNI_TEXT_Y				iScreenHeightOffset + 351 + LAPTOP_SCREEN_WEB_DELTA_Y

//#define		AIM_SORT_FIRST_SORT_COLUMN_GAP	22			//unused

#define		AIM_SORT_SORT_BY_X					IMAGE_OFFSET_X + 53
#define		AIM_SORT_SORT_BY_Y					IMAGE_OFFSET_Y + 96
#define		AIM_SORT_SORT_BY_WIDTH				394
#define		AIM_SORT_SORT_BY_HEIGHT				81

struct AimSortOption
{
	UINT16 x, y;
	UINT8 text;
	MOUSE_REGION region = {};
};

// Offsets are relative to the Sort By panel. The first 13 entries match QsortCompare.
static AimSortOption gAimSortOptions[] =
{
	{   9, 34, PRICE },
	{   9, 47, EXPERIENCE },
	{   9, 60, AIMMARKSMANSHIP },
	{ 105, 34, AIMMECHANICAL },
	{ 105, 47, AIMEXPLOSIVES },
	{ 105, 60, AIMMEDICAL },
	{ 201, 34, AIMHEALTH },
	{ 201, 47, AIMAGILITY },
	{ 201, 60, AIMDEXTERITY },
	{ 297, 34, AIMSTRENGTH },
	{ 297, 47, AIMLEADERSHIP },
	{ 297, 60, AIMWISDOM },
	{   9, 21, NAME },
	{ 372,  4, ASCENDING },
	{ 372, 17, DESCENDING }
};
static_assert(sizeof(gAimSortOptions) / sizeof(gAimSortOptions[0]) == AIM_DESCEND + 1, "Missing A.I.M. sort option");

UINT8 gubCurrentSortMode;
UINT8 gubCurrentListMode;

// Mouse stuff
//Clicking on To Mugshot
MOUSE_REGION	gSelectedToMugShotRegion;
void SelectToMugShotRegionCallBack(MOUSE_REGION * pRegion, INT32 iReason );

//Clicking on To Stats
MOUSE_REGION	gSelectedToStatsRegion;
void SelectToStatsRegionCallBack(MOUSE_REGION * pRegion, INT32 iReason );

//Clicking on To Archive
MOUSE_REGION	gSelectedToArchiveRegion;
void SelectToArchiveRegionCallBack(MOUSE_REGION * pRegion, INT32 iReason );

static void SelectSortBox(MOUSE_REGION* region, INT32 reason);
static void DrawSelectLight(UINT8 mode, UINT8 image);

INT32 QsortCompare( const void *pNum1, const void *pNum2);
INT32 CompareValue(const INT32 Num1, const INT32 Num2);
INT32 CompareName(const STR16 name1, const STR16 name2);
BOOLEAN SortMercArray(void);


UINT32		guiSortByBox;
UINT32		guiToAlumni;
UINT32		guiToMugShots;
UINT32		guiToStats;
UINT32		guiSelectLight;


//Hotkey Assignment
void HandleAimSortKeyBoardInput();


void GameInitAimSort()
{
	// initial sort is by name, ascending (A-Z)
	gubCurrentSortMode=12;
	gubCurrentListMode = AIM_ASCEND;
}

BOOLEAN EnterAimSort()
{
	VOBJECT_DESC	VObjectDesc;

	InitAimDefaults();

	// load the SortBy box graphic and add it
	VObjectDesc.fCreateFlags=VOBJECT_CREATE_FROMFILE;
	FilenameForBPP("LAPTOP\\SortBy.sti", VObjectDesc.ImageFile);
	CHECKF(AddVideoObject(&VObjectDesc, &guiSortByBox));

	// load the ToAlumni graphic and add it
	VObjectDesc.fCreateFlags=VOBJECT_CREATE_FROMFILE;
	GetMLGFilename( VObjectDesc.ImageFile, MLG_TOALUMNI );
	CHECKF(AddVideoObject(&VObjectDesc, &guiToAlumni));

	// load the ToMugShots graphic and add it
	VObjectDesc.fCreateFlags=VOBJECT_CREATE_FROMFILE;
	GetMLGFilename( VObjectDesc.ImageFile, MLG_TOMUGSHOTS );
	CHECKF(AddVideoObject(&VObjectDesc, &guiToMugShots));

	// load the ToStats graphic and add it
	VObjectDesc.fCreateFlags=VOBJECT_CREATE_FROMFILE;
	GetMLGFilename( VObjectDesc.ImageFile, MLG_TOSTATS );
	CHECKF(AddVideoObject(&VObjectDesc, &guiToStats));

	// load the SelectLight graphic and add it
	VObjectDesc.fCreateFlags=VOBJECT_CREATE_FROMFILE;
	FilenameForBPP("LAPTOP\\SelectLight.sti", VObjectDesc.ImageFile);
	CHECKF(AddVideoObject(&VObjectDesc, &guiSelectLight));


	//** Mouse Regions **

	//Mouse region for the ToMugShotRegion
	MSYS_DefineRegion( &gSelectedToMugShotRegion, AIM_SORT_TO_MUGSHOTS_X, AIM_SORT_TO_MUGSHOTS_Y, (AIM_SORT_TO_MUGSHOTS_X + AIM_SORT_TO_MUGSHOTS_SIZE), (AIM_SORT_TO_MUGSHOTS_Y + AIM_SORT_TO_MUGSHOTS_SIZE), MSYS_PRIORITY_HIGH,
							CURSOR_WWW, MSYS_NO_CALLBACK, SelectToMugShotRegionCallBack );

	//Mouse region for the ToStatsRegion
	MSYS_DefineRegion( &gSelectedToStatsRegion, AIM_SORT_TO_STATS_X, AIM_SORT_TO_STATS_Y, (AIM_SORT_TO_STATS_X + AIM_SORT_TO_STATS_SIZE), (AIM_SORT_TO_STATS_Y + AIM_SORT_TO_STATS_SIZE), MSYS_PRIORITY_HIGH,
							CURSOR_WWW, MSYS_NO_CALLBACK, SelectToStatsRegionCallBack );

	//Mouse region for the ToArchiveRegion
	MSYS_DefineRegion( &gSelectedToArchiveRegion, AIM_SORT_TO_ALUMNI_X, AIM_SORT_TO_ALUMNI_Y, (AIM_SORT_TO_ALUMNI_X + AIM_SORT_TO_ALUMNI_SIZE), (AIM_SORT_TO_ALUMNI_Y + AIM_SORT_TO_ALUMNI_SIZE), MSYS_PRIORITY_HIGH,
							CURSOR_WWW, MSYS_NO_CALLBACK, SelectToArchiveRegionCallBack );



	for (UINT8 mode = 0; mode <= AIM_DESCEND; ++mode)
	{
		AimSortOption& option = gAimSortOptions[mode];
		const UINT16 x = AIM_SORT_SORT_BY_X + option.x;
		const UINT16 y = AIM_SORT_SORT_BY_Y + option.y;
		const UINT16 width = StringPixLength(AimSortText[option.text], AIM_SORT_FONT_SORT_TEXT);

		// The direction labels sit to the left of their checkboxes.
		const UINT16 left = mode >= AIM_ASCEND ? x - width - 6 : x;
		const UINT16 right = x + AIM_SORT_CHECKBOX_SIZE + (mode >= AIM_ASCEND ? 0 : width);
		MSYS_DefineRegion(&option.region, left, y, right, y + AIM_SORT_CHECKBOX_SIZE,
			MSYS_PRIORITY_HIGH, MSYS_NO_CURSOR, MSYS_NO_CALLBACK, SelectSortBox);
		MSYS_SetRegionUserData(&option.region, 0, mode);
	}

	InitAimMenuBar();


	RenderAimSort();

	return( TRUE );
}

void ExitAimSort()
{
	// Sort the merc array
	SortMercArray();
	RemoveAimDefaults();

	DeleteVideoObjectFromIndex(guiSortByBox);
	DeleteVideoObjectFromIndex(guiToAlumni);
	DeleteVideoObjectFromIndex(guiToMugShots);
	DeleteVideoObjectFromIndex(guiToStats);
	DeleteVideoObjectFromIndex(guiSelectLight);

	MSYS_RemoveRegion( &gSelectedToMugShotRegion);
	MSYS_RemoveRegion( &gSelectedToStatsRegion);
	MSYS_RemoveRegion( &gSelectedToArchiveRegion);

	for (AimSortOption& option : gAimSortOptions)
		MSYS_RemoveRegion(&option.region);

	ExitAimMenuBar();

}

void HandleAimSort()
{
	HandleAimSortKeyBoardInput();
}

void RenderAimSort()
{
	HVOBJECT	hSortByHandle;
	HVOBJECT	hToAlumniHandle;
	HVOBJECT	hToMugShotHandle;
	HVOBJECT	hToStatsHandle;

	DrawAimDefaults();
	// SortBy
	GetVideoObject(&hSortByHandle, guiSortByBox);
	BltVideoObject(FRAME_BUFFER, hSortByHandle, 0,AIM_SORT_SORT_BY_X, AIM_SORT_SORT_BY_Y, VO_BLT_SRCTRANSPARENCY,NULL);

	// To MugShots
	GetVideoObject(&hToMugShotHandle, guiToMugShots);
	BltVideoObject(FRAME_BUFFER, hToMugShotHandle, 0,AIM_SORT_TO_MUGSHOTS_X, AIM_SORT_TO_MUGSHOTS_Y, VO_BLT_SRCTRANSPARENCY,NULL);

	// To stats
	GetVideoObject(&hToStatsHandle, guiToStats);
	BltVideoObject(FRAME_BUFFER, hToStatsHandle, 0,AIM_SORT_TO_STATS_X, AIM_SORT_TO_STATS_Y, VO_BLT_SRCTRANSPARENCY,NULL);

	// To Alumni
	GetVideoObject(&hToAlumniHandle, guiToAlumni);
	BltVideoObject(FRAME_BUFFER, hToAlumniHandle, 0,AIM_SORT_TO_ALUMNI_X, AIM_SORT_TO_ALUMNI_Y, VO_BLT_SRCTRANSPARENCY,NULL);


	// Draw the aim slogan under the symbol
	DisplayAimSlogan();

	//Display AIM Member text
	DrawTextToScreen(AimSortText[AIM_AIMMEMBERS], AIM_SORT_AIM_MEMBER_X, AIM_SORT_AIM_MEMBER_Y, AIM_SORT_AIM_MEMBER_WIDTH, AIM_MAINTITLE_FONT, AIM_MAINTITLE_COLOR, FONT_MCOLOR_BLACK, FALSE, CENTER_JUSTIFIED	);

	//Display sort title
	DrawTextToScreen(AimSortText[SORT_BY], AIM_SORT_SORT_BY_TEXT_X, AIM_SORT_SORT_BY_TEXT_Y, 0, AIM_SORT_FONT_TITLE, AIM_SORT_SORT_BY_COLOR, FONT_MCOLOR_BLACK, FALSE, LEFT_JUSTIFIED	);

	for (UINT8 mode = 0; mode <= AIM_DESCEND; ++mode)
	{
		const AimSortOption& option = gAimSortOptions[mode];
		const bool direction = mode >= AIM_ASCEND;
		const UINT16 x = AIM_SORT_SORT_BY_X + option.x + (direction ? -AIM_SORT_ASC_DESC_WIDTH - 4 : 13);
		const UINT16 y = AIM_SORT_SORT_BY_Y + option.y + (direction ? 1 : 2);
		DrawTextToScreen(AimSortText[option.text], x, y, direction ? AIM_SORT_ASC_DESC_WIDTH : 0,
			AIM_SORT_FONT_SORT_TEXT, AIM_SORT_COLOR_SORT_TEXT, FONT_MCOLOR_BLACK, FALSE,
			direction ? RIGHT_JUSTIFIED : LEFT_JUSTIFIED);
	}

	// Display text for the 3 icons
	DrawTextToScreen(AimSortText[MUGSHOT_INDEX], AIM_SORT_MUGSHOT_TEXT_X, AIM_SORT_MUGSHOT_TEXT_Y, 0, AIM_SORT_FONT_SORT_TEXT, AIM_SORT_LINK_TEXT_COLOR, FONT_MCOLOR_BLACK, FALSE, LEFT_JUSTIFIED	);
	DrawTextToScreen(AimSortText[MERCENARY_FILES], AIM_SORT_MERC_STATS_TEXT_X, AIM_SORT_MERC_STATS_TEXT_Y, 0, AIM_SORT_FONT_SORT_TEXT, AIM_SORT_LINK_TEXT_COLOR, FONT_MCOLOR_BLACK, FALSE, LEFT_JUSTIFIED	);
	DrawTextToScreen(AimSortText[ALUMNI_GALLERY], AIM_SORT_ALUMNI_TEXT_X, AIM_SORT_ALUMNI_TEXT_Y, 0, AIM_SORT_FONT_SORT_TEXT, AIM_SORT_LINK_TEXT_COLOR, FONT_MCOLOR_BLACK, FALSE, LEFT_JUSTIFIED	);

	for (UINT8 mode = 0; mode <= AIM_DESCEND; ++mode)
		DrawSelectLight(mode, AIM_SORT_OFF);

	// highlight checked box
	DrawSelectLight(gubCurrentSortMode, AIM_SORT_ON);
	DrawSelectLight(gubCurrentListMode, AIM_SORT_ON);

	DisableAimButton();

	MarkButtonsDirty( );

	RenderWWWProgramTitleBar( );

	InvalidateRegion(LAPTOP_SCREEN_UL_X,LAPTOP_SCREEN_WEB_UL_Y,LAPTOP_SCREEN_LR_X,LAPTOP_SCREEN_WEB_LR_Y);
}




void SelectToMugShotRegionCallBack(MOUSE_REGION * pRegion, INT32 iReason )
{
	if (iReason & MSYS_CALLBACK_REASON_INIT)
	{

	}
	else if(iReason & MSYS_CALLBACK_REASON_LBUTTON_UP)
	{
		guiCurrentLaptopMode = LAPTOP_MODE_AIM_MEMBERS_FACIAL_INDEX;
	}
	else if (iReason & MSYS_CALLBACK_REASON_RBUTTON_UP)
	{
	}
}


void SelectToStatsRegionCallBack(MOUSE_REGION * pRegion, INT32 iReason )
{
	if (iReason & MSYS_CALLBACK_REASON_INIT)
	{

	}
	else if(iReason & MSYS_CALLBACK_REASON_LBUTTON_UP)
	{
		guiCurrentLaptopMode = LAPTOP_MODE_AIM_MEMBERS;
	}
	else if (iReason & MSYS_CALLBACK_REASON_RBUTTON_UP)
	{
	}
}



void SelectToArchiveRegionCallBack(MOUSE_REGION * pRegion, INT32 iReason )
{
	if (iReason & MSYS_CALLBACK_REASON_INIT)
	{

	}
	else if(iReason & MSYS_CALLBACK_REASON_LBUTTON_UP)
	{
		guiCurrentLaptopMode = LAPTOP_MODE_AIM_MEMBERS_ARCHIVES;
	}
	else if (iReason & MSYS_CALLBACK_REASON_RBUTTON_UP)
	{
	}
}



static void SelectSortBox(MOUSE_REGION* region, INT32 reason)
{
	if ((reason & MSYS_CALLBACK_REASON_INIT) || !(reason & MSYS_CALLBACK_REASON_LBUTTON_UP))
		return;

	const UINT8 mode = static_cast<UINT8>(MSYS_GetRegionUserData(region, 0));
	UINT8& current = mode >= AIM_ASCEND ? gubCurrentListMode : gubCurrentSortMode;
	if (mode == current)
		return;

	const UINT8 previous = current;
	current = mode;
	DrawSelectLight(current, AIM_SORT_ON);
	DrawSelectLight(previous, AIM_SORT_OFF);
}

static void DrawSelectLight(UINT8 mode, UINT8 image)
{
	const AimSortOption& option = gAimSortOptions[mode];
	const UINT16 x = AIM_SORT_SORT_BY_X + option.x;
	const UINT16 y = AIM_SORT_SORT_BY_Y + option.y;
	HVOBJECT handle;
	GetVideoObject(&handle, guiSelectLight);
	BltVideoObject(FRAME_BUFFER, handle, image, x, y, VO_BLT_SRCTRANSPARENCY, NULL);
	InvalidateRegion(x, y, x + AIM_SORT_CHECKBOX_SIZE, y + AIM_SORT_CHECKBOX_SIZE);
}

BOOLEAN SortMercArray(void)
{
	qsort( (LPVOID)AimMercArray, (size_t) MAX_NUMBER_MERCS, sizeof(UINT8), QsortCompare);

	return(TRUE);
}




INT32 QsortCompare( const void *pNum1, const void *pNum2)
{
	UINT8 Num1 = *(UINT8*)pNum1;
	UINT8 Num2 = *(UINT8*)pNum2;

	switch( gubCurrentSortMode )
	{
		//Price						INT16	uiWeeklySalary
		case 0:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].uiWeeklySalary,	(INT32)gMercProfiles[Num2].uiWeeklySalary ) );
			break;
		//Experience			INT16	bExpLevel
		case 1:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bExpLevel,	(INT32)gMercProfiles[Num2].bExpLevel) );
			break;
		//Marksmanship		INT16	bMarksmanship
		case 2:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bMarksmanship,	(INT32)gMercProfiles[Num2].bMarksmanship ) );
			break;
		//Mechanical			INT16	bMechanical
		case 3:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bMechanical,	(INT32)gMercProfiles[Num2].bMechanical ) );
			break;
		//Explosives			INT16	bExplosive
		case 4:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bExplosive,	(INT32)gMercProfiles[Num2].bExplosive ) );
			break;
		//Medical					INT16	bMedical
		case 5:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bMedical,	(INT32)gMercProfiles[Num2].bMedical ) );
			break;
		//Health					INT16	bLifeMax
		case 6:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bLifeMax,	(INT32)gMercProfiles[Num2].bLifeMax ) );
			break;
		//Agility					INT16	bAgility
		case 7:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bAgility,	(INT32)gMercProfiles[Num2].bAgility ) );
			break;
		//Dexterity					INT16	bDexterity
		case 8:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bDexterity,	(INT32)gMercProfiles[Num2].bDexterity ) );
			break;
		//Strength					INT16	bStrength
		case 9:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bStrength,	(INT32)gMercProfiles[Num2].bStrength ) );
			break;
		//Leadership				INT16	bLeadership
		case 10:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bLeadership,	(INT32)gMercProfiles[Num2].bLeadership ) );
			break;
		//Wisdom					INT16	bWisdom
		case 11:
			return( CompareValue((INT32)gMercProfiles[ Num1 ].bWisdom,	(INT32)gMercProfiles[Num2].bWisdom ) );
			break;
		//Name						CHAR16	zNickname
		case 12:
			return (CompareName(gMercProfiles[Num1].zNickname, gMercProfiles[Num2].zNickname));
			break;

		default:
			Assert( 0 );
			return( 0 );
			break;
	}
}




INT32 CompareValue(const INT32 Num1, const INT32 Num2)
{
	// Ascending
	if( gubCurrentListMode == AIM_ASCEND)
	{
		if( Num1 < Num2)
			return(-1);
		else if( Num1 == Num2)
			return(0);
		else
			return(1);
	}

	// Descending
	else if( gubCurrentListMode == AIM_DESCEND )
	{
		if( Num1 > Num2)
			return(-1);
		else if( Num1 == Num2)
			return(0);
		else
			return(1);
	}

	return( 0 );
}

INT32 CompareName(const STR16 name1, const STR16 name2)
{
	INT16 result = wcscmp(name1, name2);
	if (result == 0) return 0;

	if (gubCurrentListMode == AIM_ASCEND)
	{
		return result < 0 ? -1 : 1;
	}
	else if (gubCurrentListMode == AIM_DESCEND)
	{
		return result > 0 ? -1 : 1;
	}

	return 0;
}

void HandleAimSortKeyBoardInput()
{
	InputAtom					InputEvent;

	while (DequeueSpecificEvent(&InputEvent, KEY_DOWN|KEY_UP|KEY_REPEAT))
	{//!HandleTextInput( &InputEvent ) &&
		if( InputEvent.usEvent == KEY_DOWN )
		{
			switch (InputEvent.usParam)
			{
				case BACKSPACE:
				case 'q':
					guiCurrentLaptopMode = LAPTOP_MODE_AIM;
					break;
				case 'a':
					guiCurrentLaptopMode = LAPTOP_MODE_AIM_MEMBERS_ARCHIVES;
					break;
				case 'f':
					guiCurrentLaptopMode = LAPTOP_MODE_AIM_MEMBERS;
					break;
				case ENTER:
				case 'e':
				case 'm':
					guiCurrentLaptopMode = LAPTOP_MODE_AIM_MEMBERS_FACIAL_INDEX;
					break;
				default:
					HandleKeyBoardShortCutsForLapTop( InputEvent.usEvent, InputEvent.usParam, InputEvent.usKeyState );
					break;
			}
		}
	}
}
