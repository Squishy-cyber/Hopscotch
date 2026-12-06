#ifndef BS_GLES1_ROOM_PACK_H
#define BS_GLES1_ROOM_PACK_H

#include <stdint.h>
typedef struct DataWin DataWin;

/* Advisory only: called after the room payload has been loaded. No resource
 * is loaded, moved, uploaded or drawn while collecting these hints. */
void GLLegacyGLES1_roomTextureHints(const DataWin* dataWin, int32_t roomIndex);

#endif
