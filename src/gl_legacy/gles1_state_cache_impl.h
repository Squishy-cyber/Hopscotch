/* Only known, valid states are suppressed. Unrecognized inputs always reach
 * the driver, including their normal validation/error behavior. */
static struct {
    unsigned capKnown, capEnabled;
    bool blendKnown, equationKnown, alphaKnown, maskKnown, envKnown;
    GLint envMode;
    unsigned blendKind;
    GLenum srcRGB, dstRGB, srcAlpha, dstAlpha, equation, alphaFunc;
    GLfloat alphaRef;
    GLboolean mask[4];
} gles1StateCache;

static GLuint gles1WhiteTexture;
static int gles1TransparencyOption = -1;
static bool gles1TransparencyEnabled(void) {
    if(gles1TransparencyOption<0) {
        const char* value=getenv("BUTTERSCOTCH_GLES_TRANSPARENCY");
        gles1TransparencyOption=value && *value && strcmp(value,"0");
    }
    return gles1TransparencyOption!=0;
}
static int gles1StateCacheOption = -1;
static bool gles1CacheStatesEnabled(void) {
    if (gles1StateCacheOption < 0) {
        const char* value = getenv("BUTTERSCOTCH_GLES_STATE_CACHE");
        gles1StateCacheOption = !value || strcmp(value, "0") != 0;
    }
    return gles1StateCacheOption != 0;
}
void GLLegacyGLES1_resetStateCache(void) {
    memset(&gles1StateCache, 0, sizeof(gles1StateCache));
    gles1StateCacheOption = -1;
    gles1TransparencyOption = -1;
    gles1WhiteTexture=0;
    (void)gles1CacheStatesEnabled();
}

static void gles1StateSkip(void) { if (bsProfileEnabled) ++bsProfile.stateSkips; }
static int gles1CapabilityBit(GLenum cap) {
    switch (cap) {
        case GL_TEXTURE_2D: return 0;
        case GL_BLEND: return 1;
        case GL_ALPHA_TEST: return 2;
        case GL_SCISSOR_TEST: return 3;
        case GL_DEPTH_TEST: return 4;
        case GL_CULL_FACE: return 5;
        case GL_STENCIL_TEST: return 6;
        case GL_LIGHTING: return 7;
        case GL_COLOR_LOGIC_OP: return 8;
        case GL_SAMPLE_ALPHA_TO_ONE: return 9;
        case GL_SAMPLE_COVERAGE: return 10;
        case GL_SAMPLE_ALPHA_TO_COVERAGE: return 11;
        default: return -1;
    }
}
static void gles1SetCapability(GLenum cap, bool enabled) {
    int bit = gles1CapabilityBit(cap);
    unsigned mask = bit < 0 ? 0 : 1u << bit;
    if (gles1CacheStatesEnabled() && mask && (gles1StateCache.capKnown & mask) &&
        !!(gles1StateCache.capEnabled & mask) == enabled) { gles1StateSkip(); return; }
    if (cap == GL_SCISSOR_TEST || cap == GL_TEXTURE_2D) GLLegacyGLES1_invalidateDrawState();
    else GLLegacyGLES1_flush();
    if (enabled) glad_glEnable(cap); else glad_glDisable(cap);
    if (mask) {
        gles1StateCache.capKnown |= mask;
        if (enabled) gles1StateCache.capEnabled |= mask;
        else gles1StateCache.capEnabled &= ~mask;
    }
}
void GLLegacyGLES1_enable(GLenum cap) { gles1SetCapability(cap, true); }
void GLLegacyGLES1_disable(GLenum cap) { gles1SetCapability(cap, false); }

static bool gles1CommonBlendFactor(GLenum factor) {
    return factor == GL_ZERO || factor == GL_ONE || factor == GL_SRC_ALPHA ||
           factor == GL_ONE_MINUS_SRC_ALPHA || factor == GL_DST_ALPHA || factor == GL_ONE_MINUS_DST_ALPHA;
}
void GLLegacyGLES1_blendFunc(GLenum src, GLenum dst) {
    bool valid = (gles1CommonBlendFactor(src) || src == GL_DST_COLOR ||
                  src == GL_ONE_MINUS_DST_COLOR || src == GL_SRC_ALPHA_SATURATE) &&
                 (gles1CommonBlendFactor(dst) || dst == GL_SRC_COLOR || dst == GL_ONE_MINUS_SRC_COLOR);
    if (gles1CacheStatesEnabled() && valid && gles1StateCache.blendKnown && gles1StateCache.blendKind == 1 &&
        gles1StateCache.srcRGB == src && gles1StateCache.dstRGB == dst) { gles1StateSkip(); return; }
    if(!valid)GLLegacyGLES1_frameResource(0,true);
    GLLegacyGLES1_flush();
    gles1StateCache.blendKnown = false;
    glad_glBlendFunc(src, dst);
    if (valid) {
        gles1StateCache.blendKnown = true; gles1StateCache.blendKind = 1;
        gles1StateCache.srcRGB = gles1StateCache.srcAlpha = src;
        gles1StateCache.dstRGB = gles1StateCache.dstAlpha = dst;
    }
}
void GLLegacyGLES1_blendFuncSeparate(GLenum srcRGB, GLenum dstRGB, GLenum srcAlpha, GLenum dstAlpha) {
    /* A conservative common subset avoids caching optional factor enums. */
    bool valid = gles1CommonBlendFactor(srcRGB) && gles1CommonBlendFactor(dstRGB) &&
                 gles1CommonBlendFactor(srcAlpha) && gles1CommonBlendFactor(dstAlpha);
    if (gles1CacheStatesEnabled() && valid && gles1StateCache.blendKnown && gles1StateCache.blendKind == 2 &&
        gles1StateCache.srcRGB == srcRGB && gles1StateCache.dstRGB == dstRGB &&
        gles1StateCache.srcAlpha == srcAlpha && gles1StateCache.dstAlpha == dstAlpha) { gles1StateSkip(); return; }
    if(!valid)GLLegacyGLES1_frameResource(0,true);
    GLLegacyGLES1_flush();
    gles1StateCache.blendKnown = false;
    glad_glBlendFuncSeparate(srcRGB, dstRGB, srcAlpha, dstAlpha);
    if (valid) {
        gles1StateCache.blendKnown = true; gles1StateCache.blendKind = 2;
        gles1StateCache.srcRGB = srcRGB; gles1StateCache.dstRGB = dstRGB;
        gles1StateCache.srcAlpha = srcAlpha; gles1StateCache.dstAlpha = dstAlpha;
    }
}
void GLLegacyGLES1_blendEquation(GLenum mode) {
    bool valid = mode == GL_FUNC_ADD;
    if (gles1CacheStatesEnabled() && valid && gles1StateCache.equationKnown && gles1StateCache.equation == mode) { gles1StateSkip(); return; }
    GLLegacyGLES1_flush();
    glad_glBlendEquation(mode);
    gles1StateCache.equationKnown = valid; gles1StateCache.equation = mode;
}
void GLLegacyGLES1_alphaFunc(GLenum function, GLfloat ref) {
    bool valid = (function == GL_NEVER || function == GL_LESS || function == GL_EQUAL ||
                  function == GL_LEQUAL || function == GL_GREATER || function == GL_NOTEQUAL ||
                  function == GL_GEQUAL || function == GL_ALWAYS) && ref >= 0 && ref <= 1;
    if (gles1CacheStatesEnabled() && valid && gles1StateCache.alphaKnown && gles1StateCache.alphaFunc == function &&
        gles1StateCache.alphaRef == ref) { gles1StateSkip(); return; }
    GLLegacyGLES1_flush();
    glad_glAlphaFunc(function, ref);
    gles1StateCache.alphaKnown = valid; gles1StateCache.alphaFunc = function; gles1StateCache.alphaRef = ref;
}
void GLLegacyGLES1_colorMask(GLboolean r, GLboolean g, GLboolean b, GLboolean a) {
    bool valid = r <= GL_TRUE && g <= GL_TRUE && b <= GL_TRUE && a <= GL_TRUE;
    if (gles1CacheStatesEnabled() && valid && gles1StateCache.maskKnown && gles1StateCache.mask[0] == r &&
        gles1StateCache.mask[1] == g && gles1StateCache.mask[2] == b && gles1StateCache.mask[3] == a) { gles1StateSkip(); return; }
    GLLegacyGLES1_flush();
    glad_glColorMask(r,g,b,a);
    gles1StateCache.maskKnown = valid;
    gles1StateCache.mask[0]=r; gles1StateCache.mask[1]=g; gles1StateCache.mask[2]=b; gles1StateCache.mask[3]=a;
}

void GLLegacyGLES1_texEnvi(GLenum target,GLenum pname,GLint value) {
    bool mode=target==GL_TEXTURE_ENV && pname==GL_TEXTURE_ENV_MODE;
    bool valid=mode && (value==GL_MODULATE || value==GL_REPLACE || value==GL_DECAL || value==GL_BLEND);
    if(gles1CacheStatesEnabled() && valid && gles1StateCache.envKnown && gles1StateCache.envMode==value) {
        gles1StateSkip();return;
    }
    GLLegacyGLES1_flush();
    glad_glTexEnvi(target,pname,value);
    if(mode){gles1StateCache.envKnown=valid;gles1StateCache.envMode=value;}
}

static bool gles1CapabilityKnown(GLenum cap,bool enabled) {
    int bit=gles1CapabilityBit(cap);
    unsigned mask=bit<0?0:1u<<bit;
    return mask && (gles1StateCache.capKnown&mask) && !!(gles1StateCache.capEnabled&mask)==enabled;
}
static bool gles1TransparencyBlend(void) {
    // Separate blending may be emulated with basic blending on ES1.0. Never
    // infer the driver's alpha factors from that optional entry point.
    return gles1TransparencyEnabled() && gles1StateCache.blendKnown && gles1StateCache.blendKind==1 &&
        gles1StateCache.equationKnown && gles1StateCache.equation==GL_FUNC_ADD &&
        gles1CapabilityKnown(GL_BLEND,true) && gles1CapabilityKnown(GL_LIGHTING,false) &&
        gles1CapabilityKnown(GL_COLOR_LOGIC_OP,false);
}
static bool gles1TransparencyDiscard(void) {
    return gles1TransparencyBlend() && gles1StateCache.srcRGB==GL_SRC_ALPHA &&
        (gles1StateCache.dstRGB==GL_ONE_MINUS_SRC_ALPHA || gles1StateCache.dstRGB==GL_ONE) &&
        gles1CapabilityKnown(GL_DEPTH_TEST,false) && gles1CapabilityKnown(GL_STENCIL_TEST,false) &&
        gles1CapabilityKnown(GL_SAMPLE_ALPHA_TO_ONE,false);
}
static bool gles1TransparencyReplace(void) {
    return gles1TransparencyBlend() &&
        (gles1StateCache.srcRGB==GL_SRC_ALPHA || gles1StateCache.srcRGB==GL_ONE) &&
        (gles1StateCache.dstRGB==GL_ONE_MINUS_SRC_ALPHA || gles1StateCache.dstRGB==GL_ZERO);
}
static bool gles1TransparencyModulate(void) {
    return gles1CapabilityKnown(GL_TEXTURE_2D,false) ||
        (gles1CapabilityKnown(GL_TEXTURE_2D,true) && gles1StateCache.envKnown && gles1StateCache.envMode==GL_MODULATE);
}
static bool gles1VerticesInvisible(const GLES1Vertex* in,size_t count) {
    if(!count || !gles1TransparencyDiscard() || !gles1TransparencyModulate())return false;
    for(size_t i=0;i<count;++i)if(!isfinite(in[i].a) || in[i].a>0)return false;
    return true;
}

// This private 1x1 texture belongs to the renderer; game surfaces and TXTR
// objects never acquire its constant-opacity guarantee.
void GLLegacyGLES1_setWhiteTexture(GLuint texture) {
    GLLegacyGLES1_flush();gles1WhiteTexture=texture;
}
