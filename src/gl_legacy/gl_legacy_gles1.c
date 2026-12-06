#include "gl_legacy_gles1.h"
#ifdef ENABLE_GLES1
#include <stdlib.h>
#include "log.h"
#include "performance.h"

#include "gles1_tile_geometry.h"
#include "gles1_vertex_stream.h"
#include "gles1_client_stream_budget.h"
#include "gles1_indexed_quad_stream.h"

static int byteColorOption = -1;
static int tightArrayOption = -1;
static int quadFastOption = -1;
static int axisBatchOption=-1;
static bool gles1AxisBatchEnabled(void) {
    if(axisBatchOption<0) {
        const char* v=getenv("BUTTERSCOTCH_GLES_AXIS_BATCH");
        axisBatchOption=v && *v && strcmp(v,"0");
    }
    return axisBatchOption!=0;
}

static GLES1AttributeStream attributeStream;

static GLES1Vertex *vertices;
static size_t vertexCount;
static size_t vertexCapacity;
static GLenum primitive;
static GLES1Vertex current = {0, 0, 0, 0, 0, 1, 1, 1, 1};

bool GLLegacyGLES1_diagnosticsEnabled(void) {
    if (logIsQuiet()) return false;
    static int enabled = -1;
    if (enabled < 0) {
        const char* value = getenv("BUTTERSCOTCH_GL_DIAGNOSTICS");
        enabled = value != NULL && value[0] != '\0' && value[0] != '0';
    }
    return enabled != 0;
}

static void appendVertex(void) {
    if(GLLegacyGLES1_drawingSuppressed())return;
    if (vertexCount == vertexCapacity) {
        if (vertexCapacity>SIZE_MAX/2/sizeof(*vertices)) return;
        size_t capacity = vertexCapacity ? vertexCapacity * 2 : 256;
        GLES1Vertex *next = (GLES1Vertex *)realloc(vertices, capacity * sizeof(*vertices));
        if (!next) return;
        vertices = next;
        vertexCapacity = capacity;
    }
    vertices[vertexCount++] = current;
}

void GLLegacyGLES1_begin(GLenum mode) {
    primitive = mode;
    vertexCount = 0;
}

void GLLegacyGLES1_color4f(GLfloat r, GLfloat g, GLfloat b, GLfloat a) {
    current.r = r; current.g = g; current.b = b; current.a = a;
}

void GLLegacyGLES1_color4ub(GLubyte r, GLubyte g, GLubyte b, GLubyte a) {
    GLLegacyGLES1_color4f(r / 255.0f, g / 255.0f, b / 255.0f, a / 255.0f);
}

void GLLegacyGLES1_texCoord2f(GLfloat u, GLfloat v) {
    current.u = u; current.v = v;
}

void GLLegacyGLES1_vertex2f(GLfloat x, GLfloat y) {
    current.x = x; current.y = y; current.z = 0.0f;
    appendVertex();
}

static uint32_t diagnosticDrawErrors;
static bool diagnosticSuppressionLogged;
static bool clientArraysEnabled;
static struct {
    bool valid;const void *position,*colors,*uv;
    GLsizei positionStride,colorStride,uvStride;GLenum colorType;
} clientPointers;

static void diagnosticCheck(const char* stage, GLenum mode, size_t count) {
    if (!GLLegacyGLES1_diagnosticsEnabled()) return;
    GLenum error;
    while ((error = glGetError()) != GL_NO_ERROR) {
        if (diagnosticDrawErrors < 64)
            logWarn("GLES1: GL error 0x%04x at %s (mode=0x%x vertices=%u)\n",
                    error, stage, mode, (unsigned)count);
        diagnosticDrawErrors++;
    }
    if (diagnosticDrawErrors >= 64 && !diagnosticSuppressionLogged) {
        logWarn("GLES1: further GL draw errors suppressed\n");
        diagnosticSuppressionLogged = true;
    }
}

static void gles1SubmitNow(GLenum primitive, const GLES1Vertex* vertices, size_t drawCount);
static GLuint physicalTexture;
static void gles1RawBindTexture(GLenum target, GLuint texture) {
    if (target == GL_TEXTURE_2D && physicalTexture == texture) {
        if (bsProfileEnabled) ++bsProfile.bindSkips;
        return;
    }
    glad_glBindTexture(target, texture);
    if (bsProfileEnabled) ++bsProfile.bindCalls;
    if (target == GL_TEXTURE_2D) physicalTexture = texture;
}
#include "gles1_frame_skip_impl.h"
#include "gles1_draw_batch_impl.h"
#include "gles1_state_cache_impl.h"
#include "gles1_tiles_impl.h"
#include "gles1_transparency_impl.h"
#include "gles1_cover_impl.h"
#include "gles1_native_alpha_impl.h"

static bool gles1TileLayerTransformSafe(void) {
    tileRefreshDrawState();
    const float* m = tileDrawState.matrix;
    return m[3] == 0 && m[7] == 0 && m[11] == 0 && m[15] > 0;
}

static bool gles1BatchBounds(const GLES1Vertex* in,size_t count,float b[4]) {
    if(tileDrawState.dirty || tileDrawState.viewportWidth<=0 || tileDrawState.viewportHeight<=0 ||
        tileDrawState.viewportWidth>4096 || tileDrawState.viewportHeight>4096)return false;
    const float* m=tileDrawState.matrix;
    if(m[3]!=0 || m[7]!=0 || m[11]!=0 || m[15]!=1)return false;
    for(size_t i=0;i<count;++i) {
        float x=in[i].x,y=in[i].y,z=in[i].z;
        float ax=m[0]*x,bx=m[4]*y,cx=m[8]*z,ay=m[1]*x,by=m[5]*y,cy=m[9]*z;
        // Bound cancellation/rounding error as well as raster coverage. Unusual
        // transforms use the original ordering instead of an optimistic bound.
        if(fabsf(ax)+fabsf(bx)+fabsf(cx)+fabsf(m[12])>256 ||
            fabsf(ay)+fabsf(by)+fabsf(cy)+fabsf(m[13])>256)return false;
        float sx=ax+bx+cx+m[12],sy=ay+by+cy+m[13];
        if(!isfinite(sx)||!isfinite(sy)||fabsf(sx)>4 || fabsf(sy)>4)return false;
        if(!i){b[0]=b[2]=sx;b[1]=b[3]=sy;}
        else {b[0]=fminf(b[0],sx);b[2]=fmaxf(b[2],sx);b[1]=fminf(b[1],sy);b[3]=fmaxf(b[3],sy);}
    }
    if(!count)return false;
    // Two pixels of conservative padding on each box cover edge precision/AA.
    float px=4.f/tileDrawState.viewportWidth,py=4.f/tileDrawState.viewportHeight;
    b[0]-=px;b[2]+=px;b[1]-=py;b[3]+=py;return true;
}

/* For filled triangles under an axis-aligned affine XY transform, world
 * endpoints stay ordered and identical endpoints produce identical GPU edges.
 * The half-open raster ownership of a shared boundary prevents a pixel/sample
 * from being covered on both sides. Bounds are taken from actual vertices,
 * not an approximate projected box. Rotated/projective work keeps padding. */
static bool gles1PacketAxisBounds(const GLES1Vertex* v,size_t count,float b[4]) {
    if(!count || !tileDrawState.axisAlignedXY)return false;
    const float* m=tileDrawState.matrix;
    if(m[1]!=0 || m[4]!=0 || m[8]!=0 || m[9]!=0 || m[3]!=0 || m[7]!=0 ||
       m[11]!=0 || m[15]!=1 || m[0]==0 || m[5]==0)return false;
    for(unsigned i=0;i<16;++i)if(!isfinite(m[i]))return false;
    for(size_t i=0;i<count;++i) {
        if(!gles1TileFinitePositionUV(v[i]))return false;
        if(!i){b[0]=b[2]=v[i].x;b[1]=b[3]=v[i].y;}
        else {b[0]=fminf(b[0],v[i].x);b[2]=fmaxf(b[2],v[i].x);
              b[1]=fminf(b[1],v[i].y);b[3]=fmaxf(b[3],v[i].y);}
    }
    return b[0]<b[2] && b[1]<b[3];
}

void GLLegacyGLES1_prepareTextureUpdate(void) {
    /* LF2000 driver workaround: WriteBits can clone in-flight texture memory
     * without refreshing its GPU descriptor address. Retire command references
     * before a subimage write. Warm cached draws do not take this path. */
    GLLegacyGLES1_flush();
    glad_glFinish();gles1ClientStreamRetired();
    if (bsProfileEnabled) ++bsProfile.textureSyncs;
}

static void gles1EndImpl(void) {
    size_t drawCount = vertexCount;
    if(gles1VerticesInvisible(vertices,drawCount)) {
        if(bsProfileEnabled)++bsProfile.alphaZeroRequests;
        return;
    }
    if (drawCount) {
        float minX = vertices[0].x, maxX = minX, minY = vertices[0].y, maxY = minY;
        for (size_t i = 1; i < drawCount; ++i) {
            if (vertices[i].x < minX) minX = vertices[i].x;
            if (vertices[i].x > maxX) maxX = vertices[i].x;
            if (vertices[i].y < minY) minY = vertices[i].y;
            if (vertices[i].y > maxY) maxY = vertices[i].y;
        }
        if (!tileBoundsVisible(minX, minY, maxX, maxY)) {
            if(bsProfileEnabled && GLLegacyGLES1_frameDeferring())++bsProfile.deferredViewCulled;
            return;
        }
    }
    // Hidden frames use the same conservative visibility predicate as normal
    // rendering. Invisible geometry need not occupy the raw command journal.
    if(gles1JournalDraw(primitive,vertices,vertexCount,logicalTexture))return;
    if (primitive == GL_QUADS) {
        if(tilesDraw(GL_QUADS,vertices,drawCount))return;
        size_t quadCount = vertexCount / 4;
        /* A registered virtual page still needs the triangle tile mapper if
         * its quad fast path rejected this geometry or texture transform. */
        /* Legacy requests larger than 256 quads use interleaved float colors
         * after expansion. Retain that transport precision for large single
         * requests; ordinary copied quad batches can still hold 384 quads. */
        if (logicalPage<0 && gles1IndexedQuadsEnabled() && quadCount &&
            quadCount<=GLES1_STREAM_CAPACITY/6) {
            gles1Submit(GL_QUADS,vertices,quadCount*4);
            return;
        }
        if (quadCount>SIZE_MAX/6/sizeof(*vertices)) return;
        if (quadCount * 6 > vertexCapacity) {
            size_t capacity = quadCount * 6;
            GLES1Vertex *next = (GLES1Vertex *)realloc(vertices, capacity * sizeof(*vertices));
            if (!next) return;
            vertices = next;
            vertexCapacity = capacity;
        }
        for (size_t q = quadCount; q > 0; --q) {
            GLES1Vertex a = vertices[(q - 1) * 4 + 0];
            GLES1Vertex b = vertices[(q - 1) * 4 + 1];
            GLES1Vertex c = vertices[(q - 1) * 4 + 2];
            GLES1Vertex d = vertices[(q - 1) * 4 + 3];
            GLES1Vertex *out = &vertices[(q - 1) * 6];
            out[0] = a; out[1] = b; out[2] = c;
            out[3] = a; out[4] = c; out[5] = d;
        }
        drawCount = quadCount * 6;
        primitive = GL_TRIANGLES;
    }
    if (drawCount == 0 || drawCount > (size_t)0x7fffffff) return;
    if (tilesDraw(primitive, vertices, drawCount)) return;
    gles1Submit(primitive, vertices, drawCount);
}

void GLLegacyGLES1_end(void) {
    uint64_t start = BSProfile_start();
    gles1EndImpl();
    if (GLLegacyGLES1_diagnosticsEnabled()) GLLegacyGLES1_flush();
    BSProfile_end(BS_PERF_ADAPTER, start);
}

void GLLegacyGLES1_coloredQuad(float x0,float y0,float x1,float y1,
                               float r,float g,float b,float a) {
    GLES1Vertex quad[6]={
        {x0,y0,0,.5f,.5f,r,g,b,a},{x1,y0,0,.5f,.5f,r,g,b,a},
        {x1,y1,0,.5f,.5f,r,g,b,a},{x0,y1,0,.5f,.5f,r,g,b,a}};
    /* glBegin/color/texcoord/vertex leave this same observable immediate state,
     * including when drawing is suppressed or visibility rejects the quad. */
    current=quad[3];
    if(GLLegacyGLES1_drawingSuppressed())return;
    GLES1Vertex* savedVertices=vertices;
    size_t savedCount=vertexCount,savedCapacity=vertexCapacity;
    GLenum savedPrimitive=primitive;
    vertices=quad;vertexCount=4;vertexCapacity=6;primitive=GL_QUADS;
    GLLegacyGLES1_end();
    vertices=savedVertices;vertexCount=savedCount;vertexCapacity=savedCapacity;primitive=savedPrimitive;
}

static void gles1ClientAttributes(const GLES1Vertex* vertices,size_t drawCount,
                                  bool tight,bool packed,GLenum primitive) {
    if (tight) gles1PackAttributes(&attributeStream, vertices, drawCount, packed);
    GLsizei positionStride = tight ? sizeof(attributeStream.positions[0]) : sizeof(GLES1Vertex);
    GLsizei colorStride = tight ? (packed ? sizeof(attributeStream.colors.bytes[0]) : sizeof(attributeStream.colors.floats[0])) : sizeof(GLES1Vertex);
    GLsizei uvStride = tight ? sizeof(attributeStream.uv[0]) : sizeof(GLES1Vertex);
    const void* position = tight ? (const void*)attributeStream.positions : (const void*)&vertices[0].x;
    const void* colors = tight ? (packed ? (const void*)attributeStream.colors.bytes : (const void*)attributeStream.colors.floats) : (const void*)&vertices[0].r;
    const void* uv = tight ? (const void*)attributeStream.uv : (const void*)&vertices[0].u;
    GLenum colorType=packed?GL_UNSIGNED_BYTE:GL_FLOAT;
    if(!clientPointers.valid || clientPointers.position!=position || clientPointers.positionStride!=positionStride) {
        glVertexPointer(3,GL_FLOAT,positionStride,position);diagnosticCheck("glVertexPointer",primitive,drawCount);
    } else if(bsProfileEnabled)++bsProfile.pointerSkips;
    if(!clientPointers.valid || clientPointers.colors!=colors || clientPointers.colorStride!=colorStride || clientPointers.colorType!=colorType) {
        glColorPointer(4,colorType,colorStride,colors);diagnosticCheck("glColorPointer",primitive,drawCount);
    } else if(bsProfileEnabled)++bsProfile.pointerSkips;
    if(!clientPointers.valid || clientPointers.uv!=uv || clientPointers.uvStride!=uvStride) {
        glTexCoordPointer(2,GL_FLOAT,uvStride,uv);diagnosticCheck("glTexCoordPointer",primitive,drawCount);
    } else if(bsProfileEnabled)++bsProfile.pointerSkips;
    clientPointers.valid=true;clientPointers.position=position;clientPointers.colors=colors;clientPointers.uv=uv;
    clientPointers.positionStride=positionStride;clientPointers.colorStride=colorStride;clientPointers.uvStride=uvStride;clientPointers.colorType=colorType;
}

static void gles1SubmitNow(GLenum primitive, const GLES1Vertex* vertices, size_t drawCount) {
    if(GLLegacyGLES1_drawingSuppressed())return;
    if(primitive==GL_QUADS && (!drawCount || drawCount%4))return;
    uint64_t start = BSProfile_start();
    unsigned transparency=gles1TransparencyClassify(primitive,vertices,drawCount);
    if(transparency==2) {
        // Two driver state changes cost more than blending a tiny sprite.
        // Require a useful projected footprint before taking this fast path.
        float bounds[4];
        if(!gles1BatchBounds(vertices,drawCount,bounds) ||
           (bounds[2]-bounds[0])*(bounds[3]-bounds[1])*
               (.25f*tileDrawState.viewportWidth*tileDrawState.viewportHeight)<512.f)transparency=0;
    }
    if(transparency==1) {
        if(bsProfileEnabled)++bsProfile.alphaEmptyBatches;
        BSProfile_end(BS_PERF_SUBMIT,start);return;
    }
    if (byteColorOption < 0) {
        const char* value = getenv("BUTTERSCOTCH_GLES_BYTE_COLORS");
        byteColorOption = value && *value && strcmp(value, "0") != 0;
        value = getenv("BUTTERSCOTCH_GLES_TIGHT_ARRAYS");
        tightArrayOption = value && *value && strcmp(value, "0") != 0;
        if (bsProfileEnabled)
            fprintf(stderr, "PERF: GLES vertex arrays=%s byte colors=%s bytes/vertex=%u\n",
                    tightArrayOption ? "tight" : "interleaved", tightArrayOption && byteColorOption ? "on" : "off",
                    tightArrayOption && byteColorOption ? 24u : 36u);
    }
    diagnosticCheck("before client state", primitive, drawCount);
    if (!clientArraysEnabled) {
        glEnableClientState(GL_VERTEX_ARRAY);
        diagnosticCheck("enable vertex array", primitive, drawCount);
        glEnableClientState(GL_COLOR_ARRAY);
        diagnosticCheck("enable color array", primitive, drawCount);
        glEnableClientState(GL_TEXTURE_COORD_ARRAY);
        diagnosticCheck("enable texcoord array", primitive, drawCount);
        clientArraysEnabled = true;
    }
    bool indexed=primitive==GL_QUADS;
    bool tight = tightArrayOption && (indexed || drawCount <= GLES1_STREAM_CAPACITY);
    bool packed = tight && byteColorOption;
    if (!indexed) gles1ClientAttributes(vertices,drawCount,tight,packed,primitive);
    // Keep this internal override entirely inside the driver submission. The
    // game's cached/observable blend state and every queued ordering barrier
    // remain unchanged, including when the next draw uses partial alpha.
    if(transparency==2)glad_glDisable(GL_BLEND);
    bool streamBudget=gles1ClientStreamEnabled();
    if(bsProfileEnabled)bsProfile.clientStreamEnabled=streamBudget;
    // This driver copies each active attribute's full stride, including in
    // the interleaved fallback, not just the sum of its logical components.
    size_t copyStride=tight ? (packed ? 24u : 36u) : 3*sizeof(GLES1Vertex);
    bool bulkGuard=!streamBudget && gles1ClientStream.option==2 &&
        (indexed ? drawCount>(GLES1_CLIENT_STREAM_BYTES-copyStride)/(copyStride+3) :
                   drawCount>GLES1_CLIENT_STREAM_BYTES/copyStride);
    if(bulkGuard){gles1ClientStreamDrain();streamBudget=true;}
    size_t chunk=indexed ? gles1QuadStreamChunk(drawCount,copyStride,streamBudget) :
        streamBudget?gles1ClientStreamChunk(primitive,drawCount,copyStride):drawCount;
    if(indexed)gles1QuadStreamInit();
    for(size_t first=0;first<drawCount;) {
        size_t count=drawCount-first;if(count>chunk)count=chunk;
        size_t charge=indexed?gles1QuadStreamBytes(count,copyStride):count*copyStride;
        if(streamBudget)gles1ClientStreamBefore(charge);
        if(indexed)gles1ClientAttributes(vertices+first,count,tight,packed,GL_TRIANGLES);
        uint64_t drawStart=BSProfile_start();
        if(indexed)glDrawElements(GL_TRIANGLES,(GLsizei)(count/4*6),GL_UNSIGNED_SHORT,quadStreamIndices);
        else glDrawArrays(primitive,(GLint)first,(GLsizei)count);
        BSProfile_end(BS_PERF_GL_DRAW,drawStart);
        if(streamBudget)gles1ClientStreamAfter(charge);
        if(bsProfileEnabled) {
            ++bsProfile.draws;bsProfile.vertices+=indexed?count/4*6:count;BSProfile_noteDraw();
            if(first)++bsProfile.clientStreamSplits;
        }
        first+=count;
    }
    if(bulkGuard && gles1ClientStream.draws)gles1ClientStreamDrain();
    if(transparency==2) {
        glad_glEnable(GL_BLEND);
        if(bsProfileEnabled)++bsProfile.alphaOpaqueBatches;
    }
    diagnosticCheck(indexed?"glDrawElements":"glDrawArrays", primitive, drawCount);
    BSProfile_end(BS_PERF_SUBMIT, start);
}
#include "gles1_deferred_frame_impl.h"

void GLLegacyGLES1_streamScene(bool known,bool dense) {
    bool previous=gles1ClientStreamEnabled();
    /* Scene instances may disappear before an older hidden frame executes.
     * Keep its protected submission policy until the pending journal is
     * rendered or overwritten. The next frame can then return to ordinary
     * draws; explicit strict/off overrides keep their original meaning. */
    if(gles1ClientStream.option==2 && previous && framePending())dense=true;
    bool next=gles1ClientStream.option==1 || (gles1ClientStream.option==2 && (!known || dense));
    if(previous!=next) {
        /* Flush with the OLD policy, then complete even untracked ordinary
         * draws before changing modes. Never clear/replay a deferred journal,
         * evict textures, alter the framebuffer, or fence unchanged frames. */
        GLLegacyGLES1_flush();glad_glFinish();gles1ClientStreamRetired();
    }
    gles1ClientStream.sceneKnown=known;gles1ClientStream.sceneDense=dense;
    if(bsProfileEnabled)bsProfile.clientStreamEnabled=next;
}
#endif
