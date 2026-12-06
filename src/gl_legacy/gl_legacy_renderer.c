#include "gl_legacy_renderer.h"
#include "matrix_math.h"
#include "text_utils.h"
#include "gl_wrappers.h"


#ifdef PLATFORM_PS3
#include "ps3gl.h"
#include "rsxutil.h"
#include "ps3_textures.h"
extern GLuint gPalettedProgram;
extern GLint  gPalettedUPaletteVLoc;
// Activate the paletted shader for a sprite draw. The caller has already bound the index texture (via glBindTexture on TEXUNIT0).
// Sets unit 1 to the CLUT atlas and pushes uPaletteV for the TPAG's row.
#define PS3_PALETTED_BEGIN(tpagIndex) do {                                                  \
    float _v = PS3Textures_getTpagPaletteV(tpagIndex);                                      \
    if (0.0f > _v) break;                                                                   \
    glActiveTexture(GL_TEXTURE1);                                                           \
    glBindTexture(GL_TEXTURE_2D, PS3Textures_getClutTexture());                             \
    glEnable(GL_TEXTURE_2D);                                                                \
    glActiveTexture(GL_TEXTURE0);                                                           \
    glUseProgram(gPalettedProgram);                                                        \
    if (gPalettedUPaletteVLoc >= 0) glUniform1f(gPalettedUPaletteVLoc, _v);               \
} while (0)
#define PS3_PALETTED_END() do {                                                             \
    glUseProgram(0);                                                                        \
    glActiveTexture(GL_TEXTURE1);                                                           \
    glDisable(GL_TEXTURE_2D);                                                               \
    glActiveTexture(GL_TEXTURE0);                                                           \
} while (0)
#elif PLATFORM_VITA
#include <vitaGL.h>
#include "vita_textures.h"
#define PS3_PALETTED_BEGIN(tpagIndex) ((void)0)
#define PS3_PALETTED_END()            ((void)0)
#else
#include <glad/glad.h>
#define PS3_PALETTED_BEGIN(tpagIndex) ((void)0)
#define PS3_PALETTED_END()            ((void)0)
#endif

/* GLES 1.0 exposes multiple texture units only through GL_OES_multitexture.
 * The LF2000 does not advertise that extension, and this renderer only uses
 * texture unit zero, which is already selected by default. */
#if defined(ENABLE_GLES1) && !defined(PLATFORM_PS3) && !defined(PLATFORM_VITA)
#define LEGACY_SELECT_TEXTURE0() ((void)0)
#else
#define LEGACY_SELECT_TEXTURE0() glActiveTexture(GL_TEXTURE0)
#endif
#include "stdio_compat.h"
#include <stdlib.h>
#include "string_compat.h"
#include "math_compat.h"

// Next power-of-two, used for FBO texture dimensions on older GPUs (Intel 82865G etc.)
// that cannot attach NPOT textures to framebuffer objects.
static inline int32_t nextPow2(int32_t v) {
    int32_t r = 1;
    while (r < v) r <<= 1;
    return r;
}

#include "stb_image.h"
#include "stb_ds.h"
#include "utils.h"
#include "image_decoder.h"
#include "performance.h"
#include "gl_common.h"
#include "gl_legacy_gles1.h"
#ifdef ENABLE_GLES1
#include "log.h"
#include "palette8.h"
#include "gles1_surface_geometry.h"
static GLES1SurfaceGeometry glLegacySurfaceGeometry(GLLegacyRenderer* gl,int w,int h) {
    return gles1SurfaceGeometry(gl->compactLargeSurfaces,w,h,gl->needsPOT);
}
#ifndef GL_PALETTE8_RGBA8_OES
#define GL_PALETTE8_RGBA8_OES 0x8B96
#endif
/* Video keeps the game's logical surface dimensions while its decoded
 * content/backing stays within the fixed 240p render budget. Only this slot
 * overrides geometry; ordinary game surfaces retain their existing policy. */
static GLES1SurfaceGeometry glLegacySurfaceBacking(GLLegacyRenderer* gl,int32_t sid) {
    int w=gl->surfaceWidth[sid],h=gl->surfaceHeight[sid];
    if(gl->videoSurfaceActive && sid==gl->videoSurfaceId) {
        int pw=gl->videoSurfaceWidth,ph=gl->videoSurfaceHeight;
        return (GLES1SurfaceGeometry){pw,ph,gl->needsPOT?nextPow2(pw):pw,
            gl->needsPOT?nextPow2(ph):ph,(float)pw/w,(float)ph/h};
    }
    return glLegacySurfaceGeometry(gl,w,h);
}
static uint32_t glDiagnosticCallErrorCount;
static bool glDiagnosticCallSuppressionLogged;
static void glDiagnosticCheckCall(const char* stage, int sourceLine) {
    if (!GLLegacyGLES1_diagnosticsEnabled()) return;
    GLenum error;
    while ((error = glGetError()) != GL_NO_ERROR) {
        if (glDiagnosticCallErrorCount < 64)
            logWarn("GLES1: GL error 0x%04x at %s (gl_legacy_renderer.c:%d)\n", error, stage, sourceLine);
        glDiagnosticCallErrorCount++;
    }
    if (glDiagnosticCallErrorCount >= 64 && !glDiagnosticCallSuppressionLogged) {
        logWarn("GLES1: further renderer GL-call errors suppressed\n");
        glDiagnosticCallSuppressionLogged = true;
    }
}
#undef glBindTexture
static void glBindTextureChecked(GLenum target, GLuint texture, int sourceLine) {
    glDiagnosticCheckCall("before glBindTexture", sourceLine);
    GLLegacyGLES1_bindTexture(target, texture);
    glDiagnosticCheckCall("after glBindTexture", sourceLine);
}
#define glBindTexture(target, texture) glBindTextureChecked((target), (texture), __LINE__)
#endif
/* Upload decoded pixels directly, then pad only the POT edge strips. This
 * avoids holding a second full RGBA page in CPU memory on shared-RAM devices. */
static void uploadRgbaTexture(GLLegacyRenderer* gl, GLuint texture, int32_t width, int32_t height,
                              const uint8_t* pixels, int32_t* outWidth, int32_t* outHeight) {
    int32_t uploadWidth = gl->needsPOT ? nextPow2(width) : width;
    int32_t uploadHeight = gl->needsPOT ? nextPow2(height) : height;
    size_t pixelBytes = gl->texture16bpp ? 2u : 4u;
    GLenum pixelType = gl->texture16bpp ? GL_UNSIGNED_SHORT_4_4_4_4 : GL_UNSIGNED_BYTE;
    const void* uploadPixels = pixels;
    uint16_t* packedPixels = NULL;

    /* GLES1 accepts RGBA data packed as 4 bits per channel. Convert here so
     * both the format and type remain valid on the target's fixed-function API. */
    if (gl->texture16bpp) {
        size_t count = (size_t)width * (size_t)height;
        packedPixels = (uint16_t*)safeMalloc(count * sizeof(uint16_t));
        for (size_t i = 0; i < count; ++i) {
            const uint8_t* src = pixels + i * 4u;
            packedPixels[i] = (uint16_t)(((src[0] >> 4) << 12) |
                                         ((src[1] >> 4) << 8) |
                                         ((src[2] >> 4) << 4) |
                                          (src[3] >> 4));
        }
        uploadPixels = packedPixels;
    }

    glBindTexture(GL_TEXTURE_2D, texture);
    if (uploadWidth == width && uploadHeight == height) {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0,
                     GL_RGBA, pixelType, uploadPixels);
    } else {
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, uploadWidth, uploadHeight, 0,
                     GL_RGBA, pixelType, NULL);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height,
                        GL_RGBA, pixelType, uploadPixels);

        int32_t padRight = uploadWidth - width;
        if (padRight > 0) {
            size_t bytes = (size_t)padRight * (size_t)height * pixelBytes;
            uint8_t* edge = (uint8_t*)safeMalloc(bytes);
            for (int32_t y = 0; y < height; ++y) {
                const uint8_t* lastPixel = (const uint8_t*)uploadPixels + ((size_t)y * width + width - 1) * pixelBytes;
                uint8_t* row = edge + (size_t)y * padRight * pixelBytes;
                for (int32_t x = 0; x < padRight; ++x)
                    memcpy(row + (size_t)x * pixelBytes, lastPixel, pixelBytes);
            }
            glTexSubImage2D(GL_TEXTURE_2D, 0, width, 0, padRight, height,
                            GL_RGBA, pixelType, edge);
            free(edge);
        }

        int32_t padBottom = uploadHeight - height;
        if (padBottom > 0) {
            size_t bytes = (size_t)uploadWidth * (size_t)padBottom * pixelBytes;
            uint8_t* edge = (uint8_t*)safeMalloc(bytes);
            const uint8_t* lastRow = (const uint8_t*)uploadPixels + (size_t)(height - 1) * width * pixelBytes;
            for (int32_t y = 0; y < padBottom; ++y) {
                uint8_t* row = edge + (size_t)y * uploadWidth * pixelBytes;
                memcpy(row, lastRow, (size_t)width * pixelBytes);
                const uint8_t* lastPixel = lastRow + (size_t)(width - 1) * pixelBytes;
                for (int32_t x = width; x < uploadWidth; ++x)
                    memcpy(row + (size_t)x * pixelBytes, lastPixel, pixelBytes);
            }
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, height, uploadWidth, padBottom,
                            GL_RGBA, pixelType, edge);
            free(edge);
        }
    }
    free(packedPixels);
    *outWidth = uploadWidth;
    *outHeight = uploadHeight;
}

#ifdef ENABLE_GLES1
static bool evictOldestTexture(GLLegacyRenderer* gl, uint32_t keepPage);

static GLenum uploadPalettedTexture(GLLegacyRenderer* gl, uint32_t pageId, int32_t width, int32_t height,
                                    const uint8_t* pixels, int32_t* outWidth,
                                    int32_t* outHeight, bool* outExact) {
    int32_t texW = nextPow2(width), texH = nextPow2(height);
    size_t bytes = 0;
    uint8_t* encoded = palette8Encode(pixels, width, height, texW, texH, &bytes, outExact);
    if (!encoded) return GL_OUT_OF_MEMORY;
    // A large probe must not evict smaller pages needed by the scene. If it
    // fails, the caller learns a smaller size instead of emptying the cache.
    glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
    glCompressedTexImage2D(GL_TEXTURE_2D, 0, GL_PALETTE8_RGBA8_OES,
                           texW, texH, 0, (GLsizei)bytes, encoded);
    GLenum error = glGetError();
    free(encoded);
    *outWidth = texW;
    *outHeight = texH;
    return error;
}

static uint8_t* downsampleRgbaNearest(const uint8_t* pixels, int32_t width, int32_t height,
                                      int32_t* outWidth, int32_t* outHeight) {
    int32_t newWidth = width > 1 ? width / 2 : width;
    int32_t newHeight = height > 1 ? height / 2 : height;
    if (newWidth == width && newHeight == height) return NULL;

    size_t count = (size_t)newWidth * (size_t)newHeight;
    uint8_t* reduced = (uint8_t*)safeMalloc(count * 4u);
    if (!reduced) return NULL;

    for (int32_t y = 0; y < newHeight; ++y) {
        int32_t sourceY = (int32_t)(((int64_t)y * height) / newHeight);
        for (int32_t x = 0; x < newWidth; ++x) {
            int32_t sourceX = (int32_t)(((int64_t)x * width) / newWidth);
            memcpy(reduced + ((size_t)y * newWidth + x) * 4u,
                   pixels + ((size_t)sourceY * width + sourceX) * 4u, 4u);
        }
    }
    *outWidth = newWidth;
    *outHeight = newHeight;
    return reduced;
}
#endif

// ===[ Runtime OpenGL extension checks ]===

// Checks whether an OpenGL extension is available. Uses the modern
// (glGetStringi + GL_NUM_EXTENSIONS) path when glGetStringi is non-null
// (GL 3.0+), otherwise falls back to the legacy glGetString(GL_EXTENSIONS)
// approach so the code works with any GL loader (glad, PS3, etc.).
#if !defined(PLATFORM_PS3) && !defined(PLATFORM_VITA)
static bool hasGLExtension(const char* name) {
#ifndef ENABLE_GLES1
    if (glGetStringi) {
        GLint numExts = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &numExts);
        for (GLint i = 0; i < numExts; i++) {
            const char* ext = (const char*)glGetStringi(GL_EXTENSIONS, (GLuint)i);
            if (ext && strcmp(ext, name) == 0)
                return true;
        }
        return false;
    }
#endif
    const char* extStr = (const char*)glGetString(GL_EXTENSIONS);
    if (!extStr) return false;
    size_t len = strlen(name);
    for (const char* p = extStr; (p = strstr(p, name)) != NULL; p++) {
        if ((p == extStr || p[-1] == ' ') && (p[len] == ' ' || p[len] == '\0'))
            return true;
    }
    return false;
}
#endif

static bool hasFBO() {
#if defined(PLATFORM_PS3) || defined(PLATFORM_VITA)
    return true;
#elif defined(ENABLE_GLES1)
    return glad_glGenFramebuffers && glad_glBindFramebuffer && glad_glFramebufferTexture2D &&
           glad_glDeleteFramebuffers && glad_glCheckFramebufferStatus;
#else
    return glGenFramebuffers && glBindFramebuffer && glFramebufferTexture2D &&
           glDeleteFramebuffers && glCheckFramebufferStatus;
#endif
}

// ===[ Helpers ]===

static int32_t scaleViewportCoordinate(int32_t value, int32_t targetSize, int32_t sourceSize) {
    if (sourceSize <= 0 || targetSize <= 0) return value;
    return (int32_t)(((int64_t)value * targetSize) / sourceSize);
}

static void glApplyViewport(GLLegacyRenderer* gl, int32_t x, int32_t y, int32_t w, int32_t h,
                            int32_t targetH) {
    // Runner_drawViews has already scaled app-surface ports to the locked
    // internal resolution. Only convert the top-left Y origin for GL.
    int32_t glX = x;
    int32_t glY = targetH - y - h;
    int32_t glW = w;
    int32_t glH = h;
    glViewport(glX, glY, glW, glH);
    glEnable(GL_SCISSOR_TEST);
    glScissor(glX, glY, glW, glH);

    gl->base.CPortX = glX;
    gl->base.CPortY = glY;
    gl->base.CPortW = glW;
    gl->base.CPortH = glH;
}

// camera_apply: swap the active world->clip projection on the current target without touching its viewport.
static void glApplyProjection(Renderer* renderer, const Matrix4f* viewMatrix, const Matrix4f* projectionMatrix) {

    Matrix4f world = renderer->gmlMatrices[MATRIX_WORLD];
    Matrix4f view = *viewMatrix;
    Matrix4f projection = *projectionMatrix;

    Matrix4f worldView;
    Matrix4f_multiply(&worldView, &view, &world);

    Matrix4f worldViewProjection;
    Matrix4f_multiply(&worldViewProjection, &projection, &worldView);

    renderer->gmlMatrices[MATRIX_VIEW] = view;
    renderer->gmlMatrices[MATRIX_PROJECTION] = projection;
    renderer->gmlMatrices[MATRIX_WORLD_VIEW] = worldView;
    renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION] = worldViewProjection;

#if !defined(PLATFORM_PS3) && !defined(ENABLE_GLES1)
    Matrix4f_flipClipY(&projection);
#endif

    glMatrixMode(GL_PROJECTION);
    glLoadMatrixf(projection.m);
    glMatrixMode(GL_MODELVIEW);
    glLoadMatrixf(worldView.m);
}

// ===[ Vtable Implementations ]===

#ifdef ENABLE_GLES1
/* Small immutable sequence hints, never a draw-order change. A shared TPAG with
 * conflicting next frames is deliberately ambiguous. Oversized asset tables
 * skip this optimization rather than growing the application's RAM budget. */
static int32_t* glBuildAnimationHints(DataWin* dw,uint32_t count,uint32_t sprites) {
    const char* option=getenv("BUTTERSCOTCH_ANIMATION_PRELOAD");
    if(!option || !*option || !strcmp(option,"0") || !count || count>16384)return NULL;
    int32_t* next=malloc((size_t)count*sizeof(*next));if(!next)return NULL;
    for(uint32_t i=0;i<count;++i)next[i]=-1;
    for(uint32_t s=0;s<sprites;++s) {
        Sprite* sprite=&dw->sprt.sprites[s];
        if(!sprite->present || !sprite->tpagIndices || sprite->textureCount<2 || sprite->textureCount>32)continue;
        for(uint32_t f=0;f<sprite->textureCount;++f) {
            int32_t a=sprite->tpagIndices[f],b=sprite->tpagIndices[(f+1)%sprite->textureCount];
            if(a<0 || b<0 || (uint32_t)a>=count || (uint32_t)b>=count || a==b)continue;
            if(dw->tpag.items[a].texturePageId!=dw->tpag.items[b].texturePageId)continue;
            if(next[a]==-1)next[a]=b;else if(next[a]!=b)next[a]=-2;
        }
    }
    return next;
}
#endif

#ifdef ENABLE_GLES1
static void glTextLayoutReset(void);
#endif
static void glInit(Renderer* renderer, DataWin* dataWin) {
#ifdef ENABLE_GLES1
    glTextLayoutReset();
#endif
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    renderer->dataWin = dataWin;

    Matrix4f world;
    Matrix4f_identity(&world);
    renderer->gmlMatrices[MATRIX_WORLD] = world;

#if !defined(PLATFORM_PS3) && !defined(PLATFORM_VITA)
    gl_init_wrappers();
#endif

    if (!hasFBO()) {
        logError("GL: The legacy-gl renderer requires FBO support!\n");
        abort();
    }

#ifdef ENABLE_GLES1
    gl->texturePaletteSupported = glad_glCompressedTexImage2D &&
        hasGLExtension("GL_OES_compressed_paletted_texture");
    bool compressedTiles = GLLegacyGLES1_compressedTilesRequested();
    gl->compactLargeSurfaces=gles1SurfaceCompactionRequested(gl->texture16bpp,gl->fixedRenderRequested,
        dataWin->gen8.fileName,dataWin->gen8.name,dataWin->gen8.displayName);
    if(bsProfileEnabled)fprintf(stderr,"SURFACE policy build=chapter-render-recovery-v1 compact=%u fixed_requested=%u packed=%u\n",
        gl->compactLargeSurfaces,gl->fixedRenderRequested,gl->texture16bpp);
    if (compressedTiles && (!gl->textureTiles || !gl->texturePaletteSupported)) {
        fprintf(stderr, "GLES1: compressed mode requires texture tiles and GL_OES_compressed_paletted_texture\n");
        exit(EXIT_FAILURE);
    }
    if (gl->textureTiles && !GLLegacyGLES1_tilesInitForGame(gl->textureCacheSourcePath,
            dataWin->gen8.fileName,dataWin->gen8.name,dataWin->gen8.displayName)) {
        if (compressedTiles) {
            fprintf(stderr, "GLES1: could not initialize the compressed tile cache\n");
            exit(EXIT_FAILURE);
        }
        gl->textureTiles = false;
        logWarn("GLES1: storage-backed tile cache unavailable; using page upload fallback\n");
    }
    if (gl->texture8bpp) {
        if (gl->texturePaletteSupported)
            logInfo("GLES1: 8bpp palette TXTR uploads enabled (256 RGBA8 colors/page, full size first)\n");
        else
            logWarn("GLES1: palette upload extension/function unavailable; falling back to 16bpp\n");
    }
    if (GLLegacyGLES1_diagnosticsEnabled()) {
        GLint maxTextureSize = 0;
        glGetIntegerv(GL_MAX_TEXTURE_SIZE, &maxTextureSize);
        logInfo("GL diagnostic: vendor=%s\n", (const char*)glGetString(GL_VENDOR));
        logInfo("GL diagnostic: renderer=%s\n", (const char*)glGetString(GL_RENDERER));
        logInfo("GL diagnostic: version=%s maxTextureSize=%d\n",
                (const char*)glGetString(GL_VERSION), maxTextureSize);
        logInfo("GL diagnostic: extensions=%s\n", (const char*)glGetString(GL_EXTENSIONS));
    }
#endif

    // GL 2.0+ has NPOT textures as core; older GL (1.x) may or may not have
    // GL_ARB_texture_non_power_of_two. Only round up to power-of-two on GPUs
    // that actually need it (Intel 82865G etc.).
    {
#if defined(PLATFORM_PS3) || defined(PLATFORM_VITA)
        gl->needsPOT = false;
#else
#ifdef ENABLE_GLES1
        // Keep repeat wrapping valid on ES 1.0/1.1 implementations without OES_texture_npot.
        gl->needsPOT = true;
#else
        GLVer ver = GLCommon_getGLVersion();
        gl->needsPOT = (ver.major < 2) && !hasGLExtension("GL_ARB_texture_non_power_of_two");
#endif
#endif
    }

    // Prepare texture slots for lazy loading (PNG decode deferred to first use)
    glEnable(GL_TEXTURE_2D);
    glDisable(GL_DEPTH_TEST);
#ifdef ENABLE_GLES1
    // The packed render target has four color bits per channel. Keep the
    // driver's spatial dithering off for crisp pixel-art and alpha edges.
    glDisable(GL_DITHER);
    // Explicit ES1 core defaults make transparency proofs valid even if a
    // previous game/context user changed these states. Scripts can still
    // change them; the fast paths then conservatively fall back.
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_LIGHTING);
    glDisable(GL_COLOR_LOGIC_OP);
    glDisable(GL_SAMPLE_ALPHA_TO_ONE);
    glDisable(GL_SAMPLE_COVERAGE);
    glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);
    glBlendEquation(GL_FUNC_ADD);
#endif
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);

#ifdef PLATFORM_PS3
    // TXTR is empty on PS3; page count comes from TEXTURES.BIN.
    gl->textureCount = PS3Textures_getPageCount();
#elif defined(PLATFORM_VITA)
    if (VitaTextures_Active())
        gl->textureCount = VitaTextures_GetPageCount();
    else
        gl->textureCount = dataWin->txtr.count;
#else
    gl->textureCount = dataWin->txtr.count;
#endif
    gl->glTextures = (GLuint *)safeMalloc(gl->textureCount * sizeof(GLuint));
    gl->textureWidths = (int32_t *)safeMalloc(gl->textureCount * sizeof(int32_t));
    gl->textureHeights = (int32_t *)safeMalloc(gl->textureCount * sizeof(int32_t));
    gl->textureUvScaleX = (float *)safeMalloc(gl->textureCount * sizeof(float));
    gl->textureUvScaleY = (float *)safeMalloc(gl->textureCount * sizeof(float));
    gl->textureLoaded = (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    gl->textureUploadFailed = (bool *)safeCalloc(gl->textureCount, sizeof(bool));
#ifdef ENABLE_GLES1
    gl->textureLastUsed = (uint64_t *)safeCalloc(gl->textureCount, sizeof(uint64_t));
    gl->textureTileRetryAfter = (uint64_t *)safeCalloc(gl->textureCount, sizeof(uint64_t));
    gl->texturePageBytes = (uint64_t *)safeCalloc(gl->textureCount, sizeof(uint64_t));
    gl->texturePreferredWidth = (int32_t *)safeCalloc(gl->textureCount, sizeof(int32_t));
    gl->texturePreferredHeight = (int32_t *)safeCalloc(gl->textureCount, sizeof(int32_t));
    gl->textureLoadLogged = (bool *)safeCalloc(gl->textureCount, sizeof(bool));
    gl->textureUseSerial = 0;
    gl->textureResidentBytes = 0;
#endif

    glGenTextures((GLsizei) gl->textureCount, gl->glTextures);

    for (uint32_t i = 0; gl->textureCount > i; i++) {
        gl->textureWidths[i] = 0;
        gl->textureHeights[i] = 0;
        gl->textureUvScaleX[i] = 1.0f;
        gl->textureUvScaleY[i] = 1.0f;
        gl->textureLoaded[i] = false;
    }

    // Create 1x1 white pixel texture for primitive drawing (rectangles, lines, etc.)
    glGenTextures(1, &gl->whiteTexture);
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);
    uint8_t whitePixel[4] = {255, 255, 255, 255};
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, whitePixel);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

#ifdef ENABLE_GLES1
    GLLegacyGLES1_setWhiteTexture(gl->whiteTexture);
#endif
    // Enable blending
    glEnable(GL_BLEND);
    glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

    glBindTexture(GL_TEXTURE_2D, 0);

    // Save original counts so we know which slots are from data.win vs dynamic
    gl->originalTexturePageCount = gl->textureCount;
    gl->originalTpagCount = dataWin->tpag.count;
    gl->originalSpriteCount = dataWin->sprt.count;
#ifdef ENABLE_GLES1
    gl->textureAnimationNext=glBuildAnimationHints(dataWin,gl->originalTpagCount,gl->originalSpriteCount);
#endif

    // application_surface is allocated lazily by glLegacyEnsureApplicationSurface as a normal entry in the surface table.
    gl->surfaces = nullptr;
    gl->surfaceTexture = nullptr;
    gl->surfaceWidth = nullptr;
    gl->surfaceHeight = nullptr;
    gl->surfaceCount = 0;

#ifdef ENABLE_GLES1
    const char* prepare=getenv("BUTTERSCOTCH_TEXTURE_PREPARE");
    if(gl->textureTiles && prepare && *prepare && strcmp(prepare,"0")) {
        unsigned ready=0;fprintf(stderr,"CACHE: preparing %u texture pages before gameplay\n",gl->originalTexturePageCount);
        for(uint32_t page=0;page<gl->originalTexturePageCount;++page) {
            if(GLLegacyRenderer_ensureTextureLoaded(gl,page))++ready;
            if((page+1)%16==0)fprintf(stderr,"CACHE: prepared %u/%u texture pages\n",page+1,gl->originalTexturePageCount);
        }
        fprintf(stderr,"CACHE: texture preparation complete (%u/%u ready)\n",ready,gl->originalTexturePageCount);
        if(bsProfileEnabled) {
            fprintf(stderr,"CACHE: pak hits=%llu builds=%llu errors=%llu decode_ms=%.2f conversion_ms=%.2f\n",
                    (unsigned long long)bsProfile.pakHits,(unsigned long long)bsProfile.pakBuilds,
                    (unsigned long long)bsProfile.pakErrors,bsProfile.ns[BS_PERF_DECODE]/1000000.0,
                    bsProfile.ns[BS_PERF_TILE_BUILD]/1000000.0);
            BSProfile_reset(); // Startup preparation is not a gameplay frame.
        }
    }
#endif
    logInfo("GL: Renderer initialized (%u texture pages)\n", gl->textureCount);
}

static void glDestroy(Renderer* renderer) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
#ifdef ENABLE_GLES1
    glTextLayoutReset();
    GLLegacyGLES1_tilesReset();
    free(gl->videoUploadScratch);
#endif

    glDeleteTextures(1, &gl->whiteTexture);

    glDeleteTextures((GLsizei) gl->textureCount, gl->glTextures);

    for (uint32_t i = 0; gl->surfaceCount > i; i++) {
        if (gl->surfaceTexture[i] != 0) glDeleteTextures(1, &gl->surfaceTexture[i]);
        if (gl->surfaces[i] != 0) glDeleteFramebuffers(1, &gl->surfaces[i]);
    }
    free(gl->surfaces);
    free(gl->surfaceTexture);
    free(gl->surfaceWidth);
    free(gl->surfaceHeight);

    free(gl->glTextures);
    free(gl->textureWidths);
    free(gl->textureHeights);
    free(gl->textureUvScaleX);
    free(gl->textureUvScaleY);
    free(gl->textureLoaded);
    free(gl->textureUploadFailed);
#ifdef ENABLE_GLES1
    free(gl->textureLastUsed);
    free(gl->textureTileRetryAfter);
    free(gl->texturePageBytes);
    free(gl->texturePreferredWidth);
    free(gl->texturePreferredHeight);
    free(gl->textureLoadLogged);
    free(gl->textureAnimationNext);
#endif
    free(gl);
}

#ifdef ENABLE_GLES1
bool GLLegacyRenderer_frameSkipSafe(Renderer* renderer) {
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;Runner* runner=renderer->runner;
    int32_t app=runner->applicationSurfaceId;
    if(!runner->usingAppSurface || app<0 || (uint32_t)app>=gl->surfaceCount || !gl->surfaces[app])return false;
    return GLLegacyGLES1_frameSkipSafe();
}
#endif

#ifdef ENABLE_GLES1
static void glUpdateStreamScene(GLLegacyRenderer* gl) {
    Renderer* renderer=&gl->base;Runner* runner=renderer->runner;
    GLES1StreamScenePolicy* policy=&gl->streamScene;
    if(!policy->checked && renderer->dataWin) {
        gles1StreamSceneInit(policy);
        for(uint32_t i=0;i<renderer->dataWin->objt.count;++i)
            gles1StreamSceneObserve(policy,(int32_t)i,renderer->dataWin->objt.objects[i].name);
    }
    bool known=gles1StreamSceneKnown(policy),dense=false;
    if(known && runner && runner->instancesByObject) {
        for(unsigned i=0;i<GLES1_STREAM_SCENE_OBJECTS && !dense;++i) {
            int32_t object=policy->objects[i];
            // Additional hazard definitions are optional in older variants;
            // the original three still establish the recognized asset set.
            if(!renderer->dataWin || object<0 || (uint32_t)object>=renderer->dataWin->objt.count)continue;
            Instance** bucket=runner->instancesByObject[object];
            for(ptrdiff_t j=0;j<arrlen(bucket);++j)
                if(bucket[j] && bucket[j]->active && !bucket[j]->destroyed){dense=true;break;}
        }
    } else known=false; // Missing runtime metadata keeps the safe strict path.
    GLLegacyGLES1_streamScene(known,dense);
}
#endif

static void glBeginFrame(Renderer* renderer, int32_t gameW, int32_t gameH, int32_t windowW, int32_t windowH) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    int32_t appId=gl->base.runner->applicationSurfaceId;
#ifdef ENABLE_GLES1
    gl->textureFrameStartSerial = gl->textureUseSerial;
    GLLegacyGLES1_frameTargets(gl->base.runner->currentRoomIndex,appId>=0 && (uint32_t)appId<gl->surfaceCount?gl->surfaces[appId]:0,0);
    bool appReady=appId>=0 && (uint32_t)appId<gl->surfaceCount && gl->surfaces[appId]!=0;
    GLLegacyGLES1_frameTargetInfo(appReady?gl->surfaceTexture[appId]:0,
        appReady?(gl->needsPOT?nextPow2(gl->surfaceWidth[appId]):gl->surfaceWidth[appId]):0,
        appReady?(gl->needsPOT?nextPow2(gl->surfaceHeight[appId]):gl->surfaceHeight[appId]):0,windowW,windowH);
    glUpdateStreamScene(gl);
    GLLegacyGLES1_applicationSurfaceReady(appReady);
    GLLegacyGLES1_preloadFrame(gl->base.runner->currentRoomIndex);
#endif

    gl->windowW = windowW;
    gl->windowH = windowH;
    gl->gameW = gameW;
    gl->gameH = gameH;

    // Bind the application_surface (sized/created by Runner_beginFrame's ensureApplicationSurface call right before this).
    if(appId<0 || (uint32_t)appId>=gl->surfaceCount || !gl->surfaces[appId]) {
        GLCommon_bindFramebuffer(GL_FRAMEBUFFER,0);
        glViewport(0,0,windowW,windowH);
        gl->base.CPortX=gl->base.CPortY=0;gl->base.CPortW=windowW;gl->base.CPortH=windowH;
        if(bsProfileEnabled)bsProfileTargets.appFramebuffer=0;
        return;
    }
    if (bsProfileEnabled) {
        bsProfileTargets.appW=gameW;bsProfileTargets.appH=gameH;
        bsProfileTargets.storageW=gl->needsPOT?nextPow2(gl->surfaceWidth[appId]):gl->surfaceWidth[appId];
        bsProfileTargets.storageH=gl->needsPOT?nextPow2(gl->surfaceHeight[appId]):gl->surfaceHeight[appId];
        bsProfileTargets.screenW=windowW;bsProfileTargets.screenH=windowH;
        bsProfileTargets.nativeW=renderer->dataWin->gen8.defaultWindowWidth;
        bsProfileTargets.nativeH=renderer->dataWin->gen8.defaultWindowHeight;
        bsProfileTargets.appFramebuffer=gl->surfaces[appId];
    }
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[appId]);
    glViewport(0, 0, gameW, gameH);
    gl->base.CPortX = 0;
    gl->base.CPortY = 0;
    gl->base.CPortW = gameW;
    gl->base.CPortH = gameH;
    glBindTexture(GL_TEXTURE_2D, 0);
}

static void glBeginView(Renderer* renderer, MAYBE_UNUSED int32_t viewX, MAYBE_UNUSED int32_t viewY, MAYBE_UNUSED int32_t viewW, MAYBE_UNUSED int32_t viewH, int32_t portX, int32_t portY, int32_t portW, int32_t portH, MAYBE_UNUSED float viewAngle) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    glBindTexture(GL_TEXTURE_2D, 0);

    glApplyViewport(gl, portX, portY, portW, portH, gl->gameH);

    int32_t viewCurrent = 0;
    if (renderer->runner->viewsEnabled) {
    viewCurrent = renderer->runner->viewCurrent;
    }
    RuntimeView* view = &renderer->runner->views[viewCurrent];
    gl->base.cameraCurrent = view->cameraId;
    GMLCamera* camera = Runner_getCameraById(renderer->runner, gl->base.cameraCurrent);
    glApplyProjection(renderer,&camera->viewMatrix,&camera->projectionMatrix);
#ifdef ENABLE_GLES1
    GLLegacyGLES1_preloadView(viewCurrent,camera->viewMatrix.m,camera->projectionMatrix.m,portX,portY,portW,portH);
#endif

    LEGACY_SELECT_TEXTURE0();

}

static void glEndView(MAYBE_UNUSED Renderer* renderer) {
    glDisable(GL_SCISSOR_TEST);
}

static void glBeginGUI(Renderer* renderer, int32_t guiW, int32_t guiH, int32_t portX, int32_t portY, int32_t portW, int32_t portH, int32_t targetSurfaceId) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    glBindTexture(GL_TEXTURE_2D, 0);

    if (targetSurfaceId == RENDER_TARGET_HOST_FRAMEBUFFER) {
        GLCommon_bindFramebuffer(GL_FRAMEBUFFER, 0);
        glViewport(0, 0, portW, portH);
        glEnable(GL_SCISSOR_TEST);
        glScissor(0, 0, portW, portH);
    } else {
        require(targetSurfaceId >= 0 && (uint32_t) targetSurfaceId < gl->surfaceCount);
        require(gl->surfaces[targetSurfaceId] != 0);
        GLCommon_bindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[targetSurfaceId]);
        int32_t targetW = gl->surfaceWidth[targetSurfaceId];
        int32_t targetH = gl->surfaceHeight[targetSurfaceId];
#ifdef ENABLE_GLES1
        GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,targetSurfaceId);
        targetW=backing.width;targetH=backing.height;
#endif
        int32_t scaledX = scaleViewportCoordinate(portX, targetW, guiW);
        int32_t scaledY = scaleViewportCoordinate(portY, targetH, guiH);
        int32_t scaledW = scaleViewportCoordinate(portW, targetW, guiW);
        int32_t scaledH = scaleViewportCoordinate(portH, targetH, guiH);
        glApplyViewport(gl, scaledX, scaledY, scaledW, scaledH, targetH);
    }

    //I dunno hopefully this is at least somewhat correct...
    gl->base.cameraCurrent = GUI_CAMERA;
    GMLCamera* camera = &renderer->runner->guiCamera;
    camera->allocated = true;
    camera->viewX = 0.0;
    camera->viewY = 0.0;
    camera->viewWidth = guiW;
    camera->viewHeight = guiH;
    camera->borderX = 0;
    camera->borderY = 0;
    camera->speedX = 0;
    camera->speedY = 0;
    camera->objectId = -1;
    camera->viewAngle = 0;

    Matrix4f projectionMatrix;
    Matrix4f_Orthographic(&projectionMatrix, (float) guiW, (float) guiH, 32000.0, 0.0);
#ifdef ENABLE_GLES1
    // Host GUI needs Y-down screen coordinates. Texture-backed passes retain
    // their existing bottom-up storage so draw_surface samples them upright.
    if(targetSurfaceId==RENDER_TARGET_HOST_FRAMEBUFFER)Matrix4f_flipClipY(&projectionMatrix);
#endif

    Matrix4f viewMatrix;
    float x = (float) guiW * 0.5f;
    float y = (float) guiH * 0.5f;
    Matrix4f_identity(&viewMatrix);
    Matrix4f_LookAt(&viewMatrix, x, y, -16000.0, x, y, 16000.0, 0.0, 1.0, 0.0);
    camera->viewMatrix = viewMatrix;
    camera->projectionMatrix = projectionMatrix;
    glApplyProjection(renderer,&camera->viewMatrix,&camera->projectionMatrix);

    LEGACY_SELECT_TEXTURE0();
}

static void glSetGuiProjection(MAYBE_UNUSED Renderer* renderer, int32_t guiW, int32_t guiH, int32_t portW, int32_t portH, bool renderingToUserSurface) {
    Matrix4f projection;
    Matrix4f_guiProjection(&projection, (float) guiW, (float) guiH, (float) portW, (float) portH);
    // GL surfaces are stored bottom-up and draw_surface samples them with vertical flip.

    renderer->cameraCurrent = GUI_CAMERA;
    GMLCamera* camera = &renderer->runner->guiCamera;
    camera->allocated = true;
    camera->viewX = 0.0;
    camera->viewY = 0.0;
    camera->viewWidth = guiW;
    camera->viewHeight = guiH;
    camera->borderX = 0;
    camera->borderY = 0;
    camera->speedX = 0;
    camera->speedY = 0;
    camera->objectId = -1;
    camera->viewAngle = 0;

    //yeah no I have no idea how to do the GUI
    Matrix4f projectionMatrix;
    Matrix4f_Orthographic(&projectionMatrix, (float) guiW, (float) guiH, 32000.0, 0.0);
    // Flip the projection when we are rendering to a user surface so it comes back upright.
#ifdef ENABLE_GLES1
    (void)renderingToUserSurface;
    if(GLCommon_getFramebufferBinding()==0)Matrix4f_flipClipY(&projectionMatrix);
#else
    if (renderingToUserSurface) Matrix4f_flipClipY(&projectionMatrix);
#endif
    Matrix4f viewMatrix;
    float x = (float) guiW * 0.5f;
    float y = (float) guiH * 0.5f;
    Matrix4f_identity(&viewMatrix);
    Matrix4f_LookAt(&viewMatrix, x, y, -16000.0, x, y, 16000.0, 0.0, 1.0, 0.0);
    camera->viewMatrix = viewMatrix;
    camera->projectionMatrix = projectionMatrix;
    glApplyProjection(renderer,&camera->viewMatrix,&camera->projectionMatrix);
}

static void glEndGUI(MAYBE_UNUSED Renderer* renderer) {
    glDisable(GL_SCISSOR_TEST);
}

static void glEndFrameInit(Renderer* renderer) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (renderer->runner->usingAppSurface && !renderer->runner->appSurfaceAutoDraw) {
        GLCommon_bindFramebuffer(GL_FRAMEBUFFER, 0);
        return;
    }
    int32_t appId = gl->base.runner->applicationSurfaceId;
    if(appId<0 || (uint32_t)appId>=gl->surfaceCount || !gl->surfaces[appId]){GLCommon_bindFramebuffer(GL_FRAMEBUFFER,0);return;}
    GLCommon_beginLetterboxBlit(gl->surfaces[appId], gl->surfaceTexture[appId], 0);
}

static void glEndFrameEnd(Renderer* renderer) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (renderer->runner->usingAppSurface && !renderer->runner->appSurfaceAutoDraw) {
        return;
    }
    int32_t appId = gl->base.runner->applicationSurfaceId;
    if(appId<0 || (uint32_t)appId>=gl->surfaceCount || !gl->surfaces[appId]){GLCommon_bindFramebuffer(GL_FRAMEBUFFER,0);return;}
    GLCommon_beginLetterboxBlit(gl->surfaces[appId], gl->surfaceTexture[appId], 0);
    GLCommon_endLetterboxBlit(gl->surfaceWidth[appId], gl->surfaceHeight[appId], gl->gameW, gl->gameH, gl->windowW, gl->windowH, 0);
}

static void glRendererFlush(MAYBE_UNUSED Renderer* renderer) {
#ifdef ENABLE_GLES1
    GLLegacyGLES1_flush();
#endif
}

static void glClearScreen(MAYBE_UNUSED Renderer* renderer, uint32_t color, float alpha) {
    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

    // GML draw_clear ignores the active scissor and clears the whole target. Disable scissor for the clear and restore it after.

    glClearColor(r, g, b, alpha);
    glClear(GL_COLOR_BUFFER_BIT);

}

// Lazily decodes and uploads a TXTR page on first access.
// Returns true if the texture is ready, false if it failed to decode.
#ifdef ENABLE_GLES1
#define LEGACY_TEXTURE_CACHE_BUDGET (16u * 1024u * 1024u)

/* Cache preparation can fail temporarily because its decoded pixels,
 * metadata or backing storage cannot be allocated. Keep already working
 * pages live and retry only the failed page, at most once per second. The
 * deadline is functional state, independent of profiler timers and counters. */
static void deferTilePreparation(GLLegacyRenderer* gl,uint32_t pageId,const char* stage) {
    if(gl->textureTileRetryAfter && pageId<gl->originalTexturePageCount) {
        uint64_t now=nowNanos(),delay=UINT64_C(1000000000);
        gl->textureTileRetryAfter[pageId]=now>UINT64_MAX-delay?UINT64_MAX:now+delay;
    }
    if(bsProfileEnabled && gl->textureUploadErrorLogs++<16)
        fprintf(stderr,"GLES1: TXTR page %u %s deferred; tiled preparation retry in 1000 ms\n",pageId,stage);
}

static bool evictOldestTexture(GLLegacyRenderer* gl, uint32_t keepPage) {
    uint32_t oldestPage = gl->originalTexturePageCount;
    uint64_t oldestUse = UINT64_MAX;
    for (uint32_t i = 0; i < gl->originalTexturePageCount; ++i) {
        if (i == keepPage || !gl->textureLoaded[i]) continue;
        if (!gl->texturePageBytes[i]) continue; // Logical tiled pages own no whole-page GPU storage.
        // Do not make pages used by this frame chase each other out of RAM.
        if (gl->textureLastUsed[i] > gl->textureFrameStartSerial) continue;
        if (gl->textureLastUsed[i] < oldestUse) {
            oldestUse = gl->textureLastUsed[i];
            oldestPage = i;
        }
    }
    if (oldestPage == gl->originalTexturePageCount) return false;

    uint64_t bytes = gl->texturePageBytes[oldestPage];
    glDeleteTextures(1, &gl->glTextures[oldestPage]);
    gl->glTextures[oldestPage] = 0;
    glGenTextures(1, &gl->glTextures[oldestPage]);
    gl->textureWidths[oldestPage] = 0;
    gl->textureHeights[oldestPage] = 0;
    gl->textureLoaded[oldestPage] = false;
    gl->textureLastUsed[oldestPage] = 0;
    gl->texturePageBytes[oldestPage] = 0;
    gl->textureResidentBytes = bytes > gl->textureResidentBytes ? 0 : gl->textureResidentBytes - bytes;
    return true;
}

static void evictTextureForBudget(GLLegacyRenderer* gl, uint32_t keepPage, uint64_t incomingBytes) {
    while (gl->textureResidentBytes + incomingBytes > LEGACY_TEXTURE_CACHE_BUDGET) {
        if (!evictOldestTexture(gl, keepPage)) break;
    }
}
#endif

bool GLLegacyRenderer_ensureTextureLoaded(GLLegacyRenderer* gl, uint32_t pageId) {
    if (gl->textureUploadFailed[pageId]) return false;
    if (gl->textureLoaded[pageId]) {
#ifdef ENABLE_GLES1
        if(gl->textureTiles && !GLLegacyGLES1_tilesPageValid(gl->glTextures[pageId])) {
            gl->textureLoaded[pageId]=false;
            return GLLegacyRenderer_ensureTextureLoaded(gl,pageId);
        }
        gl->textureLastUsed[pageId] = ++gl->textureUseSerial;
#endif
        return (gl->textureWidths[pageId] != 0);
    }
#ifndef ENABLE_GLES1
    gl->textureLoaded[pageId] = true;
#else
    if(gl->textureTileRetryAfter && pageId<gl->originalTexturePageCount &&
       gl->textureTileRetryAfter[pageId]) {
        if(nowNanos()<gl->textureTileRetryAfter[pageId])return false;
        gl->textureTileRetryAfter[pageId]=0;
    }
#endif

    int w, h;
    uint8_t* pixels = nullptr;
#ifdef PLATFORM_PS3
    // We'll load the textures on demand.
    if (!PS3Textures_loadPage(pageId, &w, &h, &pixels)) {
        logWarn("GL: PS3 page %u has no pixels\n", pageId);
        return false;
    }
    gl->textureWidths[pageId] = w;
    gl->textureHeights[pageId] = h;

    LEGACY_SELECT_TEXTURE0();
    glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RED, w, h, 0, GL_RED, GL_UNSIGNED_BYTE, pixels);
    // Nearest is mandatory for index textures, bilinear would interpolate palette indices into nonsense colors.
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

    free(pixels);
#elif defined(PLATFORM_VITA)
    if (VitaTextures_Active()) {
        glBindTexture(GL_TEXTURE_2D, gl->glTextures[pageId]);
        if (!VitaTextures_LoadPage(pageId, &gl->textureWidths[pageId], &gl->textureHeights[pageId])) {
            logError("GL: Failed to load Vita TXTR page %u", pageId);
            return false;
        }
        logInfo("GL: Loaded TXTR page %u (%dx%d)\n", pageId, gl->textureWidths[pageId], gl->textureHeights[pageId]);
        return true;
    }
#endif
    DataWin* dw = gl->base.dataWin;
    Texture* txtr = &dw->txtr.textures[pageId];

#ifdef ENABLE_GLES1
    if(gl->textureTiles && pageId<gl->originalTexturePageCount &&
        GLLegacyGLES1_tilesRestore(gl->glTextures[pageId],pageId,&gl->textureWidths[pageId],&gl->textureHeights[pageId])) {
        gl->textureUvScaleX[pageId]=gl->textureUvScaleY[pageId]=1.0f;
        gl->textureLoaded[pageId]=true;
        if(gl->textureTileRetryAfter)gl->textureTileRetryAfter[pageId]=0;
        gl->textureLastUsed[pageId]=++gl->textureUseSerial;gl->texturePageBytes[pageId]=0;
        return true;
    }
#endif
    uint64_t profileDecodeStart = BSProfile_start();
    DataWin_loadTxtrIfNeeded(dw, pageId);

    bool gm2022_5 = DataWin_isVersionAtLeast(dw, 2022, 5, 0, 0);
    pixels = ImageDecoder_decodeToRgba(txtr->blobData, (size_t) txtr->blobSize, gm2022_5, &w, &h);
    BSProfile_end(BS_PERF_DECODE, profileDecodeStart);
    if (bsProfileEnabled) ++bsProfile.pages;
    if (pixels == nullptr) {
        if(!txtr->mapped){free(txtr->blobData);txtr->blobData=nullptr;}
#ifdef ENABLE_GLES1
        if(gl->textureTiles && pageId<gl->originalTexturePageCount && GLLegacyGLES1_compressedTilesRequested())
            deferTilePreparation(gl,pageId,"decode");
#endif
        logWarn("GL: Failed to decode TXTR page %u\n", pageId);
        return false;
    }
    if (!txtr->mapped) {
        free(txtr->blobData);
        txtr->blobData = nullptr;
    }

#ifdef ENABLE_GLES1
    if (gl->textureTiles && pageId < gl->originalTexturePageCount) {
        uint64_t profileBuildStart = BSProfile_start();
        bool registered = GLLegacyGLES1_tilesRegister(gl->glTextures[pageId], pixels, w, h,
                                      &gl->textureWidths[pageId], &gl->textureHeights[pageId]);
        BSProfile_end(BS_PERF_TILE_BUILD, profileBuildStart);
        if (registered) {
            free(pixels);
            GLLegacyGLES1_tilesStore(gl->glTextures[pageId],pageId,w,h);
            gl->textureUvScaleX[pageId] = gl->textureUvScaleY[pageId] = 1.0f;
            gl->textureLoaded[pageId] = true;
            if(gl->textureTileRetryAfter)gl->textureTileRetryAfter[pageId]=0;
            gl->textureLastUsed[pageId] = ++gl->textureUseSerial;
            gl->texturePageBytes[pageId] = 0;
            logInfo("GLES1: tiled TXTR page %u source=%dx%d virtual=%dx%d full resolution (no whole-page GPU allocation)\n",
                    pageId, w, h, gl->textureWidths[pageId], gl->textureHeights[pageId]);
            return true;
        }
        if(GLLegacyGLES1_compressedTilesRequested()) {
            free(pixels);
            deferTilePreparation(gl,pageId,"tile backing");
            return false;
        }
        gl->textureTiles = false;
        logWarn("GLES1: tile backing failed for page %u; using page upload fallback\n", pageId);
    }
    if (GLLegacyGLES1_compressedTilesRequested()) {
        free(pixels);
        gl->textureUploadFailed[pageId] = true;
        fprintf(stderr, "GLES1: TXTR page %u could not be prepared as compressed tiles\n", pageId);
        return false;
    }
    bool paletted = gl->texture8bpp && gl->texturePaletteSupported;
    bool paletteExact = false;
    int32_t originalWidth = w;
    int32_t originalHeight = h;
    int32_t uploadInputWidth = w;
    int32_t uploadInputHeight = h;
    int32_t uploadedWidth = 0;
    int32_t uploadedHeight = 0;
    uint8_t* uploadPixels = pixels;
    GLenum uploadError = GL_NO_ERROR;

    // An evicted page retains its last successful size. Other pages inherit
    // the learned GPU ceiling so 2048px probes cannot thrash every frame.
    while ((gl->texturePreferredWidth[pageId] > 0 &&
            (uploadInputWidth > gl->texturePreferredWidth[pageId] ||
             uploadInputHeight > gl->texturePreferredHeight[pageId])) ||
           (gl->textureUploadLimit > 0 &&
            (uploadInputWidth > gl->textureUploadLimit || uploadInputHeight > gl->textureUploadLimit))) {
        int32_t smallerWidth, smallerHeight;
        uint8_t* smaller = downsampleRgbaNearest(uploadPixels, uploadInputWidth,
                                                uploadInputHeight, &smallerWidth, &smallerHeight);
        if (!smaller) { free(uploadPixels); return false; }
        free(uploadPixels);
        uploadPixels = smaller;
        uploadInputWidth = smallerWidth;
        uploadInputHeight = smallerHeight;
    }

    for (int attempt = 0; attempt < 4; ++attempt) {
        while (glGetError() != GL_NO_ERROR) {}
        if (paletted) {
            uint64_t bytes = (uint64_t)(uint32_t)nextPow2(uploadInputWidth) *
                             (uint32_t)nextPow2(uploadInputHeight) + 1024u;
            evictTextureForBudget(gl, pageId, bytes);
            uploadError = gl->textureResidentBytes + bytes > LEGACY_TEXTURE_CACHE_BUDGET ? GL_OUT_OF_MEMORY :
                uploadPalettedTexture(gl, pageId, uploadInputWidth,
                    uploadInputHeight, uploadPixels, &uploadedWidth, &uploadedHeight, &paletteExact);
            if (uploadError != GL_NO_ERROR && uploadError != GL_OUT_OF_MEMORY) {
                logWarn("GLES1: palette upload rejected 0x%04x page=%u; retrying full size as 16bpp\n",
                        uploadError, pageId);
                gl->texturePaletteSupported = false;
                paletted = false;
                glDeleteTextures(1, &gl->glTextures[pageId]);
                glGenTextures(1, &gl->glTextures[pageId]);
                while (glGetError() != GL_NO_ERROR) {}
            }
        }
        if (!paletted) {
            uint64_t bytes = (uint64_t)(uint32_t)(gl->needsPOT ? nextPow2(uploadInputWidth) : uploadInputWidth) *
                (uint64_t)(uint32_t)(gl->needsPOT ? nextPow2(uploadInputHeight) : uploadInputHeight) *
                (gl->texture16bpp ? 2u : 4u);
            evictTextureForBudget(gl, pageId, bytes);
            if (gl->textureResidentBytes + bytes > LEGACY_TEXTURE_CACHE_BUDGET) {
                uploadError = GL_OUT_OF_MEMORY;
            } else {
                uploadRgbaTexture(gl, gl->glTextures[pageId], uploadInputWidth, uploadInputHeight,
                                  uploadPixels, &uploadedWidth, &uploadedHeight);
                uploadError = glGetError();
            }
        }
        if (uploadError == GL_NO_ERROR) break;

        if (gl->textureUploadErrorLogs++ < 16)
            logWarn("GLES1: TXTR page %u upload failed 0x%04x at %dx%d\n",
                    pageId, uploadError, uploadInputWidth, uploadInputHeight);
        if (uploadError != GL_OUT_OF_MEMORY || attempt == 3 ||
            (uploadInputWidth <= 256 && uploadInputHeight <= 256)) break;

        int32_t smallerWidth = 0, smallerHeight = 0;
        uint8_t* smallerPixels = downsampleRgbaNearest(uploadPixels, uploadInputWidth,
                                                       uploadInputHeight, &smallerWidth,
                                                       &smallerHeight);
        if (!smallerPixels) break;
        free(uploadPixels);
        uploadPixels = smallerPixels;
        uploadInputWidth = smallerWidth;
        uploadInputHeight = smallerHeight;

        int32_t limit = smallerWidth > smallerHeight ? smallerWidth : smallerHeight;
        if (!gl->textureUploadLimit || limit < gl->textureUploadLimit) {
            gl->textureUploadLimit = limit;
            logWarn("GLES1: texture memory pressure: remembering size ceiling %d; keeping resident pages\n", limit);
        }

        glDeleteTextures(1, &gl->glTextures[pageId]);
        glFinish();
        glGenTextures(1, &gl->glTextures[pageId]);
    }

    free(uploadPixels);

    if (uploadError != GL_NO_ERROR) {
        gl->textureUploadFailed[pageId] = true;
        gl->textureWidths[pageId] = 0;
        gl->textureHeights[pageId] = 0;
        logError("GLES1: giving up on TXTR page %u after upload error 0x%04x\n",
                 pageId, uploadError);
        return false;
    }

    gl->textureWidths[pageId] = uploadedWidth;
    gl->textureHeights[pageId] = uploadedHeight;
    gl->textureUvScaleX[pageId] = (float)uploadInputWidth / (float)originalWidth;
    gl->textureUvScaleY[pageId] = (float)uploadInputHeight / (float)originalHeight;
    gl->texturePreferredWidth[pageId] = uploadInputWidth;
    gl->texturePreferredHeight[pageId] = uploadInputHeight;
    gl->texturePageBytes[pageId] = (uint64_t)(uint32_t)uploadedWidth * (uint32_t)uploadedHeight *
        (paletted ? 1u : (gl->texture16bpp ? 2u : 4u)) + (paletted ? 1024u : 0u);
    if (!gl->textureLoadLogged[pageId]) {
        logInfo("GLES1: TXTR page %u format=%s source=%dx%d upload=%dx%d bytes=%llu%s\n", pageId,
            paletted ? "PALETTE8_RGBA8_OES" : (gl->texture16bpp ? "RGBA4444" : "RGBA8888"),
            originalWidth, originalHeight, uploadedWidth, uploadedHeight,
            (unsigned long long)gl->texturePageBytes[pageId],
            paletted ? (paletteExact ? " palette=exact" : " palette=quantized") : "");
        gl->textureLoadLogged[pageId] = true;
    }
#else
    uploadRgbaTexture(gl, gl->glTextures[pageId], w, h, pixels,
                      &gl->textureWidths[pageId], &gl->textureHeights[pageId]);
    free(pixels);
    gl->textureUvScaleX[pageId] = 1.0f;
    gl->textureUvScaleY[pageId] = 1.0f;
#endif

    gl->textureLoaded[pageId] = true;
#ifdef ENABLE_GLES1
    gl->textureLastUsed[pageId] = ++gl->textureUseSerial;
    gl->textureResidentBytes += gl->texturePageBytes[pageId];
#endif

    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);
#ifndef ENABLE_GLES1
    logInfo("GL: Loaded TXTR page %u source=%dx%d upload=%dx%d\n", pageId, w, h,
            gl->textureWidths[pageId], gl->textureHeights[pageId]);
#endif
    return true;
}

#ifdef ENABLE_GLES1
void GLLegacyRenderer_preloadPart(Renderer* renderer,int32_t tpagIndex,int32_t x,int32_t y,int32_t w,int32_t h) {
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;
    DataWin* dw=renderer->dataWin;
    if(tpagIndex<0 || (uint32_t)tpagIndex>=dw->tpag.count || w<=0 || h<=0) return;
    TexturePageItem* t=&dw->tpag.items[tpagIndex];int page=t->texturePageId;
    if(page<0 || (uint32_t)page>=gl->textureCount || !GLLegacyRenderer_ensureTextureLoaded(gl,(uint32_t)page)) return;
    float uf=gl->textureUvScaleX[page]/gl->textureWidths[page];
    float vf=gl->textureUvScaleY[page]/gl->textureHeights[page];
    float sx=(float)t->sourceX+(float)x,sy=(float)t->sourceY+(float)y;
    GLLegacyGLES1_preloadRect(gl->glTextures[page],sx*uf,sy*vf,(sx+w)*uf,(sy+h)*vf);
}

void GLLegacyRenderer_preloadTile(Renderer* renderer,RoomTile* tile) {
    int32_t index=Renderer_resolveObjectTPAGIndex(renderer->dataWin,tile);
    if(index<0 || (uint32_t)index>=renderer->dataWin->tpag.count) return;
    TexturePageItem* t=&renderer->dataWin->tpag.items[index];
    int64_t x=tile->sourceX>t->targetX?tile->sourceX:t->targetX;
    int64_t y=tile->sourceY>t->targetY?tile->sourceY:t->targetY;
    int64_t right=(int64_t)tile->sourceX+tile->width,bottom=(int64_t)tile->sourceY+tile->height;
    if(right>(int64_t)t->targetX+t->sourceWidth)right=(int64_t)t->targetX+t->sourceWidth;
    if(bottom>(int64_t)t->targetY+t->sourceHeight)bottom=(int64_t)t->targetY+t->sourceHeight;
    if(right>x && bottom>y)GLLegacyRenderer_preloadPart(renderer,index,(int32_t)(x-t->targetX),(int32_t)(y-t->targetY),(int32_t)(right-x),(int32_t)(bottom-y));
}

static uint32_t glDiagnosticStateErrorCount;
static bool glDiagnosticSuppressionLogged;
static void glDiagnosticCheck(const char* stage, uint32_t pageId) {
    if (!GLLegacyGLES1_diagnosticsEnabled()) return;
    GLenum error;
    while ((error = glGetError()) != GL_NO_ERROR) {
        if (glDiagnosticStateErrorCount < 64)
            logWarn("GLES1: GL error 0x%04x at %s (texturePage=%u)\n", error, stage, pageId);
        glDiagnosticStateErrorCount++;
    }
    if (glDiagnosticStateErrorCount >= 64 && !glDiagnosticSuppressionLogged) {
        logWarn("GLES1: further renderer-state errors suppressed\n");
        glDiagnosticSuppressionLogged = true;
    }
}
static uint32_t glDiagnosticSpriteRequests;
static uint32_t glDiagnosticSpriteRequest(const char* path, int32_t tpagIndex, float x, float y) {
    if (!GLLegacyGLES1_diagnosticsEnabled() || glDiagnosticSpriteRequests >= 32) return 0;
    uint32_t id = ++glDiagnosticSpriteRequests;
    logInfo("GLES1: sprite request #%u path=%s tpag=%d pos=%.1f,%.1f\n", id, path, tpagIndex, x, y);
    return id;
}
static void glDiagnosticSpriteReady(uint32_t id, int32_t pageId, GLuint texture, int32_t width, int32_t height) {
    if (id != 0)
        logInfo("GLES1: sprite ready #%u page=%d texture=%u size=%dx%d\n", id, pageId, texture, width, height);
}
#endif

#ifdef ENABLE_GLES1
static void glPreloadSpriteRect(GLLegacyRenderer* gl,int32_t tpagIndex,GLuint logical,
                                 float u0,float v0,float u1,float v1) {
    if(!GLLegacyGLES1_preloadDrawBegin(logical,u0,v0,u1,v1))return;
    DataWin* dw=gl->base.dataWin;
    if(gl->textureAnimationNext && tpagIndex>=0 && (uint32_t)tpagIndex<gl->originalTpagCount) {
        int32_t next=gl->textureAnimationNext[tpagIndex];
        if(next>=0 && (uint32_t)next<dw->tpag.count) {
            TexturePageItem* a=&dw->tpag.items[tpagIndex];TexturePageItem* b=&dw->tpag.items[next];
            int page=a->texturePageId;
            if(page>=0 && (uint32_t)page<gl->textureCount && b->texturePageId==page &&
               b->sourceWidth>0 && b->sourceHeight>0) {
                float uf=gl->textureUvScaleX[page]/gl->textureWidths[page];
                float vf=gl->textureUvScaleY[page]/gl->textureHeights[page];
                GLLegacyGLES1_preloadHintRect(logical,b->sourceX*uf,b->sourceY*vf,
                    (b->sourceX+b->sourceWidth)*uf,(b->sourceY+b->sourceHeight)*vf);
            }
        }
    }
    GLLegacyGLES1_preloadEnd();
}
#endif

static void glDrawSprite(Renderer* renderer, int32_t tpagIndex, float x, float y, float originX, float originY, float xscale, float yscale, float angleDeg, uint32_t color, float alpha) {
#ifdef ENABLE_GLES1
    uint32_t spriteTraceId = glDiagnosticSpriteRequest("sprite", tpagIndex, x, y);
#endif
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    if (0 > tpagIndex || dw->tpag.count <= (uint32_t) tpagIndex) return;

    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    int16_t pageId = tpag->texturePageId;
    if (0 > pageId || gl->textureCount <= (uint32_t) pageId) return;
    // Use targetWidth/Height (draw size in bounding rect), not sourceWidth/Height (texture sample size).
    // They differ when the texture was auto-downscaled by GMS to fit a texture page.
    float localX0 = (float) tpag->targetX - originX;
    float localY0 = (float) tpag->targetY - originY;
    float localX1 = localX0 + (float) tpag->targetWidth;
    float localY1 = localY0 + (float) tpag->targetHeight;

    float x0, y0, x1, y1, x2, y2, x3, y3;
    if (angleDeg == 0.0f) {
        // Preserve trimmed origins and signed scales without building a matrix.
        x0 = x3 = localX0 * xscale + x;
        x1 = x2 = localX1 * xscale + x;
        y0 = y1 = localY0 * yscale + y;
        y2 = y3 = localY1 * yscale + y;
    } else {
        // Y-down coordinates require the negative GML angle.
        float angleRad = -angleDeg * ((float) M_PI / 180.0f);
        Matrix4f transform;
        Matrix4f_setTransform2D(&transform, x, y, xscale, yscale, angleRad);
        Matrix4f_transformPoint(&transform, localX0, localY0, &x0, &y0);
        Matrix4f_transformPoint(&transform, localX1, localY0, &x1, &y1);
        Matrix4f_transformPoint(&transform, localX1, localY1, &x2, &y2);
        Matrix4f_transformPoint(&transform, localX0, localY1, &x3, &y3);
    }

#ifdef ENABLE_GLES1
    const float cullQuad[8] = {x0,y0,x1,y1,x2,y2,x3,y3};
    if (angleDeg==0.0f ? !GLLegacyGLES1_rectVisible(x0,y0,x2,y2) : !GLLegacyGLES1_quadVisible(cullQuad)) return;
#endif

#ifdef ENABLE_GLES1
    glDiagnosticCheck("before ensureTextureLoaded", (uint32_t)pageId);
#endif
    if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pageId)) return;
#ifdef ENABLE_GLES1
    glDiagnosticSpriteReady(spriteTraceId, pageId, gl->glTextures[pageId], gl->textureWidths[pageId], gl->textureHeights[pageId]);
#endif
#ifdef ENABLE_GLES1
    glDiagnosticCheck("after ensureTextureLoaded", (uint32_t)pageId);
#endif

    GLuint texId = gl->glTextures[pageId];
    int32_t texW = gl->textureWidths[pageId];
    int32_t texH = gl->textureHeights[pageId];

#ifdef ENABLE_GLES1
    glDiagnosticCheck("before glBindTexture", (uint32_t)pageId);
#endif
    glBindTexture(GL_TEXTURE_2D, texId);
#ifdef ENABLE_GLES1
    glDiagnosticCheck("after glBindTexture", (uint32_t)pageId);
#endif
    PS3_PALETTED_BEGIN(tpagIndex);
#ifdef ENABLE_GLES1
    glDiagnosticCheck("after palette setup", (uint32_t)pageId);
#endif

    // Compute normalized UVs from TPAG source rect
    float u0 = (float) tpag->sourceX * gl->textureUvScaleX[pageId] / (float) texW;
    float v0 = (float) tpag->sourceY * gl->textureUvScaleY[pageId] / (float) texH;
    float u1 = (float) (tpag->sourceX + tpag->sourceWidth) * gl->textureUvScaleX[pageId] / (float) texW;
    float v1 = (float) (tpag->sourceY + tpag->sourceHeight) * gl->textureUvScaleY[pageId] / (float) texH;

    // Convert BGR color to RGB floats
    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

#ifdef ENABLE_GLES1
    if(GLLegacyGLES1_compactSpriteRect(&texId,&u0,&v0,&u1,&v1,false)) {
        glBindTexture(GL_TEXTURE_2D,texId);GLLegacyGLES1_preloadDrawRect(texId,u0,v0,u1,v1);
    } else glPreloadSpriteRect(gl,tpagIndex,texId,u0,v0,u1,v1);
#endif
    glBegin(GL_QUADS);
        // Vertex 0: top-left
        glColor4f(r, g, b, alpha);
        glTexCoord2f(u0, v0);
        glVertex2f(x0, y0);

        // Vertex 1: top-right

        glTexCoord2f(u1, v0);
        glVertex2f(x1, y1);

        // Vertex 2: bottom-right

        glTexCoord2f(u1, v1);
        glVertex2f(x2, y2);

        // Vertex 3: bottom-left

        glTexCoord2f(u0, v1);
        glVertex2f(x3, y3);
    glEnd();
    PS3_PALETTED_END();
}

static void glDrawSpriteTiled(Renderer* renderer, int32_t tpagIndex, float originX, float originY, float x, float y, float xscale, float yscale, bool tileX, bool tileY, float roomW, float roomH, uint32_t color, float alpha) {
#ifdef ENABLE_GLES1
    uint32_t spriteTraceId = glDiagnosticSpriteRequest("tiled", tpagIndex, x, y);
#endif
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    if (0 > tpagIndex || dw->tpag.count <= (uint32_t) tpagIndex) return;

    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    int16_t pageId = tpag->texturePageId;
    if (0 > pageId || gl->textureCount <= (uint32_t) pageId) return;
    float axScale = fabsf(xscale);
    float ayScale = fabsf(yscale);
    float tileW = (float) tpag->boundingWidth * axScale;
    float tileH = (float) tpag->boundingHeight * ayScale;
    if (0 >= tileW || 0 >= tileH) return;

    float startX, endX, startY, endY;
    if (tileX) {
        startX = fmodf(x - originX * axScale, tileW);
        if (startX > 0) startX -= tileW;
        endX = roomW;
    } else {
        startX = x - originX * axScale;
        endX = startX + tileW;
    }
    if (tileY) {
        startY = fmodf(y - originY * ayScale, tileH);
        if (startY > 0) startY -= tileH;
        endY = roomH;
    } else {
        startY = y - originY * ayScale;
        endY = startY + tileH;
    }

    // Use targetWidth/Height (draw size in bounding rect), not sourceWidth/Height (texture sample size).
    // They differ when the texture was auto-downscaled by GMS to fit a texture page.
    float localX0 = (float) tpag->targetX - originX;
    float localY0 = (float) tpag->targetY - originY;
    float localX1 = localX0 + (float) tpag->targetWidth;
    float localY1 = localY0 + (float) tpag->targetHeight;
    float sx0 = xscale * localX0;
    float sy0 = yscale * localY0;
    float sx1 = xscale * localX1;
    float sy1 = yscale * localY1;

#ifdef ENABLE_GLES1
    float visibleLeft, visibleTop, visibleRight, visibleBottom;
    if (GLLegacyGLES1_visibleBounds(&visibleLeft, &visibleTop, &visibleRight, &visibleBottom)) {
        float minOffsetX = originX*axScale + fminf(sx0,sx1);
        float maxOffsetX = originX*axScale + fmaxf(sx0,sx1);
        float minOffsetY = originY*ayScale + fminf(sy0,sy1);
        float maxOffsetY = originY*ayScale + fmaxf(sy0,sy1);
        startX += fmaxf(0, floorf((visibleLeft-maxOffsetX-startX)/tileW))*tileW;
        startY += fmaxf(0, floorf((visibleTop-maxOffsetY-startY)/tileH))*tileH;
        endX = fminf(endX, visibleRight-minOffsetX+tileW);
        endY = fminf(endY, visibleBottom-minOffsetY+tileH);
    }
    if (startX >= endX || startY >= endY) return;
#endif

    if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pageId)) return;
#ifdef ENABLE_GLES1
    glDiagnosticSpriteReady(spriteTraceId, pageId, gl->glTextures[pageId], gl->textureWidths[pageId], gl->textureHeights[pageId]);
#endif

    GLuint texId = gl->glTextures[pageId];
    int32_t texW = gl->textureWidths[pageId];
    int32_t texH = gl->textureHeights[pageId];

    float u0 = (float) tpag->sourceX * gl->textureUvScaleX[pageId] / (float) texW;
    float v0 = (float) tpag->sourceY * gl->textureUvScaleY[pageId] / (float) texH;
    float u1 = (float) (tpag->sourceX + tpag->sourceWidth) * gl->textureUvScaleX[pageId] / (float) texW;
    float v1 = (float) (tpag->sourceY + tpag->sourceHeight) * gl->textureUvScaleY[pageId] / (float) texH;

    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

#ifdef ENABLE_GLES1
    if(tileX || tileY)GLLegacyGLES1_compactSpriteRect(&texId,&u0,&v0,&u1,&v1,true);
    GLLegacyGLES1_preloadDrawRect(texId,u0,v0,u1,v1);
#endif
    // Emit the entire tile grid in a single glBegin -> glEnd
    glBindTexture(GL_TEXTURE_2D, texId);
    PS3_PALETTED_BEGIN(tpagIndex);
    glBegin(GL_QUADS);
    glColor4f(r, g, b, alpha);
    for (float dy = startY; endY > dy; dy += tileH) {
        float cy = dy + originY * ayScale;
        float vy0 = cy + sy0;
        float vy1 = cy + sy1;
        for (float dx = startX; endX > dx; dx += tileW) {
            float cx = dx + originX * axScale;
            float vx0 = cx + sx0;
            float vx1 = cx + sx1;

#ifdef ENABLE_GLES1
            if (!GLLegacyGLES1_rectVisible(vx0,vy0,vx1,vy1)) continue;
#endif
            glTexCoord2f(u0, v0); glVertex2f(vx0, vy0);
            glTexCoord2f(u1, v0); glVertex2f(vx1, vy0);
            glTexCoord2f(u1, v1); glVertex2f(vx1, vy1);
            glTexCoord2f(u0, v1); glVertex2f(vx0, vy1);
        }
    }
    glEnd();
    PS3_PALETTED_END();
}

static void glDrawSpritePos(Renderer* renderer, int32_t tpagIndex, float x1, float y1, float x2, float y2, float x3, float y3, float x4, float y4, float alpha) {
#ifdef ENABLE_GLES1
    uint32_t spriteTraceId = glDiagnosticSpriteRequest("pos", tpagIndex, x1, y1);
#endif
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    if (0 > tpagIndex || dw->tpag.count <= (uint32_t) tpagIndex) return;

    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    int16_t pageId = tpag->texturePageId;
    if (0 > pageId || gl->textureCount <= (uint32_t) pageId) return;

#ifdef ENABLE_GLES1
    const float cullQuad[8] = {x1,y1,x2,y2,x3,y3,x4,y4};
    if (!GLLegacyGLES1_quadVisible(cullQuad)) return;
#endif

    if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pageId)) return;
#ifdef ENABLE_GLES1
    glDiagnosticSpriteReady(spriteTraceId, pageId, gl->glTextures[pageId], gl->textureWidths[pageId], gl->textureHeights[pageId]);
#endif

    GLuint texId = gl->glTextures[pageId];
    int32_t texW = gl->textureWidths[pageId];
    int32_t texH = gl->textureHeights[pageId];
    glBindTexture(GL_TEXTURE_2D, texId);
    PS3_PALETTED_BEGIN(tpagIndex);

    float u0 = (float) tpag->sourceX * gl->textureUvScaleX[pageId] / (float) texW;
    float v0 = (float) tpag->sourceY * gl->textureUvScaleY[pageId] / (float) texH;
    float u1 = (float) (tpag->sourceX + tpag->sourceWidth) * gl->textureUvScaleX[pageId] / (float) texW;
    float v1 = (float) (tpag->sourceY + tpag->sourceHeight) * gl->textureUvScaleY[pageId] / (float) texH;

#ifdef ENABLE_GLES1
    if(GLLegacyGLES1_compactSpriteRect(&texId,&u0,&v0,&u1,&v1,false)) {
        glBindTexture(GL_TEXTURE_2D,texId);GLLegacyGLES1_preloadDrawRect(texId,u0,v0,u1,v1);
    } else glPreloadSpriteRect(gl,tpagIndex,texId,u0,v0,u1,v1);
#endif
    glBegin(GL_QUADS);
        glColor4f(1.0f, 1.0f, 1.0f, alpha);
        glTexCoord2f(u0, v0);
        glVertex2f(x1, y1);


        glTexCoord2f(u1, v0);
        glVertex2f(x2, y2);


        glTexCoord2f(u1, v1);
        glVertex2f(x3, y3);


        glTexCoord2f(u0, v1);
        glVertex2f(x4, y4);
    glEnd();
    PS3_PALETTED_END();
}

#ifdef ENABLE_GLES1
int GLLegacyRenderer_staticTileRunBegin(Renderer* renderer,int32_t tpagIndex,const uint32_t* cells,
    unsigned count,const void* layout,unsigned layoutBytes,float x,float y,float width,float height) {
    if(!GLLegacyGLES1_staticRunsEnabled() || !cells || count>16 || layoutBytes>64)return 0;
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;DataWin* dw=renderer->dataWin;
    if(tpagIndex<0 || (uint32_t)tpagIndex>=dw->tpag.count)return 0;
    TexturePageItem* item=&dw->tpag.items[tpagIndex];int page=item->texturePageId;
    if(page<0 || (uint32_t)page>=gl->textureCount || !GLLegacyRenderer_ensureTextureLoaded(gl,(uint32_t)page))return 0;
    struct {uintptr_t renderer;GLuint logical;int32_t width,height;float u,v;TexturePageItem item;} source={0};
    source.renderer=(uintptr_t)renderer;source.logical=gl->glTextures[page];source.width=gl->textureWidths[page];source.height=gl->textureHeights[page];
    source.u=gl->textureUvScaleX[page];source.v=gl->textureUvScaleY[page];source.item=*item;
    unsigned bytes=(unsigned)sizeof(source)+layoutBytes+count*sizeof(*cells);uint8_t key[256];
    if(bytes>sizeof(key))return 0;
    memcpy(key,&source,sizeof(source));memcpy(key+sizeof(source),layout,layoutBytes);
    memcpy(key+sizeof(source)+layoutBytes,cells,count*sizeof(*cells));
    return GLLegacyGLES1_staticRunBegin(source.logical,cells,key,bytes,x,y,width,height);
}
#endif

static void glDrawSpritePart(Renderer* renderer, int32_t tpagIndex, int32_t srcOffX, int32_t srcOffY, int32_t srcW, int32_t srcH, float x, float y, float xscale, float yscale, float angleDeg, float pivotX, float pivotY, uint32_t color, float alpha) {
#ifdef ENABLE_GLES1
    uint32_t spriteTraceId = glDiagnosticSpriteRequest("part", tpagIndex, x, y);
#endif
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    if (0 > tpagIndex || dw->tpag.count <= (uint32_t) tpagIndex) return;

    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    int16_t pageId = tpag->texturePageId;
    if (0 > pageId || gl->textureCount <= (uint32_t) pageId) return;
    // Quad corners (no origin offset - draw_sprite_part ignores sprite origin)
    float cx0, cy0, cx1, cy1, cx2, cy2, cx3, cy3;
    if (angleDeg == 0.0f) {
        cx0 = x;                         cy0 = y;
        cx1 = x + (float) srcW * xscale; cy1 = y;
        cx2 = x + (float) srcW * xscale; cy2 = y + (float) srcH * yscale;
        cx3 = x;                         cy3 = y + (float) srcH * yscale;
    } else {
        float angleRad = -angleDeg * ((float) M_PI / 180.0f);
        float cosA = cosf(angleRad);
        float sinA = sinf(angleRad);
        float qx0 = x,                         qy0 = y;
        float qx1 = x + (float) srcW * xscale, qy1 = y;
        float qx2 = x + (float) srcW * xscale, qy2 = y + (float) srcH * yscale;
        float qx3 = x,                         qy3 = y + (float) srcH * yscale;
        float dx, dy;
        dx = qx0 - pivotX; dy = qy0 - pivotY; cx0 = cosA * dx - sinA * dy + pivotX; cy0 = sinA * dx + cosA * dy + pivotY;
        dx = qx1 - pivotX; dy = qy1 - pivotY; cx1 = cosA * dx - sinA * dy + pivotX; cy1 = sinA * dx + cosA * dy + pivotY;
        dx = qx2 - pivotX; dy = qy2 - pivotY; cx2 = cosA * dx - sinA * dy + pivotX; cy2 = sinA * dx + cosA * dy + pivotY;
        dx = qx3 - pivotX; dy = qy3 - pivotY; cx3 = cosA * dx - sinA * dy + pivotX; cy3 = sinA * dx + cosA * dy + pivotY;
    }


#ifdef ENABLE_GLES1
    const float cullQuad[8] = {cx0,cy0,cx1,cy1,cx2,cy2,cx3,cy3};
    if (angleDeg==0.0f ? !GLLegacyGLES1_rectVisible(cx0,cy0,cx2,cy2) : !GLLegacyGLES1_quadVisible(cullQuad)) return;
#endif

    if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pageId)) return;
#ifdef ENABLE_GLES1
    glDiagnosticSpriteReady(spriteTraceId, pageId, gl->glTextures[pageId], gl->textureWidths[pageId], gl->textureHeights[pageId]);
#endif

    GLuint texId = gl->glTextures[pageId];
    int32_t texW = gl->textureWidths[pageId];
    int32_t texH = gl->textureHeights[pageId];

    glBindTexture(GL_TEXTURE_2D, texId);

    // Compute UVs for the sub-region within the atlas
    float u0 = (float) (tpag->sourceX + srcOffX) * gl->textureUvScaleX[pageId] / (float) texW;
    float v0 = (float) (tpag->sourceY + srcOffY) * gl->textureUvScaleY[pageId] / (float) texH;
    float u1 = (float) (tpag->sourceX + srcOffX + srcW) * gl->textureUvScaleX[pageId] / (float) texW;
    float v1 = (float) (tpag->sourceY + srcOffY + srcH) * gl->textureUvScaleY[pageId] / (float) texH;

    // Convert BGR color to RGB floats
    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

    PS3_PALETTED_BEGIN(tpagIndex);
#ifdef ENABLE_GLES1
    if(GLLegacyGLES1_compactSpriteRect(&texId,&u0,&v0,&u1,&v1,false))glBindTexture(GL_TEXTURE_2D,texId);
    GLLegacyGLES1_preloadDrawRect(texId,u0,v0,u1,v1);
#endif
    glBegin(GL_QUADS);
        glColor4f(r, g, b, alpha);
        glTexCoord2f(u0, v0); glVertex2f(cx0, cy0);


        glTexCoord2f(u1, v0); glVertex2f(cx1, cy1);


        glTexCoord2f(u1, v1); glVertex2f(cx2, cy2);


        glTexCoord2f(u0, v1); glVertex2f(cx3, cy3);
    glEnd();
    PS3_PALETTED_END();
}

// Emits a single colored quad into the batch using the white pixel texture
static void emitColoredQuad(GLLegacyRenderer* gl, float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);

#ifdef ENABLE_GLES1
    GLLegacyGLES1_coloredQuad(x0,y0,x1,y1,r,g,b,a);
#else
    glBegin(GL_QUADS);
        // All UVs point to (0.5, 0.5) center of the 1x1 white texture
        // Vertex 0: top-left
        glColor4f(r, g, b, a);
        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x0, y0);

        // Vertex 1: top-right

        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x1, y0);

        // Vertex 2: bottom-right

        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x1, y1);

        // Vertex 3: bottom-left

        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x0, y1);
    glEnd();
#endif
}

static void glDrawRectangle(Renderer* renderer, float x1, float y1, float x2, float y2, uint32_t color, float alpha, bool outline) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

    if (outline) {
        // Draw 4 one-pixel-wide edges: top, bottom, left, right
        emitColoredQuad(gl, x1, y1, x2 + 1, y1 + 1, r, g, b, alpha); // top
        emitColoredQuad(gl, x1, y2, x2 + 1, y2 + 1, r, g, b, alpha); // bottom
        emitColoredQuad(gl, x1, y1 + 1, x1 + 1, y2, r, g, b, alpha); // left
        emitColoredQuad(gl, x2, y1 + 1, x2 + 1, y2, r, g, b, alpha); // right
    } else {
        // Filled rectangle: GML adds +1 to width/height for filled rects
        emitColoredQuad(gl, x1, y1, x2 + 1, y2 + 1, r, g, b, alpha);
    }
}

static void glDrawLineColor(Renderer* renderer, float x1, float y1, float x2, float y2, float width, uint32_t color1, uint32_t color2, float alpha);
static void glDrawRectangleColor(Renderer* renderer, float x1, float y1, float x2, float y2, uint32_t color1, uint32_t color2, uint32_t color3, uint32_t color4, float alpha, bool outline) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    float r1 = (float) BGR_R(color1) / 255.0f;
    float g1 = (float) BGR_G(color1) / 255.0f;
    float b1 = (float) BGR_B(color1) / 255.0f;

    float r2 = (float) BGR_R(color2) / 255.0f;
    float g2 = (float) BGR_G(color2) / 255.0f;
    float b2 = (float) BGR_B(color2) / 255.0f;

    float r3 = (float) BGR_R(color3) / 255.0f;
    float g3 = (float) BGR_G(color3) / 255.0f;
    float b3 = (float) BGR_B(color3) / 255.0f;

    float r4 = (float) BGR_R(color4) / 255.0f;
    float g4 = (float) BGR_G(color4) / 255.0f;
    float b4 = (float) BGR_B(color4) / 255.0f;

    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);

    if (outline) {
        // Draw 4 one-pixel-wide edges: top, bottom, left, right
        glDrawLineColor(renderer, x1, y1, x2, y1, 1.0, color1, color2, alpha);
        glDrawLineColor(renderer, x2, y1, x2, y2, 1.0, color2, color3, alpha);
        glDrawLineColor(renderer, x2, y2, x1, y2, 1.0, color3, color4, alpha);
        glDrawLineColor(renderer, x1, y2, x1, y1, 1.0, color4, color1, alpha);
    } else {
        // Filled rectangle: GML adds +1 to width/height for filled rects

        // All UVs point to (0.5, 0.5) center of the 1x1 white texture
        glBegin(GL_QUADS);
            // Vertex 0: top-left
            glColor4f(r1, g1, b1, alpha);
            glTexCoord2f(0.5f, 0.5f);
            glVertex2f(x1, y1);

            // Vertex 1: top-right
            glColor4f(r2, g2, b2, alpha);
            glTexCoord2f(0.5f, 0.5f);
            glVertex2f(x2+1, y1);

            // Vertex 2: bottom-right
            glColor4f(r3, g3, b3, alpha);
            glTexCoord2f(0.5f, 0.5f);
            glVertex2f(x2+1, y2+1);

            // Vertex 3: bottom-left
            glColor4f(r4, g4, b4, alpha);
            glTexCoord2f(0.5f, 0.5f);
            glVertex2f(x1, y2+1);

        glEnd();
    }
}

// ===[ Line Drawing ]===

static void glDrawLine(Renderer* renderer, float x1, float y1, float x2, float y2, float width, uint32_t color, float alpha) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

    // Compute perpendicular offset for line thickness
    float dx = x2 - x1;
    float dy = y2 - y1;
    float len = sqrtf(dx * dx + dy * dy);
    if (0.0001f > len) return;

    float halfW = width * 0.5f;
    float px = (-dy / len) * halfW;
    float py = (dx / len) * halfW;

    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);

    // Vertex 0: start + perpendicular
    glBegin(GL_QUADS);
        glColor4f(r, g, b, alpha);
        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x1 + px, y1 + py);

        // Vertex 1: start - perpendicular

        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x1 - px, y1 - py);

        // Vertex 2: end - perpendicular

        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x2 - px, y2 - py);

        // Vertex 3: end + perpendicular

        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x2 + px, y2 + py);
    glEnd();
}

static void glDrawLineColor(Renderer* renderer, float x1, float y1, float x2, float y2, float width, uint32_t color1, uint32_t color2, float alpha) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    float r1 = (float) BGR_R(color1) / 255.0f;
    float g1 = (float) BGR_G(color1) / 255.0f;
    float b1 = (float) BGR_B(color1) / 255.0f;

    float r2 = (float) BGR_R(color2) / 255.0f;
    float g2 = (float) BGR_G(color2) / 255.0f;
    float b2 = (float) BGR_B(color2) / 255.0f;

    // Compute perpendicular offset for line thickness
    float dx = x2 - x1;
    float dy = y2 - y1;
    float len = sqrtf(dx * dx + dy * dy);
    if (0.0001f > len) return;

    float halfW = width * 0.5f;
    float px = (-dy / len) * halfW;
    float py = (dx / len) * halfW;

    // Emit quad with per-vertex colors (color1 at start, color2 at end)
    glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);

    glBegin(GL_QUADS);
        // Vertex 0: start + perpendicular (color1)
        glColor4f(r1, g1, b1, alpha);
        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x1 + px, y1 + py);

        // Vertex 1: start - perpendicular (color1)
        glColor4f(r1, g1, b1, alpha);
        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x1 - px, y1 - py);

        // Vertex 2: end - perpendicular (color2)
        glColor4f(r2, g2, b2, alpha);
        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x2 - px, y2 - py);

        // Vertex 3: end + perpendicular (color2)
        glColor4f(r2, g2, b2, alpha);
        glTexCoord2f(0.5f, 0.5f);
        glVertex2f(x2 + px, y2 + py);
    glEnd();
}

static void glDrawTriangle(Renderer *renderer, float x1, float y1, float x2, float y2, float x3, float y3, uint32_t color1, uint32_t color2, uint32_t color3, float alpha, bool outline)
{
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if(outline)
    {
        glDrawLineColor(renderer, x1, y1, x2, y2, 1, color1, color2, alpha);
        glDrawLineColor(renderer, x2, y2, x3, y3, 1, color2, color3, alpha);
        glDrawLineColor(renderer, x3, y3, x1, y1, 1, color3, color1, alpha);
    } else {
        glBindTexture(GL_TEXTURE_2D, gl->whiteTexture);

        glBegin(GL_TRIANGLES);
            glColor4f((float) BGR_R(color1) / 255.0f, (float) BGR_G(color1) / 255.0f, (float) BGR_B(color1) / 255.0f, alpha);
            glTexCoord2f(0.5f, 0.5f);
            glVertex2f(x1 , y1);

            glColor4f((float) BGR_R(color2) / 255.0f, (float) BGR_G(color2) / 255.0f, (float) BGR_B(color2) / 255.0f, alpha);
            glTexCoord2f(0.5f, 0.5f);
            glVertex2f(x2, y2);

            glColor4f((float) BGR_R(color3) / 255.0f, (float) BGR_G(color3) / 255.0f, (float) BGR_B(color3) / 255.0f, alpha);
            glTexCoord2f(0.5f, 0.5f);
            glVertex2f(x3, y3);
        glEnd();
    }
}

// ===[ Text Drawing ]===

// Resolved font state shared between glDrawText and glDrawTextColor
typedef struct {
    Font* font;
    TexturePageItem* fontTpag; // single TPAG for regular fonts (nullptr for sprite fonts)
    int32_t fontTpagIndex;     // TPAG index for regular fonts (-1 for sprite fonts)
    GLuint texId;
    int32_t texW, texH;
    float uvScaleX, uvScaleY;
    float uFactor, vFactor; // regular-font texel-to-UV conversion, once per text call
    Sprite* spriteFontSprite; // source sprite for sprite fonts (nullptr for regular fonts)
} GlFontState;

// Resolves font texture state
// Returns false if the font can't be drawn
static bool glResolveFontState(GLLegacyRenderer* gl, DataWin* dw, Font* font, GlFontState* state) {
    state->font = font;
    state->fontTpag = nullptr;
    state->fontTpagIndex = -1;
    state->texId = 0;
    state->texW = 0;
    state->texH = 0;
    state->uvScaleX = 1.0f;
    state->uvScaleY = 1.0f;
    state->spriteFontSprite = nullptr;

    if (!font->isSpriteFont) {
        int32_t fontTpagIndex = font->tpagIndex;
        if (0 > fontTpagIndex) return false;

        state->fontTpagIndex = fontTpagIndex;
        state->fontTpag = &dw->tpag.items[fontTpagIndex];
        int16_t pageId = state->fontTpag->texturePageId;
        if (0 > pageId || (uint32_t) pageId >= gl->textureCount) return false;
        if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pageId)) return false;

        state->texId = gl->glTextures[pageId];
        state->texW = gl->textureWidths[pageId];
        state->texH = gl->textureHeights[pageId];
        state->uvScaleX = gl->textureUvScaleX[pageId];
        state->uvScaleY = gl->textureUvScaleY[pageId];
        state->uFactor = state->uvScaleX / (float)state->texW;
        state->vFactor = state->uvScaleY / (float)state->texH;
    } else if (font->spriteIndex >= 0 && dw->sprt.count > (uint32_t) font->spriteIndex) {
        state->spriteFontSprite = &dw->sprt.sprites[font->spriteIndex];
    }
    return true;
}

// Resolves UV coordinates, texture ID, and local position for a single glyph
// Returns false if the glyph can't be drawn
static bool glResolveGlyph(GLLegacyRenderer* gl, DataWin* dw, GlFontState* state, FontGlyph* glyph, float cursorX, float cursorY, GLuint* outTexId, int32_t* outTpagIdx, float* outU0, float* outV0, float* outU1, float* outV1, float* outLocalX0, float* outLocalY0) {
    Font* font = state->font;
    if (font->isSpriteFont && state->spriteFontSprite != nullptr) {
        Sprite* sprite = state->spriteFontSprite;
        int32_t glyphIndex = (int32_t) (glyph - font->glyphs);
        if (0 > glyphIndex ||  glyphIndex >= (int32_t) sprite->textureCount) return false;

        int32_t tpagIdx = sprite->tpagIndices[glyphIndex];
        if (0 > tpagIdx) return false;

        TexturePageItem* glyphTpag = &dw->tpag.items[tpagIdx];
        int16_t pid = glyphTpag->texturePageId;
        if (0 > pid || (uint32_t) pid >= gl->textureCount) return false;
        if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pid)) return false;

        *outTexId = gl->glTextures[pid];
        *outTpagIdx = tpagIdx;
        int32_t tw = gl->textureWidths[pid];
        int32_t th = gl->textureHeights[pid];

        *outU0 = (float) glyphTpag->sourceX * gl->textureUvScaleX[pid] / (float) tw;
        *outV0 = (float) glyphTpag->sourceY * gl->textureUvScaleY[pid] / (float) th;
        *outU1 = (float) (glyphTpag->sourceX + glyphTpag->sourceWidth) * gl->textureUvScaleX[pid] / (float) tw;
        *outV1 = (float) (glyphTpag->sourceY + glyphTpag->sourceHeight) * gl->textureUvScaleY[pid] / (float) th;

        // Sprite-font glyphs sit at the cell offset. GM 2023.2+ subtracts the sprite origin, pre-2023.2 it cancels.
        // (See GameMaker-HTML5's commit a7c5b909209d5a28602fedfe2031965386a99921)
        *outLocalX0 = cursorX + (float) glyph->offset;
        *outLocalY0 = cursorY + (float) (int32_t) glyphTpag->targetY - (float) font->spriteOriginYAdjust;
    } else {
        *outTexId = state->texId;
        *outTpagIdx = state->fontTpagIndex;
        *outU0 = (float) (state->fontTpag->sourceX + glyph->sourceX) * state->uFactor;
        *outV0 = (float) (state->fontTpag->sourceY + glyph->sourceY) * state->vFactor;
        *outU1 = (float) (state->fontTpag->sourceX + glyph->sourceX + glyph->sourceWidth) * state->uFactor;
        *outV1 = (float) (state->fontTpag->sourceY + glyph->sourceY + glyph->sourceHeight) * state->vFactor;

        *outLocalX0 = cursorX + glyph->offset;
        *outLocalY0 = cursorY;
#ifdef ENABLE_GLES1
        if(state->uvScaleX==1 && state->uvScaleY==1 && glyph->sourceWidth>0 && glyph->sourceHeight>0) {
            unsigned index=(unsigned)(glyph-font->glyphs);
            GLES1FontRect requested={state->fontTpag->sourceX+glyph->sourceX,state->fontTpag->sourceY+glyph->sourceY,
                glyph->sourceWidth,glyph->sourceHeight};
            int packed=GLLegacyGLES1_fontGlyph(state->texId,(uintptr_t)font->glyphs,font->glyphCount,index,
                &requested,NULL,outTexId,outU0,outV0,outU1,outV1);
            if(packed==0) {
                GLES1FontRect rects[128];unsigned first=(index/128)*128,n=font->glyphCount-first;if(n>128)n=128;
                for(unsigned i=0;i<n;++i){const FontGlyph* g=&font->glyphs[first+i];
                    rects[i]=(GLES1FontRect){state->fontTpag->sourceX+g->sourceX,state->fontTpag->sourceY+g->sourceY,g->sourceWidth,g->sourceHeight};}
                (void)GLLegacyGLES1_fontGlyph(state->texId,(uintptr_t)font->glyphs,font->glyphCount,index,
                    &requested,rects,outTexId,outU0,outV0,outU1,outV1);
            }
        }
#endif
    }
    return true;
}

static bool glTextRunsEnabled(void) {
#if defined(ENABLE_GLES1) && !defined(PLATFORM_PS3) && !defined(PLATFORM_VITA)
    static int option=-1;
    if(option<0){const char* value=getenv("BUTTERSCOTCH_GLES_TEXT_RUNS");option=value && *value && strcmp(value,"0");}
    return option!=0;
#else
    return false;
#endif
}

#ifdef ENABLE_GLES1
#include "gl_text_layout_impl.h"
#endif
static void glDrawTextImpl(Renderer* renderer, const char* text, float x, float y, float xscale, float yscale, float angleDeg, float lineSeparation) {
#ifdef ENABLE_GLES1
    if(GLLegacyGLES1_drawingSuppressed())return;
#endif
#ifdef ENABLE_GLES1
    if(glDrawPreparedText(renderer,text,x,y,xscale,yscale,angleDeg,lineSeparation,
        renderer->drawColor,renderer->drawAlpha))return;
#endif
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    int32_t fontIndex = renderer->drawFont;
    if (0 > fontIndex || dw->font.count <= (uint32_t) fontIndex) return;

    Font* font = &dw->font.fonts[fontIndex];

    uint64_t profileSetupStart = BSProfile_start();
    GlFontState fontState;
    if (!glResolveFontState(gl, dw, font, &fontState)) {
        BSProfile_end(BS_PERF_TEXT_SETUP, profileSetupStart);
        return;
    }

    bool glyphRuns=glTextRunsEnabled() && !font->isSpriteFont;
    unsigned glyphRunCount=0;GLuint glyphRunTexture=0;
    uint32_t color = renderer->drawColor;
    float alpha = renderer->drawAlpha;
    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

    int32_t textLen = (int32_t) strlen(text);

    // Count lines, treating \r\n and \n\r as single breaks
    int32_t lineCount = TextUtils_countLines(text, textLen);

    // Per-line vertical stride. HTML5 runner's default `linesep` is `max_glyph_height * scaleY`.
    // We apply scaleY via the transform matrix below, so keep the stride in pre-scale (local) coords.
    // Caller-supplied separation is in world pre-scale pixels; divide by font->scaleY so the transform restores it.
    float lineStride = (0.0f > lineSeparation) ? TextUtils_lineStride(font) : (lineSeparation / (font->scaleY != 0.0f ? font->scaleY : 1.0f));

    // Vertical alignment offset
    float totalHeight = (float) lineCount * lineStride;
    float valignOffset = 0;
    if (renderer->drawValign == 1) valignOffset = -totalHeight / 2.0f;
    else if (renderer->drawValign == 2) valignOffset = -totalHeight;

    // Build transform matrix
    bool unrotated = angleDeg == 0.0f;
    float scaledX = xscale * font->scaleX, scaledY = yscale * font->scaleY;
    Matrix4f transform;
    if (!unrotated) {
        float angleRad = -angleDeg * ((float) M_PI / 180.0f);
        Matrix4f_setTransform2D(&transform, x, y, scaledX, scaledY, angleRad);
    }

    // Iterate through lines. HTML5 subtracts ascenderOffset from the per-line y offset
    // (see yyFont.GR_Text_Draw), shifting glyphs up so the baseline aligns with the drawn y.
    float cursorY = valignOffset - (float) font->ascenderOffset;
    int32_t lineStart = 0;
    BSProfile_end(BS_PERF_TEXT_SETUP, profileSetupStart);

    for (int32_t lineIdx = 0; lineCount > lineIdx; lineIdx++) {
        // Find end of current line
        int32_t lineEnd = lineStart;
        while (textLen > lineEnd && !TextUtils_isNewlineChar(text[lineEnd])) {
            lineEnd++;
        }
        int32_t lineLen = lineEnd - lineStart;

        // Horizontal alignment offset for this line
        float lineWidth = 0;
        if (renderer->drawHalign == 1 || renderer->drawHalign == 2) {
            uint64_t widthStart = BSProfile_start();
            lineWidth = TextUtils_measureLineWidth(font, text + lineStart, lineLen);
            BSProfile_end(BS_PERF_TEXT_PREPARE, widthStart);
            if (bsProfileEnabled) ++bsProfile.textWidthPasses;
        }
        float halignOffset = 0;
        if (renderer->drawHalign == 1) halignOffset = -lineWidth / 2.0f;
        else if (renderer->drawHalign == 2) halignOffset = -lineWidth;

        float cursorX = halignOffset;

        // Render each glyph in the line - decode each codepoint once and carry it forward as next iteration's ch (also used for kerning)
        int32_t pos = 0;
        uint16_t ch = 0;
        bool hasCh = false;
        if (lineLen > pos) {
            ch = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);
            hasCh = true;
        }

        while (hasCh) {
            uint64_t profileGlyphStart = BSProfile_start();
            bool glyphPrepared = false;
            FontGlyph* glyph = TextUtils_findGlyph(font, ch);
            if (bsProfileEnabled && ch>=128) {++bsProfile.textUnicodeGlyphs;if(font->glyphsSorted)++bsProfile.textUnicodeBinaryGlyphs;}

            uint16_t nextCh = 0;
            bool hasNext = lineLen > pos;
            if (hasNext) nextCh = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);

            if (glyph != nullptr) {
                bool drewSuccessfully = false;
                if (glyph->sourceWidth != 0 && glyph->sourceHeight != 0) {
                    float u0, v0, u1, v1;
                    float localX0, localY0;
                    GLuint glyphTexId;
                    int32_t glyphTpagIdx;

                    if (glResolveGlyph(gl, dw, &fontState, glyph, cursorX, cursorY, &glyphTexId, &glyphTpagIdx, &u0, &v0, &u1, &v1, &localX0, &localY0)) {
                        float localX1 = localX0 + (float) glyph->sourceWidth;
                        float localY1 = localY0 + (float) glyph->sourceHeight;

                        // Transform corners
                        float px0, py0, px1, py1, px2, py2, px3, py3;
                        if (unrotated) {
                            px0 = x + localX0 * scaledX; py0 = y + localY0 * scaledY;
                            px1 = x + localX1 * scaledX; py1 = py0;
                            px2 = px1; py2 = y + localY1 * scaledY;
                            px3 = px0; py3 = py2;
                        } else {
                            Matrix4f_transformPoint(&transform, localX0, localY0, &px0, &py0);
                            Matrix4f_transformPoint(&transform, localX1, localY0, &px1, &py1);
                            Matrix4f_transformPoint(&transform, localX1, localY1, &px2, &py2);
                            Matrix4f_transformPoint(&transform, localX0, localY1, &px3, &py3);
                        }
                        BSProfile_end(BS_PERF_TEXT_PREPARE, profileGlyphStart);
                        glyphPrepared = true;
                        if (bsProfileEnabled) {
                            ++bsProfile.textGlyphs;
                            if (unrotated) ++bsProfile.textUnrotatedGlyphs;
                        }
                        if(glyphRunCount && glyphRunTexture!=glyphTexId) {
                            glEnd();glyphRunCount=0;
                            if(bsProfileEnabled){++bsProfile.textRuns;++bsProfile.fontTextureBreaks;}
                        }
                        glyphRunTexture=glyphTexId;
                        glBindTexture(GL_TEXTURE_2D, glyphTexId);
                        PS3_PALETTED_BEGIN(glyphTpagIdx);

                        if(!glyphRunCount)glBegin(GL_QUADS);
                            glColor4f(r, g, b, alpha);
                            glTexCoord2f(u0, v0);
                            glVertex2f(px0, py0);


                            glTexCoord2f(u1, v0);
                            glVertex2f(px1, py1);


                            glTexCoord2f(u1, v1);
                            glVertex2f(px2, py2);


                            glTexCoord2f(u0, v1);
                            glVertex2f(px3, py3);
                        if(!glyphRuns || ++glyphRunCount==16){glEnd();if(glyphRuns && bsProfileEnabled)++bsProfile.textRuns;glyphRunCount=0;}
                        PS3_PALETTED_END();

                        drewSuccessfully = true;
                    }
                }

                cursorX += glyph->shift;
                if (drewSuccessfully && hasNext) {
                    cursorX += TextUtils_getKerningOffset(glyph, nextCh);
                }
            }

            if (!glyphPrepared) BSProfile_end(BS_PERF_TEXT_PREPARE, profileGlyphStart);
            ch = nextCh;
            hasCh = hasNext;
        }

        cursorY += lineStride;
        // Skip past the newline, treating \r\n and \n\r as single breaks
        if (textLen > lineEnd) {
            lineStart = TextUtils_skipNewline(text, lineEnd, textLen);
        } else {
            lineStart = lineEnd;
        }
    }
    if(glyphRunCount){glEnd();if(bsProfileEnabled)++bsProfile.textRuns;}
}

static void glDrawText(Renderer* renderer, const char* text, float x, float y, float xscale, float yscale, float angleDeg, float lineSeparation) {
    uint64_t start = BSProfile_start();
    if (bsProfileEnabled) ++bsProfile.textCalls;
    glDrawTextImpl(renderer, text, x, y, xscale, yscale, angleDeg, lineSeparation);
    BSProfile_end(BS_PERF_TEXT, start);
}

static void glDrawTextColorImpl(Renderer* renderer, const char* text, float x, float y, float xscale, float yscale, float angleDeg, int32_t _c1, int32_t _c2, int32_t _c3, int32_t _c4, float alpha, float lineSeparation) {
#ifdef ENABLE_GLES1
    if(GLLegacyGLES1_drawingSuppressed())return;
#endif
    if(_c1==_c2 && _c1==_c3 && _c1==_c4 && alpha>=0 && alpha<=1) {
        uint32_t savedColor=renderer->drawColor;float savedAlpha=renderer->drawAlpha;
        renderer->drawColor=(uint32_t)_c1;
        renderer->drawAlpha=(uint8_t)(alpha*255)/255.f; // Preserve glColor4ub truncation.
        if(bsProfileEnabled)++bsProfile.textUniformColors;
        glDrawTextImpl(renderer,text,x,y,xscale,yscale,angleDeg,lineSeparation);
        renderer->drawColor=savedColor;renderer->drawAlpha=savedAlpha;return;
    }
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    int32_t fontIndex = renderer->drawFont;
    if (0 > fontIndex || dw->font.count <= (uint32_t) fontIndex) return;

    Font* font = &dw->font.fonts[fontIndex];

    uint64_t profileSetupStart = BSProfile_start();
    GlFontState fontState;
    if (!glResolveFontState(gl, dw, font, &fontState)) {
        BSProfile_end(BS_PERF_TEXT_SETUP, profileSetupStart);
        return;
    }

    bool glyphRuns=glTextRunsEnabled() && !font->isSpriteFont;
    unsigned glyphRunCount=0;GLuint glyphRunTexture=0;
    int32_t textLen = (int32_t) strlen(text);
    if(textLen == 0) {
        BSProfile_end(BS_PERF_TEXT_SETUP, profileSetupStart);
        return;
    }

    // Count lines, treating \r\n and \n\r as single breaks
    int32_t lineCount = TextUtils_countLines(text, textLen);

    float lineStride = (0.0f > lineSeparation) ? TextUtils_lineStride(font) : (lineSeparation / (font->scaleY != 0.0f ? font->scaleY : 1.0f));

    // Vertical alignment offset
    float totalHeight = (float) lineCount * lineStride;
    float valignOffset = 0;
    if (renderer->drawValign == 1) valignOffset = -totalHeight / 2.0f;
    else if (renderer->drawValign == 2) valignOffset = -totalHeight;

    // Build transform matrix
    bool unrotated = angleDeg == 0.0f;
    float scaledX = xscale * font->scaleX, scaledY = yscale * font->scaleY;
    Matrix4f transform;
    if (!unrotated) {
        float angleRad = -angleDeg * ((float) M_PI / 180.0f);
        Matrix4f_setTransform2D(&transform, x, y, scaledX, scaledY, angleRad);
    }

    // Iterate through lines. HTML5 subtracts ascenderOffset from per-line y offset.
    float cursorY = valignOffset - (float) font->ascenderOffset;
    int32_t lineStart = 0;
    BSProfile_end(BS_PERF_TEXT_SETUP, profileSetupStart);

    for (int32_t lineIdx = 0; lineCount > lineIdx; lineIdx++) {
        // Find end of current line
        int32_t lineEnd = lineStart;
        while (textLen > lineEnd && !TextUtils_isNewlineChar(text[lineEnd])) {
            lineEnd++;
        }
        int32_t lineLen = lineEnd - lineStart;

        // Horizontal alignment offset for this line
        uint64_t widthStart = BSProfile_start();
        float lineWidth = TextUtils_measureLineWidth(font, text + lineStart, lineLen);
        BSProfile_end(BS_PERF_TEXT_PREPARE, widthStart);
        if (bsProfileEnabled) ++bsProfile.textWidthPasses;
        float halignOffset = 0;
        if (renderer->drawHalign == 1) halignOffset = -lineWidth / 2.0f;
        else if (renderer->drawHalign == 2) halignOffset = -lineWidth;

        float cursorX = halignOffset;
        // Pixel-position cursor for the gradient
        float gradientX = 0.0f;

        // Render each glyph in the line - decode each codepoint once and carry it forward as next iteration's ch (also used for kerning)
        int32_t pos = 0;
        uint16_t ch = 0;
        bool hasCh = false;
        if (lineLen > pos) {
            ch = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);
            hasCh = true;
        }

        while (hasCh) {
            uint64_t profileGlyphStart = BSProfile_start();
            bool glyphPrepared = false;
            FontGlyph* glyph = TextUtils_findGlyph(font, ch);
            if (bsProfileEnabled && ch>=128) {++bsProfile.textUnicodeGlyphs;if(font->glyphsSorted)++bsProfile.textUnicodeBinaryGlyphs;}

            uint16_t nextCh = 0;
            bool hasNext = lineLen > pos;
            if (hasNext) nextCh = TextUtils_decodeUtf8(text + lineStart, lineLen, &pos);

            if (glyph != nullptr) {
                float advance = (float) glyph->shift;
                float leftFrac  = (lineWidth > 0.0f) ? (gradientX           / lineWidth) : 0.0f;
                float rightFrac = (lineWidth > 0.0f) ? ((gradientX + advance) / lineWidth) : 1.0f;
                int32_t c1 = Color_lerp(_c1, _c2, leftFrac);
                int32_t c2 = Color_lerp(_c1, _c2, rightFrac);
                int32_t c3 = Color_lerp(_c4, _c3, rightFrac);
                int32_t c4 = Color_lerp(_c4, _c3, leftFrac);

                bool drewSuccessfully = false;
                if (glyph->sourceWidth != 0 && glyph->sourceHeight != 0) {
                    float u0, v0, u1, v1;
                    float localX0, localY0;
                    GLuint glyphTexId;
                    int32_t glyphTpagIdx;

                    if (glResolveGlyph(gl, dw, &fontState, glyph, cursorX, cursorY, &glyphTexId, &glyphTpagIdx, &u0, &v0, &u1, &v1, &localX0, &localY0)) {
                        float localX1 = localX0 + (float) glyph->sourceWidth;
                        float localY1 = localY0 + (float) glyph->sourceHeight;

                        // Transform corners
                        float px0, py0, px1, py1, px2, py2, px3, py3;
                        if (unrotated) {
                            px0 = x + localX0 * scaledX; py0 = y + localY0 * scaledY;
                            px1 = x + localX1 * scaledX; py1 = py0;
                            px2 = px1; py2 = y + localY1 * scaledY;
                            px3 = px0; py3 = py2;
                        } else {
                            Matrix4f_transformPoint(&transform, localX0, localY0, &px0, &py0);
                            Matrix4f_transformPoint(&transform, localX1, localY0, &px1, &py1);
                            Matrix4f_transformPoint(&transform, localX1, localY1, &px2, &py2);
                            Matrix4f_transformPoint(&transform, localX0, localY1, &px3, &py3);
                        }
                        BSProfile_end(BS_PERF_TEXT_PREPARE, profileGlyphStart);
                        glyphPrepared = true;
                        if (bsProfileEnabled) {
                            ++bsProfile.textGlyphs;
                            if (unrotated) ++bsProfile.textUnrotatedGlyphs;
                        }
                        if(glyphRunCount && glyphRunTexture!=glyphTexId) {
                            glEnd();glyphRunCount=0;
                            if(bsProfileEnabled){++bsProfile.textRuns;++bsProfile.fontTextureBreaks;}
                        }
                        glyphRunTexture=glyphTexId;
                        glBindTexture(GL_TEXTURE_2D, glyphTexId);
                        PS3_PALETTED_BEGIN(glyphTpagIdx);

                        if(!glyphRunCount)glBegin(GL_QUADS);
                            glColor4ub(BGR_R(c1), BGR_G(c1), BGR_B(c1), alpha * 255);
                            glTexCoord2f(u0, v0);
                            glVertex2f(px0, py0);

                            glColor4ub(BGR_R(c2), BGR_G(c2), BGR_B(c2), alpha * 255);
                            glTexCoord2f(u1, v0);
                            glVertex2f(px1, py1);

                            glColor4ub(BGR_R(c3), BGR_G(c3), BGR_B(c3), alpha * 255);
                            glTexCoord2f(u1, v1);
                            glVertex2f(px2, py2);

                            glColor4ub(BGR_R(c4), BGR_G(c4), BGR_B(c4), alpha * 255);
                            glTexCoord2f(u0, v1);
                            glVertex2f(px3, py3);
                        if(!glyphRuns || ++glyphRunCount==16){glEnd();if(glyphRuns && bsProfileEnabled)++bsProfile.textRuns;glyphRunCount=0;}
                        PS3_PALETTED_END();

                        drewSuccessfully = true;
                    }
                }

                cursorX += glyph->shift;
                gradientX   += glyph->shift;
                if (drewSuccessfully && hasNext) {
                    float kern = TextUtils_getKerningOffset(glyph, nextCh);
                    cursorX += kern;
                    gradientX   += kern;
                }
            }

            if (!glyphPrepared) BSProfile_end(BS_PERF_TEXT_PREPARE, profileGlyphStart);
            ch = nextCh;
            hasCh = hasNext;
        }

        cursorY += lineStride;
        // Skip past the newline, treating \r\n and \n\r as single breaks
        if (textLen > lineEnd) {
            lineStart = TextUtils_skipNewline(text, lineEnd, textLen);
        } else {
            lineStart = lineEnd;
        }
    }
    if(glyphRunCount){glEnd();if(bsProfileEnabled)++bsProfile.textRuns;}
}

static void glDrawTextColor(Renderer* renderer, const char* text, float x, float y, float xscale, float yscale, float angleDeg, int32_t c1, int32_t c2, int32_t c3, int32_t c4, float alpha, float lineSeparation) {
    uint64_t start = BSProfile_start();
    if (bsProfileEnabled) ++bsProfile.textCalls;
    glDrawTextColorImpl(renderer, text, x, y, xscale, yscale, angleDeg, c1, c2, c3, c4, alpha, lineSeparation);
    BSProfile_end(BS_PERF_TEXT, start);
}

#include "gl_native_glyph_runs_impl.h"

#ifdef ENABLE_GLES1
#include "gles1_capture_geometry.h"
#endif
// ===[ Dynamic Sprite Creation/Deletion ]===

// Finds a free dynamic texture page slot (glTextures[i] == 0), or appends a new one.
static uint32_t findOrAllocTexturePageSlot(GLLegacyRenderer* gl) {
    // Scan dynamic range for a reusable slot
    for (uint32_t i = gl->originalTexturePageCount; gl->textureCount > i; i++) {
        if (gl->glTextures[i] == 0) return i;
    }
    // No free slot found, grow the arrays
    uint32_t newPageId = gl->textureCount;
    gl->textureCount++;
    gl->glTextures = (GLuint *)safeRealloc(gl->glTextures, gl->textureCount * sizeof(GLuint));
    gl->textureWidths = (int32_t *)safeRealloc(gl->textureWidths, gl->textureCount * sizeof(int32_t));
    gl->textureHeights = (int32_t *)safeRealloc(gl->textureHeights, gl->textureCount * sizeof(int32_t));
    gl->textureUvScaleX = (float *)safeRealloc(gl->textureUvScaleX, gl->textureCount * sizeof(float));
    gl->textureUvScaleY = (float *)safeRealloc(gl->textureUvScaleY, gl->textureCount * sizeof(float));
    gl->textureLoaded = (bool *)safeRealloc(gl->textureLoaded, gl->textureCount * sizeof(bool));
    gl->textureUploadFailed = (bool *)safeRealloc(gl->textureUploadFailed, gl->textureCount * sizeof(bool));
#ifdef ENABLE_GLES1
    gl->textureLastUsed = (uint64_t *)safeRealloc(gl->textureLastUsed, gl->textureCount * sizeof(uint64_t));
    gl->textureLastUsed[newPageId] = 0;
    gl->texturePageBytes = (uint64_t *)safeRealloc(gl->texturePageBytes, gl->textureCount * sizeof(uint64_t));
    gl->texturePageBytes[newPageId] = 0;
    gl->texturePreferredWidth = (int32_t *)safeRealloc(gl->texturePreferredWidth, gl->textureCount * sizeof(int32_t));
    gl->texturePreferredHeight = (int32_t *)safeRealloc(gl->texturePreferredHeight, gl->textureCount * sizeof(int32_t));
    gl->textureLoadLogged = (bool *)safeRealloc(gl->textureLoadLogged, gl->textureCount * sizeof(bool));
    gl->texturePreferredWidth[newPageId] = 0;
    gl->texturePreferredHeight[newPageId] = 0;
    gl->textureLoadLogged[newPageId] = false;
#endif
    gl->glTextures[newPageId] = 0;
    gl->textureWidths[newPageId] = 0;
    gl->textureHeights[newPageId] = 0;
    gl->textureUvScaleX[newPageId] = 1.0f;
    gl->textureUvScaleY[newPageId] = 1.0f;
    gl->textureLoaded[newPageId] = false;
    gl->textureUploadFailed[newPageId] = false;
    return newPageId;
}

// Finds a free dynamic TPAG slot (texturePageId == -1), or appends a new one.
static uint32_t findOrAllocTpagSlot(DataWin* dw, uint32_t originalTpagCount) {
    for (uint32_t i = originalTpagCount; dw->tpag.count > i; i++) {
        if (dw->tpag.items[i].texturePageId == -1) return i;
    }
    uint32_t newIndex = dw->tpag.count;
    dw->tpag.count++;
    dw->tpag.items = (TexturePageItem *)safeRealloc(dw->tpag.items, dw->tpag.count * sizeof(TexturePageItem));
    memset(&dw->tpag.items[newIndex], 0, sizeof(TexturePageItem));
    dw->tpag.items[newIndex].texturePageId = -1;
    return newIndex;
}

static int32_t glCreateSpriteFromSurface(Renderer* renderer, int32_t surfaceID, int32_t x, int32_t y, int32_t w, int32_t h, bool removeback, bool smooth, int32_t xorig, int32_t yorig) {
    // TODO: implement these
    (void)smooth;
    (void)removeback;
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    if (0 >= w || 0 >= h) return -1;
    if (0 > surfaceID || (uint32_t) surfaceID >= gl->surfaceCount) return -1;
    if (gl->surfaces[surfaceID] == 0) return -1;

#ifdef ENABLE_GLES1
    GLES1CaptureGeometry crop;
    bool app=surfaceID==renderer->runner->applicationSurfaceId && renderer->runner->fixedRenderWidth>0 && renderer->runner->fixedRenderHeight>0;
    bool nativeCoordinates=app && (gles1UndertaleCaptureTitle(dw->gen8.fileName) ||
        gles1UndertaleCaptureTitle(dw->gen8.name) || gles1UndertaleCaptureTitle(dw->gen8.displayName));
    if(!gles1CaptureGeometry(x,y,w,h,gl->surfaceWidth[surfaceID],gl->surfaceHeight[surfaceID],
        (int)dw->gen8.defaultWindowWidth,(int)dw->gen8.defaultWindowHeight,app,nativeCoordinates,&crop)) {
        static unsigned rejected;
        if(bsProfileEnabled && rejected++<16)fprintf(stderr,"SURFACE capture rejected id=%d crop=%d,%d %dx%d physical=%dx%d native=%ux%u app=%u\n",surfaceID,x,y,w,h,
            gl->surfaceWidth[surfaceID],gl->surfaceHeight[surfaceID],dw->gen8.defaultWindowWidth,dw->gen8.defaultWindowHeight,app);
        return -1;
    }
    static unsigned mapped;
    if(bsProfileEnabled && crop.scaled && mapped++<8)fprintf(stderr,"SURFACE capture native crop=%d,%d %dx%d mapped=%.2f,%.2f %.2fx%.2f output=%dx%d framebufferY=%.2f..%.2f\n",x,y,w,h,crop.x,crop.y,crop.w,crop.h,crop.outputW,crop.outputH,crop.textureY,crop.textureY+crop.textureH);
    int32_t uploadedWidth,uploadedHeight;
    GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,surfaceID);
    if(backing.width!=gl->surfaceWidth[surfaceID] || backing.height!=gl->surfaceHeight[surfaceID]) {
        crop.x*=backing.scaleX;crop.y*=backing.scaleY;crop.w*=backing.scaleX;crop.h*=backing.scaleY;
        crop.textureY*=backing.scaleY;crop.textureH*=backing.scaleY;
        crop.outputW=(int)(((uint64_t)w*backing.width+gl->surfaceWidth[surfaceID]-1)/gl->surfaceWidth[surfaceID]);
        crop.outputH=(int)(((uint64_t)h*backing.height+gl->surfaceHeight[surfaceID]-1)/gl->surfaceHeight[surfaceID]);crop.scaled=true;
    }
    GLuint newTexId=GLCommon_gles1CaptureScaled(gl->surfaceTexture[surfaceID],backing.textureW,
        backing.textureH,crop.x,crop.textureY,crop.w,crop.textureH,crop.outputW,crop.outputH,&uploadedWidth,&uploadedHeight);
    if(!newTexId)return -1;
#else
    GLCommon_bindFramebuffer(GL_READ_FRAMEBUFFER,gl->surfaces[surfaceID]);
    uint8_t* pixels = (uint8_t *)safeMalloc((size_t) w * (size_t) h * 4);
    if (pixels == nullptr)
        return -1;

    glReadPixels(x, y, w, h, GL_RGBA, GL_UNSIGNED_BYTE, pixels);

    // Create a new GL texture from the captured pixels
    GLuint newTexId;
    glGenTextures(1, &newTexId);
    int32_t uploadedWidth, uploadedHeight;
    uploadRgbaTexture(gl, newTexId, w, h, pixels, &uploadedWidth, &uploadedHeight);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

    free(pixels);

#endif

    // Find or allocate slots for texture page, TPAG, and sprite
    uint32_t pageId = findOrAllocTexturePageSlot(gl);
    gl->glTextures[pageId] = newTexId;
    gl->textureWidths[pageId] = uploadedWidth;
    gl->textureHeights[pageId] = uploadedHeight;
#ifdef ENABLE_GLES1
    gl->textureUvScaleX[pageId]=(float)crop.outputW/w;gl->textureUvScaleY[pageId]=(float)crop.outputH/h;
#else
    gl->textureUvScaleX[pageId]=gl->textureUvScaleY[pageId]=1.0f;
#endif
    gl->textureLoaded[pageId] = true;
    gl->textureUploadFailed[pageId] = false;

    uint32_t tpagIndex = findOrAllocTpagSlot(dw, gl->originalTpagCount);
    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    tpag->sourceX = 0;
    tpag->sourceY = 0;
    tpag->sourceWidth = (uint16_t) w;
    tpag->sourceHeight = (uint16_t) h;
    tpag->targetX = 0;
    tpag->targetY = 0;
    tpag->targetWidth = (uint16_t) w;
    tpag->targetHeight = (uint16_t) h;
    tpag->boundingWidth = (uint16_t) w;
    tpag->boundingHeight = (uint16_t) h;
    tpag->texturePageId = (int16_t) pageId;

    uint32_t spriteIndex = DataWin_allocSpriteSlot(dw, gl->originalSpriteCount);
    Sprite* sprite = &dw->sprt.sprites[spriteIndex];
    // name was set by DataWin_allocSpriteSlot ("__newsprite<N>"); don't overwrite it here
    sprite->width = (uint32_t) w;
    sprite->height = (uint32_t) h;
    sprite->originX = xorig;
    sprite->originY = yorig;
    sprite->textureCount = 1;
    sprite->tpagIndices = (int32_t *)safeMalloc(sizeof(int32_t));
    sprite->tpagIndices[0] = (int32_t) tpagIndex;
    sprite->maskCount = 0;
    sprite->masks = nullptr;

    logInfo("GL: Created dynamic sprite %u (%dx%d) from surface at (%d,%d)\n", spriteIndex, w, h, x, y);
    return (int32_t) spriteIndex;
}

static void glDeleteSprite(Renderer* renderer, int32_t spriteIndex) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;

    if (0 > spriteIndex || dw->sprt.count <= (uint32_t) spriteIndex) return;

    // Refuse to delete original data.win sprites
    if (gl->originalSpriteCount > (uint32_t) spriteIndex) {
        logWarn("GL: Cannot delete data.win sprite %d\n", spriteIndex);
        return;
    }

    Sprite* sprite = &dw->sprt.sprites[spriteIndex];
    if (sprite->textureCount == 0) return; // already deleted

    // Clean up GL texture and TPAG entries owned by this sprite.
    // Slots with index >= originalTpagCount are dynamically allocated and ours to free.
    repeat(sprite->textureCount, i) {
        int32_t tpagIdx = sprite->tpagIndices[i];
        if (tpagIdx >= 0 && (uint32_t) tpagIdx >= gl->originalTpagCount) {
            TexturePageItem* tpag = &dw->tpag.items[tpagIdx];
            int16_t pageId = tpag->texturePageId;
            if (pageId >= 0 && gl->textureCount > (uint32_t) pageId) {
                glDeleteTextures(1, &gl->glTextures[pageId]);
                gl->glTextures[pageId] = 0;
            }
            // Mark TPAG slot as free for reuse
            tpag->texturePageId = -1;
        }
    }

    // Clear the sprite entry so it won't be drawn and can be reused. Preserve `name` across the memset: the slot is still in sprt.count and must keep a valid string for asset_get_index / name lookups.
    free(sprite->tpagIndices);
    const char* keepName = sprite->name;
    memset(sprite, 0, sizeof(Sprite));
    sprite->name = keepName;

    logInfo("GL: Deleted sprite %d\n", spriteIndex);
}

static BlendFactors glGpuGetBlendFactors(Renderer* renderer) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*)renderer;
    BlendFactors ret;
    ret.src = gl->currentSFactor;
    ret.dst = gl->currentDFactor;
    ret.srcAlpha = gl->currentSFactorAlpha;
    ret.dstAlpha = gl->currentDFactorAlpha;
    return ret;
}

static int32_t glGpuGetBlendMode(Renderer* renderer) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    return gl->currentBlendMode;
}

static void glGpuSetBlendMode(Renderer* renderer, int32_t mode) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    gl->currentBlendMode = mode;
    gl->currentSFactor = GLCommon_blendModeToSFactor(mode);
    gl->currentDFactor = GLCommon_blendModeToDFactor(mode);
    gl->currentSFactorAlpha = gl->currentSFactor;
    gl->currentDFactorAlpha = gl->currentDFactor;
    glBlendEquation(GLCommon_blendModeToEquation(mode));
    glBlendFunc(gl->currentSFactor, gl->currentDFactor);
}

static void glGpuSetBlendModeExt(Renderer* renderer, int32_t sfactor, int32_t dfactor, int32_t sfactor_alpha, int32_t dfactor_alpha) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;

    gl->currentBlendMode = bm_complex;
    gl->currentSFactor = sfactor;
    gl->currentDFactor = dfactor;
    gl->currentSFactorAlpha = sfactor_alpha;
    gl->currentDFactorAlpha = dfactor_alpha;

    glBlendFuncSeparate(
        GLCommon_blendFactorToGL(sfactor),
        GLCommon_blendFactorToGL(dfactor),
        GLCommon_blendFactorToGL(sfactor_alpha),
        GLCommon_blendFactorToGL(dfactor_alpha)
    );
}

static void glGpuSetBlendEnable(Renderer* renderer, bool enable) {
    (void)renderer;
    enable ? glEnable(GL_BLEND) : glDisable(GL_BLEND);
}

static bool glGpuGetBlendEnable(MAYBE_UNUSED Renderer* renderer) {

    return glIsEnabled(GL_BLEND);
}

static void glGpuSetAlphaTestEnable(MAYBE_UNUSED Renderer* renderer, bool enable) {
    enable ? glEnable(GL_ALPHA_TEST) : glDisable(GL_ALPHA_TEST);
}

static void glGpuSetAlphaTestRef(MAYBE_UNUSED Renderer* renderer, uint8_t ref) {
    glAlphaFunc(GL_GREATER, ref/255.0f);
}

static void glGpuSetColorWriteEnable(Renderer* renderer, bool red, bool green, bool blue, bool alpha) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    gl->colorWriteR = red;
    gl->colorWriteG = green;
    gl->colorWriteB = blue;
    gl->colorWriteA = alpha;
    glColorMask(red, green, blue, alpha);
}

static void glGpuGetColorWriteEnable(Renderer* renderer, bool* red, bool* green, bool* blue, bool* alpha) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    *red = gl->colorWriteR;
    *green = gl->colorWriteG;
    *blue = gl->colorWriteB;
    *alpha = gl->colorWriteA;
}

// ===[ Surfaces ]===
#ifdef ENABLE_GLES1
static unsigned glSurfaceReports,glSurfaceErrorReports,glSurfaceAttemptReports;
static void glSurfaceReportAttempt(GLLegacyRenderer* gl,const char* operation,int id,int width,int height,int tw,int th) {
    if(glSurfaceAttemptReports++<8)
        fprintf(stderr,"GLES1: surface %s begin id=%d logical=%dx%d storage=%dx%d bytes=%llu bpp=%u\n",
                operation,id,width,height,tw,th,(unsigned long long)(unsigned)tw*(unsigned)th*(gl->texture16bpp?2u:4u),gl->texture16bpp?16u:32u);
}
static bool glSurfaceStorageReady(GLuint texture,int width,int height,GLenum* error) {
    *error=glGetError();
    if(!texture || *error!=GL_NO_ERROR)return false;
    /* LF2000's completeness checker dereferences a missing texture mip image.
     * Reject reported allocation failures before asking it to inspect an FBO.
     * GLES1 has no level-size query; check errors immediately at the upload. */
    return width>0 && height>0;
}
static void glSurfaceBeginAllocation(void) {
    GLLegacyGLES1_flush();
    for(unsigned i=0;i<16;++i) {
        GLenum error=glGetError();if(error==GL_NO_ERROR)break;
        if(glSurfaceErrorReports++<8)
            fprintf(stderr,"GLES1: preceding GL error 0x%04x before surface allocation\n",error);
    }
}
static void glSurfaceReportAllocation(GLLegacyRenderer* gl,const char* operation,int id,int width,int height,int tw,int th,GLenum error,GLenum status) {
    bool failed=error!=GL_NO_ERROR || status!=GL_FRAMEBUFFER_COMPLETE;
    if((failed && glSurfaceErrorReports++<8) || (!failed && glSurfaceReports++<8))
        fprintf(stderr,"GLES1: surface %s id=%d logical=%dx%d storage=%dx%d bytes=%llu error=0x%04x status=0x%04x\n",
                operation,id,width,height,tw,th,(unsigned long long)(unsigned)tw*(unsigned)th*(gl->texture16bpp?2u:4u),error,status);
}
#endif

static int32_t glLegacyCreateSurface(Renderer* renderer, int32_t width, int32_t height) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if(width<=0 || height<=0 || width>32768 || height>32768)return -1;
    GLuint previousFramebuffer = GLCommon_getFramebufferBinding();
#ifdef ENABLE_GLES1
    GLuint previousTexture=GLLegacyGLES1_immediateState(NULL,NULL);
    GLint previousViewport[4];glGetIntegerv(GL_VIEWPORT,previousViewport);
    bool reclaimed=false;GLenum surfaceError=GL_NO_ERROR;
#endif

    uint32_t surfaceIndex = GLCommon_findOrAllocateSurfaceSlot(
        &gl->surfaces, &gl->surfaceTexture, &gl->surfaceWidth,
        &gl->surfaceHeight, &gl->surfaceCount
    );
    int32_t textureWidth = gl->needsPOT ? nextPow2(width) : width;
    int32_t textureHeight = gl->needsPOT ? nextPow2(height) : height;

#ifdef ENABLE_GLES1
    GLES1SurfaceGeometry backing=glLegacySurfaceGeometry(gl,width,height);
    textureWidth=backing.textureW;textureHeight=backing.textureH;
    static unsigned compactReports;
    if(bsProfileEnabled && (backing.width!=width || backing.height!=height) && compactReports++<12)
        fprintf(stderr,"SURFACE compact id=%u logical=%dx%d physical=%dx%d storage=%dx%d bytes=%llu\n",
            surfaceIndex,width,height,backing.width,backing.height,textureWidth,textureHeight,
            (unsigned long long)(unsigned)textureWidth*(unsigned)textureHeight*2u);
createRetry:
    surfaceError=GL_NO_ERROR;
    glSurfaceReportAttempt(gl,"create",surfaceIndex,width,height,textureWidth,textureHeight);
    glSurfaceBeginAllocation();
#endif
    glGenFramebuffers(1, &gl->surfaces[surfaceIndex]);
#ifdef ENABLE_GLES1
    glDiagnosticCheckCall("after glGenFramebuffers", __LINE__);
#endif
    glGenTextures(1, &gl->surfaceTexture[surfaceIndex]);
#ifdef ENABLE_GLES1
    glDiagnosticCheckCall("after glGenTextures", __LINE__);
#endif
    glBindTexture(GL_TEXTURE_2D, gl->surfaceTexture[surfaceIndex]);
    GLenum surfaceType=GL_UNSIGNED_BYTE;
#ifdef ENABLE_GLES1
    /* LF2000 FramebufferTexture2D reallocates UNSIGNED_BYTE RGB(A) images
     * through a separate renderable-format conversion, which can fail OOM.
     * Packed RGBA4444 avoids that branch and halves the resident surface. */
    if(gl->texture16bpp)surfaceType=GL_UNSIGNED_SHORT_4_4_4_4;
#endif
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, textureWidth, textureHeight, 0,
                 GL_RGBA, surfaceType, NULL);
#ifdef ENABLE_GLES1
    GLenum allocationError;
    if(!glSurfaceStorageReady(gl->surfaceTexture[surfaceIndex],textureWidth,textureHeight,&allocationError)) {
        surfaceError=allocationError;
        glSurfaceReportAllocation(gl,"create texture failed (status not queried)",surfaceIndex,width,height,textureWidth,textureHeight,allocationError,0);
        goto createFailed;
    }
#endif
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);

#ifdef ENABLE_GLES1
    if(!GLCommon_bindFramebufferChecked(GL_FRAMEBUFFER,gl->surfaces[surfaceIndex],&surfaceError)) {
        if(bsProfileEnabled)glSurfaceReportAllocation(gl,"create bind failed (attachment not attempted)",surfaceIndex,width,height,textureWidth,textureHeight,surfaceError,0);
        goto createFailed;
    }
#else
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[surfaceIndex]);
#endif
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                           GL_TEXTURE_2D, gl->surfaceTexture[surfaceIndex], 0);
#ifdef ENABLE_GLES1
    GLenum attachmentError=glGetError();
    if(attachmentError!=GL_NO_ERROR || !gl->surfaces[surfaceIndex]) {
        surfaceError=attachmentError;
        glSurfaceReportAllocation(gl,"create attachment failed (status not queried)",surfaceIndex,width,height,textureWidth,textureHeight,attachmentError,0);
        goto createFailed;
    }
#endif
    GLenum status = glCheckFramebufferStatus(GL_FRAMEBUFFER);
#ifdef ENABLE_GLES1
    glSurfaceReportAllocation(gl,"create",surfaceIndex,width,height,textureWidth,textureHeight,glGetError(),status);
#endif
#ifdef ENABLE_GLES1
    glDiagnosticCheckCall("after glCheckFramebufferStatus", __LINE__);
    if (GLLegacyGLES1_diagnosticsEnabled())
        logInfo("GL diagnostic: FBO surface=%u size=%dx%d framebuffer=%u texture=%u status=0x%04x\n",
                surfaceIndex, width, height, gl->surfaces[surfaceIndex],
                gl->surfaceTexture[surfaceIndex], status);
#endif
    if (status != GL_FRAMEBUFFER_COMPLETE) {
        logWarn("GL: Surface FBO incomplete (status=0x%X)\n", status);
#ifdef ENABLE_GLES1
        goto createFailed;
#endif
    }

    gl->surfaceWidth[surfaceIndex] = width;
    gl->surfaceHeight[surfaceIndex] = height;
#ifdef ENABLE_GLES1
    GLLegacyGLES1_trackTextureStorage(gl->surfaceTexture[surfaceIndex],
        (uint64_t)(unsigned)textureWidth*(unsigned)textureHeight*(gl->texture16bpp?2u:4u));
#endif
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, (GLuint)previousFramebuffer);
#ifdef ENABLE_GLES1
    glBindTexture(GL_TEXTURE_2D,previousTexture);
    glViewport(previousViewport[0],previousViewport[1],previousViewport[2],previousViewport[3]);
#endif
    return (int32_t)surfaceIndex;
#ifdef ENABLE_GLES1
createFailed:
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER,previousFramebuffer);
    if(gl->surfaceTexture[surfaceIndex])glDeleteTextures(1,&gl->surfaceTexture[surfaceIndex]);
    if(gl->surfaces[surfaceIndex])glDeleteFramebuffers(1,&gl->surfaces[surfaceIndex]);
    gl->surfaceTexture[surfaceIndex]=gl->surfaces[surfaceIndex]=0;
    gl->surfaceWidth[surfaceIndex]=gl->surfaceHeight[surfaceIndex]=0;
    glBindTexture(GL_TEXTURE_2D,previousTexture);
    glViewport(previousViewport[0],previousViewport[1],previousViewport[2],previousViewport[3]);
    /* Tile-cache residency must not permanently starve a required render
     * target. Reclaim once, retaining CPU pixels, then retry one allocation. */
    if(surfaceError==GL_OUT_OF_MEMORY && !reclaimed) {
        reclaimed=true;
        if(GLLegacyGLES1_reclaimTextureStorage((uint64_t)(unsigned)textureWidth*(unsigned)textureHeight*(gl->texture16bpp?2u:4u)))goto createRetry;
    }
    return -1;
#endif
}
static int32_t glLegacyEnsureApplicationSurface(Renderer* renderer, int32_t width, int32_t height) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    int32_t id = renderer->runner->applicationSurfaceId;
    if(renderer->runner->fixedRenderWidth>0 && renderer->runner->fixedRenderHeight>0) {
        width=renderer->runner->fixedRenderWidth;height=renderer->runner->fixedRenderHeight;
    }

    bool needsCreate = (id < 0) || ((uint32_t) id >= gl->surfaceCount) || (gl->surfaces[id] == 0);
    if (needsCreate) {
        id = glLegacyCreateSurface(renderer, width, height);
        // Publish immediately so anything that re-queries the runner during this frame sees the new ID.
        renderer->runner->applicationSurfaceId = id;
        return id;
    }

    if (gl->surfaceWidth[id] != width || gl->surfaceHeight[id] != height) {
        renderer->vtable->surfaceResize(renderer, id, width, height);
    }
    return id;
}

static bool glLegacySurfaceExists(Renderer* renderer, int32_t surfaceId) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (0 > surfaceId || (uint32_t) surfaceId >= gl->surfaceCount) return false;
    return gl->surfaces[surfaceId] != 0;
}

static float glLegacyGetSurfaceWidth(Renderer* renderer, int32_t surfaceId) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (0 > surfaceId || (uint32_t) surfaceId >= gl->surfaceCount) return 0.0f;
    if (gl->surfaces[surfaceId] == 0) return 0.0f;
    return (float) gl->surfaceWidth[surfaceId];
}

static float glLegacyGetSurfaceHeight(Renderer* renderer, int32_t surfaceId) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (0 > surfaceId || (uint32_t) surfaceId >= gl->surfaceCount) return 0.0f;
    if (gl->surfaces[surfaceId] == 0) return 0.0f;
    return (float) gl->surfaceHeight[surfaceId];
}

static void glLegacySurfaceResize(Renderer* renderer, int32_t surfaceId, int32_t width, int32_t height) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if(surfaceId==renderer->runner->applicationSurfaceId && renderer->runner->fixedRenderWidth>0 && renderer->runner->fixedRenderHeight>0) {
        width=renderer->runner->fixedRenderWidth;height=renderer->runner->fixedRenderHeight;
    }
    if(width<=0 || height<=0 || width>32768 || height>32768)return;
    if (0 > surfaceId || (uint32_t) surfaceId >= gl->surfaceCount) return;
    if (gl->surfaces[surfaceId] == 0) return;
    if (gl->surfaceWidth[surfaceId] == width && gl->surfaceHeight[surfaceId] == height) return;

#ifdef ENABLE_GLES1
    /* Keep the original complete target alive until its replacement is fully
     * allocated and attached. An OOM must not turn a usable application
     * surface into a permanently black/missing framebuffer. */
    GLuint prevBinding=GLCommon_getFramebufferBinding();
    GLuint prevTexture=GLLegacyGLES1_immediateState(NULL,NULL);
    GLint prevViewport[4];glGetIntegerv(GL_VIEWPORT,prevViewport);
    GLLegacyGLES1_frameResource(gl->surfaceTexture[surfaceId],false);
    int32_t replacement=glLegacyCreateSurface(renderer,width,height);
    if(replacement<0)return;
    GLuint oldFbo=gl->surfaces[surfaceId],oldTexture=gl->surfaceTexture[surfaceId];
    if(gl->videoSurfaceActive && gl->videoSurfaceId==surfaceId)gl->videoSurfaceActive=false;
    gl->surfaces[surfaceId]=gl->surfaces[replacement];
    gl->surfaceTexture[surfaceId]=gl->surfaceTexture[replacement];
    gl->surfaceWidth[surfaceId]=width;gl->surfaceHeight[surfaceId]=height;
    gl->surfaces[replacement]=gl->surfaceTexture[replacement]=0;
    gl->surfaceWidth[replacement]=gl->surfaceHeight[replacement]=0;
    if(prevBinding==oldFbo)prevBinding=gl->surfaces[surfaceId];
    if(prevTexture==oldTexture)prevTexture=gl->surfaceTexture[surfaceId];
    glDeleteTextures(1,&oldTexture);glDeleteFramebuffers(1,&oldFbo);
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER,prevBinding);
    glBindTexture(GL_TEXTURE_2D,prevTexture);
    glViewport(prevViewport[0],prevViewport[1],prevViewport[2],prevViewport[3]);
    logInfo("GL: Resized Surface %u to (%dx%d)\n",surfaceId,width,height);
#else
    GLuint prevBinding = GLCommon_getFramebufferBinding();
#ifdef ENABLE_GLES1
    GLLegacyGLES1_prepareTextureUpdate();
    glSurfaceReportAttempt(gl,"resize",surfaceId,width,height,gl->needsPOT?nextPow2(width):width,gl->needsPOT?nextPow2(height):height);
    glSurfaceBeginAllocation();
#endif
    if (gl->surfaceTexture[surfaceId] != 0) glDeleteTextures(1, &gl->surfaceTexture[surfaceId]);

    int32_t texW = gl->needsPOT ? nextPow2(width)  : width;
    int32_t texH = gl->needsPOT ? nextPow2(height) : height;

    glGenTextures(1, &gl->surfaceTexture[surfaceId]);
    glBindTexture(GL_TEXTURE_2D, gl->surfaceTexture[surfaceId]);
    GLenum surfaceType=GL_UNSIGNED_BYTE;
#ifdef ENABLE_GLES1
    if(gl->texture16bpp)surfaceType=GL_UNSIGNED_SHORT_4_4_4_4;
#endif
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, texW, texH, 0, GL_RGBA, surfaceType, nullptr);
#ifdef ENABLE_GLES1
    GLenum allocationError;
    if(!glSurfaceStorageReady(gl->surfaceTexture[surfaceId],texW,texH,&allocationError)) {
        glSurfaceReportAllocation(gl,"resize texture failed (status not queried)",surfaceId,width,height,texW,texH,allocationError,0);
        goto resizeFailed;
    }
#endif
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_REPEAT);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_REPEAT);

    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[surfaceId]);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, gl->surfaceTexture[surfaceId], 0);
#ifdef ENABLE_GLES1
    GLenum attachmentError=glGetError();
    if(attachmentError!=GL_NO_ERROR) {
        glSurfaceReportAllocation(gl,"resize attachment failed (status not queried)",surfaceId,width,height,texW,texH,attachmentError,0);
        goto resizeFailed;
    }
    GLenum status=glCheckFramebufferStatus(GL_FRAMEBUFFER);
    glSurfaceReportAllocation(gl,"resize",surfaceId,width,height,texW,texH,glGetError(),status);
    if(status!=GL_FRAMEBUFFER_COMPLETE)goto resizeFailed;
#endif
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, (GLuint) prevBinding);

    gl->surfaceWidth[surfaceId] = width;
    gl->surfaceHeight[surfaceId] = height;
    logInfo("GL: Resized Surface %u to (%dx%d)\n", surfaceId, width, height);
    return;
#ifdef ENABLE_GLES1
resizeFailed:
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER,prevBinding==gl->surfaces[surfaceId]?0:prevBinding);
    if(gl->surfaceTexture[surfaceId])glDeleteTextures(1,&gl->surfaceTexture[surfaceId]);
    glDeleteFramebuffers(1,&gl->surfaces[surfaceId]);
    gl->surfaceTexture[surfaceId]=gl->surfaces[surfaceId]=0;
    gl->surfaceWidth[surfaceId]=gl->surfaceHeight[surfaceId]=0;
    if(surfaceId==renderer->runner->applicationSurfaceId)renderer->runner->applicationSurfaceId=-1;
#endif
#endif
}

static void glLegacySurfaceFree(Renderer* renderer, int32_t surfaceId) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (0 > surfaceId || (uint32_t) surfaceId >= gl->surfaceCount) return;
#ifdef ENABLE_GLES1
    if(gl->videoSurfaceActive && gl->videoSurfaceId==surfaceId)gl->videoSurfaceActive=false;
    if(gl->videoUploadScratch && gl->videoUploadOwner==surfaceId) {
        free(gl->videoUploadScratch);gl->videoUploadScratch=NULL;gl->videoUploadCapacity=0;
    }
#endif
    // Freeing the application_surface is a no-op from GML; the runner manages its lifecycle via application_surface_enable.
    if (surfaceId == renderer->runner->applicationSurfaceId) return;
    if (gl->surfaceTexture[surfaceId] != 0) glDeleteTextures(1, &gl->surfaceTexture[surfaceId]);
    if (gl->surfaces[surfaceId] != 0) glDeleteFramebuffers(1, &gl->surfaces[surfaceId]);
    gl->surfaces[surfaceId] = 0;
    gl->surfaceTexture[surfaceId] = 0;
    gl->surfaceWidth[surfaceId] = 0;
    gl->surfaceHeight[surfaceId] = 0;
    logInfo("GL: Freed Surface %d\n", surfaceId);
}

static bool glLegacySetRenderTarget(Renderer* renderer, int32_t surfaceId, bool implicitApplicationSurface) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (0 > surfaceId || (uint32_t) surfaceId >= gl->surfaceCount) return false;
    if (gl->surfaces[surfaceId] == 0) return false;

    int32_t viewCurrent = 0;
    if (renderer->runner->viewsEnabled) {
    viewCurrent = renderer->runner->viewCurrent;
    }
    RuntimeView* view = &renderer->runner->views[viewCurrent];
    gl->base.cameraCurrent = view->cameraId;
    GMLCamera* camera = Runner_getCameraById(renderer->runner, gl->base.cameraCurrent);


#ifdef ENABLE_GLES1
    /* Fence a bounded set of large-target binds without consuming GL errors
     * or changing state. Vendor allocation failures between these markers
     * identify a bind-time failure rather than a texture-cache miss. */
    static unsigned largeTargetReports;
    bool reportTarget=bsProfileEnabled && largeTargetReports<12 &&
        (gl->surfaceWidth[surfaceId]>1024 || gl->surfaceHeight[surfaceId]>1024);
    if(reportTarget){++largeTargetReports;fprintf(stderr,"SURFACE target bind begin id=%d fbo=%u texture=%u logical=%dx%d\n",
        surfaceId,gl->surfaces[surfaceId],gl->surfaceTexture[surfaceId],gl->surfaceWidth[surfaceId],gl->surfaceHeight[surfaceId]);}
#endif
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, gl->surfaces[surfaceId]);
#ifdef ENABLE_GLES1
    if(reportTarget)fprintf(stderr,"SURFACE target bind done id=%d\n",surfaceId);
#endif

    if (surfaceId == renderer->runner->applicationSurfaceId && implicitApplicationSurface) {
        glViewport(gl->base.CPortX, gl->base.CPortY, gl->base.CPortW, gl->base.CPortH);
        glEnable(GL_SCISSOR_TEST);
        glApplyProjection(renderer,&camera->viewMatrix,&camera->projectionMatrix);
        return true;
    }

    if (surfaceId == view->surfaceId) {
    //the surface belongs to the view we are rending, we use the view's camera.
#ifdef ENABLE_GLES1
    GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,surfaceId);
    glViewport(0,0,backing.width,backing.height);
#else
    glViewport(0, 0, gl->surfaceWidth[surfaceId], gl->surfaceHeight[surfaceId]);
#endif
    glDisable(GL_SCISSOR_TEST);
    glApplyProjection(renderer,&camera->viewMatrix,&camera->projectionMatrix);
    return true;
    } else {
    //camera will use full surface.
    gl->base.cameraCurrent = SURFACE_CAMERA;
    GMLCamera* camera =  &renderer->runner->surfaceCamera;

    camera->allocated = true;
    camera->viewX = 0.0;
    camera->viewY = 0.0;
    camera->viewWidth = gl->surfaceWidth[surfaceId];
    camera->viewHeight = gl->surfaceHeight[surfaceId];
    camera->borderX = 0;
    camera->borderY = 0;
    camera->speedX = 0;
    camera->speedY = 0;
    camera->objectId = -1;
    camera->viewAngle = 0;
    Runner_updateCameraViewSimple(camera);

#ifdef ENABLE_GLES1
    GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,surfaceId);
    glViewport(0,0,backing.width,backing.height);
#else
    glViewport(0, 0, gl->surfaceWidth[surfaceId], gl->surfaceHeight[surfaceId]);
#endif
    glDisable(GL_SCISSOR_TEST);
    glApplyProjection(renderer, &camera->viewMatrix,&camera->projectionMatrix);
    return true;
    }


#ifdef ENABLE_GLES1
    GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,surfaceId);
    glViewport(0,0,backing.width,backing.height);
#else
    glViewport(0, 0, gl->surfaceWidth[surfaceId], gl->surfaceHeight[surfaceId]);
#endif
    glDisable(GL_SCISSOR_TEST);

    return true;
}

// Resolves a surfaceID to a GL texture and its actual texture size
// (POT dimensions if needsPOT, logical dimensions otherwise).
static bool resolveSurfaceTexture(GLLegacyRenderer* gl, int32_t surfaceId, GLuint* outTexId, int32_t* outTexW, int32_t* outTexH) {
    if (0 > surfaceId || (uint32_t) surfaceId >= gl->surfaceCount) return false;
    if (gl->surfaces[surfaceId] == 0) return false;
    *outTexId = gl->surfaceTexture[surfaceId];
#ifdef ENABLE_GLES1
    GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,surfaceId);
    *outTexW=backing.textureW;*outTexH=backing.textureH;return true;
#endif
    if (gl->needsPOT) {
        *outTexW = nextPow2(gl->surfaceWidth[surfaceId]);
        *outTexH = nextPow2(gl->surfaceHeight[surfaceId]);
    } else {
        *outTexW = gl->surfaceWidth[surfaceId];
        *outTexH = gl->surfaceHeight[surfaceId];
    }
    return true;
}

static void glLegacyDrawSurfaceTiled(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t surfaceID, MAYBE_UNUSED float x, MAYBE_UNUSED float y, MAYBE_UNUSED float xscale, MAYBE_UNUSED float yscale, MAYBE_UNUSED float roomW, MAYBE_UNUSED float roomH, MAYBE_UNUSED uint32_t color, MAYBE_UNUSED float alpha) {
    // No-op
}

#ifdef ENABLE_GLES1
/* Board effects address application_surface in the game's original screen
 * coordinates, even when their destination is only a small board cell.
 * Keep the app allocation physical; reinterpret only these GML reads. */
static GLES1SurfaceGeometry glLegacySurfaceDrawGeometry(GLLegacyRenderer* gl,int32_t sid,
        int left,int top,int width,int height,int* logicalW,int* logicalH) {
    int lw=gl->surfaceWidth[sid],lh=gl->surfaceHeight[sid];
    GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,sid);
    *logicalW=lw;*logicalH=lh;
    Runner* runner=gl->base.runner;
    if(!gl->compactLargeSurfaces || !runner || sid!=runner->applicationSurfaceId ||
       runner->fixedRenderWidth<=0 || runner->fixedRenderHeight<=0)return backing;
    int nw=(int)gl->base.dataWin->gen8.defaultWindowWidth,nh=(int)gl->base.dataWin->gen8.defaultWindowHeight;
    if(nw<=0 || nh<=0 || nw<lw || nh<lh || (nw==lw && nh==lh))return backing;
    bool custom=false,largePeer=false;
    GLuint bound=GLCommon_getFramebufferBinding();
    for(uint32_t i=0;i<gl->surfaceCount;++i) {
        if((int32_t)i!=sid && gl->surfaces[i] && gl->surfaces[i]==bound) {
            custom=true;largePeer=gl->surfaceWidth[i]>lw || gl->surfaceHeight[i]>lh;break;
        }
    }
    bool part=width>=0;
    bool explicitNative=part && left>=0 && top>=0 && width>0 && height>0 &&
        (int64_t)left+width<=nw && (int64_t)top+height<=nh &&
        ((int64_t)left+width>lw || (int64_t)top+height>lh);
    if((custom && (part || largePeer)) || explicitNative) {
        *logicalW=nw;*logicalH=nh;
        backing.scaleX=(float)backing.width/nw;backing.scaleY=(float)backing.height/nh;
    }
    return backing;
}
#endif

static void glLegacyDrawSurface(Renderer* renderer, int32_t surfaceId, int32_t srcLeft, int32_t srcTop, int32_t srcWidth, int32_t srcHeight, float x, float y, float xscale, float yscale, float angleDeg, uint32_t color, float alpha) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    GLuint texId;
    int32_t texW, texH;
    if (!resolveSurfaceTexture(gl, surfaceId, &texId, &texW, &texH)) return;

    // Source coordinates remain logical even when app pixels are fixed at 240p.
    int logicalW=gl->surfaceWidth[surfaceId],logicalH=gl->surfaceHeight[surfaceId];
#ifdef ENABLE_GLES1
    GLES1SurfaceGeometry backing=glLegacySurfaceDrawGeometry(gl,surfaceId,srcLeft,srcTop,srcWidth,srcHeight,&logicalW,&logicalH);
#endif
    if (0 > srcWidth) {
        srcLeft = 0;srcTop = 0;srcWidth = logicalW;srcHeight = logicalH;
    }

    // top-down GML coords -> flipped V for our bottom-up texture
    float u0 = (float) srcLeft / (float) texW;
    float u1 = (float) (srcLeft + srcWidth) / (float) texW;
    float v0 = (float) srcTop / (float) texH;
    float v1 = (float) (srcTop + srcHeight) / (float) texH;
#ifdef ENABLE_GLES1
    u0*=backing.scaleX;u1*=backing.scaleX;v0*=backing.scaleY;v1*=backing.scaleY;
    /* Every GLES surface camera paints logical top at high physical Y,
     * including ordinary unscaled quiz/board canvases. Keep that convention
     * through every draw-back pass and exclude unused power-of-two rows. */
    float contentTop=(float)backing.height/texH;
    v0=contentTop-v0;v1=contentTop-v1;
#endif

    float r = (float) BGR_R(color) / 255.0f;
    float g = (float) BGR_G(color) / 255.0f;
    float b = (float) BGR_B(color) / 255.0f;

    float angleRad = -angleDeg * ((float) M_PI / 180.0f);
    Matrix4f transform;
    Matrix4f_setTransform2D(&transform, x, y, xscale, yscale, angleRad);

    float x0, y0, x1, y1, x2, y2, x3, y3;
    Matrix4f_transformPoint(&transform, 0.0f,             0.0f,             &x0, &y0);
    Matrix4f_transformPoint(&transform, (float) srcWidth, 0.0f,             &x1, &y1);
    Matrix4f_transformPoint(&transform, (float) srcWidth, (float) srcHeight, &x2, &y2);
    Matrix4f_transformPoint(&transform, 0.0f,             (float) srcHeight, &x3, &y3);

    glBindTexture(GL_TEXTURE_2D, texId);
    glBegin(GL_QUADS);
        glColor4f(r, g, b, alpha); glTexCoord2f(u0, v0); glVertex2f(x0, y0);
        glTexCoord2f(u1, v0); glVertex2f(x1, y1);
        glTexCoord2f(u1, v1); glVertex2f(x2, y2);
        glTexCoord2f(u0, v1); glVertex2f(x3, y3);
    glEnd();
}

static void glLegacyDrawSurfaceColor(Renderer* renderer, int32_t surfaceId, int32_t srcLeft, int32_t srcTop, int32_t srcWidth, int32_t srcHeight, float x, float y, float xscale, float yscale, float angleDeg, uint32_t color1, uint32_t color2, uint32_t color3, uint32_t color4, float alpha) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    GLuint texId;
    int32_t texW, texH;
    if (!resolveSurfaceTexture(gl, surfaceId, &texId, &texW, &texH)) return;

    // Source coordinates remain logical even when app pixels are fixed at 240p.
    int logicalW=gl->surfaceWidth[surfaceId],logicalH=gl->surfaceHeight[surfaceId];
#ifdef ENABLE_GLES1
    GLES1SurfaceGeometry backing=glLegacySurfaceDrawGeometry(gl,surfaceId,srcLeft,srcTop,srcWidth,srcHeight,&logicalW,&logicalH);
#endif
    if (0 > srcWidth) {
        srcLeft = 0;srcTop = 0;srcWidth = logicalW;srcHeight = logicalH;
    }

    // top-down GML coords -> flipped V for our bottom-up texture
    float u0 = (float) srcLeft / (float) texW;
    float u1 = (float) (srcLeft + srcWidth) / (float) texW;
    float v0 = (float) srcTop / (float) texH;
    float v1 = (float) (srcTop + srcHeight) / (float) texH;
#ifdef ENABLE_GLES1
    u0*=backing.scaleX;u1*=backing.scaleX;v0*=backing.scaleY;v1*=backing.scaleY;
    /* Every GLES surface camera paints logical top at high physical Y,
     * including ordinary unscaled quiz/board canvases. Keep that convention
     * through every draw-back pass and exclude unused power-of-two rows. */
    float contentTop=(float)backing.height/texH;
    v0=contentTop-v0;v1=contentTop-v1;
#endif

    float r1 = (float) BGR_R(color1) / 255.0f;
    float g1 = (float) BGR_G(color1) / 255.0f;
    float b1 = (float) BGR_B(color1) / 255.0f;
    float r2 = (float) BGR_R(color2) / 255.0f;
    float g2 = (float) BGR_G(color2) / 255.0f;
    float b2 = (float) BGR_B(color2) / 255.0f;
    float r3 = (float) BGR_R(color3) / 255.0f;
    float g3 = (float) BGR_G(color3) / 255.0f;
    float b3 = (float) BGR_B(color3) / 255.0f;
    float r4 = (float) BGR_R(color4) / 255.0f;
    float g4 = (float) BGR_G(color4) / 255.0f;
    float b4 = (float) BGR_B(color4) / 255.0f;

    float angleRad = -angleDeg * ((float) M_PI / 180.0f);
    Matrix4f transform;
    Matrix4f_setTransform2D(&transform, x, y, xscale, yscale, angleRad);

    float x0, y0, x1, y1, x2, y2, x3, y3;
    Matrix4f_transformPoint(&transform, 0.0f,             0.0f,             &x0, &y0);
    Matrix4f_transformPoint(&transform, (float) srcWidth, 0.0f,             &x1, &y1);
    Matrix4f_transformPoint(&transform, (float) srcWidth, (float) srcHeight, &x2, &y2);
    Matrix4f_transformPoint(&transform, 0.0f,             (float) srcHeight, &x3, &y3);

    glBindTexture(GL_TEXTURE_2D, texId);
    glBegin(GL_QUADS);
        glColor4f(r1, g1, b1, alpha); glTexCoord2f(u0, v0); glVertex2f(x0, y0);
        glColor4f(r2, g2, b2, alpha); glTexCoord2f(u1, v0); glVertex2f(x1, y1);
        glColor4f(r3, g3, b3, alpha); glTexCoord2f(u1, v1); glVertex2f(x2, y2);
        glColor4f(r4, g4, b4, alpha); glTexCoord2f(u0, v1); glVertex2f(x3, y3);
    glEnd();
}


static void glLegacySurfaceCopy(Renderer* renderer, int32_t destSurfaceID, int32_t destX, int32_t destY, int32_t srcSurfaceID, int32_t srcX, int32_t srcY, int32_t srcW, int32_t srcH, bool part) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
#ifdef ENABLE_GLES1
    if(destSurfaceID<0 || srcSurfaceID<0 || (uint32_t)destSurfaceID>=gl->surfaceCount ||
       (uint32_t)srcSurfaceID>=gl->surfaceCount || !gl->surfaces[destSurfaceID] || !gl->surfaces[srcSurfaceID])return;
    int lw=gl->surfaceWidth[srcSurfaceID],lh=gl->surfaceHeight[srcSurfaceID];
    int dw=gl->surfaceWidth[destSurfaceID],dh=gl->surfaceHeight[destSurfaceID];
    GLES1SurfaceGeometry source=glLegacySurfaceBacking(gl,srcSurfaceID),dest=glLegacySurfaceBacking(gl,destSurfaceID);
    /* Chapter 3's screen effects allocate native 640x480 canvases and copy
     * application_surface (including 640x2 strips) into them. Its storage is
     * deliberately 320x240. Interpret the app side in native copy coordinates
     * when a board/native-sized peer or rectangle identifies that intent. A canvas
     * created from surface_get_width(app) still uses physical coordinates.
     * Only the copy transform changes; no FBO allocation or viewport grows. */
    Runner* runner=renderer->runner;
    if(gl->compactLargeSurfaces && runner && runner->fixedRenderWidth>0 && runner->fixedRenderHeight>0) {
        int nw=(int)renderer->dataWin->gen8.defaultWindowWidth,nh=(int)renderer->dataWin->gen8.defaultWindowHeight;
        bool sourceApp=srcSurfaceID==runner->applicationSurfaceId,destApp=destSurfaceID==runner->applicationSurfaceId;
        if(nw>0 && nh>0 && srcSurfaceID!=destSurfaceID) {
            bool sourceNative=sourceApp && (((dw>lw || dh>lh) && dw>0 && dh>0) ||
                (part && srcX>=0 && srcY>=0 && srcW>0 && srcH>0 &&
                 (int64_t)srcX+srcW<=nw && (int64_t)srcY+srcH<=nh &&
                 ((int64_t)srcX+srcW>lw || (int64_t)srcY+srcH>lh)));
            bool destNative=destApp && (((lw>dw || lh>dh) && lw>0 && lh>0) ||
                (part && destX>=0 && destY>=0 && srcW>0 && srcH>0 &&
                 (int64_t)destX+srcW<=nw && (int64_t)destY+srcH<=nh &&
                 ((int64_t)destX+srcW>dw || (int64_t)destY+srcH>dh)));
            if(sourceNative && nw>=lw && nh>=lh && (nw>lw || nh>lh)) {
                lw=nw;lh=nh;source.scaleX=(float)source.width/lw;source.scaleY=(float)source.height/lh;
            }
            if(destNative && nw>=dw && nh>=dh && (nw>dw || nh>dh)) {
                dw=nw;dh=nh;dest.scaleX=(float)dest.width/dw;dest.scaleY=(float)dest.height/dh;
            }
        }
    }
    { // All GLES copies share the same top-down logical coordinates.
        int x=part?srcX:0,y=part?srcY:0,w=part?srcW:lw,h=part?srcH:lh;
        if(x<0){destX-=x;w+=x;x=0;}if(y<0){destY-=y;h+=y;y=0;}
        if(destX<0){x-=destX;w+=destX;destX=0;}if(destY<0){y-=destY;h+=destY;destY=0;}
        if(w>lw-x)w=lw-x;if(h>lh-y)h=lh-y;
        if(w>dw-destX)w=dw-destX;if(h>dh-destY)h=dh-destY;
        if(w<=0 || h<=0)return;
        int dx=(int)lroundf(destX*dest.scaleX),dy=(int)lroundf(destY*dest.scaleY);
        int width=(int)lroundf((destX+w)*dest.scaleX)-dx,height=(int)lroundf((destY+h)*dest.scaleY)-dy;
        if(width<=0 || height<=0)return;
        GLuint texture=gl->surfaceTexture[srcSurfaceID],snapshot=0;
        int tw=source.textureW,th=source.textureH;
        float sx=x*source.scaleX,sy=source.height-(y+h)*source.scaleY;
        float sw=w*source.scaleX,sh=h*source.scaleY;
        dy=dest.height-(int)lroundf((destY+h)*dest.scaleY);
        if(srcSurfaceID==destSurfaceID) {
            int pw=(int)ceilf(sw),ph=(int)ceilf(sh);
            snapshot=GLCommon_gles1CaptureScaled(texture,tw,th,sx,sy,sw,sh,pw,ph,&tw,&th);
            if(!snapshot)return;texture=snapshot;sx=sy=0;sw=pw;sh=ph;
        }
        GLCommon_gles1CopyTextureScaled(texture,tw,th,gl->surfaces[destSurfaceID],dest.width,dest.height,sx,sy,sw,sh,width,height,dx,dy);
        if(snapshot)glDeleteTextures(1,&snapshot);
        return;
    }
#endif
    GLCommon_surfaceBlit(gl->surfaces, gl->surfaceTexture, gl->surfaceWidth, gl->surfaceHeight, gl->surfaceCount, destSurfaceID, destX, destY, srcSurfaceID, srcX, srcY, srcW, srcH, part);
}

static bool glLegacySurfaceGetPixels(Renderer* renderer, int32_t surfaceId, uint8_t* outRGBA) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
#ifdef ENABLE_GLES1
    if(surfaceId<0 || (uint32_t)surfaceId>=gl->surfaceCount || !gl->surfaces[surfaceId] || !outRGBA)return false;
    int w=gl->surfaceWidth[surfaceId],h=gl->surfaceHeight[surfaceId];
    GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,surfaceId);
    if(backing.width!=w || backing.height!=h) {
        uint8_t* pixels=malloc((size_t)backing.width*backing.height*4);if(!pixels)return false;
        GLLegacyGLES1_frameResource(gl->surfaceTexture[surfaceId],false);GLLegacyGLES1_flush();
        GLint previousFbo=GLCommon_getFramebufferBinding(),viewport[4],pack;
        glGetIntegerv(GL_VIEWPORT,viewport);glGetIntegerv(GL_PACK_ALIGNMENT,&pack);
        for(unsigned i=0;i<16 && glGetError()!=GL_NO_ERROR;++i){}
        GLCommon_bindFramebuffer(GL_FRAMEBUFFER,gl->surfaces[surfaceId]);glPixelStorei(GL_PACK_ALIGNMENT,1);
        glReadPixels(0,0,backing.width,backing.height,GL_RGBA,GL_UNSIGNED_BYTE,pixels);
        GLenum error=glGetError();
        glPixelStorei(GL_PACK_ALIGNMENT,pack);GLCommon_bindFramebuffer(GL_FRAMEBUFFER,previousFbo);
        glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        if(error!=GL_NO_ERROR){free(pixels);return false;}
        for(int y=0;y<h;++y) {
            unsigned py=backing.height-1-(unsigned)(((uint64_t)y*2+1)*backing.height/((uint64_t)h*2));
            for(int x=0;x<w;++x) {
                unsigned px=(unsigned)(((uint64_t)x*2+1)*backing.width/((uint64_t)w*2));
                memcpy(outRGBA+((size_t)y*w+x)*4,pixels+((size_t)py*backing.width+px)*4,4);
            }
        }
        free(pixels);return true;
    }
#endif
    return GLCommon_surfaceGetPixels(gl->surfaces, gl->surfaceWidth, gl->surfaceHeight, gl->surfaceCount, surfaceId, outRGBA);
}


// ===[ Vtable ]===

// Decode a texture handle produced by glSpriteGetTexture back into its tpag and page dimensions.
// Returns false for the 0 ("no texture") handle or an unresolvable one.
static bool glLegacyResolveTextureHandle(GLLegacyRenderer* gl, uint32_t texHandle, TexturePageItem** outTpag, int32_t* outW, int32_t* outH) {
    if (texHandle == 0) return false;
    if (texHandle & GL_SURFACE_TEXTURE_FLAG) {
        uint32_t sid = texHandle & ~GL_SURFACE_TEXTURE_FLAG;
        if (sid >= gl->surfaceCount || gl->surfaceTexture[sid] == 0) return false;
        if (outTpag) *outTpag = nullptr;
        *outW = gl->surfaceWidth[sid];
        *outH = gl->surfaceHeight[sid];
#ifdef ENABLE_GLES1
        GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,sid);
        *outW=backing.textureW;*outH=backing.textureH;
#endif
        return true;
    }
    DataWin* dw = gl->base.dataWin;
    int32_t tpagIndex = (int32_t) texHandle - 1;
    if (0 > tpagIndex || dw->tpag.count <= (uint32_t) tpagIndex) return false;
    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    int16_t pageId = tpag->texturePageId;
    if (0 > pageId || gl->textureCount <= (uint32_t) pageId) return false;
    if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pageId)) return false;
    *outTpag = tpag;
    *outW = gl->textureWidths[pageId];
    *outH = gl->textureHeights[pageId];
    return true;
}

static uint32_t glSpriteGetTexture(Renderer* renderer, int32_t tpagIndex) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    DataWin* dw = renderer->dataWin;
    if (0 > tpagIndex || dw->tpag.count <= (uint32_t) tpagIndex) return 0;
    TexturePageItem* tpag = &dw->tpag.items[tpagIndex];
    int16_t pageId = tpag->texturePageId;
    if (0 > pageId || gl->textureCount <= (uint32_t) pageId) return 0;
    if (!GLLegacyRenderer_ensureTextureLoaded(gl, (uint32_t) pageId)) return 0;
    return (uint32_t) (tpagIndex + 1);
}

static uint32_t glSurfaceGetTexture(Renderer* renderer, int32_t surfaceID) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    if (surfaceID < 0 || (uint32_t) surfaceID >= gl->surfaceCount) return 0;
    if (gl->surfaceTexture[surfaceID] == 0) return 0;
    return GL_SURFACE_TEXTURE_FLAG | (uint32_t) surfaceID;
}

static float glTextureGetTexelWidth(Renderer* renderer, uint32_t texHandle) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    TexturePageItem* tpag;
    int32_t w = 0, h = 0;
    if (!glLegacyResolveTextureHandle(gl, texHandle, &tpag, &w, &h) || 0 >= w) return 1.0f;
    return 1.0f / (float) w;
}

static float glTextureGetTexelHeight(Renderer* renderer, uint32_t texHandle) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    TexturePageItem* tpag;
    int32_t w = 0, h = 0;
    if (!glLegacyResolveTextureHandle(gl, texHandle, &tpag, &w, &h) || 0 >= h) return 1.0f;
    return 1.0f / (float) h;
}

static bool glTextureGetUVs(Renderer* renderer, uint32_t texHandle, float* outUVs) {
    GLLegacyRenderer* gl = (GLLegacyRenderer*) renderer;
    TexturePageItem* tpag;
    int32_t w = 0, h = 0;
    if (!glLegacyResolveTextureHandle(gl, texHandle, &tpag, &w, &h) || 0 >= w || 0 >= h) return false;
    // Surface handles cover the whole texture (no tpag sub-region).
    if (tpag == nullptr) {
        outUVs[0] = 0.0f; outUVs[1] = 0.0f; outUVs[2] = 1.0f; outUVs[3] = 1.0f;
#ifdef ENABLE_GLES1
        uint32_t sid=texHandle & ~GL_SURFACE_TEXTURE_FLAG;
        GLES1SurfaceGeometry backing=glLegacySurfaceBacking(gl,sid);
        outUVs[1]=(float)backing.height/backing.textureH;
        outUVs[2]=(float)backing.width/backing.textureW;outUVs[3]=0.0f;
#endif
        return true;
    }
    int16_t pageId = tpag->texturePageId;
    float divW = gl->textureUvScaleX[pageId] / (float) w;
    float divH = gl->textureUvScaleY[pageId] / (float) h;
    outUVs[0] = (float) tpag->sourceX * divW;                       // left
    outUVs[1] = (float) tpag->sourceY * divH;                       // top
    outUVs[2] = outUVs[0] + (float) tpag->sourceWidth * divW;       // right
    outUVs[3] = outUVs[1] + (float) tpag->sourceHeight * divH;      // bottom
    return true;
}

static void glTextureSetStage(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t slot, MAYBE_UNUSED uint32_t texHandle) {
}

static void glGpuSetShader(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t shaderIndex) {}
static void glGpuResetShader(MAYBE_UNUSED Renderer* renderer) {}
static int32_t glShaderGetUniform(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t shaderIndex, MAYBE_UNUSED char* uniform) { return -1; }
static int32_t glShaderGetSamplerIndex(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t shaderIndex, MAYBE_UNUSED char* uniform) { return -1; }
static void glShaderSetUniformF(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t handle, MAYBE_UNUSED int32_t count, MAYBE_UNUSED float value1, MAYBE_UNUSED float value2, MAYBE_UNUSED float value3, MAYBE_UNUSED float value4) {}
static void glShaderSetUniformFArray(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t handle, MAYBE_UNUSED float* values, MAYBE_UNUSED uint32_t count) {}
static void glShaderSetUniformI(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t handle, MAYBE_UNUSED int32_t count, MAYBE_UNUSED int32_t value1, MAYBE_UNUSED int32_t value2, MAYBE_UNUSED int32_t value3, MAYBE_UNUSED int32_t value4) {}
static bool glShaderIsCompiled(MAYBE_UNUSED Renderer* renderer, MAYBE_UNUSED int32_t shader) { return false; }
static bool glShadersSupported(void) { return false; }


#ifdef ENABLE_GLES1
static int32_t glLegacyCreateVideoSurface(Renderer* renderer,int logicalW,int logicalH,int maxW,int maxH) {
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;
    if(logicalW<=0 || logicalH<=0 || logicalW>32768 || logicalH>32768 || gl->videoSurfaceActive)return -1;
    if(maxW<=0)maxW=logicalW;if(maxH<=0)maxH=logicalH;
    double scale=fmin(1.0,fmin((double)maxW/logicalW,(double)maxH/logicalH));
    int pw=(int)fmax(1,floor(logicalW*scale+.5)),ph=(int)fmax(1,floor(logicalH*scale+.5));
    int32_t sid=glLegacyCreateSurface(renderer,pw,ph);if(sid<0)return -1;
    gl->surfaceWidth[sid]=logicalW;gl->surfaceHeight[sid]=logicalH;
    gl->videoSurfaceActive=true;gl->videoSurfaceId=sid;gl->videoSurfaceWidth=pw;gl->videoSurfaceHeight=ph;
    return sid;
}
static bool glLegacySurfaceUploadSize(Renderer* renderer,int32_t sid,int* width,int* height) {
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;
    if(sid<0 || (uint32_t)sid>=gl->surfaceCount || !gl->surfaceTexture[sid])return false;
    GLES1SurfaceGeometry s=glLegacySurfaceBacking(gl,sid);
    *width=s.width;*height=s.height;return true;
}
static bool glLegacySurfaceUploadRGBA(Renderer* renderer,int32_t sid,const uint8_t* rgba,int width,int height) {
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;int w,h;
    if(!rgba || !glLegacySurfaceUploadSize(renderer,sid,&w,&h) || w!=width || h!=height)return false;
    /* All FBOs store the logical top at high physical Y. */
    size_t bytes=(size_t)width*height*(gl->texture16bpp?2u:4u);
    if(bytes>gl->videoUploadCapacity) {
        void* p=realloc(gl->videoUploadScratch,bytes);if(!p)return false;
        gl->videoUploadScratch=p;gl->videoUploadCapacity=bytes;
    }
    gl->videoUploadOwner=sid;
    for(int y=0;y<height;++y) {
        const uint8_t* src=rgba+(size_t)(height-1-y)*width*4;
        if(gl->texture16bpp) {
            uint16_t* dst=(uint16_t*)gl->videoUploadScratch+(size_t)y*width;
            for(int x=0;x<width;++x,src+=4)dst[x]=(uint16_t)((src[0]>>4)<<12|(src[1]>>4)<<8|(src[2]>>4)<<4|(src[3]>>4));
        } else memcpy((uint8_t*)gl->videoUploadScratch+(size_t)y*width*4,src,(size_t)width*4);
    }
    /* Materialize earlier commands referencing the old frame, then replace
     * its pixels in place. No FBO, viewport, projection or SDL mode changes. */
    GLLegacyGLES1_frameResource(gl->surfaceTexture[sid],true);GLLegacyGLES1_flush();
    GLint texture,unpack;glGetIntegerv(GL_TEXTURE_BINDING_2D,&texture);glGetIntegerv(GL_UNPACK_ALIGNMENT,&unpack);
    for(unsigned i=0;i<16 && glGetError()!=GL_NO_ERROR;++i){}
    glBindTexture(GL_TEXTURE_2D,gl->surfaceTexture[sid]);glPixelStorei(GL_UNPACK_ALIGNMENT,1);
    glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width,height,GL_RGBA,
        gl->texture16bpp?GL_UNSIGNED_SHORT_4_4_4_4:GL_UNSIGNED_BYTE,gl->videoUploadScratch);
    GLenum error=glGetError();
    glPixelStorei(GL_UNPACK_ALIGNMENT,unpack);glBindTexture(GL_TEXTURE_2D,(GLuint)texture);
    return error==GL_NO_ERROR;
}
#endif

static RendererVtable glVtable;

// ===[ Public API ]===

#ifdef ENABLE_GLES1
#include "gles1_native_scene_impl.h"
#endif

Renderer* GLLegacyRenderer_create(void) {
    GLLegacyRenderer* gl = (GLLegacyRenderer *)safeCalloc(1, sizeof(GLLegacyRenderer));
    gl->base.vtable = &glVtable;
    glVtable.init = glInit;
    glVtable.destroy = glDestroy;
    glVtable.beginFrame = glBeginFrame;
    glVtable.endFrameInit = glEndFrameInit;
    glVtable.endFrameEnd = glEndFrameEnd;
    glVtable.beginView = glBeginView;
    glVtable.endView = glEndView;
    glVtable.applyProjection = glApplyProjection;
#ifdef ENABLE_GLES1
    glVtable.getNativeCullRect = glNativeCullRect;
    glVtable.getSpriteOpaqueRows = glNativeOpaqueRows;
    glVtable.drawSpriteSparsePart = glNativeSparsePart;
    glVtable.drawSpriteShadowPart = glNativeShadowPart;
#endif
    glVtable.beginGUI = glBeginGUI;
    glVtable.setGuiProjection = glSetGuiProjection;
    glVtable.endGUI = glEndGUI;
    glVtable.drawSprite = glDrawSprite;
    glVtable.drawSpritePos = glDrawSpritePos;
    glVtable.drawSpritePart = glDrawSpritePart;
    glVtable.drawRectangle = glDrawRectangle;
    glVtable.drawRectangleColor = glDrawRectangleColor;
    glVtable.drawLine = glDrawLine;
    glVtable.drawLineColor = glDrawLineColor;
    glVtable.drawTriangle = glDrawTriangle;
    glVtable.drawText = glDrawText;
    glVtable.drawTextColor = glDrawTextColor;
    glVtable.drawGlyphRun = glDrawGlyphRun;
    glVtable.drawGlyphGlowRun = glDrawGlyphGlowRun;
    glVtable.drawGlyphOutlinedRun = glDrawGlyphOutlinedRun;
    glVtable.flush = glRendererFlush;
    glVtable.clearScreen = glClearScreen;
    glVtable.createSpriteFromSurface = glCreateSpriteFromSurface;
    glVtable.deleteSprite = glDeleteSprite;
    glVtable.gpuGetBlendFactors = glGpuGetBlendFactors;
    glVtable.gpuGetBlendMode = glGpuGetBlendMode;
    glVtable.gpuSetBlendMode = glGpuSetBlendMode;
    glVtable.gpuSetBlendModeExt = glGpuSetBlendModeExt;
    glVtable.gpuSetBlendEnable = glGpuSetBlendEnable;
    glVtable.gpuSetAlphaTestEnable = glGpuSetAlphaTestEnable;
    glVtable.gpuSetAlphaTestRef = glGpuSetAlphaTestRef;
    glVtable.gpuSetColorWriteEnable = glGpuSetColorWriteEnable;
    glVtable.gpuGetColorWriteEnable = glGpuGetColorWriteEnable;
    glVtable.gpuGetBlendEnable = glGpuGetBlendEnable;
    glVtable.drawTile = nullptr;
    glVtable.drawSpriteTiled = glDrawSpriteTiled;
    glVtable.createSurface = glLegacyCreateSurface;
    glVtable.surfaceExists = glLegacySurfaceExists;
    glVtable.setRenderTarget = glLegacySetRenderTarget;
    glVtable.ensureApplicationSurface = glLegacyEnsureApplicationSurface;
    glVtable.getSurfaceWidth = glLegacyGetSurfaceWidth;
    glVtable.getSurfaceHeight = glLegacyGetSurfaceHeight;
    glVtable.drawSurface = glLegacyDrawSurface;
    glVtable.drawSurfaceColor = glLegacyDrawSurfaceColor;
    glVtable.drawSurfaceTiled = glLegacyDrawSurfaceTiled;
    glVtable.surfaceResize = glLegacySurfaceResize;
    glVtable.surfaceFree = glLegacySurfaceFree;
    glVtable.surfaceCopy = glLegacySurfaceCopy;
    glVtable.surfaceGetPixels = glLegacySurfaceGetPixels;
#ifdef ENABLE_GLES1
    glVtable.createVideoSurface = glLegacyCreateVideoSurface;
    glVtable.surfaceUploadSize = glLegacySurfaceUploadSize;
    glVtable.surfaceUploadRGBA = glLegacySurfaceUploadRGBA;
#endif
    glVtable.spriteGetTexture = glSpriteGetTexture;
    glVtable.surfaceGetTexture = glSurfaceGetTexture;
    glVtable.textureGetTexelWidth = glTextureGetTexelWidth;
    glVtable.textureGetTexelHeight = glTextureGetTexelHeight;
    glVtable.textureGetUVs = glTextureGetUVs;
    glVtable.textureSetStage = glTextureSetStage;
    glVtable.gpuSetShader = glGpuSetShader;
    glVtable.gpuResetShader = glGpuResetShader;
    glVtable.shaderGetUniform = glShaderGetUniform;
    glVtable.shaderGetSamplerIndex = glShaderGetSamplerIndex;
    glVtable.shaderSetUniformF = glShaderSetUniformF;
    glVtable.shaderSetUniformFArray = glShaderSetUniformFArray;
    glVtable.shaderSetUniformI = glShaderSetUniformI;
    glVtable.shaderIsCompiled = glShaderIsCompiled;
    glVtable.shadersSupported = glShadersSupported;
    gl->base.drawColor = 0xFFFFFF; // white (BGR)
    gl->base.drawAlpha = 1.0f;
    gl->base.drawFont = -1;
    gl->base.drawHalign = 0;
    gl->base.drawValign = 0;
    gl->base.circlePrecision = 24;
    gl->colorWriteR = true;
    gl->colorWriteG = true;
    gl->colorWriteB = true;
    gl->colorWriteA = true;

    return (Renderer*) gl;
}
