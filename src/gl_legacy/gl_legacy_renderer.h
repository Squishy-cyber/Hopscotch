#ifndef _BS_GL_LEGACY_RENDERER_H_
#define _BS_GL_LEGACY_RENDERER_H_

#include "common.h"
#include "renderer.h"
#include "runner.h"
#ifdef ENABLE_GLES1
#include "gles1_stream_scene_policy.h"
#endif
#ifdef PLATFORM_PS3
#include "ps3gl.h"
#include "rsxutil.h"
#elif PLATFORM_VITA
#include <vitaGL.h>
#else
#include <glad/glad.h>
#endif

// ===[ GLLegacyRenderer Struct ]===
// Exposed in the header so platform-specific code (main.c) can access FBO fields for screenshots.
typedef struct {
    Renderer base; // Must be first field for struct embedding

    GLuint* glTextures;       // one GL texture per TXTR page
    int32_t* textureWidths;   // GL image or virtual page dimensions
    int32_t* textureHeights;
    float* textureUvScaleX; // source pixel coordinates to uploaded texture pixels
    float* textureUvScaleY;
    bool* textureLoaded;      // usable GPU image or registered storage-backed tile page
    bool* textureUploadFailed; // true after all GLES OOM fallback sizes failed
    uint64_t* textureLastUsed;
    uint64_t textureUseSerial;
    uint64_t textureFrameStartSerial;
    uint64_t textureResidentBytes;
    uint64_t* texturePageBytes; // Submitted storage per TXTR page, including its palette.
    int32_t* texturePreferredWidth; // Successful logical upload size, retained after eviction.
    int32_t* texturePreferredHeight;
    bool* textureLoadLogged;
    int32_t textureUploadLimit; // Learned conservative size ceiling after GPU OOM; 0 = unknown.
    uint32_t textureUploadErrorLogs;
    bool texture16bpp;
    bool texture8bpp;
    bool texturePaletteSupported;
    bool textureTiles;
    const char* textureCacheSourcePath;
    int32_t* textureAnimationNext; // Bounded original-asset hint table; no pixel data.
    uint32_t textureCount;
#ifdef ENABLE_GLES1
    // Original TXTR pages only; dynamic sprite slots never index this array.
    // A transient preparation failure is retryable and must not disable tiles.
    uint64_t* textureTileRetryAfter;
    GLES1StreamScenePolicy streamScene;
#endif

    GLuint whiteTexture; // 1x1 white pixel for drawing primitives (rectangles, lines, etc.)

    int32_t windowW; // stored from beginFrame for endFrame blit
    int32_t windowH;
    int32_t gameW; // game width (matches the application_surface size)
    int32_t gameH; // game height (matches the application_surface size)

    // Original counts from data.win (dynamic slots start at these indices)
    uint32_t originalTexturePageCount;
    uint32_t originalTpagCount;
    uint32_t originalSpriteCount;

    bool colorWriteR, colorWriteG, colorWriteB, colorWriteA;

    // GML surfaces (each is an FBO with a backing color texture)
    GLuint* surfaces;
    GLuint* surfaceTexture;
    int32_t* surfaceWidth;
    int32_t* surfaceHeight;
    uint32_t surfaceCount;
#ifdef ENABLE_GLES1
    bool fixedRenderRequested; // startup input populated before Runner_create invokes renderer init
    bool compactLargeSurfaces; // immutable game policy; surface API dimensions stay logical
    void* videoUploadScratch; // allocated only while a streaming video surface is uploaded
    size_t videoUploadCapacity;
    int32_t videoUploadOwner;
    bool videoSurfaceActive;
    int32_t videoSurfaceId,videoSurfaceWidth,videoSurfaceHeight;
#endif

    // True if the GPU doesn't support NPOT textures (GL < 2.0), requiring
    // FBO color-attachment textures to have power-of-two dimensions.
    bool needsPOT;

    // Blending mode + factors
    int32_t currentBlendMode;
    int32_t currentSFactor;
    int32_t currentDFactor;
    int32_t currentSFactorAlpha;
    int32_t currentDFactorAlpha;
} GLLegacyRenderer;

bool GLLegacyRenderer_ensureTextureLoaded(GLLegacyRenderer* gl, uint32_t pageId);
Renderer* GLLegacyRenderer_create(void);
#ifdef ENABLE_GLES1
void GLLegacyRenderer_preloadPart(Renderer* renderer,int32_t tpagIndex,int32_t x,int32_t y,int32_t w,int32_t h);
int GLLegacyRenderer_staticTileRunBegin(Renderer* renderer,int32_t tpagIndex,const uint32_t* cells,
    unsigned count,const void* layout,unsigned layoutBytes,float x,float y,float width,float height);
void GLLegacyRenderer_preloadTile(Renderer* renderer,RoomTile* tile);
bool GLLegacyRenderer_frameSkipSafe(Renderer* renderer);
#endif

#endif /* _BS_GL_LEGACY_RENDERER_H_ */
