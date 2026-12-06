/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision a5ca4ea57f7e01eb68a14882d61b07602eda8570.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon. LF2000 port retains interpreter fallback.
 */
#include "nativeScripts/native_runtime.h"

#include "instance.h"
#include "renderer.h"
#include "runner.h"

static bool conveyorParentDraw(VMContext* ctx, RValue* outResult) {
    Instance* self = ctx->currentInstance;
    Renderer* renderer = ctx->runner->renderer;
    if (self == nullptr || renderer == nullptr) return false;

    for (int32_t i = 0; (GMLReal)i < self->imageYscale; ++i) {
        for (int32_t j = 0; (GMLReal)j < self->imageXscale; ++j) {
            Renderer_drawSpriteExt(renderer, self->spriteIndex, (int32_t)self->imageIndex,
                self->x + j * 20.0f, self->y + i * 20.0f,
                1.0f, 1.0f, 0.0f, 0xFFFFFFu, self->imageAlpha);
        }
    }

    *outResult = DataWin_isVersionAtLeast(ctx->dataWin, 2, 3, 1, 0)
        ? RValue_makeUndefined() : RValue_makeReal(0.0);
    return true;
}

void NativeConveyorParentDraw_register(VMContext* ctx) {
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_conveyor_parent_Draw_0", conveyorParentDraw);
}
