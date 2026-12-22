#ifndef __IMP_GEAR__H_
#define __IMP_GEAR__H_

/**
* @file
* @author Flugente (bears-pit.com)
*/

#include "types.h"
#include "soldier profile type.h"

void	EnterIMPGear( void );
void	RenderIMPGear( void );
void	ExitIMPGear( void );
void	HandleIMPGear( void );

void	DisplayGear( UINT16 usItem, UINT16 usPosX, UINT16 usPosY, BOOLEAN fWithBackGround, UINT8 aNumber, BOOLEAN fDisplayNumber );

void	GiveIMPSelectedGear( MERCPROFILESTRUCT *pProfile );
INT32	GetIMPGearCost();
// coop: the gear page's chosen items (gIMPGearSelectedItems) for the IMP values; returns the count.
UINT8	IMPGearSelectedList( UINT16 *pusItems, UINT8 *pubNumbers, UINT8 ubMax );
// coop: GetIMPGearCost for given items (the price the gear page sums for them, above the profile cost).
INT32	IMPGearCostOf( const UINT16 *pusItems, const UINT8 *pubNumbers, UINT8 ubCount );

#endif
