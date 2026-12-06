#include "gl_common.h"
#ifdef ENABLE_GLES1
#include "gl_legacy_gles1.h"
#endif

#include "stdio_compat.h"
#include <stdlib.h>
#include "string_compat.h"

#include "runner.h"
#include "utils.h"
#include "renderer.h" // for bm_* constants

#ifdef ENABLE_GLES1
#include "log.h"
#include "performance.h"
void GLCommon_bindFramebuffer(GLenum target, GLuint framebuffer) {
    glBindFramebuffer(target, framebuffer);
    if (target == GL_FRAMEBUFFER) {
        if (bsProfileEnabled) bsProfileTargets.currentFramebuffer=framebuffer;
    }
}
GLuint GLCommon_getFramebufferBinding(void) { return GLLegacyGLES1_framebufferBinding(); }
bool GLCommon_bindFramebufferChecked(GLenum target,GLuint framebuffer,GLenum* error) {
    GLuint previous=GLCommon_getFramebufferBinding();
    GLCommon_bindFramebuffer(target,framebuffer);
    GLenum failure=glGetError();
    if(error)*error=failure;
    if(failure==GL_NO_ERROR)return true;
    /* The LF2000 driver lazily allocates its FBO object at first bind. On
     * OOM it retains the previous binding; the adapter has already recorded
     * the requested name. Restore both before any attachment can run. */
    GLCommon_bindFramebuffer(target,previous);
    return false;
}
static void glCommonDiagnosticCheck(const char* stage) {
    if (!GLLegacyGLES1_diagnosticsEnabled()) return;
    GLenum error;
    while ((error = glGetError()) != GL_NO_ERROR)
        logWarn("GLES1: GL error 0x%04x in gl_common at %s\n", error, stage);
}
#endif

// ===[ Letterbox blit ]===

void GLCommon_computeLetterbox(int32_t gameW, int32_t gameH, int32_t windowW, int32_t windowH, int32_t* outStartX, int32_t* outStartY, int32_t* outEndX, int32_t* outEndY) {
    int32_t effW, effH;
    if ((gameW * windowH) / gameH < windowW) {
        effW = (gameW * windowH) / gameH;
        effH = windowH;
    } else {
        effW = windowW;
        effH = (gameH * windowW) / gameW;
    }
    int32_t startX = (windowW - effW) / 2;
    int32_t startY = (windowH - effH) / 2;
    *outStartX = startX;
    *outStartY = startY;
    *outEndX = startX + effW;
    *outEndY = startY + effH;
}

#ifdef ENABLE_GLES1
static GLuint gles1LetterboxSource;
static GLuint gles1LetterboxSourceTexture;
static int32_t gles1NextPowerOfTwo(int32_t v) {
    int32_t n = 1;
    while (n < v) n <<= 1;
    return n;
}
static bool gles1ApplicationPixelProbeDone;
static bool gles1PresentedPixelProbeDone;
static void gles1ProbePixels(const char* label, GLuint framebuffer, int32_t width, int32_t height) {
    if (!GLLegacyGLES1_diagnosticsEnabled() || width <= 0 || height <= 0) return;
    size_t pixelCount = (size_t)width * (size_t)height;
    if (pixelCount > SIZE_MAX / 4u) return;
    GLubyte* pixels = (GLubyte*)malloc(pixelCount * 4u);
    if (!pixels) {
        logWarn("GLES1: pixel probe %s allocation failed (%dx%d)\n", label, width, height);
        return;
    }
    GLuint previousFramebuffer = GLCommon_getFramebufferBinding();
    GLint previousViewport[4];glGetIntegerv(GL_VIEWPORT,previousViewport);
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, framebuffer);
    glReadPixels(0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
    GLenum error = glGetError();
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, previousFramebuffer);
    glViewport(previousViewport[0],previousViewport[1],previousViewport[2],previousViewport[3]);
    if (error != GL_NO_ERROR) {
        logWarn("GLES1: pixel probe %s readback failed: GL error 0x%04x (%dx%d)\n",
                label, error, width, height);
        free(pixels);
        return;
    }
    size_t coloredPixels = 0;
    for (size_t i = 0; i < pixelCount; ++i) {
        const GLubyte* p = &pixels[i * 4u];
        if (p[0] || p[1] || p[2]) coloredPixels++;
    }
    const GLubyte* center = &pixels[((size_t)(height / 2) * (size_t)width + (size_t)(width / 2)) * 4u];
    logWarn("GLES1: pixel probe %s %dx%d rgb_nonzero=%u/%u center=%u,%u,%u,%u\n",
            label, width, height, (unsigned)coloredPixels, (unsigned)pixelCount,
            center[0], center[1], center[2], center[3]);
    free(pixels);
}
void GLCommon_beginLetterboxBlit(GLuint fbo, GLuint sourceTexture, GLuint hostFbo) {
    (void)hostFbo;
    gles1LetterboxSource = fbo;
    gles1LetterboxSourceTexture = sourceTexture;
}
#else
void GLCommon_beginLetterboxBlit(GLuint fbo, GLuint sourceTexture, GLuint hostFbo) {
    (void)sourceTexture;
    GLCommon_bindFramebuffer(GL_READ_FRAMEBUFFER, fbo);
    GLCommon_bindFramebuffer(GL_DRAW_FRAMEBUFFER, hostFbo);
}
#endif

void GLCommon_endLetterboxBlit(int32_t fboWidth, int32_t fboHeight, int32_t gameW, int32_t gameH, int32_t windowW, int32_t windowH, GLuint hostFbo) {
    int32_t sx, sy, ex, ey;
#ifdef ENABLE_GLES1
    if(!gles1LetterboxSourceTexture) {
        logWarn("GLES1: application surface has no texture for letterbox draw\n");
        return;
    }
    GLfloat oldClearColor[4] = {0};
    glGetFloatv(GL_COLOR_CLEAR_VALUE, oldClearColor);
#endif
    glClearColor(0.0, 0.0, 0.0, 1.0);
    GLCommon_computeLetterbox(gameW, gameH, windowW, windowH, &sx, &sy, &ex, &ey);

#ifdef PLATFORM_PS3
    ey = windowH - ey;
    sy = windowH - sy;
#endif

#ifdef ENABLE_GLES1
    GLint oldMatrixMode = GL_MODELVIEW;
    GLint oldTextureBinding = 0;
    GLint oldViewport[4] = {0};
    GLint oldScissorBox[4] = {0};
    glGetIntegerv(GL_MATRIX_MODE, &oldMatrixMode);
    // Virtual source pages have a logical binding distinct from the driver's
    // currently selected physical slice. Preserve the adapter's binding and
    // immediate attributes, rather than converting that slice into game state.
    GLfloat oldDrawColor[4],oldUV[2];
    oldTextureBinding=(GLint)GLLegacyGLES1_immediateState(oldDrawColor,oldUV);
    const GLenum presentationCaps[]={GL_LIGHTING,GL_FOG,GL_COLOR_LOGIC_OP,GL_DITHER};
    GLboolean oldPresentationCaps[sizeof(presentationCaps)/sizeof(presentationCaps[0])];
    for(unsigned i=0;i<sizeof(presentationCaps)/sizeof(presentationCaps[0]);++i)
        oldPresentationCaps[i]=glIsEnabled(presentationCaps[i]);
    glGetIntegerv(GL_VIEWPORT, oldViewport);
    glGetIntegerv(GL_SCISSOR_BOX, oldScissorBox);
    GLboolean oldBlend = glIsEnabled(GL_BLEND);
    GLboolean oldScissor = glIsEnabled(GL_SCISSOR_TEST);
    GLboolean oldTexture2D = glIsEnabled(GL_TEXTURE_2D);
    GLboolean oldAlphaTest = glIsEnabled(GL_ALPHA_TEST);
    GLboolean oldDepthTest = glIsEnabled(GL_DEPTH_TEST);
    GLboolean oldCullFace = glIsEnabled(GL_CULL_FACE);
    GLboolean oldStencilTest = glIsEnabled(GL_STENCIL_TEST);
    GLboolean oldColorMask[4] = {GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE};
    GLint oldTextureEnvMode = GL_MODULATE;
    glGetBooleanv(GL_COLOR_WRITEMASK, oldColorMask);
    glGetTexEnviv(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, &oldTextureEnvMode);
    int32_t textureWidth = gles1NextPowerOfTwo(fboWidth);
    int32_t textureHeight = gles1NextPowerOfTwo(fboHeight);
    if (!gles1ApplicationPixelProbeDone) {
        gles1ProbePixels("application FBO", gles1LetterboxSource, fboWidth, fboHeight);
        gles1ApplicationPixelProbeDone = true;
    }

    /* The application surface texture already contains the completed scene.
       Sampling it directly avoids glCopyTexSubImage2D, which this driver's
       OES framebuffer path rejects with GL_INVALID_OPERATION. */
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, hostFbo);
    glCommonDiagnosticCheck("bind host framebuffer for letterbox draw");
    glViewport(0, 0, windowW, windowH);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_BLEND);
    glDisable(GL_ALPHA_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_STENCIL_TEST);
    for(unsigned i=0;i<sizeof(presentationCaps)/sizeof(presentationCaps[0]);++i)glDisable(presentationCaps[i]);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, GL_MODULATE);
    // Do not erase the displayed scene while the replacement frame is being
    // drawn. The quad overwrites its entire destination; only bars need clear.
    glEnable(GL_SCISSOR_TEST);
    if (sx > 0) { glScissor(0, 0, sx, windowH); glClear(GL_COLOR_BUFFER_BIT); }
    if (ex < windowW) { glScissor(ex, 0, windowW - ex, windowH); glClear(GL_COLOR_BUFFER_BIT); }
    if (sy > 0) { glScissor(sx, 0, ex - sx, sy); glClear(GL_COLOR_BUFFER_BIT); }
    if (ey < windowH) { glScissor(sx, ey, ex - sx, windowH - ey); glClear(GL_COLOR_BUFFER_BIT); }
    glDisable(GL_SCISSOR_TEST);
    glMatrixMode(GL_PROJECTION); glPushMatrix(); glLoadIdentity();
    glOrthof(0, windowW, 0, windowH, -1, 1);
    glCommonDiagnosticCheck("set letterbox orthographic projection");
    glMatrixMode(GL_MODELVIEW); glPushMatrix(); glLoadIdentity();
    glMatrixMode(GL_TEXTURE); glPushMatrix(); glLoadIdentity();
    glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D, gles1LetterboxSourceTexture);
    glCommonDiagnosticCheck("bind application surface texture");
    glColor4f(1, 1, 1, 1);
    glBegin(GL_QUADS);
        // Preserve the hardware-confirmed vertical mapping; U increases
        // from the left edge to the right edge of the presentation quad.
        glTexCoord2f(0, 0); glVertex2f((GLfloat)sx, (GLfloat)sy);
        glTexCoord2f((GLfloat)fboWidth / textureWidth, 0); glVertex2f((GLfloat)ex, (GLfloat)sy);
        glTexCoord2f((GLfloat)fboWidth / textureWidth, (GLfloat)fboHeight / textureHeight); glVertex2f((GLfloat)ex, (GLfloat)ey);
        glTexCoord2f(0, (GLfloat)fboHeight / textureHeight); glVertex2f((GLfloat)sx, (GLfloat)ey);
    glEnd();
    if (!gles1PresentedPixelProbeDone) {
        gles1ProbePixels("presented framebuffer", hostFbo, windowW, windowH);
        gles1PresentedPixelProbeDone = true;
    }
    glMatrixMode(GL_TEXTURE); glPopMatrix();
    glMatrixMode(GL_MODELVIEW); glPopMatrix();
    glMatrixMode(GL_PROJECTION); glPopMatrix();
    glBindTexture(GL_TEXTURE_2D, (GLuint)oldTextureBinding);
    glColor4f(oldDrawColor[0],oldDrawColor[1],oldDrawColor[2],oldDrawColor[3]);
    glTexCoord2f(oldUV[0],oldUV[1]);
    for(unsigned i=0;i<sizeof(presentationCaps)/sizeof(presentationCaps[0]);++i)
        if(oldPresentationCaps[i])glEnable(presentationCaps[i]);
    glTexEnvi(GL_TEXTURE_ENV, GL_TEXTURE_ENV_MODE, (GLint)oldTextureEnvMode);
    glColorMask(oldColorMask[0], oldColorMask[1], oldColorMask[2], oldColorMask[3]);
    if (oldTexture2D) glEnable(GL_TEXTURE_2D); else glDisable(GL_TEXTURE_2D);
    if (oldBlend) glEnable(GL_BLEND); else glDisable(GL_BLEND);
    if (oldAlphaTest) glEnable(GL_ALPHA_TEST); else glDisable(GL_ALPHA_TEST);
    if (oldDepthTest) glEnable(GL_DEPTH_TEST); else glDisable(GL_DEPTH_TEST);
    if (oldCullFace) glEnable(GL_CULL_FACE); else glDisable(GL_CULL_FACE);
    if (oldStencilTest) glEnable(GL_STENCIL_TEST); else glDisable(GL_STENCIL_TEST);
    glScissor(oldScissorBox[0], oldScissorBox[1], oldScissorBox[2], oldScissorBox[3]);
    if (oldScissor) glEnable(GL_SCISSOR_TEST);
    glViewport(oldViewport[0], oldViewport[1], oldViewport[2], oldViewport[3]);
    glClearColor(oldClearColor[0], oldClearColor[1], oldClearColor[2], oldClearColor[3]);
    glMatrixMode((GLenum)oldMatrixMode);
#else
    glBlitFramebuffer(0, 0, fboWidth, fboHeight, sx, ey, ex, sy, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, hostFbo);
#endif
}

#ifdef ENABLE_GLES1
#include "gles1_surface_copy_impl.h"
#endif

// ===[ Surface arrays ]===

uint32_t GLCommon_findOrAllocateSurfaceSlot(GLuint** surfaces, GLuint** surfaceTexture, int32_t** surfaceWidth, int32_t** surfaceHeight, uint32_t* count) {
    repeat(*count, i) {
        if ((*surfaces)[i] == 0)
            return i;
    }

    uint32_t newIndex = *count;
    (*count)++;
    *surfaces = (GLuint *)safeRealloc(*surfaces, *count * sizeof(GLuint));
    *surfaceTexture = (GLuint *)safeRealloc(*surfaceTexture, *count * sizeof(GLuint));
    *surfaceWidth = (int32_t *)safeRealloc(*surfaceWidth,   *count * sizeof(int32_t));
    *surfaceHeight = (int32_t *)safeRealloc(*surfaceHeight,  *count * sizeof(int32_t));
    (*surfaces)[newIndex]       = 0;
    (*surfaceTexture)[newIndex] = 0;
    (*surfaceWidth)[newIndex]   = 0;
    (*surfaceHeight)[newIndex]  = 0;
    return newIndex;
}

// Resolves a surface ID to its FBO handle and dimensions. Returns false for out-of-range or freed surfaces.
static bool resolveSurfaceFBO(GLuint* surfaces, int32_t* surfaceWidth, int32_t* surfaceHeight, uint32_t count, int32_t id, GLuint* outFbo, int32_t* outW, int32_t* outH) {
    if (0 > id || (uint32_t) id >= count) return false;
    if (surfaces[id] == 0) return false;
    *outFbo = surfaces[id];
    *outW = surfaceWidth[id];
    *outH = surfaceHeight[id];
    return true;
}

void GLCommon_surfaceBlit(GLuint* surfaces, MAYBE_UNUSED GLuint* surfaceTextures, int32_t* surfaceWidth, int32_t* surfaceHeight, uint32_t count, int32_t dstId, int32_t dstX, int32_t dstY, int32_t srcId, int32_t srcX, int32_t srcY, int32_t srcW, int32_t srcH, bool part) {
    GLuint srcFbo, dstFbo;
    int32_t srcFboW, srcFboH;
    MAYBE_UNUSED int32_t dstFboW, dstFboH;

    if (!resolveSurfaceFBO(surfaces, surfaceWidth, surfaceHeight, count, srcId, &srcFbo, &srcFboW, &srcFboH))
        return;

    if (!resolveSurfaceFBO(surfaces, surfaceWidth, surfaceHeight, count, dstId, &dstFbo, &dstFboW, &dstFboH))
        return;

    MAYBE_UNUSED int originalFramebufferBinding;
#ifdef ENABLE_GLES1
    originalFramebufferBinding = (int)GLCommon_getFramebufferBinding();
#else
    // Desktop GL has separate draw/read framebuffer bindings.
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &originalFramebufferBinding);
#endif

    GLboolean scissorWasEnabled = glIsEnabled(GL_SCISSOR_TEST);
    if (scissorWasEnabled) glDisable(GL_SCISSOR_TEST);

#ifdef ENABLE_GLES1
    int x=part?srcX:0,y=part?srcY:0,w=part?srcW:srcFboW,h=part?srcH:srcFboH;
    // Clip both sides together, preserving the copy's pixel mapping.
    if(x<0){dstX-=x;w+=x;x=0;}if(y<0){dstY-=y;h+=y;y=0;}
    if(dstX<0){x-=dstX;w+=dstX;dstX=0;}if(dstY<0){y-=dstY;h+=dstY;dstY=0;}
    if(w>srcFboW-x)w=srcFboW-x;if(h>srcFboH-y)h=srcFboH-y;
    if(w>dstFboW-dstX)w=dstFboW-dstX;if(h>dstFboH-dstY)h=dstFboH-dstY;
    if(w>0 && h>0) {
        int tw=gles1NextPowerOfTwo(srcFboW),th=gles1NextPowerOfTwo(srcFboH);
        GLuint source=surfaceTextures[srcId],snapshot=0;
        if(srcFbo==dstFbo) {
            snapshot=GLCommon_gles1Capture(source,tw,th,x,y,w,h,&tw,&th);
            source=snapshot;x=y=0;
        }
        if(source)GLCommon_gles1CopyTexture(source,tw,th,dstFbo,dstFboW,dstFboH,x,y,w,h,dstX,dstY);
        if(snapshot)glDeleteTextures(1,&snapshot);
    }
#else
    GLCommon_bindFramebuffer(GL_READ_FRAMEBUFFER, srcFbo);
    GLCommon_bindFramebuffer(GL_DRAW_FRAMEBUFFER, dstFbo);

    if (part) {
        // GL Y is bottom-up; convert GML's top-down (srcX, srcY) source rect.
        int32_t srcY0 = srcY;
        glBlitFramebuffer(srcX, srcY0, srcX + srcW, srcY0 + srcH, dstX, dstY, dstX + srcW, dstY + srcH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    } else {
        glBlitFramebuffer(0, 0, srcFboW, srcFboH, dstX, dstY, dstX + srcFboW, dstY + srcFboH, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    }

    GLCommon_bindFramebuffer(GL_DRAW_FRAMEBUFFER, originalFramebufferBinding);
#endif
    if (scissorWasEnabled) glEnable(GL_SCISSOR_TEST);
}

bool GLCommon_surfaceGetPixels(GLuint* surfaces, int32_t* surfaceWidth, int32_t* surfaceHeight, uint32_t count, int32_t surfaceId, uint8_t* outRGBA) {
    if (0 > surfaceId || (uint32_t) surfaceId >= count)
        return false;

    if (surfaces[surfaceId] == 0)
        return false;

    int32_t w = surfaceWidth[surfaceId];
    int32_t h = surfaceHeight[surfaceId];
    if (0 >= w || 0 >= h)
        return false;

#ifdef ENABLE_GLES1
    GLint prevFbo = (GLint)GLCommon_getFramebufferBinding();
    GLint prevViewport[4];glGetIntegerv(GL_VIEWPORT,prevViewport);
#else
    GLint prevFbo = 0;
    glGetIntegerv(GL_FRAMEBUFFER_BINDING, &prevFbo);
#endif
    GLint prevPackAlign = 4;
    glGetIntegerv(GL_PACK_ALIGNMENT, &prevPackAlign);

    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, surfaces[surfaceId]);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);

    uint8_t* tmp = (uint8_t *)safeMalloc((size_t) w * (size_t) h * 4);
    glReadPixels(0, 0, w, h, GL_RGBA, GL_UNSIGNED_BYTE, tmp);

    // OpenGL reads bottom-up; native expects y=0 at the top
    int32_t rowBytes = w * 4;
    for (int32_t py = 0; h > py; py++) {
        memcpy(outRGBA + (size_t) py * (size_t) rowBytes, tmp + (size_t) (h - 1 - py) * (size_t) rowBytes, (size_t) rowBytes);
    }
    free(tmp);

    glPixelStorei(GL_PACK_ALIGNMENT, prevPackAlign);
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER, (GLuint) prevFbo);
#ifdef ENABLE_GLES1
    glViewport(prevViewport[0],prevViewport[1],prevViewport[2],prevViewport[3]);
#endif
    return true;
}

#ifndef PLATFORM_PS3

// ===[ GL version queries ]===

GLVer GLCommon_getGLVersion(void) {
    GLVer v = {0, 0, false};
    const char* ver = (const char*)glGetString(GL_VERSION);
    if (!ver) return v;
    if (strstr(ver, "OpenGL ES")) v.isGLES = true;
    const char* p = ver;
    while (*p && (*p < '0' || *p > '9')) p++;
    if (*p) {
        v.major = *p - '0';
        ++p;
        if (*p == '.') ++p;
        v.minor = *p - '0';
    }
    return v;
}

#endif

// ===[ Blend mode translation ]===

GLenum GLCommon_blendFactorToGL(int factor) {
    switch (factor) {
        case bm_zero:           return GL_ZERO;
        default:
        case bm_one:            return GL_ONE;
        case bm_src_color:      return GL_SRC_COLOR;
        case bm_inv_src_color:  return GL_ONE_MINUS_SRC_COLOR;
        case bm_src_alpha:      return GL_SRC_ALPHA;
        case bm_inv_src_alpha:  return GL_ONE_MINUS_SRC_ALPHA;
        case bm_dest_alpha:     return GL_DST_ALPHA;
        case bm_inv_dest_alpha: return GL_ONE_MINUS_DST_ALPHA;
        case bm_dest_color:     return GL_DST_COLOR;
        case bm_inv_dest_color: return GL_ONE_MINUS_DST_COLOR;
        case bm_src_alpha_sat:  return GL_SRC_ALPHA_SATURATE;
    }
}

GLenum GLCommon_blendModeToEquation(int mode) {
    switch (mode) {
        default:
        case bm_normal:           return GL_FUNC_ADD;
        case bm_add:              return GL_FUNC_ADD;
        case bm_subtract:         return GL_FUNC_ADD;
        case bm_reverse_subtract: return GL_FUNC_REVERSE_SUBTRACT;
        case bm_min:              return GL_MIN;
        case bm_max:              return GL_FUNC_ADD;
    }
}

GLenum GLCommon_blendModeToSFactor(int mode) {
    switch (mode) {
        default:
        case bm_normal:           return GL_SRC_ALPHA;
        case bm_add:              return GL_SRC_ALPHA;
        case bm_subtract:         return GL_ZERO;
        case bm_reverse_subtract: return GL_SRC_ALPHA;
        case bm_min:              return GL_ONE;
        case bm_max:              return GL_SRC_ALPHA;
    }
}

GLenum GLCommon_blendModeToDFactor(int mode) {
    switch (mode) {
        default:
        case bm_normal:           return GL_ONE_MINUS_SRC_ALPHA;
        case bm_add:              return GL_ONE;
        case bm_subtract:         return GL_ONE_MINUS_SRC_COLOR;
        case bm_reverse_subtract: return GL_ONE;
        case bm_min:              return GL_ONE;
        case bm_max:              return GL_ONE_MINUS_SRC_COLOR;
    }
}
