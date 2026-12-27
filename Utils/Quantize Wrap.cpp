#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif

#include <windows.h>
#include "types.h"
#include "himage.h"
#include "Quantize.h"
#include "Quantize Wrap.h"


BOOLEAN	QuantizeImage( UINT8 *pDest, UINT8 *pSrc, INT16 sWidth, INT16 sHeight, SGPPaletteEntry *pPalette )
{
	INT16		sNumColors;

	// FIRST CREATE PALETTE
	CQuantizer		q( 255, 6 );

	q.ProcessImage( pSrc, sWidth, sHeight );

	sNumColors = q.GetColorCount();

	memset( pPalette, 0,	sizeof( SGPPaletteEntry ) * 256 );

	q.GetColorTable( (RGBQUAD*)pPalette );

	// THEN MAP IMAGE TO PALETTE
	// OK, MAPIT!
	MapPalette( pDest, pSrc, sWidth, sHeight, sNumColors, pPalette );

	return( TRUE );
}


void MapPalette( UINT8 *pDest, UINT8 *pSrc, INT16 sWidth, INT16 sHeight, INT16 sNumColors, SGPPaletteEntry *pTable )
{
	const UINT8 *pixel = pSrc;
	for (INT32 y = 0; y < sHeight; ++y)
	{
		for (INT32 x = 0; x < sWidth; ++x, pixel += 3)
		{
			// Squared RGB distances preserve the ordering without a square root per color.
			INT32 bestDistance = 3 * 255 * 255 + 1;
			UINT8 best = 0;
			for (INT32 i = 0; i < sNumColors; ++i)
			{
				const INT32 dr = pixel[0] - pTable[i].peRed;
				const INT32 dg = pixel[1] - pTable[i].peGreen;
				const INT32 db = pixel[2] - pTable[i].peBlue;
				const INT32 distance = dr * dr + dg * dg + db * db;
				if (distance < bestDistance)
				{
					bestDistance = distance;
					best = static_cast<UINT8>(i);
					if (distance == 0)
						break;
				}
			}
			*pDest++ = best;
		}
	}
}
