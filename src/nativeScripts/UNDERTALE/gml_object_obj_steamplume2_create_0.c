/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision a5ca4ea57f7e01eb68a14882d61b07602eda8570.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon. LF2000 port retains interpreter fallback.
 */
// taken from https://github.com/Project-Sunshine-Native/cinnamon/tree/UNDERTALE-3DS because i was lazy
#include "nativeScripts/native_runtime.h"

#include "instance.h"
#include "runner.h"
#include "vm_builtins.h"
#include "random.h"

#include <stdlib.h>

static NativeVarBinding aaBinding = NATIVE_VAR_BINDING_INIT;
static NativeVarBinding timeBinding = NATIVE_VAR_BINDING_INIT;

static GMLReal randomReal(VMContext* ctx,GMLReal maxValue) {
    return ((GMLReal)Random_nextUInt32(&ctx->runner->random)/(GMLReal)BS_RAND_MAX)*maxValue;
}

static bool steamplume2Create(VMContext* ctx, RValue* outResult) {
    Instance* self = ctx->currentInstance;
    if (self == nullptr) return false;

    self->friction = 0.1f;
    self->vspeed = -6.0f;
    VMBuiltins_setVariable(ctx,self,BUILTIN_VAR_IMAGE_XSCALE,"image_xscale",RValue_makeReal(0.3),-1);
    VMBuiltins_setVariable(ctx,self,BUILTIN_VAR_IMAGE_YSCALE,"image_yscale",RValue_makeReal(0.3),-1);
    VMBuiltins_setVariable(ctx,self,BUILTIN_VAR_IMAGE_ANGLE,"image_angle",RValue_makeReal(randomReal(ctx,360.0)),-1);
    self->hspeed = (float)(0.2 - randomReal(ctx,0.4));
    Instance_computeSpeedFromComponents(self);

    NativeScript_setVariable(ctx, self, &aaBinding, "aa", RValue_makeReal(2.0 - randomReal(ctx,4.0)));
    NativeScript_setVariable(ctx, self, &timeBinding, "t", RValue_makeReal(0.0));
    *outResult = DataWin_isVersionAtLeast(ctx->dataWin,2,3,1,0)?RValue_makeUndefined():RValue_makeReal(0);
    return true;
}

void NativeSteamplume2Create_register(VMContext* ctx) {
    aaBinding = (NativeVarBinding)NATIVE_VAR_BINDING_INIT;
    timeBinding = (NativeVarBinding)NATIVE_VAR_BINDING_INIT;
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_steamplume2_Create_0", steamplume2Create);
}
