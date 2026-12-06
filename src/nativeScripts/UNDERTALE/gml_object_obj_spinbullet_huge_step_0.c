/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision a5ca4ea57f7e01eb68a14882d61b07602eda8570.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon. LF2000 port retains interpreter fallback.
 */
#include "nativeScripts/native_runtime.h"

#include "instance.h"
#include "vm_builtins.h"

static bool spinbulletHugeStep(VMContext* ctx, RValue* outResult) {
    Instance* self = ctx->currentInstance;
    if (self == nullptr) return false;
    VMBuiltins_setVariable(ctx, self, BUILTIN_VAR_IMAGE_ANGLE, "image_angle",
        RValue_makeReal(self->imageAngle + 30.0), -1);
    *outResult = DataWin_isVersionAtLeast(ctx->dataWin, 2, 3, 1, 0)
        ? RValue_makeUndefined() : RValue_makeReal(0.0);
    return true;
}

void NativeSpinbulletHugeStep_register(VMContext* ctx) {
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_spinbullet_huge_Step_0", spinbulletHugeStep);
}
