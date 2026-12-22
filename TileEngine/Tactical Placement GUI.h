#ifndef __TACTICAL_PLACEMENT_GUI_H
#define __TACTICAL_PLACEMENT_GUI_H

//#include "Soldier Control.h"
//#include "mousesystem.h"
typedef struct _MOUSE_REGION MOUSE_REGION;
class SOLDIERTYPE;

void InitTacticalPlacementGUI();
void KillTacticalPlacementGUI();
void TacticalPlacementHandle();
void RenderTacticalPlacementGUI();

void HandleTacticalPlacementClicksInOverheadMap( MOUSE_REGION *reg, INT32 reason );

// WANNE - MP: This method checks, if the desired entry direction (N, E, S, W) on the map is valid. If not it chooses the next valid diretion
UINT8 GetValidInsertionDirectionForMP(UINT8	currentInsertionPoint);

// coop: per-player placement.
BOOLEAN PutDownSoldierPiece( SOLDIERTYPE *pSoldier );
INT32	PlacementIndexOf( SOLDIERTYPE *pSoldier );
void	PlacementSetPlaced( INT32 iPlacement, BOOLEAN fPlaced );
void	PlacementFixInsertion( SOLDIERTYPE *pSoldier );
BOOLEAN	MercTakesPartInPlacement( SOLDIERTYPE *pSoldier );
BOOLEAN	PlacementAllPlaced();
UINT8	PlacementEntryCode( INT32 iPlacement );
UINT32	PlacementDoneButton();
extern BOOLEAN gfKillTacticalGUI;

extern BOOLEAN gfTacticalPlacementGUIActive;
extern BOOLEAN gfEnterTacticalPlacementGUI;
extern BOOLEAN gfTacticalPlacementGUIDirty;//dnl ch45 071009

extern SOLDIERTYPE *gpTacticalPlacementSelectedSoldier;
extern SOLDIERTYPE *gpTacticalPlacementHilightedSoldier;

//Saved value.	Contains the last choice for future battles.
extern UINT8	gubDefaultButton;

#endif
