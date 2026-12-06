/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision a5ca4ea57f7e01eb68a14882d61b07602eda8570.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon. LF2000 port retains interpreter fallback.
 */
#include "nativeScripts/native_runtime.h"

#include "instance.h"

static struct {
    const VMContext* owner;
    int32_t s, sf, sv;
} cache;

static bool sinefireAsghelixCreate(VMContext* ctx, RValue* outResult) {
    Instance* self = ctx->currentInstance;
    if (self == nullptr) return false;
    if (cache.owner != ctx) {
        cache.owner = ctx;
        cache.s = NativeScript_getSelfVarID(ctx, "s");
        cache.sf = NativeScript_getSelfVarID(ctx, "sf");
        cache.sv = NativeScript_getSelfVarID(ctx, "sv");
    }

    Instance_setSelfVar(self, cache.s, RValue_makeReal(0.0));
    Instance_setSelfVar(self, cache.sf, RValue_makeReal(10.0));
    Instance_setSelfVar(self, cache.sv, RValue_makeReal(5.0));
    self->vspeed = 2.0f;
    Instance_computeSpeedFromComponents(self);

    *outResult = DataWin_isVersionAtLeast(ctx->dataWin, 2, 3, 1, 0)
        ? RValue_makeUndefined() : RValue_makeReal(0.0);
    return true;
}

void NativeSinefireAsghelixCreate_register(VMContext* ctx) {
    cache.owner = nullptr;
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_sinefire_asghelix_Create_0", sinefireAsghelixCreate);
}
