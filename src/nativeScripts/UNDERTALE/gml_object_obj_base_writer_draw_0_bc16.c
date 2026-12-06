/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * a5ca4ea57f7e01eb68a14882d61b07602eda8570. GNU AGPL v3; see COPYING.cinnamon.
 * LF2000 uses the existing portable drawText/drawTextColor fallback rather
 * than requiring Citro3D glyph-run callbacks. */
#include "nativeScripts/native_runtime.h"

bool NativeBaseWriter_drawBc16(VMContext* ctx, RValue* outResult);

void NativeBaseWriterBc16_register(VMContext* ctx) {
    if (ctx->dataWin->gen8.wadVersion != 16) return;
    (void)VM_registerNativeScript(ctx, "gml_Object_obj_base_writer_Draw_0", NativeBaseWriter_drawBc16);
}
