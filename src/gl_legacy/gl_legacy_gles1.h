#ifndef BS_GL_LEGACY_GLES1_H
#define BS_GL_LEGACY_GLES1_H

#include <glad/glad.h>
#include <stdbool.h>
#include <stdint.h>
#include "gles1_native_alpha.h"

#ifdef ENABLE_GLES1
/* GLES 1.1 has fixed-function client arrays, but no desktop immediate mode. */
/* glOrthof is core GLES1; glad's desktop GL headers don't declare it. */
void glOrthof(GLfloat left, GLfloat right, GLfloat bottom, GLfloat top, GLfloat zNear, GLfloat zFar);
void GLLegacyGLES1_begin(GLenum mode);
void GLLegacyGLES1_end(void);
void GLLegacyGLES1_coloredQuad(float x0,float y0,float x1,float y1,float r,float g,float b,float a);
void GLLegacyGLES1_flush(void);
bool GLLegacyGLES1_drawingSuppressed(void);
void GLLegacyGLES1_frameSkip(bool skip);
bool GLLegacyGLES1_frameComplete(bool requested);
bool GLLegacyGLES1_frameDeferring(void);
void GLLegacyGLES1_frameTick(int room);
void GLLegacyGLES1_streamScene(bool known,bool dense);
void GLLegacyGLES1_frameTargetInfo(GLuint texture,int appW,int appH,int hostW,int hostH);
void GLLegacyGLES1_frameResource(GLuint texture,bool all);
void GLLegacyGLES1_frameTextureWrite(void);
void GLLegacyGLES1_frameTextureUnit(GLenum unit);
void GLLegacyGLES1_frameAttachment(GLenum target,GLenum attachment,GLuint texture);
void GLLegacyGLES1_frameTargets(int room,GLuint application,GLuint host);
bool GLLegacyGLES1_frameSkipSafe(void);
void GLLegacyGLES1_frameReadback(void);
bool GLLegacyGLES1_reclaimTextureStorage(uint64_t bytes);
void GLLegacyGLES1_trackTextureStorage(GLuint texture,uint64_t bytes);
GLuint GLLegacyGLES1_immediateState(GLfloat* color,GLfloat* uv);
void GLLegacyGLES1_bindFramebuffer(GLenum target,GLuint framebuffer);
GLuint GLLegacyGLES1_framebufferBinding(void);
void GLLegacyGLES1_deleteFramebuffers(GLsizei count,const GLuint* framebuffers);
void GLLegacyGLES1_beginTileLayer(void);
void GLLegacyGLES1_tileLayerRect(float x, float y, float width, float height, float sx, float sy);
void GLLegacyGLES1_endTileLayer(void);
bool GLLegacyGLES1_staticRunsEnabled(void);
int GLLegacyGLES1_staticRunBegin(GLuint logical,const void* tag,const void* key,unsigned keyBytes,
                                float x,float y,float width,float height);
void GLLegacyGLES1_staticRunEnd(void);
void GLLegacyGLES1_clear(GLbitfield bits);
void GLLegacyGLES1_prepareTextureUpdate(void);
void GLLegacyGLES1_tileGeometryCacheBegin(void);
void GLLegacyGLES1_tileGeometryCacheEnd(void);
void GLLegacyGLES1_color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a);
void GLLegacyGLES1_color4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a);
void GLLegacyGLES1_texCoord2f(GLfloat u, GLfloat v);
void GLLegacyGLES1_vertex2f(GLfloat x, GLfloat y);
bool GLLegacyGLES1_diagnosticsEnabled(void);
void GLLegacyGLES1_invalidateDrawState(void);
void GLLegacyGLES1_enable(GLenum cap);
void GLLegacyGLES1_disable(GLenum cap);
void GLLegacyGLES1_resetStateCache(void);
void GLLegacyGLES1_setWhiteTexture(GLuint texture);
typedef struct {int32_t x,y,w,h;} GLES1FontRect;
int GLLegacyGLES1_fontGlyph(GLuint source,uintptr_t font,unsigned count,unsigned index,
                          const GLES1FontRect* request,const GLES1FontRect* rects,
                          GLuint* texture,float* u0,float* v0,float* u1,float* v1);
void GLLegacyGLES1_blendFunc(GLenum src, GLenum dst);
void GLLegacyGLES1_blendFuncSeparate(GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha);
void GLLegacyGLES1_blendEquation(GLenum mode);
void GLLegacyGLES1_alphaFunc(GLenum function, GLfloat ref);
void GLLegacyGLES1_texEnvi(GLenum target,GLenum pname,GLint value);
void GLLegacyGLES1_colorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a);
bool GLLegacyGLES1_quadVisible(const float xy[8]);
bool GLLegacyGLES1_rectVisible(float x0,float y0,float x1,float y1);
bool GLLegacyGLES1_compactSpriteRect(GLuint* logical,float* u0,float* v0,float* u1,float* v1,bool tiled);
bool GLLegacyGLES1_visibleBounds(float* left, float* top, float* right, float* bottom);
void GLLegacyGLES1_bindTexture(GLenum target, GLuint texture);
void GLLegacyGLES1_texParameteri(GLenum target, GLenum pname, GLint value);
void GLLegacyGLES1_deleteTextures(GLsizei count, const GLuint* textures);
bool GLLegacyGLES1_compressedTilesRequested(void);
bool GLLegacyGLES1_tilesInit(const char* sourcePath);
bool GLLegacyGLES1_tilesInitForGame(const char* sourcePath,const char* fileName,const char* name,const char* displayName);
bool GLLegacyGLES1_tilesRestore(GLuint logical,uint32_t sourcePage,int32_t* outWidth,int32_t* outHeight);
bool GLLegacyGLES1_tilesStore(GLuint logical,uint32_t sourcePage,int width,int height);
bool GLLegacyGLES1_tilesPageValid(GLuint logical);
void GLLegacyGLES1_applicationSurfaceReady(bool ready);
void GLLegacyGLES1_preloadFrame(int room);
void GLLegacyGLES1_preloadView(int view,const float* model,const float* projection,int x,int y,int w,int h);
bool GLLegacyGLES1_preloadDrawBegin(GLuint logical,float u0,float v0,float u1,float v1);
void GLLegacyGLES1_preloadHintRect(GLuint logical,float u0,float v0,float u1,float v1);
bool GLLegacyGLES1_preloadBegin(void);
void GLLegacyGLES1_preloadRect(GLuint logical,float u0,float v0,float u1,float v1);
void GLLegacyGLES1_preloadEnd(void);
void GLLegacyGLES1_preloadDrawRect(GLuint logical,float u0,float v0,float u1,float v1);
void GLLegacyGLES1_tilesReset(void);
bool GLLegacyGLES1_tilesRegister(GLuint logical, const uint8_t* rgba, int width, int height,
                                int32_t* outWidth, int32_t* outHeight);
#undef glBegin
#undef glEnd
#undef glColor4f
#undef glColor4ub
#undef glTexCoord2f
#undef glVertex2f
#define glBegin GLLegacyGLES1_begin
#define glEnd GLLegacyGLES1_end
#define glColor4f GLLegacyGLES1_color4f
#define glColor4ub GLLegacyGLES1_color4ub
#define glTexCoord2f GLLegacyGLES1_texCoord2f
#define glVertex2f GLLegacyGLES1_vertex2f
#undef glBindTexture
#undef glTexParameteri
#define glBindTexture GLLegacyGLES1_bindTexture
#define glTexParameteri GLLegacyGLES1_texParameteri
#undef glLoadMatrixf
#undef glLoadIdentity
#undef glPopMatrix
#undef glViewport
#undef glScissor
#undef glEnable
#undef glDisable
#define glLoadMatrixf(m) (GLLegacyGLES1_invalidateDrawState(), glad_glLoadMatrixf(m))
#define glLoadIdentity() (GLLegacyGLES1_invalidateDrawState(), glad_glLoadIdentity())
#define glPopMatrix() (GLLegacyGLES1_invalidateDrawState(), glad_glPopMatrix())
#define glViewport(x,y,w,h) (GLLegacyGLES1_invalidateDrawState(), glad_glViewport((x),(y),(w),(h)))
#define glScissor(x,y,w,h) (GLLegacyGLES1_invalidateDrawState(), glad_glScissor((x),(y),(w),(h)))
#define glEnable GLLegacyGLES1_enable
#define glDisable GLLegacyGLES1_disable
#define glOrthof(...) (GLLegacyGLES1_invalidateDrawState(), (glOrthof)(__VA_ARGS__))
/* Binding a texture alone does not end a batch: the copied vertices carry
 * its physical texture key. Draw-state changes and resource hazards do. */
#undef glBlendFunc
#undef glBlendFuncSeparate
#undef glBlendEquation
#undef glAlphaFunc
#undef glColorMask
#undef glTexEnvi
#undef glClear
#undef glBindFramebuffer
#undef glFramebufferTexture2D
#undef glDeleteFramebuffers
#undef glDeleteTextures
#undef glTexImage2D
#undef glTexSubImage2D
#undef glCompressedTexImage2D
#undef glCopyTexSubImage2D
#undef glReadPixels
#undef glFinish
#undef glFlush
#define glBlendFunc(...) GLLegacyGLES1_blendFunc(__VA_ARGS__)
#define glBlendFuncSeparate(...) GLLegacyGLES1_blendFuncSeparate(__VA_ARGS__)
#define glBlendEquation(...) GLLegacyGLES1_blendEquation(__VA_ARGS__)
#define glAlphaFunc(...) GLLegacyGLES1_alphaFunc(__VA_ARGS__)
#define glColorMask(...) GLLegacyGLES1_colorMask(__VA_ARGS__)
#define glTexEnvi(...) GLLegacyGLES1_texEnvi(__VA_ARGS__)
#define glClear(...) GLLegacyGLES1_clear(__VA_ARGS__)
#define glBindFramebuffer(...) GLLegacyGLES1_bindFramebuffer(__VA_ARGS__)
#define glFramebufferTexture2D(target,attachment,textarget,texture,level) (GLLegacyGLES1_frameAttachment((target),(attachment),(texture)), GLLegacyGLES1_flush(), glad_glFramebufferTexture2D((target),(attachment),(textarget),(texture),(level)))
#define glDeleteFramebuffers(...) GLLegacyGLES1_deleteFramebuffers(__VA_ARGS__)
#define glDeleteTextures GLLegacyGLES1_deleteTextures
#define glTexImage2D(...) (GLLegacyGLES1_frameTextureWrite(), GLLegacyGLES1_flush(), glad_glTexImage2D(__VA_ARGS__))
#define glTexSubImage2D(...) (GLLegacyGLES1_frameTextureWrite(), GLLegacyGLES1_prepareTextureUpdate(), glad_glTexSubImage2D(__VA_ARGS__))
#define glCompressedTexImage2D(...) (GLLegacyGLES1_frameTextureWrite(), GLLegacyGLES1_flush(), glad_glCompressedTexImage2D(__VA_ARGS__))
#define glCopyTexSubImage2D(...) (GLLegacyGLES1_frameTextureWrite(), GLLegacyGLES1_frameReadback(), GLLegacyGLES1_flush(), glad_glCopyTexSubImage2D(__VA_ARGS__))
#define glReadPixels(...) (GLLegacyGLES1_frameReadback(), GLLegacyGLES1_flush(), glad_glReadPixels(__VA_ARGS__))
#define glFinish() (GLLegacyGLES1_flush(), glad_glFinish())
#define glFlush() (GLLegacyGLES1_flush(), glad_glFlush())
/* Native state must be captured before a subsequent deferred packet. */
#undef glActiveTexture
#define glActiveTexture(unit) (GLLegacyGLES1_frameTextureUnit(unit), glad_glActiveTexture(unit))
#undef glLineWidth
#define glLineWidth(...) (GLLegacyGLES1_invalidateDrawState(), glad_glLineWidth(__VA_ARGS__))
#undef glPointSize
#define glPointSize(...) (GLLegacyGLES1_invalidateDrawState(), glad_glPointSize(__VA_ARGS__))
#undef glShadeModel
#define glShadeModel(...) (GLLegacyGLES1_invalidateDrawState(), glad_glShadeModel(__VA_ARGS__))
#undef glMultMatrixf
#define glMultMatrixf(...) (GLLegacyGLES1_invalidateDrawState(), glad_glMultMatrixf(__VA_ARGS__))
#undef glTranslatef
#define glTranslatef(...) (GLLegacyGLES1_invalidateDrawState(), glad_glTranslatef(__VA_ARGS__))
#undef glRotatef
#define glRotatef(...) (GLLegacyGLES1_invalidateDrawState(), glad_glRotatef(__VA_ARGS__))
#undef glScalef
#define glScalef(...) (GLLegacyGLES1_invalidateDrawState(), glad_glScalef(__VA_ARGS__))
#undef GL_READ_FRAMEBUFFER
#define GL_READ_FRAMEBUFFER GL_FRAMEBUFFER
#undef GL_DRAW_FRAMEBUFFER
#define GL_DRAW_FRAMEBUFFER GL_FRAMEBUFFER
#undef GL_DRAW_FRAMEBUFFER_BINDING
#define GL_DRAW_FRAMEBUFFER_BINDING GL_FRAMEBUFFER_BINDING
#undef GL_READ_FRAMEBUFFER_BINDING
#define GL_READ_FRAMEBUFFER_BINDING GL_FRAMEBUFFER_BINDING
#endif

#endif
