#ifndef BS_NATIVE_SCRIPTS_H
#define BS_NATIVE_SCRIPTS_H
#include <stdint.h>
#include <stdbool.h>
typedef struct VMContext VMContext;
bool NativeScripts_codeCompatible(VMContext* ctx,int32_t codeIndex);
void NativeScripts_registerAll(VMContext* ctx);
#endif
