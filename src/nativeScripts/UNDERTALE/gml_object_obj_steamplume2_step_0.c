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

static NativeVarBinding timeBinding = NATIVE_VAR_BINDING_INIT;
static NativeVarBinding aaBinding = NATIVE_VAR_BINDING_INIT;

static bool steamplume2Step(VMContext* ctx, RValue* outResult) {
    Instance* self = ctx->currentInstance;
    if (self == nullptr) return false;

    GMLReal t = RValue_toReal(NativeScript_getVariable(ctx, self, &timeBinding, "t"));
    GMLReal aa = RValue_toReal(NativeScript_getVariable(ctx, self, &aaBinding, "aa"));

    VMBuiltins_setVariable(ctx,self,BUILTIN_VAR_IMAGE_XSCALE,"image_xscale",RValue_makeReal((GMLReal)self->imageXscale+0.1),-1);
    VMBuiltins_setVariable(ctx,self,BUILTIN_VAR_IMAGE_YSCALE,"image_yscale",RValue_makeReal((GMLReal)self->imageYscale+0.1),-1);
    t += 1.0;

    if (t > 7.0) self->imageAlpha = (float)((GMLReal)self->imageAlpha - 0.08);
    if (self->imageAlpha <= 0.02f) Runner_destroyInstance(ctx->runner, self, true);

    VMBuiltins_setVariable(ctx,self,BUILTIN_VAR_IMAGE_ANGLE,"image_angle",RValue_makeReal((GMLReal)self->imageAngle+aa),-1);
    NativeScript_setVariable(ctx, self, &timeBinding, "t", RValue_makeReal(t));
    *outResult = DataWin_isVersionAtLeast(ctx->dataWin,2,3,1,0)?RValue_makeUndefined():RValue_makeReal(0);
    return true;
}

void NativeSteamplume2Step_register(VMContext* ctx) {
    timeBinding = (NativeVarBinding)NATIVE_VAR_BINDING_INIT;
    aaBinding = (NativeVarBinding)NATIVE_VAR_BINDING_INIT;
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_steamplume2_Step_0", steamplume2Step);
}
