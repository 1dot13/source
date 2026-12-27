	#include <stdio.h>
	#include "pcx.h"
	#include "MemMan.h"
	#include "FileMan.h"
	#include "sgp_auto_memory.h"

// Local typedefs

#define PCX_NORMAL		 1
#define PCX_RLE			2
#define PCX_256COLOR		4
#define PCX_TRANSPARENT	8
#define PCX_CLIPPED		16
#define PCX_REALIZEPALETTE 32
#define PCX_X_CLIPPING	 64
#define PCX_Y_CLIPPING	 128
#define PCX_NOTLOADED		256

#define PCX_ERROROPENING	1
#define PCX_INVALIDFORMAT	2
#define PCX_INVALIDLEN	 4
#define PCX_OUTOFMEMORY	8


BOOLEAN SetPcxPalette( PcxObject *pCurrentPcxObject, HIMAGE hImage );
BOOLEAN BlitPcxToBuffer( PcxObject *pCurrentPcxObject, UINT8 *pBuffer, UINT16 usBufferWidth, UINT16 usBufferHeight, UINT16 usX, UINT16 usY, BOOLEAN fTransp);


BOOLEAN LoadPCXFileToImage( HIMAGE hImage, UINT16 fContents )
{
	const HWFILE file = FileOpen( hImage->ImageFile, FILE_ACCESS_READ | FILE_OPEN_EXISTING, FALSE );
	if ( !file )
		return FALSE;

	struct PcxFileGuard
	{
		HWFILE handle;

		void Close()
		{
			const HWFILE f = handle;
			handle = 0;
			FileClose( f );
		}

		~PcxFileGuard()
		{
			// Loading has already failed. Preserve the original I/O error.
			if ( handle )
			{
				try { Close(); }
				catch ( ... ) {}
			}
		}
	} guard{ file };

	PcxHeader header;
	PcxObject pcx;
	const UINT32 fileSize = FileGetSize( file );
	const UINT32 overhead = sizeof( header ) + sizeof( pcx.ubPalette );
	if ( fileSize <= overhead || !FileRead( file, &header, sizeof( header ), NULL ) ||
		header.ubManufacturer != 10 || header.ubEncoding != 1 )
		return FALSE;

	pcx.uiBufferSize = fileSize - overhead;
	sgp::AutoMMArray<UINT8> buffer( pcx.uiBufferSize );
	if ( !buffer || !FileRead( file, buffer(), pcx.uiBufferSize, NULL ) ||
		!FileRead( file, pcx.ubPalette, sizeof( pcx.ubPalette ), NULL ) )
		return FALSE;

	guard.Close();

	pcx.pPcxBuffer = buffer();
	pcx.usPcxFlags = header.ubBitsPerPixel == 8 ? PCX_256COLOR : 0;
	pcx.usWidth = 1 + ( header.usRight - header.usLeft );
	pcx.usHeight = 1 + ( header.usBottom - header.usTop );

	// Only transfer newly loaded data to the caller once all requested parts are ready.
	image_type image = *hImage;
	if ( fContents & IMAGE_BITMAPDATA )
	{
		image.p8BPPData = (UINT8 *) MemAlloc( static_cast<UINT32>( pcx.usWidth ) * pcx.usHeight );
		if ( !image.p8BPPData )
			return FALSE;

		if ( !BlitPcxToBuffer( &pcx, image.p8BPPData, pcx.usWidth, pcx.usHeight, 0, 0, FALSE ) )
		{
			MemFree( image.p8BPPData );
			return FALSE;
		}
	}

	if ( fContents & IMAGE_PALETTE )
	{
		if ( !SetPcxPalette( &pcx, &image ) )
		{
			if ( fContents & IMAGE_BITMAPDATA )
				MemFree( image.p8BPPData );
			return FALSE;
		}
		image.pui16BPPPalette = Create16BPPPalette( image.pPalette );
	}

	image.usWidth = pcx.usWidth;
	image.usHeight = pcx.usHeight;
	image.ubBitDepth = 8;
	image.fFlags |= fContents;
	*hImage = image;
	return TRUE;
}

BOOLEAN BlitPcxToBuffer( PcxObject *pCurrentPcxObject, UINT8 *pBuffer, UINT16 usBufferWidth, UINT16 usBufferHeight, UINT16 usX, UINT16 usY, BOOLEAN fTransp)
{
	UINT8	 *pPcxBuffer;
	UINT8		ubRepCount;
	UINT16	 usMaxX, usMaxY;
	UINT32	 uiImageSize;
	UINT8		ubCurrentByte = 0;
	UINT8		ubMode;
	UINT16	 usCurrentX, usCurrentY;
	UINT32	 uiOffset, uiIndex;
	UINT32	 uiNextLineOffset, uiStartOffset, uiCurrentOffset;

	pPcxBuffer = pCurrentPcxObject->pPcxBuffer;

	if (((pCurrentPcxObject->usWidth + usX) == usBufferWidth)&&((pCurrentPcxObject->usHeight + usY)== usBufferHeight))
	{ // Pre-compute PCX blitting aspects.
	uiImageSize = usBufferWidth * usBufferHeight;
	ubMode		= PCX_NORMAL;
	uiOffset	= 0;
	ubRepCount	= 0;

	// Blit Pcx object. Two main cases, one for transparency (0's are skipped and for without transparency.
	if (fTransp == TRUE)
	{
		for (uiIndex = 0; uiIndex < uiImageSize; uiIndex++)
		{
		if (ubMode == PCX_NORMAL)
		{
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (ubCurrentByte > 0x0BF)
			{
			ubRepCount = ubCurrentByte & 0x03F;
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (--ubRepCount > 0)
			{
				ubMode = PCX_RLE;
			}
			}
		}
		else
		{
			if (--ubRepCount == 0)
			{
			ubMode = PCX_NORMAL;
			}
		}
		if (ubCurrentByte != 0)
		{
			*(pBuffer + uiIndex) = ubCurrentByte;
		}
		}
	}
	else
	{
		for (uiIndex = 0; uiIndex < uiImageSize; uiIndex++)
		{
		if (ubMode == PCX_NORMAL)
		{
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (ubCurrentByte > 0x0BF)
			{
			ubRepCount = ubCurrentByte & 0x03F;
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (--ubRepCount > 0)
			{
				ubMode = PCX_RLE;
			}
			}
		}
		else
		{
			if (--ubRepCount == 0)
			{ ubMode = PCX_NORMAL;
			}
		}
		*(pBuffer + uiIndex) = ubCurrentByte;
		}
	}
	} else
	{ // Pre-compute PCX blitting aspects.
	if ((pCurrentPcxObject->usWidth + usX) >= usBufferWidth)
	{
		pCurrentPcxObject->usPcxFlags |= PCX_X_CLIPPING;
		usMaxX = usBufferWidth - 1;
	}
	else
	{
		usMaxX = pCurrentPcxObject->usWidth + usX;
	}

	if ((pCurrentPcxObject->usHeight + usY) >= usBufferHeight)
	{
		pCurrentPcxObject->usPcxFlags |= PCX_Y_CLIPPING;
		uiImageSize = pCurrentPcxObject->usWidth * (usBufferHeight - usY);
		usMaxY = usBufferHeight - 1;
	}
	else
	{ uiImageSize = pCurrentPcxObject->usWidth * pCurrentPcxObject->usHeight;
		usMaxY = pCurrentPcxObject->usHeight + usY;
	}

	ubMode	 = PCX_NORMAL;
	uiOffset	= 0;
	ubRepCount = 0;
	usCurrentX = usX;
	usCurrentY = usY;

	// Blit Pcx object. Two main cases, one for transparency (0's are skipped and for without transparency.
	if (fTransp == TRUE)
	{
		for (uiIndex = 0; uiIndex < uiImageSize; uiIndex++)
		{
		if (ubMode == PCX_NORMAL)
		{
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (ubCurrentByte > 0x0BF)
			{
			ubRepCount = ubCurrentByte & 0x03F;
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (--ubRepCount > 0)
			{
				ubMode = PCX_RLE;
			}
			}
		}
		else
		{
			if (--ubRepCount == 0)
			{ ubMode = PCX_NORMAL;
			}
		}
		if (ubCurrentByte != 0)
		{ *(pBuffer + (usCurrentY*usBufferWidth) + usCurrentX) = ubCurrentByte;
		}
		usCurrentX++;
		if (usCurrentX > usMaxX)
		{
			usCurrentX = usX;
			usCurrentY++;
		}
		}
	} else
	{
		uiStartOffset = (usCurrentY*usBufferWidth) + usCurrentX;
		uiNextLineOffset = uiStartOffset + usBufferWidth;
		uiCurrentOffset = uiStartOffset;

		for (uiIndex = 0; uiIndex < uiImageSize; uiIndex++)
		{

		if (ubMode == PCX_NORMAL)
		{
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (ubCurrentByte > 0x0BF)
			{
			ubRepCount = ubCurrentByte & 0x03F;
			ubCurrentByte = *(pPcxBuffer + uiOffset++);
			if (--ubRepCount > 0)
			{
				ubMode = PCX_RLE;
			}
			}
		}
		else
		{
			if (--ubRepCount == 0)
			{
			ubMode = PCX_NORMAL;
			}
		}

		if (usCurrentX < usMaxX)
		{ // We are within the visible bounds so we write the byte to buffer
			*(pBuffer + uiCurrentOffset) = ubCurrentByte;
			uiCurrentOffset++;
			usCurrentX++;
		}
		else
		{ if ((uiCurrentOffset + 1)< uiNextLineOffset)
			{ // Increment the uiCurrentOffset
			uiCurrentOffset++;
			}
			else
			{ // Go to next line
			usCurrentX = usX;
			usCurrentY++;
			if (usCurrentY > usMaxY)
			{
				break;
			}
			uiStartOffset = (usCurrentY*usBufferWidth) + usCurrentX;
			uiNextLineOffset = uiStartOffset + usBufferWidth;
			uiCurrentOffset = uiStartOffset;
			}
		}
		}
	}
	}

	return( TRUE );
}

BOOLEAN SetPcxPalette( PcxObject *pCurrentPcxObject, HIMAGE hImage )
{
	UINT16 Index;
	UINT8	*pubPalette;

	pubPalette = &(pCurrentPcxObject->ubPalette[0]);

	// Allocate memory for palette
	hImage->pPalette = (SGPPaletteEntry *) MemAlloc( sizeof( SGPPaletteEntry ) * 256 );

	if ( hImage->pPalette == NULL )
	{
		return( FALSE );
	}

	// Initialize the proper palette entries
	for (Index = 0; Index < 256; Index++)
	{
		hImage->pPalette[ Index ].peRed	= *(pubPalette+(Index*3));
	hImage->pPalette[ Index ].peGreen = *(pubPalette+(Index*3)+1);
	hImage->pPalette[ Index ].peBlue	= *(pubPalette+(Index*3)+2);
	hImage->pPalette[ Index ].peFlags = 0;
	}

	return TRUE;
}
