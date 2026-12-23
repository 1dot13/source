#ifndef _MINIEVENTS_H
#define _MINIEVENTS_H

#define MINI_EVENT_Z_OFFSET 9

#include "types.h"

void InitMiniEvents();
void CheckMiniEvents(UINT32 nextEventId);
void MiniEventsRunLua( const char *pCode );	// coop: test aid, a line of Lua with the events' functions

#endif
