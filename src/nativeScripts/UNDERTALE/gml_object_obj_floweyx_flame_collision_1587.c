/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision a5ca4ea57f7e01eb68a14882d61b07602eda8570.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon. LF2000 port retains interpreter fallback.
 */
#include "nativeScripts/native_runtime.h"

#include "instance.h"
#include "runner.h"

static bool flameCollision(VMContext* ctx, RValue* outResult) {
    GMLReal frame = ctx->currentInstance->imageIndex;
    GMLReal epsilon = GML_MATH_EPSILON;
    if (NativeScript_compareReals(frame, 3.0, epsilon) >= 0 &&
        NativeScript_compareReals(frame, 18.0, epsilon) <= 0) return false;

    *outResult = DataWin_isVersionAtLeast(ctx->dataWin, 2, 3, 1, 0)
        ? RValue_makeUndefined() : RValue_makeReal(0.0);
    return true;
}

void NativeFloweyFlameCollision_register(VMContext* ctx) {
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_floweyx_flame_Collision_1587", flameCollision);
}
