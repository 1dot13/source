
	#include "WorldDat.h"
	#include "Sys Globals.h"
	#include "Tile Surface.h"
	#include "DEBUG.H"

#include <cstring>
#include <utility>
#include <vfs/Core/vfs.h>
#include <vfs/Core/vfs_file_raii.h>
#include "XML_TileSet.hpp"
#include "XMLWriter.h"

void ExportTilesets(vfs::Path const& filename);

// THIS FILE CONTAINS DEFINITIONS FOR TILESET FILES

void SetTilesetThreeTerrainValues();
void SetTilesetFourTerrainValues();

// Snap: This global gives the number of tilesets in JA2SET.DAT
// It is properly initialized in InitEngineTilesets,
// where it is read from JA2SET.DAT header.
UINT8 gubNumSets = MAX_TILESETS;

TILESET	gTilesets[ MAX_TILESETS ];

namespace
{
	// Both direct loading and first-run XML export use the same JA2SET.DAT layout.
	struct BinaryTilesetReader
	{
		HWFILE file = FileOpen( "BINARYDATA\\JA2SET.DAT", FILE_ACCESS_READ, FALSE );
		UINT8 numSets;
		UINT32 numFiles;
		CHAR8 name[32];
		UINT8 ambientID;
		CHAR8 files[NUMBEROFTILETYPES][32];

		BinaryTilesetReader() = default;
		BinaryTilesetReader( const BinaryTilesetReader& ) = delete;
		BinaryTilesetReader& operator=( const BinaryTilesetReader& ) = delete;

		void Close()
		{
			// FileClose can throw. Never retry a failed close during unwinding.
			if ( file )
				FileClose( std::exchange( file, 0 ) );
		}

		~BinaryTilesetReader() noexcept
		{
			// Early exit after a load error. Preserve the original failure.
			try
			{
				Close();
			}
			catch ( ... )
			{
				DebugMsg( TOPIC_JA2, DBG_LEVEL_3, "Cannot close tileset data after a load error" );
			}
		}

		bool ReadHeader()
		{
			return FileRead( file, &numSets, sizeof( numSets ), NULL ) &&
				FileRead( file, &numFiles, sizeof( numFiles ), NULL );
		}

		bool HasExpectedSlots() const
		{
			return numFiles == giNumberOfTileTypes && numFiles <= NUMBEROFTILETYPES;
		}

		bool ReadSet()
		{
			// Slot names are consecutive fixed-width fields, including empty slots.
			if ( !FileRead( file, name, sizeof( name ), NULL ) ||
				!FileRead( file, &ambientID, sizeof( ambientID ), NULL ) ||
				!FileRead( file, files, numFiles * sizeof( files[0] ), NULL ) )
				return false;

			if ( !memchr( name, '\0', sizeof( name ) ) )
				return false;
			for ( UINT32 i = 0; i < numFiles; ++i )
			{
				if ( !memchr( files[i], '\0', sizeof( files[i] ) ) )
					return false;
			}
			return true;
		}
	};
}

void InitEngineTilesets( )
{
	if(gGameExternalOptions.fUseXmlTileSets)
	{
		const vfs::Path tileset_filename(L"Ja2Set.dat.xml");
		if(!getVFS()->fileExists(tileset_filename))
		{
			SGP_TRYCATCH_RETHROW( ExportTilesets(tileset_filename), L"Could not export tileset XML file");
		}
		vfs::tReadableFile* file = getVFS()->getReadFile(tileset_filename);
		SGP_THROW_IFFALSE(file, 
			_BS(L"File '") << tileset_filename << L"' does not exist and could not be created" << _BS::wget);

		CTilesetReader tileset_reader(gTilesets);
		xml_auto::TGenericXMLParser<CTilesetReader> pars(&tileset_reader,NULL);
		
		SGP_TRYCATCH_RETHROW( pars.parseFile(file),
			_BS(L"Parser Error in file : ") << file->getPath() << _BS::wget );
	}
	else
	{
		BinaryTilesetReader input;
		if ( !input.file )
		{
			SET_ERROR( "Cannot open tileset data file" );
			return;
		}
		if ( !input.ReadHeader() )
		{
			SET_ERROR( "Cannot read tileset header" );
			return;
		}
		if ( !input.HasExpectedSlots() )
		{
			SET_ERROR( "Number of tileset slots in code does not match data file" );
			return;
		}

		for ( UINT32 i = 0; i < input.numSets; ++i )
		{
			if ( !input.ReadSet() )
			{
				SET_ERROR( "Cannot read tileset %u", i );
				return;
			}
			TILESET& set = gTilesets[i];
			swprintf( set.zName, L"%S", input.name );
			set.ubAmbientID = input.ambientID;
			for ( UINT32 slot = 0; slot < input.numFiles; ++slot )
				strcpy( set.TileSurfaceFilenames[slot], input.files[slot] );
		}
		input.Close();
		gubNumSets = input.numSets;
	}

	#ifdef JA2UBMAPS
	gTilesets[ TLS_CAVES_1 ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetTwoTerrainValues;
	gTilesets[ TLS_AIRSTRIP ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_DEAD_AIRSTRIP ].MovementCostFnc		= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TEMP_14 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TEMP_18 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TEMP_19 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TEMP_26 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TEMP_27 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TEMP_28 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TEMP_29 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_TROPICAL_1 ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetFourTerrainValues;
	gTilesets[ TEMP_20 ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetFourTerrainValues;
	#else
	// SET CALLBACK FUNTIONS!!!!!!!!!!!!!
	gTilesets[ TLS_CAVES_1 ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetTwoTerrainValues;
	gTilesets[ TLS_AIRSTRIP ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_DEAD_AIRSTRIP ].MovementCostFnc		= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_PALACE ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_BALIME ].MovementCostFnc				= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_BALIME_MUSEUM ].MovementCostFnc		= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_QUEENS_TROPICAL ].MovementCostFnc	= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_MEDUNA_INNER_TOWN ].MovementCostFnc	= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_QUEENS_SAM ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;
	gTilesets[ TLS_QUEENS_AIRPORT ].MovementCostFnc		= (TILESET_CALLBACK)SetTilesetThreeTerrainValues;

	gTilesets[ TLS_TROPICAL_1 ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetFourTerrainValues;
	gTilesets[ TLS_DESERT_SAM ].MovementCostFnc			= (TILESET_CALLBACK)SetTilesetFourTerrainValues;
	#endif
}

void ExportTilesets(vfs::Path const& filename)
{
	BinaryTilesetReader input;
	SGP_THROW_IFFALSE( input.file, L"Cannot open tileset data file" );
	SGP_THROW_IFFALSE( input.ReadHeader(), L"Cannot read tileset header" );
	SGP_THROW_IFFALSE( input.HasExpectedSlots(), L"Number of tileset slots in code does not match data file" );

	XMLWriter xmlw;
	xmlw.openNode( "JA2SET" );
	xmlw.addAttributeToNextValue( "numTilesets", (int)input.numSets );
	xmlw.addAttributeToNextValue( "numFiles", (int)input.numFiles );
	xmlw.openNode( "tilesets" );

	for ( UINT32 i = 0; i < input.numSets; ++i )
	{
		SGP_THROW_IFFALSE( input.ReadSet(), L"Cannot read tileset" );
		xmlw.addAttributeToNextValue( "index", (int)i );
		xmlw.openNode( "Tileset" );
		xmlw.addValue( "Name", std::string( input.name ) );
		xmlw.addValue( "AmbientID", (int)input.ambientID );
		xmlw.openNode( "Files" );

		for ( UINT32 slot = 0; slot < input.numFiles; ++slot )
		{
			const CHAR8* name = input.files[slot];
			if ( name[0] != '\0' )
			{
				xmlw.addAttributeToNextValue( "index", (int)slot );
				xmlw.addValue( "file", std::string( name ) );
			}
			strcpy( gTilesets[i].TileSurfaceFilenames[slot], name );
		}
		xmlw.closeNode(); // Files
		xmlw.closeNode(); // Tileset
	}
	xmlw.closeNode(); // tilesets
	xmlw.closeNode(); // JA2SET
	input.Close();
	xmlw.writeToFile( filename );
}

void SetTilesetOneTerrainValues( )
{
		// FIRST TEXUTRES
		gTileSurfaceArray[ FIRSTTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ SECONDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ THIRDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FOURTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FIFTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SIXTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SEVENTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ REGWATERTEXTURE ]->ubTerrainID = LOW_WATER;
		gTileSurfaceArray[ DEEPWATERTEXTURE ]->ubTerrainID = DEEP_WATER;

		// NOW ROADS
		gTileSurfaceArray[ FIRSTROAD ]->ubTerrainID = DIRT_ROAD;
		gTileSurfaceArray[ ROADPIECES ]->ubTerrainID = DIRT_ROAD;

		// NOW FLOORS
		gTileSurfaceArray[ FIRSTFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ SECONDFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ THIRDFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ FOURTHFLOOR ]->ubTerrainID = FLAT_FLOOR;

		// NOW ANY TERRAIN MODIFYING DEBRIS

}


void SetTilesetTwoTerrainValues( )
{
		// FIRST TEXUTRES
		gTileSurfaceArray[ FIRSTTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ SECONDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ THIRDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FOURTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FIFTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SIXTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SEVENTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ REGWATERTEXTURE ]->ubTerrainID = LOW_WATER;
		gTileSurfaceArray[ DEEPWATERTEXTURE ]->ubTerrainID = DEEP_WATER;

		// NOW ROADS
		gTileSurfaceArray[ FIRSTROAD ]->ubTerrainID = DIRT_ROAD;
		gTileSurfaceArray[ ROADPIECES ]->ubTerrainID = DIRT_ROAD;


		// NOW FLOORS
		gTileSurfaceArray[ FIRSTFLOOR ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ SECONDFLOOR ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ THIRDFLOOR ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FOURTHFLOOR ]->ubTerrainID = FLAT_GROUND;

}


void SetTilesetThreeTerrainValues( )
{
		// DIFFERENCE FROM #1 IS THAT ROADS ARE PAVED

		// FIRST TEXUTRES
		gTileSurfaceArray[ FIRSTTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ SECONDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ THIRDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FOURTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FIFTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SIXTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SEVENTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ REGWATERTEXTURE ]->ubTerrainID = LOW_WATER;
		gTileSurfaceArray[ DEEPWATERTEXTURE ]->ubTerrainID = DEEP_WATER;

		// NOW ROADS
		gTileSurfaceArray[ FIRSTROAD ]->ubTerrainID = PAVED_ROAD;
		gTileSurfaceArray[ ROADPIECES ]->ubTerrainID = PAVED_ROAD;


		// NOW FLOORS
		gTileSurfaceArray[ FIRSTFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ SECONDFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ THIRDFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ FOURTHFLOOR ]->ubTerrainID = FLAT_FLOOR;

		// NOW ANY TERRAIN MODIFYING DEBRIS

}

void SetTilesetFourTerrainValues( )
{
		// DIFFERENCE FROM #1 IS THAT FLOOR2 IS NOT FLAT_FLOOR BUT FLAT_GROUND

		// FIRST TEXUTRES
		gTileSurfaceArray[ FIRSTTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ SECONDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ THIRDTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FOURTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ FIFTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SIXTHTEXTURE ]->ubTerrainID = LOW_GRASS;
		gTileSurfaceArray[ SEVENTHTEXTURE ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ REGWATERTEXTURE ]->ubTerrainID = LOW_WATER;
		gTileSurfaceArray[ DEEPWATERTEXTURE ]->ubTerrainID = DEEP_WATER;

		// NOW ROADS
		gTileSurfaceArray[ FIRSTROAD ]->ubTerrainID = DIRT_ROAD;
		gTileSurfaceArray[ ROADPIECES ]->ubTerrainID = DIRT_ROAD;


		// NOW FLOORS
		gTileSurfaceArray[ FIRSTFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ SECONDFLOOR ]->ubTerrainID = FLAT_GROUND;
		gTileSurfaceArray[ THIRDFLOOR ]->ubTerrainID = FLAT_FLOOR;
		gTileSurfaceArray[ FOURTHFLOOR ]->ubTerrainID = FLAT_FLOOR;

		// NOW ANY TERRAIN MODIFYING DEBRIS

}
