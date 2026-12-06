/* Adapted from Project Sunshine Native / misdaze, cinnamon-runner
 * revision 055905c9103af267836fafe7d1ae27d55046699f.
 * https://github.com/Project-Sunshine-Native/cinnamon-runner
 * GNU AGPL v3; see COPYING.cinnamon.
 * LF2000: preserve the reference CODE's ordered, overlapping sprite draws
 * through the existing renderer instead of the 3DS merged rectangle path.
 */
#if defined(__clang__) || defined(_MSC_VER)
#pragma float_control(precise, on)
#elif defined(__GNUC__)
#pragma GCC optimize ("no-fast-math", "fp-contract=off")
#endif
#include "nativeScripts/native_runtime.h"
#include "instance.h"
#include "renderer.h"
#include "runner.h"
#include <string.h>

static struct {
    int32_t drawblack, roomScale, blackTile;
    int32_t horizontalRooms[3], teacupRoom, slideRoom;
} cache;

static bool parallaxerCyber2Draw(VMContext* ctx, RValue* outResult) {
    Runner* runner = ctx->runner;
    Instance* self = ctx->currentInstance;
    if (runner == nullptr || self == nullptr || runner->renderer == nullptr ||
        runner->currentRoom == nullptr) return false;
    Renderer* renderer = runner->renderer;
    if (renderer->vtable == nullptr || renderer->vtable->drawRectangle == nullptr)
        return false;

    int32_t room = runner->currentRoomIndex;
    bool horizontal = false;
    for (int32_t i = 0; i < 3; ++i)
        if (room == cache.horizontalRooms[i]) horizontal = true;
    bool teacup = room == cache.teacupRoom;
    bool slide = room == cache.slideRoom;
    GMLCamera* camera = Runner_getCameraForView(runner, 0);
    GMLReal camX = camera != nullptr ? (GMLReal)camera->viewX : -1;
    GMLReal camY = camera != nullptr ? (GMLReal)camera->viewY : -1;

    *outResult = RValue_makeUndefined();
    if (RValue_toBool(Instance_getSelfVar(self, cache.drawblack))) {
        renderer->drawColor = 0x532D2Du;
        renderer->vtable->drawRectangle(renderer, (float)(camX - 80),
            (float)(camY + 360 - camY / 40), (float)(camX + 720),
            (float)(camY + 600), renderer->drawColor, renderer->drawAlpha, false);
        renderer->drawAlpha = 0.3f;
        renderer->drawColor = 0;
        for (int32_t i = 0; i < 6; ++i)
            renderer->vtable->drawRectangle(renderer, (float)(camX - 80),
                (float)(camY + 340 + i * 20), (float)(camX + 720),
                (float)(camY + 600), 0, 0.3f, false);
        renderer->drawAlpha = 1.0f;
    }

    if (horizontal || teacup) {
        GMLReal scale = RValue_toReal(Instance_getSelfVar(self, cache.roomScale));
        static const GMLReal y[] = {244, 280, 320, 360, 400};
        GMLReal offset = teacup ? 8500 : 0;
        for (int32_t band = 0; band < 5; ++band)
            for (int32_t i = 0; i < 2 * band + 1; ++i)
                Renderer_drawSpriteExt(renderer, cache.blackTile, 0, 0,
                    (float)(y[band] + offset), (float)scale,
                    band == 0 ? 0.9f : 1.0f, 0, 0xFFFFFF, 1.0f);
        renderer->drawColor = 0;
        renderer->vtable->drawRectangle(renderer, -100,
            teacup ? 8860 : 360,
            teacup ? 2000 : (float)runner->currentRoom->width,
            (float)(runner->currentRoom->height + 10),
            0, renderer->drawAlpha, false);
    }
    if (slide) {
        static const float x[] = {2480, 2440, 2400, 2360, 2320,
                                  840, 880, 920, 960, 1000};
        for (int32_t band = 0; band < 10; ++band)
            for (int32_t i = 0; i < 9 - 2 * (band % 5); ++i)
                Renderer_drawSpriteExt(renderer, cache.blackTile, 0, x[band],
                    0, 1, (float)runner->currentRoom->height,
                    0, 0xFFFFFF, 1.0f);
    }
    return true;
}

void NativeChapter2ParallaxerCyber2Draw_register(VMContext* ctx) {
    cache.blackTile = cache.teacupRoom = cache.slideRoom = -1;
    for (int32_t i = 0; i < 3; ++i) cache.horizontalRooms[i] = -1;
    for (uint32_t i = 0; i < ctx->dataWin->sprt.count; ++i) {
        const Sprite* sprite = &ctx->dataWin->sprt.sprites[i];
        if (sprite->present && sprite->name != nullptr &&
            strcmp(sprite->name, "spr_blackTile_20alpha") == 0)
            cache.blackTile = (int32_t)i;
    }
    static const char* const rooms[] = {
        "room_dw_cyber_battle_maze_1", "room_dw_cyber_tasque_battle",
        "room_dw_cyber_maze_queenscreen", "room_dw_cyber_teacup_final",
        "room_dw_cyber_post_music_boss_slide"
    };
    for (uint32_t i = 0; i < ctx->dataWin->room.count; ++i) {
        const Room* room = &ctx->dataWin->room.rooms[i];
        if (room->name == nullptr) continue;
        for (int32_t j = 0; j < 5; ++j) {
            if (strcmp(room->name, rooms[j]) != 0) continue;
            if (j < 3) cache.horizontalRooms[j] = (int32_t)i;
            else if (j == 3) cache.teacupRoom = (int32_t)i;
            else cache.slideRoom = (int32_t)i;
        }
    }
    if (cache.blackTile < 0) return;
    cache.drawblack = NativeScript_getSelfVarID(ctx, "drawblack");
    cache.roomScale = NativeScript_getSelfVarID(ctx, "room_scale");
    (void)VM_registerNativeScript(ctx,
        "gml_Object_obj_parallaxer_cyber_2_Draw_0", parallaxerCyber2Draw);
}
