#include "CoopInternal.h"

#include <stdio.h>
#include <string>

#include "types.h"
#include "Game Clock.h"
#include "LaptopSave.h"
#include "Map Information.h"
#include "Overhead.h"
#include "Soldier Control.h"
#include "strategicmap.h"

// A short summary of the game state, the same on host and client when both have the same game: clock, sector,
// money, and the player's mercs with their place, health and items. Used to check a loaded sync (CoopSync.cpp);
// the per-soldier hashes of the desync check will grow from here.

#define FNV_OFFSET		14695981039346656037ULL
#define FNV_PRIME		1099511628211ULL

namespace coop
{
	static void HashValue( UINT64 &uiHash, UINT32 uiValue )
	{
		for ( UINT32 i = 0; i < 4; i++ )
		{
			uiHash ^= ( uiValue >> ( i * 8 ) ) & 0xFF;
			uiHash *= FNV_PRIME;
		}
	}

	std::string StateSummary( UINT64 &uiHash )
	{
		UINT32	uiMercs = 0;
		char	zText[256];

		uiHash = FNV_OFFSET;
		HashValue( uiHash, GetWorldTotalMin() );
		HashValue( uiHash, (UINT32)gWorldSectorX );
		HashValue( uiHash, (UINT32)gWorldSectorY );
		HashValue( uiHash, (UINT32)gbWorldSectorZ );
		HashValue( uiHash, (UINT32)LaptopSaveInfo.iCurrentBalance );

		for ( SoldierID id = gTacticalStatus.Team[ OUR_TEAM ].bFirstID; id <= gTacticalStatus.Team[ OUR_TEAM ].bLastID; ++id )
		{
			SOLDIERTYPE *pSoldier = id;

			if ( pSoldier == NULL || !pSoldier->bActive )
				continue;

			uiMercs++;
			HashValue( uiHash, id.i );
			HashValue( uiHash, pSoldier->ubProfile );
			HashValue( uiHash, (UINT32)pSoldier->sGridNo );
			HashValue( uiHash, (UINT32)pSoldier->stats.bLife );
			HashValue( uiHash, (UINT32)pSoldier->sSectorX );
			HashValue( uiHash, (UINT32)pSoldier->sSectorY );
			HashValue( uiHash, (UINT32)pSoldier->bSectorZ );
			HashValue( uiHash, (UINT32)pSoldier->bAssignment );

			for ( UINT32 i = 0; i < pSoldier->inv.size(); i++ )
			{
				HashValue( uiHash, pSoldier->inv[i].usItem );
				HashValue( uiHash, pSoldier->inv[i].ubNumberOfObjects );
			}
		}

		_snprintf( zText, sizeof(zText), "day %u %02u:%02u, sector %d,%d,%d%s, balance %d, %u mercs, hash %016llx",
			GetWorldDay(), GetWorldHour(), guiMin, gWorldSectorX, gWorldSectorY, gbWorldSectorZ,
			gfWorldLoaded ? "" : " (no map loaded)", LaptopSaveInfo.iCurrentBalance, uiMercs, uiHash );
		zText[ sizeof(zText) - 1 ] = '\0';
		return zText;
	}
}
