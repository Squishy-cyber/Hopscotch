#ifndef BS_VIDEO_PLAYER_H
#define BS_VIDEO_PLAYER_H
#include "common.h"
#include "vm.h"
#include "runner.h"
void BSVideo_registerBuiltins(VMContext* ctx);
void BSVideo_update(Runner* runner);
void BSVideo_close(Runner* runner);
#endif
