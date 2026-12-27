
	#include "DEBUG.H"
	#include "Sys Globals.h"

#include "XML.h"
#include "Tile Surface.h"
#include <memory>

TILE_IMAGERY				*gTileSurfaceArray[ NUMBEROFTILETYPES ];
UINT8								gbDefaultSurfaceUsed[ NUMBEROFTILETYPES ];
UINT8								gbSameAsDefaultSurfaceUsed[ NUMBEROFTILETYPES ];

TILE_IMAGERY *LoadTileSurface(	STR8	cFilename )
{
	// Add tile surface
	VOBJECT_DESC	VObjectDesc;
	HVOBJECT		hVObject;
	HIMAGE				hImage;
	SGPFILENAME						cStructureFilename;
	SGPFILENAME						cAdditionalPropertiesFilename;
	SGPFILENAME						cCommonAdditionalPropertiesFilename;
	STR										cEndOfName;
	BOOLEAN								fOk;


	hImage = CreateImage( cFilename, IMAGE_ALLDATA );
	if (hImage == NULL)
	{
		// Report error
		SET_ERROR( "Could not load tile file: %s", cFilename );
		return( NULL );
	}

	VObjectDesc.fCreateFlags = VOBJECT_CREATE_FROMHIMAGE;
	VObjectDesc.hImage = hImage;

	hVObject = CreateVideoObject( &VObjectDesc );

	if ( hVObject == NULL )
	{
		// Report error
		SET_ERROR( "Could not load tile file: %s", cFilename );
		// Video Object will set error conition.]
		DestroyImage( hImage );
		return( NULL );
	}

	// Keep the acquired resources owned while structure and XML loading can still fail.
	std::unique_ptr<image_type, decltype(&DestroyImage)> image( hImage, DestroyImage );
	std::unique_ptr<SGPVObject, decltype(&DeleteVideoObject)> video( hVObject, DeleteVideoObject );
	std::unique_ptr<STRUCTURE_FILE_REF, decltype(&FreeStructureFile)> structure( nullptr, FreeStructureFile );

	// Load structure data, if any.
	// Start by hacking the image filename into that for the structure data
	strcpy( cStructureFilename, cFilename );
	cEndOfName = strchr( cStructureFilename, '.' );
	if (cEndOfName != NULL)
	{
		cEndOfName++;
		*cEndOfName = '\0';
	}
	else
	{
		strcat( cStructureFilename, "." );
	}
	strcat( cStructureFilename, STRUCTURE_FILE_EXTENSION );
	if (FileExists( cStructureFilename ))
	{
		structure.reset( LoadStructureFile( cStructureFilename ) );
		if (!structure || hVObject->usNumberOfObjects != structure->usNumberOfStructures)
		{
			SET_ERROR(	"Structure file error: %s", cStructureFilename );
			return( NULL );
		}

		DebugMsg( TOPIC_JA2, DBG_LEVEL_3, cStructureFilename );

		fOk = AddZStripInfoToVObject( hVObject, structure.get(), FALSE, 0 );
		if (fOk == FALSE)
		{
			SET_ERROR(	"ZStrip creation error: %s", cStructureFilename );
			return( NULL );
		}

	}

	// anv: load additional tile properties, if any.
	memset(&zAdditionalTileProperties,0,sizeof(zAdditionalTileProperties));

	// Start by hacking the image filename into that for the structure data
	strcpy( cAdditionalPropertiesFilename, cFilename );
	cEndOfName = strchr( cAdditionalPropertiesFilename, '.' );
	if (cEndOfName != NULL)
	{
		cEndOfName++;
		*cEndOfName = '\0';
	}
	else
	{
		strcat( cAdditionalPropertiesFilename, "." );
	}
	strcat( cAdditionalPropertiesFilename, ADDITIONAL_TILE_PROPERTIES_EXTENSION );
	// first in /Tilesets/XX/
	if (FileExists(cAdditionalPropertiesFilename))
	{	
		DebugMsg (TOPIC_JA2,DBG_LEVEL_3,String("LoadExternalGameplayData, fileName = %s", cAdditionalPropertiesFilename));
		SGP_THROW_IFFALSE(ReadInAdditionalTileProperties(cAdditionalPropertiesFilename), cAdditionalPropertiesFilename);
	}
	else
	{
		// and if not found, then in /AdditionalProperties/
		cEndOfName = strrchr( cAdditionalPropertiesFilename, '\\' );
		sprintf( cCommonAdditionalPropertiesFilename, "TILESETS\\ADDITIONALPROPERTIES%s", cEndOfName );
		if (FileExists( cCommonAdditionalPropertiesFilename ))
		{	
			DebugMsg (TOPIC_JA2,DBG_LEVEL_3,String("LoadExternalGameplayData, fileName = %s", cAdditionalPropertiesFilename));
			SGP_THROW_IFFALSE(ReadInAdditionalTileProperties(cCommonAdditionalPropertiesFilename), cCommonAdditionalPropertiesFilename);
		}
	}


	std::unique_ptr<TILE_IMAGERY, decltype(&DeleteTileSurface)> pTileSurf(
		static_cast<TILE_IMAGERY *>( MemAlloc( sizeof( TILE_IMAGERY ) ) ), DeleteTileSurface );
	if (!pTileSurf)
		return NULL;

	memset( pTileSurf.get(), 0, sizeof( TILE_IMAGERY ) );
	pTileSurf->vo = video.release();
	pTileSurf->pStructureFileRef = structure.release();

	pTileSurf->ubTerrainID = zAdditionalTileProperties.ubTerrainID;

	pTileSurf->bWoodCamoAffinity = zAdditionalTileProperties.bWoodCamoAffinity;
	pTileSurf->bDesertCamoAffinity = zAdditionalTileProperties.bDesertCamoAffinity;
	pTileSurf->bUrbanCamoAffinity = zAdditionalTileProperties.bUrbanCamoAffinity;
	pTileSurf->bSnowCamoAffinity = zAdditionalTileProperties.bSnowCamoAffinity;

	pTileSurf->bSoundModifier = zAdditionalTileProperties.bSoundModifier;
	pTileSurf->bCamoStanceModifer = zAdditionalTileProperties.bCamoStanceModifer;
	pTileSurf->bStealthDifficultyModifer = zAdditionalTileProperties.bStealthDifficultyModifer;

	pTileSurf->bTrapBonus  = zAdditionalTileProperties.bTrapBonus;

	pTileSurf->uiAdditionalFlags = zAdditionalTileProperties.uiAdditionalFlags;

	const STRUCTURE_FILE_REF *pStructureFileRef = pTileSurf->pStructureFileRef;
	if (pStructureFileRef && pStructureFileRef->pAuxData != NULL)
	{
		pTileSurf->pAuxData = pStructureFileRef->pAuxData;
		pTileSurf->pTileLocData = pStructureFileRef->pTileLocData;
	}
	else if (hImage->uiAppDataSize == hVObject->usNumberOfObjects * sizeof( AuxObjectData ))
	{
		// Valid auxiliary data, so make a copy of it for TileSurf
		pTileSurf->pAuxData = (AuxObjectData *) MemAlloc( hImage->uiAppDataSize );
		if ( pTileSurf->pAuxData == NULL)
			return( NULL );
		memcpy( pTileSurf->pAuxData, hImage->pAppData, hImage->uiAppDataSize );
	}
	else
	{
		pTileSurf->pAuxData = NULL;
	}

	return pTileSurf.release();
}


void DeleteTileSurface( PTILE_IMAGERY	pTileSurf )
{
	// The surface owns the image copy even if a JSD exists without auxiliary data.
	if (pTileSurf->pAuxData && (!pTileSurf->pStructureFileRef ||
		pTileSurf->pAuxData != pTileSurf->pStructureFileRef->pAuxData))
	{
		MemFree( pTileSurf->pAuxData );
	}
	if ( pTileSurf->pStructureFileRef != NULL )
	{
		FreeStructureFile( pTileSurf->pStructureFileRef );
	}

	DeleteVideoObject( pTileSurf->vo );
	MemFree( pTileSurf );
}


extern void GetRootName( STR8 pDestStr, const STR8 pSrcStr );


void SetRaisedObjectFlag( STR8 cFilename, TILE_IMAGERY *pTileSurf )
{
	static const CHAR8* const raisedObjectFiles[] =
	{
		"bones",
		"bones2",
		"grass2",
		"grass3",
		"l_weed3",
		"litter",
		"miniweed",
		"sblast",
		"sweeds",
		"twigs",
		"wing"
	};

	if ( ( pTileSurf->fType >= DEBRISWOOD && pTileSurf->fType <= DEBRISWEEDS ) || pTileSurf->fType == DEBRIS2MISC || pTileSurf->fType == ANOTHERDEBRIS )
	{
		CHAR8 cRootFile[128];
		GetRootName( cRootFile, cFilename );
		for (const CHAR8* name : raisedObjectFiles)
		{
			if ( _stricmp( name, cRootFile ) == 0 )
			{
				pTileSurf->bRaisedObjectType = TRUE;
				return;
			}
		}
	}
}
