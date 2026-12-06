#ifndef _BS_GL_WRAPPERS_H_
#define _BS_GL_WRAPPERS_H_
#include <dlfcn.h>

#if !defined(__EMSCRIPTEN__) && !defined(PLATFORM_PS3) && !defined(PLATFORM_VITA) && !defined(__ANDROID__)
#ifdef ENABLE_GLES1
static inline void gles1BlendEquationFallback(GLenum mode) {
    (void)mode;
}
static inline void gles1BlendFuncSeparateFallback(GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha) {
    (void)srcAlpha;
    (void)dstAlpha;
    glBlendFunc(srcRGB, dstRGB);
}
#endif

static inline void gl_init_wrappers(void) {
    void *gles = dlopen("libGLESv1_CM.so", RTLD_LAZY | RTLD_NOLOAD);
    if (!gles) gles = dlopen("libGLESv1_CM.so", RTLD_LAZY | RTLD_GLOBAL);
#ifdef ENABLE_GLES1
    if (gles) {
        // ES 1.0 supports this entry point even when the desktop GL 1.3
        // loader block is skipped. Paletted formats use the core ES name.
        glCompressedTexImage2D = (PFNGLCOMPRESSEDTEXIMAGE2DPROC)dlsym(gles, "glCompressedTexImage2D");
        glGenFramebuffers = (PFNGLGENFRAMEBUFFERSPROC)dlsym(gles, "glGenFramebuffersOES");
        glBindFramebuffer = (PFNGLBINDFRAMEBUFFERPROC)dlsym(gles, "glBindFramebufferOES");
        glFramebufferTexture2D = (PFNGLFRAMEBUFFERTEXTURE2DPROC)dlsym(gles, "glFramebufferTexture2DOES");
        glDeleteFramebuffers = (PFNGLDELETEFRAMEBUFFERSPROC)dlsym(gles, "glDeleteFramebuffersOES");
        glCheckFramebufferStatus = (PFNGLCHECKFRAMEBUFFERSTATUSPROC)dlsym(gles, "glCheckFramebufferStatusOES");
        glBlendEquation = (PFNGLBLENDEQUATIONPROC)dlsym(gles, "glBlendEquationOES");
        glBlendFuncSeparate = (PFNGLBLENDFUNCSEPARATEPROC)dlsym(gles, "glBlendFuncSeparateOES");
        if (!glBlendEquation) glBlendEquation = gles1BlendEquationFallback;
        if (!glBlendFuncSeparate) glBlendFuncSeparate = gles1BlendFuncSeparateFallback;
    }
#else
    if (!glBindVertexArray) glBindVertexArray = glBindVertexArrayOES;
    if (!glGenVertexArrays) glGenVertexArrays = glGenVertexArraysOES;
    if (!glDeleteVertexArrays) glDeleteVertexArrays = glDeleteVertexArraysOES;
    if (!glGenFramebuffers) glGenFramebuffers = glGenFramebuffersEXT;
    if (!glBindFramebuffer) glBindFramebuffer = glBindFramebufferEXT;
    if (!glFramebufferTexture2D) glFramebufferTexture2D = glFramebufferTexture2DEXT;
    if (!glDeleteFramebuffers) glDeleteFramebuffers = glDeleteFramebuffersEXT;
    if (!glCheckFramebufferStatus) glCheckFramebufferStatus = glCheckFramebufferStatusEXT;
    if (!glBlendEquation) glBlendEquation = glBlendEquationEXT;
    if (!glBlendFuncSeparate) glBlendFuncSeparate = glBlendFuncSeparateEXT;
#endif
    /* Keep the GLES library loaded while its function pointers are in use. */
}
#endif
#endif
