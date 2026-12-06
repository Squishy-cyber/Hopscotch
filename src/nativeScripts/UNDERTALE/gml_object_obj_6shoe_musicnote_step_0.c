/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision a5ca4ea57f7e01eb68a14882d61b07602eda8570.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon. LF2000 port retains interpreter fallback.
 */
#include "nativeScripts/native_runtime.h"

#include "instance.h"
#include "vm_builtins.h"

static int32_t sinerVar;

static bool shoeMusicnoteStep(VMContext* ctx, RValue* outResult) {
    Instance* self = ctx->currentInstance;
    if (self == nullptr) return false;
    GMLReal siner = RValue_toReal(Instance_getSelfVar(self, sinerVar)) + 1.0;
    Instance_setSelfVar(self, sinerVar, RValue_makeReal(siner));
    GMLReal phase = siner / 3.0;
    VMBuiltins_setVariable(ctx, self, BUILTIN_VAR_X, "x",
        RValue_makeReal(self->x + GMLReal_sin(phase)), -1);
    VMBuiltins_setVariable(ctx, self, BUILTIN_VAR_Y, "y",
        RValue_makeReal(self->y + GMLReal_cos(phase)), -1);
    *outResult = DataWin_isVersionAtLeast(ctx->dataWin, 2, 3, 1, 0)
        ? RValue_makeUndefined() : RValue_makeReal(0.0);
    return true;
}

void Native6ShoeMusicnoteStep_register(VMContext* ctx) {
    sinerVar = NativeScript_getSelfVarID(ctx, "siner");
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_6shoe_musicnote_Step_0", shoeMusicnoteStep);
}
