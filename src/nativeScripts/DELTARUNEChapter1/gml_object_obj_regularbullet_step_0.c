/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision a5ca4ea57f7e01eb68a14882d61b07602eda8570.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon. LF2000 port retains interpreter fallback.
 */
#include "nativeScripts/native_runtime.h"

#include "instance.h"
#include "runner.h"

#include <string.h>

static int32_t wallDestroyId;

static bool regularBulletStep(VMContext* ctx, RValue* outResult) {
    Instance* self = ctx->currentInstance;
    if (self == nullptr) return false;

    Runner* runner = ctx->runner;
    RValue wallDestroy = Instance_getSelfVar(self, wallDestroyId);
    GMLReal epsilon = GML_MATH_EPSILON;
    if (wallDestroy.type != RVALUE_UNDEFINED &&
        NativeScript_compareReals(RValue_toReal(wallDestroy), 1, epsilon) == 0) {
        GMLCamera* camera = Runner_getCameraForView(runner, 0);
        GMLReal x = camera != nullptr ? (GMLReal)camera->viewX : -1;
        GMLReal y = camera != nullptr ? (GMLReal)camera->viewY : -1;
        if (NativeScript_compareReals(self->x, x - 40, epsilon) < 0 ||
            NativeScript_compareReals(self->x, x + 680, epsilon) > 0 ||
            NativeScript_compareReals(self->y, y - 40, epsilon) < 0 ||
            NativeScript_compareReals(self->y, y + 520, epsilon) > 0) {
            Runner_destroyInstance(runner, self, true);
        }
    }
    *outResult = DataWin_isVersionAtLeast(ctx->dataWin, 2, 3, 1, 0)
        ? RValue_makeUndefined() : RValue_makeReal(0);
    return true;
}

void NativeRegularBulletStep_register(VMContext* ctx) {
    const char* title = ctx->dataWin->gen8.displayName;
    if (title == nullptr || strcmp(title, "DELTARUNE Chapter 1") != 0 ||
        !VM_registerNativeScript(ctx, "gml_Object_obj_regularbullet_Step_0", regularBulletStep)) return;

    wallDestroyId = NativeScript_getSelfVarID(ctx, "wall_destroy");
}
