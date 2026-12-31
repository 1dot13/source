#include <types.h>

extern int ParseKeyString(const STR value);
extern BOOLEAN IsKeyPressed(int value);

struct InputAtom;
void SetGameplayKeyLayout(const char* layout);
void ApplyGameplayKeyLayout(InputAtom& event);
