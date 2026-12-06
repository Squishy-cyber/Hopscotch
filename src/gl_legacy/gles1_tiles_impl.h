/* Included by gl_legacy_gles1.c: all GL changes here use raw glad calls so
 * the renderer continues to see the logical TXTR page binding. */
#include <stdio.h>
#include <unistd.h>
#include <limits.h>
#include "gles1_tile_geometry.h"
#include "gles1_texture_pak.h"
#include "gles1_cpu_texture_cache.h"
#include "gles1_compressed_upload.h"
#include "gles1_game_texture_policy.h"

#define TILE_CACHE_SLOTS 192
#define TILE_CACHE_MAX_SLOTS 256
#define TILE_BATCH_VERTICES 1536

typedef struct {
    GLuint logical;
    int width, height, columns, rows;
    long offset;
    GLint minFilter, magFilter, wrapS, wrapT;
    int16_t* slots; // Direct tile/wrap key -> GPU slot, zero means absent.
    FILE* pak;
    TilePakEntry* pakEntries;
    uint32_t pakPageId;
    bool pakFailed,ownedLogical;
    uint32_t roomSourcePage;
    bool roomSourceValid;
    uint64_t revision;
    int sharedRecent,sharedPairRecent;
} GLES1TilePage;
typedef struct {
    GLuint texture;
    int page, x, y, clampS, clampT;
    uint64_t used;
    GLint minFilter, magFilter;
} GLES1TileSlot;

static FILE* tileFile;
static bool tileAtlasEnabled;
static GLES1TilePage* tilePages;
static size_t tilePageCount;
static GLES1TileSlot tileSlots[TILE_CACHE_MAX_SLOTS];
#include "gles1_shared_tiles_decl.h"
static uint64_t tileClock,tileEvictionSerial,tileIndividualMissSerial;
static uint16_t tilePixels[GLES1_TILE_SIZE * GLES1_TILE_SIZE];
static GLuint logicalTexture;
static int logicalPage = -1;
static uint64_t tilePageGeneration=1,logicalLookupGeneration,tileContentSerial;
static void tileAssetReset(void);
static void tileStaticReset(void);
static void tileStaticCaptureFail(void);
static void tileStaticRecord(GLenum mode,const GLES1Vertex* vertices,size_t count);
static void fontBanksReset(void);
static void tileAssetFrame(void);
static void tileAdmissionReset(void);
static void tileAdmissionRoom(int room);
static void tileRoomPackReset(void);
static unsigned tileErrors;
static bool tileCacheNoGrow;
static uint64_t tileRecoveryAfterFrame;
static unsigned tilePriorErrorReports,tileUploadErrorReports;
/* Allocation diagnostics read real resource state even without a profiler.
 * These scans run on errors only, never on the warm drawing path. */
static unsigned tileAtlasImageCount(void);
static unsigned tileResidentCount(GLuint failedObject) {
    unsigned count=0;
    for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i)count+=tileSlots[i].texture!=0 && tileSlots[i].texture!=failedObject;
    return count;
}


/* A queued draw/FBO error belongs to that operation, not to the next upload.
 * Inspect only on cold paths after flushing; keep diagnostics visible in quiet
 * mode, but bounded so a broken driver cannot flood the SD card. */
static void tileClearPriorErrors(void) {
    for(unsigned i=0;i<16;++i) {
        GLenum error=glGetError();if(error==GL_NO_ERROR)break;
        if(bsProfileEnabled)++bsProfile.texturePriorErrors;
        if(tilePriorErrorReports++<4)
            fprintf(stderr,"GLES1: preceding GL error 0x%04x before texture allocation (not an upload failure)\n",error);
    }
}
#include "gles1_memory_policy.h"
static void tileReportUploadErrorPolicy(const char* path,GLenum error,int width,int height,GLuint object,bool constrainCache) {
    if(error==GL_OUT_OF_MEMORY) {
        if(constrainCache)tileMemoryOOM(width>=512,object);
        else ++tileMemory.gpuOomTotal;
    }
    if(bsProfileEnabled) {
        ++bsProfile.uploadErrors;bsProfile.textureLastError=error;
        if(error==GL_OUT_OF_MEMORY)++bsProfile.textureOOM;
        else if(error==GL_INVALID_OPERATION || error==GL_INVALID_VALUE || error==GL_INVALID_ENUM)++bsProfile.textureInvalid;
        else ++bsProfile.textureOtherErrors;
    }
    if(tileUploadErrorReports++<8)
        fprintf(stderr,"GLES1: %s upload failed error=0x%04x size=%dx%d object=%u resident=%u atlases=%u\n",
                path,error,width,height,object,tileResidentCount(object),tileAtlasImageCount());
}
static void tileReportUploadError(const char* path,GLenum error,int width,int height,GLuint object) {
    tileReportUploadErrorPolicy(path,error,width,height,object,true);
}
static int tilePrimitiveFastOption = -1;
static int tileRunQueueOption = -1;
static int tileGroupOption = -1;
static int tileQuadGroupOption=-1;
static void tileWavePlanReset(void);
static bool tileRunQueueEnabled(void) {
    if(tileRunQueueOption<0) {
        const char* value=getenv("BUTTERSCOTCH_GLES_RUN_QUEUE");
        tileRunQueueOption=value && *value && strcmp(value,"0");
    }
    return tileRunQueueOption!=0;
}
static GLES1Vertex tileBatch[TILE_BATCH_VERTICES];
static size_t tileBatchCount;
static GLenum tileBatchMode;
static GLuint tileBatchTexture;
static int batchPage, batchX, batchY, batchClampS, batchClampT;
static void tileAtlasReset(void);
static void tileAtlasLockIndividual(void);
static void tileAtlasInvalidateStage(void);
static void tileForgetSlot(int slot);

static struct {
    bool dirty, empty, textured, identityTexture, axisAlignedXY;
    float texture[16], matrix[16], frustum[6][6];
    float left, right, bottom, top;
    int viewportWidth,viewportHeight;
} tileDrawState = {.dirty = true};
static uint64_t tileDrawStateVersion;
static struct {uint64_t version;bool initialized,valid;float bounds[4];} tileVisibleBoundsCache;
static struct {uint64_t generation;GLuint logical;int page;} tilePageLookups[64];
#include "gles1_tile_geometry_cache.h"
#include "gles1_quad_split_cache.h"

void GLLegacyGLES1_invalidateDrawState(void) {
    tileStaticCaptureFail();
    GLLegacyGLES1_flush();
    tileDrawState.dirty = true;
}

static void tileRefreshDrawState(void) {
    if (!tileDrawState.dirty) return;
    uint64_t profileStateStart = BSProfile_start();
    if (bsProfileEnabled) ++bsProfile.stateRefreshes;
    tileDrawState.dirty = false;
    ++tileDrawStateVersion;
    float model[16], projection[16];
    glGetFloatv(GL_TEXTURE_MATRIX, tileDrawState.texture);
    glGetFloatv(GL_MODELVIEW_MATRIX, model); glGetFloatv(GL_PROJECTION_MATRIX, projection);
    // Do not infer separable GPU transforms from cancellation in the combined
    // matrix: check model and projection independently while already reading them.
    tileDrawState.axisAlignedXY=true;
    for(unsigned which=0;which<2;++which) {
        const float* a=which?projection:model;
        if(a[1]!=0 || a[4]!=0 || a[8]!=0 || a[9]!=0 || a[3]!=0 || a[7]!=0 ||
           a[11]!=0 || a[15]!=1 || a[0]==0 || a[5]==0)tileDrawState.axisAlignedXY=false;
        for(unsigned i=0;i<16;++i)if(!isfinite(a[i]))tileDrawState.axisAlignedXY=false;
    }
    tileDrawState.identityTexture = true;
    for (int i = 0; i < 16; ++i)
        if (tileDrawState.texture[i] != (i%5 == 0 ? 1.0f : 0.0f)) tileDrawState.identityTexture = false;
    for (int col = 0; col < 4; ++col) for (int row = 0; row < 4; ++row) {
        float value = 0;
        for (int k = 0; k < 4; ++k) value += projection[k*4+row]*model[col*4+k];
        tileDrawState.matrix[col*4+row] = value;
    }
    GLint view[4], scissor[4];
    glGetIntegerv(GL_VIEWPORT, view);
    tileDrawState.viewportWidth=view[2];tileDrawState.viewportHeight=view[3];
    if (bsProfileEnabled) {bsProfileTargets.viewportW=view[2];bsProfileTargets.viewportH=view[3];}
    tileDrawState.left = tileDrawState.bottom = -1;
    tileDrawState.right = tileDrawState.top = 1;
    tileDrawState.empty = view[2] <= 0 || view[3] <= 0;
    if (!tileDrawState.empty && glIsEnabled(GL_SCISSOR_TEST)) {
        glGetIntegerv(GL_SCISSOR_BOX, scissor);
        tileDrawState.left = fmaxf(-1, 2.0f*(scissor[0] - view[0])/view[2] - 1);
        tileDrawState.right = fminf(1, 2.0f*((float)scissor[0] + scissor[2] - view[0])/view[2] - 1);
        tileDrawState.bottom = fmaxf(-1, 2.0f*(scissor[1] - view[1])/view[3] - 1);
        tileDrawState.top = fminf(1, 2.0f*((float)scissor[1] + scissor[3] - view[1])/view[3] - 1);
        tileDrawState.empty = tileDrawState.left >= tileDrawState.right || tileDrawState.bottom >= tileDrawState.top;
    }
    float limits[6] = {tileDrawState.left, tileDrawState.right, tileDrawState.bottom, tileDrawState.top, -1, 1};
    for (int axis = 0; axis < 3; ++axis) for (int side = 0; side < 2; ++side) {
        int plane = axis*2+side;
        float sign = side ? -1 : 1;
        memset(tileDrawState.frustum[plane], 0, sizeof(tileDrawState.frustum[plane]));
        for (int c = 0; c < 4; ++c) {
            float value = sign*(tileDrawState.matrix[c*4+axis] - limits[plane]*tileDrawState.matrix[c*4+3]);
            tileDrawState.frustum[plane][c == 3 ? 5 : c] = value;
        }
    }
    tileDrawState.textured = glIsEnabled(GL_TEXTURE_2D);
    BSProfile_end(BS_PERF_STATE, profileStateStart);
}

static bool tileBoundsVisible(float minX, float minY, float maxX, float maxY) {
    if(GLLegacyGLES1_drawingSuppressed())return false;
    tileRefreshDrawState();
    if (tileDrawState.empty) return false;
    for (int plane = 0; plane < 6; ++plane) {
        const float* p = tileDrawState.frustum[plane];
        float maxDistance = p[0]*(p[0] >= 0 ? maxX : minX) + p[1]*(p[1] >= 0 ? maxY : minY) + p[5];
        if (maxDistance < 0) return false;
    }
    return true;
}

bool GLLegacyGLES1_quadVisible(const float xy[8]) {
    if(bsProfileEnabled)++bsProfile.quadCullQueries;
    float minX = xy[0], maxX = xy[0], minY = xy[1], maxY = xy[1];
    for (int i = 2; i < 8; i += 2) {
        if (xy[i] < minX) minX = xy[i];
        if (xy[i] > maxX) maxX = xy[i];
        if (xy[i+1] < minY) minY = xy[i+1];
        if (xy[i+1] > maxY) maxY = xy[i+1];
    }
    bool visible=tileBoundsVisible(minX,minY,maxX,maxY);
    if(bsProfileEnabled && !visible)++bsProfile.quadCullRejected;
    return visible;
}

bool GLLegacyGLES1_rectVisible(float x0,float y0,float x1,float y1) {
    if(!isfinite(x0)||!isfinite(y0)||!isfinite(x1)||!isfinite(y1)) {
        const float xy[8]={x0,y0,x1,y0,x1,y1,x0,y1};return GLLegacyGLES1_quadVisible(xy);
    }
    if(bsProfileEnabled)++bsProfile.quadCullQueries;
    bool visible=tileBoundsVisible(x1<x0?x1:x0,y1<y0?y1:y0,x1>x0?x1:x0,y1>y0?y1:y0);
    if(bsProfileEnabled && !visible)++bsProfile.quadCullRejected;
    return visible;
}

bool GLLegacyGLES1_visibleBounds(float* left, float* top, float* right, float* bottom) {
    tileRefreshDrawState();
    if(tileVisibleBoundsCache.initialized && tileVisibleBoundsCache.version==tileDrawStateVersion) {
        if(bsProfileEnabled)++bsProfile.viewBoundsHits;
        if(tileVisibleBoundsCache.valid) {
            *left=tileVisibleBoundsCache.bounds[0];*top=tileVisibleBoundsCache.bounds[1];
            *right=tileVisibleBoundsCache.bounds[2];*bottom=tileVisibleBoundsCache.bounds[3];
        }
        return tileVisibleBoundsCache.valid;
    }
    tileVisibleBoundsCache.initialized=true;tileVisibleBoundsCache.version=tileDrawStateVersion;
    tileVisibleBoundsCache.valid=false;
    const float* m = tileDrawState.matrix;
    float determinant = m[0]*m[5] - m[4]*m[1];
    if (tileDrawState.empty || m[3] != 0 || m[7] != 0 || m[15] <= 0 || fabsf(determinant) < 1e-12f) return false;
    *left = *top = FLT_MAX; *right = *bottom = -FLT_MAX;
    for (int y = 0; y < 2; ++y) for (int x = 0; x < 2; ++x) {
        float sx = (x ? tileDrawState.right : tileDrawState.left)*m[15] - m[12];
        float sy = (y ? tileDrawState.top : tileDrawState.bottom)*m[15] - m[13];
        float px = (sx*m[5] - sy*m[4])/determinant;
        float py = (sy*m[0] - sx*m[1])/determinant;
        *left = fminf(*left, px); *right = fmaxf(*right, px);
        *top = fminf(*top, py); *bottom = fmaxf(*bottom, py);
    }
    tileVisibleBoundsCache.valid=true;
    tileVisibleBoundsCache.bounds[0]=*left;tileVisibleBoundsCache.bounds[1]=*top;
    tileVisibleBoundsCache.bounds[2]=*right;tileVisibleBoundsCache.bounds[3]=*bottom;
    return true;
}

static int tileFindPage(GLuint logical) {
    unsigned index=(logical*2654435761u)>>26;
    if(tilePageLookups[index].generation==tilePageGeneration && tilePageLookups[index].logical==logical) {
        if(bsProfileEnabled)++bsProfile.pageLookupHits;
        return tilePageLookups[index].page;
    }
    if(bsProfileEnabled)++bsProfile.pageLookupMisses;
    int page=-1;
    for(size_t i=0;i<tilePageCount;++i)
        if(tilePages[i].logical==logical){page=(int)i;break;}
    tilePageLookups[index].generation=tilePageGeneration;
    tilePageLookups[index].logical=logical;tilePageLookups[index].page=page;
    return page;
}

GLuint GLLegacyGLES1_immediateState(GLfloat* color,GLfloat* uv) {
    if(color){color[0]=current.r;color[1]=current.g;color[2]=current.b;color[3]=current.a;}
    if(uv){uv[0]=current.u;uv[1]=current.v;}return logicalTexture;
}
void GLLegacyGLES1_bindTexture(GLenum target, GLuint texture) {
    if(target==GL_TEXTURE_2D && logicalLookupGeneration==tilePageGeneration && logicalTexture==texture && physicalTexture==texture) {
        if(bsProfileEnabled)++bsProfile.bindSkips;
        return;
    }
    uint64_t profileBindStart = BSProfile_start();
    if (target == GL_TEXTURE_2D) {
        if(logicalTexture!=texture || logicalLookupGeneration!=tilePageGeneration)logicalPage = tileFindPage(texture);
        logicalTexture = texture;
        logicalLookupGeneration=tilePageGeneration;
    }
    gles1RawBindTexture(target, texture);
    BSProfile_end(BS_PERF_BIND, profileBindStart);
}

void GLLegacyGLES1_texParameteri(GLenum target, GLenum pname, GLint value) {
    /* Source sampler mutations must not retroactively change queued draws. */
    bool changed=true;
    if(target==GL_TEXTURE_2D && logicalPage>=0){
        GLES1TilePage* p=&tilePages[logicalPage];
        if(pname==GL_TEXTURE_MIN_FILTER)changed=p->minFilter!=value;
        else if(pname==GL_TEXTURE_MAG_FILTER)changed=p->magFilter!=value;
        else if(pname==GL_TEXTURE_WRAP_S)changed=p->wrapS!=value;
        else if(pname==GL_TEXTURE_WRAP_T)changed=p->wrapT!=value;
    }
    if(changed)GLLegacyGLES1_frameResource(logicalTexture,false);
    GLLegacyGLES1_flush();
    if (target == GL_TEXTURE_2D && logicalPage >= 0) {
        GLES1TilePage* p = &tilePages[logicalPage];
        if (pname == GL_TEXTURE_MIN_FILTER) p->minFilter = value;
        if (pname == GL_TEXTURE_MAG_FILTER) p->magFilter = value;
        if (pname == GL_TEXTURE_WRAP_S) p->wrapS = value;
        if (pname == GL_TEXTURE_WRAP_T) p->wrapT = value;
    }
    gles1RawTexParameteri(target, pname, value);
}

void GLLegacyGLES1_deleteTextures(GLsizei count, const GLuint* textures) {
    GLLegacyGLES1_flush();
    for (GLsizei i = 0; i < count; ++i) {
        GLLegacyGLES1_frameResource(textures[i],false);
        if (physicalTexture == textures[i]) physicalTexture = 0;
        if (gles1WhiteTexture == textures[i]) gles1WhiteTexture=0;
        if (logicalTexture == textures[i]) { logicalTexture = 0; logicalPage = -1;logicalLookupGeneration=0; }
    }
    glad_glDeleteTextures(count, textures);
    for(GLsizei i=0;i<count;++i)tileMemoryStorageDeleted(textures[i]);
}

void GLLegacyGLES1_tilesReset(void) {
    tilePrimitiveFastOption = -1;tileQuadGroupOption=-1;gles1ResetFrameSkip();
    tileRunQueueOption = -1;
    tileGroupOption = -1;
    tileVisibleBoundsCache.initialized=false;
    memset(tilePageLookups,0,sizeof(tilePageLookups));
    GLLegacyGLES1_flush();
    gles1ResetTileLayer();
    gles1ResetPacketBatch();
    GLLegacyGLES1_resetStateCache();
    tileGeometryReset();tileQuadSplitReset();tileWavePlanReset();
    drawBatchOption = -1;
    disjointOption = -1;
    gles1CoverReset();
    quadFastOption = indexedQuadOption = -1;
    GLLegacyGLES1_nativeAlphaReset();
    clientArraysEnabled=false;clientPointers.valid=false;
    tileMemoryReset();
    tileStaticReset();tileAdmissionReset();tileRoomPackReset();
    tileSharedReset();
    tileAtlasReset();
    tileAssetReset();fontBanksReset();
    memset(tileSlots, 0, sizeof(tileSlots));
    if (tileFile) fclose(tileFile);
    for (size_t i = 0; i < tilePageCount; ++i) {
        if(tilePages[i].ownedLogical)GLLegacyGLES1_deleteTextures(1,&tilePages[i].logical);
        free(tilePages[i].slots);free(tilePages[i].pakEntries);
        if(tilePages[i].pak)fclose(tilePages[i].pak);
    }
    tilePakReset();tileCpuReset();
    free(compressedUploadBuffer);
    compressedUploadBuffer = NULL;
    compressedUploadCapacity = 0;
    free(compressedFormatBuffer);compressedFormatBuffer=NULL;compressedFormatCapacity=0;
    if (bsProfileEnabled) {
        bsProfile.textureTileSide = GLES1_TILE_SIZE;
        bsProfile.textureTileCompressed = false;
    }
    compressedTileUploads = false;
    compressedHalfResolution = false;
    compressedResolutionLocked = false;
    compressedFullResolutionLocked = false;
    tileIndividualMissSerial = 0;
    tileFile = NULL;
    free(tilePages); tilePages = NULL; tilePageCount = 0;
    ++tilePageGeneration;logicalLookupGeneration=0;
    tileClock = tileContentSerial = tileEvictionSerial = 0; tileErrors = 0; tileBatchCount = 0;
    tileCacheNoGrow = false;tileRecoveryAfterFrame=0;
    tilePriorErrorReports=tileUploadErrorReports=0;
    if(bsProfileEnabled)bsProfile.textureLastError=0;
    if (bsProfileEnabled) bsProfile.residentTiles = 0;
    tileDrawState.dirty = true;
    GLLegacyGLES1_bindTexture(GL_TEXTURE_2D, 0);gles1ClientStreamReset();axisBatchOption=-1;
}

bool GLLegacyGLES1_tilesInitForGame(const char* sourcePath,const char* fileName,const char* name,const char* displayName) {
    GLLegacyGLES1_tilesReset();
    if (!sourcePath || !*sourcePath) return false;
    const char* directory = getenv("BUTTERSCOTCH_TEXTURE_CACHE_DIR");
    size_t len = strlen(directory && *directory ? directory : sourcePath) + 40;
    char* path = (char*)malloc(len);
    if (!path) return false;
    if (directory && *directory) snprintf(path, len, "%s/butterscotch-tiles-XXXXXX", directory);
    else snprintf(path, len, "%s.lf2000-tiles-XXXXXX", sourcePath);
    int fd = mkstemp(path);
    if (fd < 0) {
        logWarn("GLES1: cannot create tile backing file at %s; set BUTTERSCOTCH_TEXTURE_CACHE_DIR to a writable storage directory\n", path);
        free(path); return false;
    }
    tileFile = fdopen(fd, "w+b");
    if (!tileFile) { close(fd); unlink(path); free(path); return false; }
    // No stale files after a crash or repeated launch. The open descriptor
    // retains the backing storage until renderer teardown.
    unlink(path);
    free(path);
    setvbuf(tileFile, NULL, _IONBF, 0);
    tilePakInit(sourcePath);
    tileCpuConfigure(tileMemory.enabled,fileName,name,displayName);
    if(bsProfileEnabled)tileMemoryDiagnostic("cache-start",0);
    compressedTileUploads = GLLegacyGLES1_compressedTilesRequested();
    int tileSize=gles1GameTextureSide(getenv("BUTTERSCOTCH_GLES_COMPRESSED_TILE_SIZE"),fileName,name,displayName);
    compressedResolutionLocked = compressedTileUploads && tileSize==64;
    compressedFullResolutionLocked = compressedTileUploads && tileSize==GLES1_TILE_SIZE;
    if(compressedResolutionLocked || compressedFullResolutionLocked)tileAtlasLockIndividual();
    if(compressedFullResolutionLocked && bsProfileEnabled)
        fprintf(stderr,"GLES1: compressed texture uploads locked to full resolution (128x128); downscaling disabled\n");
    if (compressedResolutionLocked) {
        /* Reuse the tested 128-logical/64-physical mapper from the first
         * upload. Never allocate a 512px atlas or probe 128px textures. */
        compressedHalfResolution = true;

        if (bsProfileEnabled) {
            bsProfile.textureTileSide = GLES1_TILE_SIZE / 2;
            bsProfile.textureCacheAtlas = false;
            fprintf(stderr, "GLES1: compressed texture uploads locked to 64x64; full-resolution probes disabled\n");
        }
    }
    tileSharedConfigure();
    if (bsProfileEnabled) bsProfile.textureTileCompressed = compressedTileUploads;
    if (compressedTileUploads)
        fprintf(stderr, "GLES1: compressed game textures enabled (PALETTE8_RGBA4_OES)\n");
    logInfo("GLES1: full-resolution tile cache enabled: 128x128 RGBA4444 tiles, 126x126 interiors, %u KiB GPU budget (%u slots)\n",
            (unsigned)(tileCacheSlotLimit * sizeof(tilePixels) / 1024u), tileCacheSlotLimit);
    return true;
}

/* Direct/cache tests can still request explicit 64/128 or legacy adaptive
 * behavior. The renderer always supplies the parsed game identity. */
bool GLLegacyGLES1_tilesInit(const char* sourcePath) {
    return GLLegacyGLES1_tilesInitForGame(sourcePath,NULL,NULL,NULL);
}

static void tilePakTrimHandles(int keepPage) {
    unsigned count=0;for(size_t i=0;i<tilePageCount;++i)if(tilePages[i].pak)++count;
    for(size_t i=0;i<tilePageCount && count>16;++i)if((int)i!=keepPage && tilePages[i].pak) {
        fclose(tilePages[i].pak);tilePages[i].pak=NULL;--count;
    }
}

bool GLLegacyGLES1_tilesPageValid(GLuint logical) {
    int page=tileFindPage(logical);return page<0 || !tilePages[page].pakFailed;
}

bool GLLegacyGLES1_tilesRestore(GLuint logical,uint32_t sourcePage,int32_t* outWidth,int32_t* outHeight) {
    if(!tileFile || tileFindPage(logical)>=0)return false;
    TilePakHeader h;TilePakEntry* entries=NULL;FILE* pak=tilePakOpen(sourcePage,&h,&entries);
    if(!pak){if(bsProfileEnabled && tilePakDirectory)++bsProfile.pakMisses;return false;}
    int16_t* slots=calloc((size_t)h.count*4,sizeof(*slots));
    GLES1TilePage* next=realloc(tilePages,(tilePageCount+1)*sizeof(*next));
    if(next)tilePages=next;
    if(!slots || !next){free(slots);free(entries);fclose(pak);return false;}
    tilePages[tilePageCount++]=(GLES1TilePage){.logical=logical,.revision=++tileContentSerial,.width=(int)h.tw,.height=(int)h.th,
        .columns=(int)h.columns,.rows=(int)h.rows,.minFilter=GL_NEAREST,.magFilter=GL_NEAREST,
        .wrapS=GL_REPEAT,.wrapT=GL_REPEAT,.slots=slots,.pak=pak,.pakEntries=entries,.pakPageId=sourcePage,
        .roomSourcePage=sourcePage,.roomSourceValid=true};
    tilePakTrimHandles((int)tilePageCount-1);
    *outWidth=(int32_t)h.tw;*outHeight=(int32_t)h.th;
    ++tilePageGeneration;
    if(bsProfileEnabled)++bsProfile.pakHits;
    return true;
}

bool GLLegacyGLES1_tilesStore(GLuint logical,uint32_t sourcePage,int width,int height) {
    int page=tileFindPage(logical);if(page<0)return false;
    GLES1TilePage* p=&tilePages[page];
    p->roomSourcePage=sourcePage;p->roomSourceValid=true;
    if(!tilePakDirectory)return false;
    if(p->pakEntries)return true;
    if(!tilePakWrite(sourcePage,tileFile,p->offset,width,height,p->width,p->height)) {
        if(bsProfileEnabled)++bsProfile.pakErrors;return false;
    }
    TilePakHeader h;TilePakEntry* entries=NULL;FILE* pak=tilePakOpen(sourcePage,&h,&entries);
    if(!pak){if(bsProfileEnabled)++bsProfile.pakErrors;return false;}
    p->pak=pak;p->pakEntries=entries;p->pakPageId=sourcePage;tilePakTrimHandles(page);
    // This is the just-appended page. Keep earlier raw fallback pages intact.
    if(ftruncate(fileno(tileFile),p->offset)==0)p->offset=0;
    if(bsProfileEnabled)++bsProfile.pakBuilds;
    return true;
}

bool GLLegacyGLES1_tilesRegister(GLuint logical, const uint8_t* rgba, int width, int height,
                                int32_t* outWidth, int32_t* outHeight) {
    if (!tileFile || !rgba || !logical || width <= 0 || height <= 0 || width > 16384 || height > 16384) return false;
    GLLegacyGLES1_frameResource(logical,false);
    int tw = 1, th = 1;
    while (tw < width) tw <<= 1;
    while (th < height) th <<= 1;
    int columns = (tw + GLES1_TILE_CORE - 1) / GLES1_TILE_CORE;
    int rows = (th + GLES1_TILE_CORE - 1) / GLES1_TILE_CORE;
    if (fseek(tileFile, 0, SEEK_END) != 0) return false;
    long offset = ftell(tileFile);
    uint64_t bytes = (uint64_t)columns * rows * sizeof(tilePixels);
    if (offset < 0 || bytes > (uint64_t)LONG_MAX - (uint64_t)offset) return false;
    GLES1TilePage* next = (GLES1TilePage*)realloc(tilePages, (tilePageCount + 1) * sizeof(*tilePages));
    if (!next) return false;
    tilePages = next;
    int16_t* slots = (int16_t*)calloc((size_t)columns*rows*4, sizeof(int16_t));
    if (!slots) return false;
    for (int ty = 0; ty < rows; ++ty) for (int tx = 0; tx < columns; ++tx) {
        for (int y = 0; y < GLES1_TILE_SIZE; ++y) {
            int sy = (ty*GLES1_TILE_CORE + y - 1 + th) & (th - 1);
            if (sy >= height) sy = height - 1;
            for (int x = 0; x < GLES1_TILE_SIZE; ++x) {
                int sx = (tx*GLES1_TILE_CORE + x - 1 + tw) & (tw - 1);
                if (sx >= width) sx = width - 1;
                const uint8_t* p = rgba + ((size_t)sy * width + sx) * 4;
                tilePixels[y*GLES1_TILE_SIZE+x] = (uint16_t)((p[0]>>4)<<12 | (p[1]>>4)<<8 | (p[2]>>4)<<4 | (p[3]>>4));
            }
        }
        if (fwrite(tilePixels, 1, sizeof(tilePixels), tileFile) != sizeof(tilePixels)) {
            clearerr(tileFile);
            if (ftruncate(fileno(tileFile), offset) != 0)
                logWarn("GLES1: could not discard partial tile backing data\n");
            logWarn("GLES1: tile backing write failed; storage may be full\n");
            free(slots);
            return false;
        }
    }
    int previous=tileFindPage(logical);
    bool ownedLogical=previous>=0 && tilePages[previous].ownedLogical;
    GLint minFilter=GL_NEAREST,magFilter=GL_NEAREST,wrapS=GL_REPEAT,wrapT=GL_REPEAT;
    if(previous>=0) {
        tileCpuInvalidate(tilePages[previous].revision);
        minFilter=tilePages[previous].minFilter;magFilter=tilePages[previous].magFilter;
        wrapS=tilePages[previous].wrapS;wrapT=tilePages[previous].wrapT;
        GLLegacyGLES1_flush();
        if (tileSharedEnabled) tileSharedForgetPage(previous);
        bool retiredIndividuals=false;
        for(int i=0;i<TILE_CACHE_MAX_SLOTS;++i)if(tileSlots[i].texture && tileSlots[i].page==previous) {
            if(!tileAtlasEnabled && !tileSharedEnabled) {
                // Source replacement invalidates these objects, not just the
                // lookup records. Retire once, then release every old image.
                if(!retiredIndividuals){GLLegacyGLES1_prepareTextureUpdate();retiredIndividuals=true;}
                tileForgetSlot(i);glDeleteTextures(1,&tileSlots[i].texture);
            } else tileForgetSlot(i);
            memset(&tileSlots[i],0,sizeof(tileSlots[i]));
            if(bsProfileEnabled)--bsProfile.residentTiles;
        }
        free(tilePages[previous].slots);free(tilePages[previous].pakEntries);
        if(tilePages[previous].pak)fclose(tilePages[previous].pak);
        tileAtlasInvalidateStage();tileGeometryReset();
    } else previous=(int)tilePageCount++;
    tilePages[previous] = (GLES1TilePage){.logical=logical,.revision=++tileContentSerial,.ownedLogical=ownedLogical,.width=tw,.height=th,.columns=columns,.rows=rows,.offset=offset,
        .minFilter=minFilter,.magFilter=magFilter,.wrapS=wrapS,.wrapT=wrapT,.slots=slots};
    *outWidth = tw; *outHeight = th;
    ++tilePageGeneration;
    return true;
}

static void tileFlush(void) {
    if (tileBatchCount) {tileStaticRecord(tileBatchMode,tileBatch,tileBatchCount);gles1SubmitTile(tileBatchMode, tileBatch, tileBatchCount,tileBatchTexture);}
    tileBatchCount = 0;
}

static void tileForgetSlot(int slot) {
    GLES1TileSlot* s = &tileSlots[slot];
    if (s->texture) {
        ++tileEvictionSerial;
        if (bsProfileEnabled) ++bsProfile.tileEvictions;
        GLES1TilePage* p = &tilePages[s->page];
        p->slots[(s->y*p->columns+s->x)*4 + s->clampS + s->clampT*2] = 0;
    }
}

static int tileWrapMode(GLint wrap);
#include "gles1_tile_atlas_impl.h"
#include "gles1_tiled_asset_impl.h"
#include "gles1_font_banks_impl.h"
#include "gles1_room_pack_impl.h"
#include "gles1_shared_tiles_impl.h"
#include "gles1_static_runs_impl.h"
#include "gles1_cache_admission.h"

static GLuint tileBindIndividual(int page, int x, int y, int clampS, int clampT) {
    GLES1TilePage* p = &tilePages[page];
    size_t key = (size_t)(y*p->columns+x)*4 + clampS + clampT*2;
    int slot = p->slots[key] - 1, oldest = -1, empty = -1;
    bool admission=compressedFullResolutionLocked && tileCacheNoGrow && tileCacheSlotLimit>=3 && tileAdmissionEnabled();
    unsigned incomingFrequency=0;
    if(admission){
        GLES1TileSlot reference={.page=page,.x=x,.y=y,.clampS=clampS,.clampT=clampT};
        uint32_t frequencyKey=tileAdmissionKey(&reference);
        // Compare the previous frequency, so the current miss alone cannot
        // win a tie against an equally reused resident during a cyclic scan.
        tileAdmissionTrack(slot>=0);
        incomingFrequency=tileAdmissionFrequency(frequencyKey);tileAdmissionRecord(frequencyKey);
        if(slot>=0 && slot==tileAdmission.scratch && tileAdmission.scratchHits<UINT_MAX)++tileAdmission.scratchHits;
    }
    if (bsProfileEnabled) {
        if (slot < 0) ++bsProfile.tileMisses;
        else ++bsProfile.tileHits;
    }
    if (slot < 0) ++tileIndividualMissSerial;
    if (slot < 0) for (int i = 0; i < TILE_CACHE_MAX_SLOTS; ++i) {
        GLES1TileSlot* s = &tileSlots[i];
        if (!s->texture) { if (empty < 0) empty = i; }
        else if (oldest < 0 || s->used < tileSlots[oldest].used) oldest = i;
    }
    if (slot < 0) {
        /* After complete allocation failure, retry once a second at 60 Hz.
         * The old no-grow policy could reach zero residents and then never
         * attempt another upload, even after GPU memory became available. */
        unsigned resident=tileResidentCount(0);
        bool recovering=tileCacheNoGrow && oldest<0;
        unsigned ceiling=tileMemory.gpuProbeCeiling>tileCacheSlotLimit?tileMemory.gpuProbeCeiling:tileCacheSlotLimit;
        bool refill=tileFullSharing && tileCacheNoGrow && fullPairRefill && resident<tileCacheSlotLimit;
        bool capacityProbe=!refill && tileCacheNoGrow && empty>=0 && resident<TILE_CACHE_MAX_SLOTS && resident<ceiling &&
            tileMemoryTakeProbe(tileApplicationSurfaceReady,resident);
        if(recovering && !capacityProbe)return 0;
        // Retiring a paired victim releases two cells. Reusing its
        // second cell stays within the already-proven footprint, even while
        // larger capacity remains on a timed recovery probe.
        bool canAdd=resident<tileCacheSlotLimit || capacityProbe;
        if(!canAdd&&tileMemoryMaybeGrow())canAdd=true;
        slot=(!tileCacheNoGrow || capacityProbe || refill) && canAdd && empty>=0?empty:oldest;
        if(admission && slot==oldest && !capacityProbe && !refill && resident>=tileCacheSlotLimit)
            slot=tileAdmissionVictim(oldest,incomingFrequency);
        if(slot<0)return 0;
        if(recovering) {
            tileRecoveryAfterFrame=tileAssetFrameNumber+60;
            if(bsProfileEnabled)++bsProfile.textureRecoveryAttempts;
        }
        TileCpuKey cpuKey={.revision=p->revision,.x=(unsigned)x,.y=(unsigned)y,
            .clampS=(unsigned)clampS,.clampT=(unsigned)clampT};
        /* Native pixels are unnecessary when the exact full128 upload is
         * already encoded. Take a bounded local snapshot BEFORE any resource
         * barrier: replay/eviction may invalidate the CPU cache's pointer.
         * Keep cold native reads transactional, before retiring the victim. */
        uint16_t encodedSnapshot[8448];bool encodedReady=false;
        Gles1PaletteView encodedView={0};
        if(compressedTileUploads && !compressedHalfResolution) {
            encodedView=tileCpuPaletteViewGet(&cpuKey);
            if(!encodedView.data) {
                const uint16_t* prepared=tilePreparedGet(&cpuKey);
                if(prepared)encodedView=(Gles1PaletteView){prepared,sizeof(encodedSnapshot),GLES1_PALETTE8_BITS};
            }
            if(encodedView.data){memcpy(encodedSnapshot,encodedView.data,encodedView.bytes);
                encodedView.data=encodedSnapshot;encodedReady=true;
                if(bsProfileEnabled)++bsProfile.encodedNativeReadSkips;}
        }
        if(!encodedReady && !tileReadPixels(page,x,y,clampS,clampT)){
            if(capacityProbe)tileMemoryProbeDeferred();return 0;
        }
        GLES1TileSlot* s=NULL;
        bool success=false;
        uint64_t profileUploadStart=BSProfile_start();
        bool fencedGrowthRetry=false,successfulGrowth=false,confirmedProbeOOM=false;
        if(capacityProbe)GLLegacyGLES1_prepareTextureUpdate();
        for(int attempt=0;attempt<3 && !success;++attempt) {
            s=&tileSlots[slot];bool replacing=s->texture!=0;
            /* The individual fallback must use the same fresh-object rule as
             * shared atlases. In-place subimages can corrupt LF2000 driver
             * descriptors; finish and delete BEFORE allocating a replacement. */
            if(replacing)GLLegacyGLES1_prepareTextureUpdate();
            else GLLegacyGLES1_flush();
            tileClearPriorErrors();
            if(replacing) {
                if(tileFullSharing) {
                    int owner=tileSharedGroup(slot);
                    if(tileCacheNoGrow && owner>=0 && tileSharedImages[owner].second>=0)fullPairRefill+=tileSharedImages[owner].third>=0?3:1;
                    tileSharedDiscardSlot(slot);
                }
                else {tileForgetSlot(slot);glDeleteTextures(1,&s->texture);
                    if(bsProfileEnabled)--bsProfile.residentTiles;}
            }
            memset(s,0,sizeof(*s));
            glGenTextures(1,&s->texture);
            size_t uploadedBytes = 0;
            GLenum error;
            if (s->texture) {
                gles1RawBindTexture(GL_TEXTURE_2D, s->texture);
                if(encodedReady) {
                    error=uploadPaletteView(128,128,encodedView,&uploadedBytes);
                } else error=uploadTileImageCached(GLES1_TILE_SIZE,tilePixels,&uploadedBytes,&cpuKey);
            } else {
                error = glGetError();
            }
            if (bsProfileEnabled) {
                ++bsProfile.uploads;
                bsProfile.uploadBytes += uploadedBytes;
            }
            success=s->texture && error==GL_NO_ERROR;
            if(success){successfulGrowth=!replacing && slot==empty;break;}
            int uploadSide = compressedTileUploads && compressedHalfResolution
                ? GLES1_TILE_SIZE / 2 : GLES1_TILE_SIZE;
            bool retryEmpty=error==GL_OUT_OF_MEMORY && !replacing && !fencedGrowthRetry;
            tileReportUploadErrorPolicy("individual tile",error,uploadSide,uploadSide,s->texture,!retryEmpty);
            if(s->texture)glDeleteTextures(1,&s->texture);
            memset(s,0,sizeof(*s));
            if(retryEmpty) {
                /* In-flight commands can transiently pin driver memory. Prove
                 * whether growth still fails after retiring those commands,
                 * before shrinking the cap or deleting a healthy neighbor. */
                GLLegacyGLES1_prepareTextureUpdate();fencedGrowthRetry=true;continue;
            }
            if(error==GL_OUT_OF_MEMORY) {
                if(capacityProbe)confirmedProbeOOM=true;
                if(tileFullSharing)fullPairRefill=0;
                tileCacheNoGrow=true;tileRecoveryAfterFrame=tileAssetFrameNumber+60;
                /* A failed growth attempt may still succeed after retiring
                 * one older image. Never evict a chain of healthy neighbors. */
                if(!replacing && oldest>=0 && oldest!=slot && attempt<2){slot=oldest;continue;}
            } else if(capacityProbe && !tileMemory.gpuProbePending)tileMemoryProbeDeferred();
            break;
        }
        BSProfile_end(BS_PERF_TILE_UPLOAD,profileUploadStart);
        if(confirmedProbeOOM && !successfulGrowth)tileMemoryProbeFailed(tileResidentCount(0));
        if(!success)return 0;
        if(refill && successfulGrowth && fullPairRefill)--fullPairRefill;
        if((capacityProbe || recovering) && successfulGrowth){tileMemoryProbeSucceeded(tileResidentCount(0));fullPairRefill=0;}
        if(admission && slot==tileAdmission.scratch)tileAdmission.scratchHits=0;
        if(bsProfileEnabled)++bsProfile.residentTiles;
        s->page = page; s->x = x; s->y = y; s->clampS = clampS; s->clampT = clampT;
        p->slots[key] = (int16_t)(slot + 1);
        gles1RawTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        gles1RawTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        s->minFilter = s->magFilter = 0;
    }
    GLES1TileSlot* s = &tileSlots[slot];
    // Tiles have no mip chain. Nearest and linear base-level filtering retain
    // their normal behavior; mipmap requests use the corresponding base filter.
    GLint minFilter = (p->minFilter == GL_NEAREST || p->minFilter == GL_NEAREST_MIPMAP_NEAREST ||
                       p->minFilter == GL_NEAREST_MIPMAP_LINEAR) ? GL_NEAREST : GL_LINEAR;
    if(s->minFilter!=minFilter || s->magFilter!=p->magFilter)gles1RawBindTexture(GL_TEXTURE_2D,s->texture);
    if (s->minFilter != minFilter) gles1RawTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, minFilter);
    if (s->magFilter != p->magFilter) gles1RawTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, p->magFilter);
    s->minFilter = minFilter; s->magFilter = p->magFilter; s->used = ++tileClock;
    return tileFullSharing?fullPairBind(slot):s->texture;
}

static GLuint tileBind(int page, int x, int y, int clampS, int clampT) {
    uint64_t start = BSProfile_start();
    GLuint result = tileSharedEnabled && !tileFullSharing ? tileBindShared(page,x,y,clampS,clampT) :
        tileAtlasEnabled ? tileBindAtlas(page,x,y,clampS,clampT) : tileBindIndividual(page,x,y,clampS,clampT);
    BSProfile_end(BS_PERF_BIND, start);
    return result;
}

static bool tileSelectBatch(int page, GLenum mode, int count, int x, int y) {
    int clampS = tilePages[page].wrapS != GL_REPEAT;
    int clampT = tilePages[page].wrapT != GL_REPEAT;
    bool same = tileBatchCount && batchPage == page && batchX == x && batchY == y &&
        batchClampS == clampS && batchClampT == clampT && tileBatchMode == mode;
    if(!same && tileBatchCount && (tileAtlasEnabled || tileSharedEnabled) && tileRunQueueEnabled() &&
       batchPage==page && batchClampS==clampS && batchClampT==clampT && tileBatchMode==mode &&
       tileBatchCount+(size_t)count<=TILE_BATCH_VERTICES) {
        // A resident cell in the same physical atlas needs no upload or sampler
        // mutation. Keep local vertices queued; every vertex already carries
        // its own atlas UV. Misses must flush BEFORE a live atlas can retire.
        int slot=tilePages[page].slots[(size_t)(y*tilePages[page].columns+x)*4+clampS+clampT*2]-1;
        if(slot>=0 && tileSlots[slot].texture==tileBatchTexture) {
            batchSlot=slot;batchX=x;batchY=y;
            if(tileSharedEnabled)tileSharedTouch(slot);else tileSlots[slot].used=++tileClock;
            if(bsProfileEnabled){++bsProfile.tileHits;++bsProfile.atlasQueueJoins;}
            return true;
        }
    }
    if (!same || tileBatchCount + (size_t)count > TILE_BATCH_VERTICES) {
        tileFlush();
        GLuint selected=tileBind(page, x, y, clampS, clampT);
        if (!selected) { tileGeometryCaptureFail();tileStaticCaptureFail();tileQuadSplitCaptureFail(); return false; }
        tileBatchTexture=selected;
        batchSlot=tilePages[page].slots[(size_t)(y*tilePages[page].columns+x)*4+clampS+clampT*2]-1;
        batchPage = page; batchX = x; batchY = y;
        batchClampS = clampS; batchClampT = clampT; tileBatchMode = mode;
    }
    return true;
}

static void tileEmit(int page, GLenum mode, const GLES1Vertex* in, int count, GLES1TileAxis x, GLES1TileAxis y) {
    if (!tileSelectBatch(page, mode, count, x.tile, y.tile)) return;
    size_t start = tileBatchCount;
    for (int i = 0; i < count; ++i) tileBatch[tileBatchCount++] = gles1TileRemap(in[i], x, y);
    tileGeometryCapture(x.tile, y.tile, mode, tileBatch + start, count);
    tileQuadSplitRecord(x.tile,y.tile,mode,tileBatch+start,count);
    for(size_t i=start;i<tileBatchCount;++i) tileBatch[i]=tileAtlasRemap(tileBatch[i],batchSlot);
}

static int tileWrapMode(GLint wrap) {
    if (wrap == GL_REPEAT) return 0;
#ifdef GL_MIRRORED_REPEAT
    if (wrap == GL_MIRRORED_REPEAT) return 2;
#endif
    return 1;
}

static void tileDrawCell(int page,GLenum mode,const GLES1Vertex* poly,int count,
                          float minU,float maxU,float minV,float maxV,GLES1TileAxis x,GLES1TileAxis y) {
GLES1Vertex aStorage[GLES1_CLIP_VERTICES],bStorage[GLES1_CLIP_VERTICES];
GLES1Vertex* a=aStorage;GLES1Vertex* b=bStorage;
memcpy(a, poly, (size_t)count*sizeof(*a));
int n = count;
for (int plane = 0; plane < 4 && n; ++plane) {
    if ((plane == 0 && minU >= x.low) || (plane == 1 && maxU <= x.high) ||
        (plane == 2 && minV >= y.low) || (plane == 3 && maxV <= y.high)) continue;
    if (mode == GL_TRIANGLES) {
        float bound=plane<2?(plane==0?x.low:x.high):(plane==2?y.low:y.high);
        n = gles1TileClipUV(a,n,b,plane/2,!(plane&1),bound);
        GLES1Vertex* swap=a;a=b;b=swap;
    } else if (mode == GL_LINES) {
        float bound=plane<2?(plane==0?x.low:x.high):(plane==2?y.low:y.high);
        if (!gles1TileClipLineUV(&a[0],&a[1],plane/2,!(plane&1),bound)) n = 0;
    } else {
        float bound=plane<2?(plane==0?x.low:x.high):(plane==2?y.low:y.high);
        if(gles1TileUVDistance(a[0],plane/2,!(plane&1),bound)<0)n=0;
    }
}
if (mode == GL_TRIANGLES) {
    for (int i = 1; i+1 < n; ++i) {
        GLES1Vertex triangle[3] = {a[0], a[i], a[i+1]};
        if ((triangle[1].x-triangle[0].x)*(triangle[2].y-triangle[0].y) ==
            (triangle[1].y-triangle[0].y)*(triangle[2].x-triangle[0].x)) continue;
        tileEmit(page, mode, triangle, 3, x, y);
    }
} else if (n) tileEmit(page, mode, a, n, x, y);
}

typedef struct {float u,v;GLuint texture;} TileGroupCell;
#define TILE_GROUP_CELLS 64

/* Only reorder UV partitions of ONE nondegenerate source triangle. No input
 * triangles/objects/layers are sorted. Resident-only planning cannot trigger
 * uploads or retire a texture behind queued geometry. Wrapped/perspective,
 * excessive and ill-conditioned work keeps its original traversal. */
static unsigned tilePlanGroup(int page,const GLES1Vertex* poly,int count,
                              float minU,float maxU,float minV,float maxV,TileGroupCell cells[TILE_GROUP_CELLS]) {
    if(tileGroupOption<0){const char* value=getenv("BUTTERSCOTCH_GLES_TILE_GROUP");tileGroupOption=value && *value && strcmp(value,"0");}
    if(!tileGroupOption || (!tileAtlasEnabled && !tileSharedEnabled) || count<3)return 0;
    GLES1TilePage* p=&tilePages[page];const float* m=tileDrawState.matrix;
    if(minU<0 || minV<0 || maxU>p->width || maxV>p->height ||
       m[3]!=0 || m[7]!=0 || m[11]!=0 || !(m[15]>0))return 0;
    double ua=0,pa=0,us=0,ps=0;
    for(int i=0,j=count-1;i<count;j=i++) {
        if(!isfinite(poly[i].x)||!isfinite(poly[i].y)||!isfinite(poly[i].z)||!isfinite(poly[i].u)||!isfinite(poly[i].v))return 0;
        double a=(double)poly[j].u*poly[i].v,b=(double)poly[i].u*poly[j].v;
        double c=(double)poly[j].x*poly[i].y,d=(double)poly[i].x*poly[j].y;
        ua+=a-b;pa+=c-d;us+=fabs(a)+fabs(b);ps+=fabs(c)+fabs(d);
    }
    if(!(fabs(ua)>1e-8*us) || !(fabs(pa)>1e-8*ps))return 0;
    int cs=p->wrapS!=GL_REPEAT,ct=p->wrapT!=GL_REPEAT;
    int ws=tileWrapMode(p->wrapS),wt=tileWrapMode(p->wrapT);
    unsigned n=0,runs=0;GLuint previous=0;
    for(float v=minV;;) {
        GLES1TileAxis y=gles1TileAxis(v,p->height,wt);
        for(float u=minU;;) {
            GLES1TileAxis x=gles1TileAxis(u,p->width,ws);
            if(n==TILE_GROUP_CELLS)return 0;
            int slot=p->slots[(size_t)(y.tile*p->columns+x.tile)*4+cs+ct*2]-1;
            if(slot<0)return 0;
            GLuint texture=tileSlots[slot].texture;
            if(!n || texture!=previous)++runs;previous=texture;
            cells[n++]=(TileGroupCell){u,v,texture};
            if(x.high>=maxU || x.high<=u)break;u=x.high;
        }
        if(y.high>=maxV || y.high<=v)break;v=y.high;
    }
    if(runs<3)return 0;
    // Stable insertion by physical key, with no extra vertex/pixel storage.
    for(unsigned i=1;i<n;++i){TileGroupCell item=cells[i];unsigned j=i;
        while(j && cells[j-1].texture>item.texture){cells[j]=cells[j-1];--j;}cells[j]=item;}
    unsigned grouped=0;previous=0;
    for(unsigned i=0;i<n;++i){if(!i || cells[i].texture!=previous)++grouped;previous=cells[i].texture;}
    if(grouped>=runs)return 0;
    if(bsProfileEnabled){++bsProfile.tileGroupedTriangles;bsProfile.tileGroupedCells+=n;bsProfile.tileGroupRunsSaved+=runs-grouped;}
    return n;
}

#if defined(__GNUC__) || defined(__clang__)
__attribute__((noinline))
#endif
static void tileDrawPrimitiveGeneral(int page, GLenum mode, const GLES1Vertex* in, int count,
                              const float textureMatrix[16], float frustum[6][6]) {
    GLES1TilePage* p = &tilePages[page];
    GLES1Vertex polyStorage[GLES1_CLIP_VERTICES],tempStorage[GLES1_CLIP_VERTICES];
    GLES1Vertex* poly=polyStorage;GLES1Vertex* temp=tempStorage;
    memcpy(poly, in, (size_t)count*sizeof(*poly));
    unsigned outsideAll = 63, outsideAny = 0;
    for (int i = 0; i < count; ++i) {
        float u = poly[i].u, v = poly[i].v;
        poly[i].u = (tileDrawState.identityTexture ? u : textureMatrix[0]*u + textureMatrix[4]*v + textureMatrix[12])*p->width;
        poly[i].v = (tileDrawState.identityTexture ? v : textureMatrix[1]*u + textureMatrix[5]*v + textureMatrix[13])*p->height;
        if (!isfinite(poly[i].u) || !isfinite(poly[i].v)) return;
        unsigned outside = 0;
        for (int plane = 0; plane < 6; ++plane)
            if (gles1TileDistance(poly[i], frustum[plane]) < 0) outside |= 1u << plane;
        outsideAll &= outside; outsideAny |= outside;
    }
    if (outsideAll) return;
    for (int plane = 0; plane < 6 && count; ++plane) {
        if (!(outsideAny & (1u << plane))) continue;
        if (mode == GL_TRIANGLES) {
            count = gles1TileClip(poly, count, temp, frustum[plane]);
            GLES1Vertex* swap=poly;poly=temp;temp=swap;
        } else if (mode == GL_LINES) {
            if (!gles1TileClipLine(&poly[0], &poly[1], frustum[plane])) return;
        } else if (gles1TileDistance(poly[0], frustum[plane]) < 0) return;
    }
    if (!count || (mode == GL_TRIANGLES && count < 3)) return;
    float minU = poly[0].u, maxU = minU, minV = poly[0].v, maxV = minV;
    for (int i = 1; i < count; ++i) {
        if (poly[i].u < minU) minU = poly[i].u;
        if (poly[i].u > maxU) maxU = poly[i].u;
        if (poly[i].v < minV) minV = poly[i].v;
        if (poly[i].v > maxV) maxV = poly[i].v;
    }
    int wrapS = tileWrapMode(p->wrapS), wrapT = tileWrapMode(p->wrapT);
    TileGroupCell cells[TILE_GROUP_CELLS];
    unsigned grouped=mode==GL_TRIANGLES?tilePlanGroup(page,poly,count,minU,maxU,minV,maxV,cells):0;
    if(grouped) {
        tileFlush(); // Preserve every preceding input triangle before this one.
        for(unsigned i=0;i<grouped;++i) {
            GLES1TileAxis x=gles1TileAxis(cells[i].u,p->width,wrapS),y=gles1TileAxis(cells[i].v,p->height,wrapT);
            tileDrawCell(page,mode,poly,count,minU,maxU,minV,maxV,x,y);
        }
        tileFlush(); // Later triangles keep their original blending order.
        return;
    }
    for (float v = minV;;) {
        GLES1TileAxis y = gles1TileAxis(v, p->height, wrapT);
        for (float u = minU;;) {
            GLES1TileAxis x = gles1TileAxis(u, p->width, wrapS);
            tileDrawCell(page,mode,poly,count,minU,maxU,minV,maxV,x,y);
            if (x.high >= maxU || x.high <= u) break;
            u = x.high;
        }
        if (y.high >= maxV || y.high <= v) break;
        v = y.high;
    }
}

/* Common glyph/small-sprite case: no clipping is necessary when all three
 * vertices are inside the position frustum and one virtual UV cell. Keep this
 * separate from the general function so the common path avoids its large
 * polygon scratch frame, plane construction, and polygon copies. */
static bool tileTryFastTriangle(int page, GLenum mode, const GLES1Vertex* in, int count,
                                const float textureMatrix[16], float frustum[6][6]) {
    if (mode != GL_TRIANGLES || count != 3) return false;
    if (tilePrimitiveFastOption < 0) {
        const char* value = getenv("BUTTERSCOTCH_GLES_TILE_FASTPATH");
        tilePrimitiveFastOption = !value || strcmp(value, "0") != 0;
    }
    if (!tilePrimitiveFastOption) return false;
    GLES1TilePage* p = &tilePages[page];
    GLES1Vertex triangle[3];
    float minU=0, maxU=0, minV=0, maxV=0;
    for (int i=0;i<3;++i) {
        triangle[i]=in[i];
        float u=in[i].u, v=in[i].v;
        triangle[i].u=(tileDrawState.identityTexture?u:textureMatrix[0]*u+textureMatrix[4]*v+textureMatrix[12])*p->width;
        triangle[i].v=(tileDrawState.identityTexture?v:textureMatrix[1]*u+textureMatrix[5]*v+textureMatrix[13])*p->height;
        if (!isfinite(triangle[i].u) || !isfinite(triangle[i].v) ||
            !isfinite(in[i].x) || !isfinite(in[i].y) || !isfinite(in[i].z)) return false;
        if (i==0) {minU=maxU=triangle[i].u;minV=maxV=triangle[i].v;}
        else {
            if (triangle[i].u<minU) minU=triangle[i].u;
            if (triangle[i].u>maxU) maxU=triangle[i].u;
            if (triangle[i].v<minV) minV=triangle[i].v;
            if (triangle[i].v>maxV) maxV=triangle[i].v;
        }
    }
    GLES1TileAxis x=gles1TileAxis(minU,p->width,tileWrapMode(p->wrapS));
    GLES1TileAxis y=gles1TileAxis(minV,p->height,tileWrapMode(p->wrapT));
    if (!(minU>=x.low && maxU<=x.high && minV>=y.low && maxV<=y.high)) return false;
    for (int i=0;i<3;++i) for (int plane=0;plane<6;++plane) {
        /* Use the general path's exact predicate, including its arithmetic
         * ordering, so borderline frustum vertices cannot take a shortcut. */
        float distance=gles1TileDistance(triangle[i],frustum[plane]);
        if (!(distance>=0) || !isfinite(distance)) return false;
    }
    if (bsProfileEnabled) ++bsProfile.tileFastTriangles;
    if ((triangle[1].x-triangle[0].x)*(triangle[2].y-triangle[0].y) !=
        (triangle[1].y-triangle[0].y)*(triangle[2].x-triangle[0].x))
        tileEmit(page,mode,triangle,3,x,y);
    return true;
}

static void tileDrawPrimitiveImpl(int page, GLenum mode, const GLES1Vertex* in, int count,
                                  const float textureMatrix[16], float frustum[6][6]) {
    if (tileTryFastTriangle(page,mode,in,count,textureMatrix,frustum)) return;
    if (bsProfileEnabled) ++bsProfile.tileGeneralPrimitives;
    tileDrawPrimitiveGeneral(page,mode,in,count,textureMatrix,frustum);
}

static void tileDrawPrimitiveCached(int page, GLenum mode, const GLES1Vertex* in, int count,
                                    const float textureMatrix[16], float frustum[6][6]) {
    if (!tileGeometryEligible(mode, in, count)) {
        if (bsProfileEnabled && tileGeometryCache.depth) ++bsProfile.tileGeometryBypasses;
        tileDrawPrimitiveImpl(page, mode, in, count, textureMatrix, frustum);
        return;
    }
    tileGeometryState(tileDrawStateVersion, tileDrawState.matrix, textureMatrix, frustum[0]);
    TileGeometryKey key = {0};
    key.page = page; key.wrapS = tilePages[page].wrapS; key.wrapT = tilePages[page].wrapT;
    for (unsigned i = 0; i < 3; ++i) key.vertices[i] = tileGeometryVertex(in[i]);
    bool hit;
    TileGeometryEntry* entry = tileGeometryFind(&key, &hit);
    if (hit) {
        if (bsProfileEnabled) ++bsProfile.tileGeometryHits;
        for (unsigned p = 0; p < entry->pieceCount; ++p) {
            const TileGeometryPiece* piece = &entry->pieces[p];
            if (!tileSelectBatch(page, GL_TRIANGLES, 3, piece->x, piece->y)) continue;
            for (unsigned i = 0; i < 3; ++i) {
                TileGeometryVertex v = piece->vertices[i];
                GLES1Vertex local={v.x,v.y,v.z,v.u,v.v,in[0].r,in[0].g,in[0].b,in[0].a};
                tileBatch[tileBatchCount++] = tileAtlasRemap(local,batchSlot);
            }
        }
        return;
    }
    if (bsProfileEnabled) ++bsProfile.tileGeometryMisses;
    tileGeometryCache.capture = entry; tileGeometryCache.captureFailed = false;
    tileDrawPrimitiveImpl(page, mode, in, count, textureMatrix, frustum);
    tileGeometryCache.capture = NULL;
    if (!tileGeometryCache.captureFailed) entry->epoch = tileGeometryCache.epoch;
    else if (bsProfileEnabled) ++bsProfile.tileGeometryBypasses;
}

static void tileDrawPrimitive(int page, GLenum mode, const GLES1Vertex* in, int count,
                              const float textureMatrix[16], float frustum[6][6]) {
    tileDrawPrimitiveCached(page, mode, in, count, textureMatrix, frustum);
}

/* A rectangular quad's least distance to a linear plane occurs at one
 * of its four corners. Use the exact generic predicate on that corner, keeping
 * finite UV zero terms and arithmetic order; no normalized bounds or epsilon.
 * Nonrectangular/3D quads keep the original per-vertex containment checks. */
static bool tileQuadInside(const GLES1Vertex q[4]) {
    if(q[0].x==q[3].x && q[1].x==q[2].x && q[0].y==q[1].y && q[2].y==q[3].y &&
       q[0].z==q[1].z && q[0].z==q[2].z && q[0].z==q[3].z) {
        float left=q[1].x<q[0].x?q[1].x:q[0].x,right=q[1].x>q[0].x?q[1].x:q[0].x;
        float top=q[2].y<q[0].y?q[2].y:q[0].y,bottom=q[2].y>q[0].y?q[2].y:q[0].y;
        if(bsProfileEnabled)++bsProfile.rectFrustumChecks;
        for(int plane=0;plane<6;++plane) {
            const float* p=tileDrawState.frustum[plane];GLES1Vertex v=q[0];
            v.x=p[0]>=0?left:right;v.y=p[1]>=0?top:bottom;
            float d=gles1TileDistance(v,p);if(!(d>=0)||!isfinite(d))return false;
        }
        return true;
    }
    for(int i=0;i<4;++i)for(int plane=0;plane<6;++plane) {
        float d=gles1TileDistance(q[i],tileDrawState.frustum[plane]);if(!(d>=0)||!isfinite(d))return false;
    }
    return true;
}

#include "gles1_wave_strip_impl.h"
#include "gles1_wave_plan_cache.h"
#include "gles1_quad_group_impl.h"

static bool tileTryAppendQuad(const GLES1Vertex* in) {
    if(!tileDrawState.identityTexture)return false;
    GLES1TilePage* p=&tilePages[logicalPage];GLES1Vertex q[4];
    float minU=0,maxU=0,minV=0,maxV=0;
    for(int i=0;i<4;++i) {
        q[i]=in[i];q[i].u*=p->width;q[i].v*=p->height;
        if(!isfinite(q[i].x)||!isfinite(q[i].y)||!isfinite(q[i].z)||!isfinite(q[i].u)||!isfinite(q[i].v))return false;
        if(!i){minU=maxU=q[i].u;minV=maxV=q[i].v;}
        else {minU=fminf(minU,q[i].u);maxU=fmaxf(maxU,q[i].u);minV=fminf(minV,q[i].v);maxV=fmaxf(maxV,q[i].v);}
    }
    GLES1TileAxis x=gles1TileAxis(minU,p->width,tileWrapMode(p->wrapS));
    GLES1TileAxis y=gles1TileAxis(minV,p->height,tileWrapMode(p->wrapT));
    if(!(minU>=x.low && maxU<=x.high && minV>=y.low && maxV<=y.high))return false;
    if(!tileQuadInside(q))return false;
    for(int t=0;t<2;++t) {
        GLES1Vertex tri[3]={q[0],q[t+1],q[t+2]};
        if((tri[1].x-tri[0].x)*(tri[2].y-tri[0].y)!=(tri[1].y-tri[0].y)*(tri[2].x-tri[0].x))
            tileEmit(logicalPage,GL_TRIANGLES,tri,3,x,y);
    }
    if(bsProfileEnabled)++bsProfile.quadFast;
    return true;
}

static bool tileTrySimpleQuad(const GLES1Vertex* in) {
    tileBatchCount=0;
    if(!tileTryAppendQuad(in) && !tileTryGroupedQuad(in))return false;
    tileFlush();gles1RawBindTexture(GL_TEXTURE_2D,logicalTexture);return true;
}

static bool tilesDrawImpl(GLenum mode, const GLES1Vertex* in, size_t count) {
    if(mode==GL_QUADS) {
        if(quadFastOption<0) {const char* value=getenv("BUTTERSCOTCH_GLES_QUAD_FASTPATH");quadFastOption=value && *value && strcmp(value,"0");}
        if(!quadFastOption || !count || count%4)return false;
    }
    if (logicalPage < 0) return false;
    tileRefreshDrawState();
    if (!tileDrawState.textured) return false;
    if (tileDrawState.empty) return true;
    if(mode==GL_QUADS) {
        if(count==4)return tileTrySimpleQuad(in);
        if(!tileDrawState.identityTexture)return false;
        bool queued=tileRunQueueEnabled();tileBatchCount=0;
        for(size_t i=0;i<count;i+=4) {
            if(queued?tileTryAppendQuad(in+i):tileTrySimpleQuad(in+i))continue;
            if(tileTryGroupedQuad(in+i))continue;
            float minX=in[i].x,maxX=minX,minY=in[i].y,maxY=minY;
            for(int j=1;j<4;++j){minX=fminf(minX,in[i+j].x);maxX=fmaxf(maxX,in[i+j].x);minY=fminf(minY,in[i+j].y);maxY=fmaxf(maxY,in[i+j].y);}
            if(!tileBoundsVisible(minX,minY,maxX,maxY))continue;
            if(queued)tileFlush();
            GLES1Vertex tri[6]={in[i],in[i+1],in[i+2],in[i],in[i+2],in[i+3]};
            tilesDrawImpl(GL_TRIANGLES,tri,6);
        }
        if(queued){tileFlush();gles1RawBindTexture(GL_TEXTURE_2D,logicalTexture);}
        return true;
    }
    const float* texture = tileDrawState.texture;
    float (*frustum)[6] = tileDrawState.frustum;
    GLint matrixMode = GL_MODELVIEW;
    if (!tileDrawState.identityTexture) {
        GLLegacyGLES1_flush();
        glGetIntegerv(GL_MATRIX_MODE, &matrixMode);
        glMatrixMode(GL_TEXTURE); glPushMatrix(); glad_glLoadIdentity();
    }
    tileBatchCount = 0;
    int page = logicalPage;
    if (mode == GL_TRIANGLES) {
        for (size_t i = 0; i+2 < count; i += 3) tileDrawPrimitive(page, mode, in+i, 3, texture, frustum);
    } else if (mode == GL_TRIANGLE_STRIP) {
        for (size_t i = 2; i < count; ++i) {
            GLES1Vertex tri[3] = {in[i-2+(i&1)], in[i-1-(i&1)], in[i]};
            tileDrawPrimitive(page, GL_TRIANGLES, tri, 3, texture, frustum);
        }
    } else if (mode == GL_TRIANGLE_FAN || mode == GL_POLYGON) {
        for (size_t i = 2; i < count; ++i) {
            GLES1Vertex tri[3] = {in[0], in[i-1], in[i]};
            tileDrawPrimitive(page, GL_TRIANGLES, tri, 3, texture, frustum);
        }
    } else if (mode == GL_LINES) {
        for (size_t i = 0; i+1 < count; i += 2) tileDrawPrimitive(page, mode, in+i, 2, texture, frustum);
    } else if (mode == GL_LINE_STRIP || mode == GL_LINE_LOOP) {
        for (size_t i = 1; i < count; ++i) tileDrawPrimitive(page, GL_LINES, in+i-1, 2, texture, frustum);
        if (mode == GL_LINE_LOOP && count > 1) {
            GLES1Vertex line[2] = {in[count-1], in[0]};
            tileDrawPrimitive(page, GL_LINES, line, 2, texture, frustum);
        }
    } else if (mode == GL_POINTS) {
        for (size_t i = 0; i < count; ++i) tileDrawPrimitive(page, mode, in+i, 1, texture, frustum);
    }
    tileFlush();
    gles1RawBindTexture(GL_TEXTURE_2D, logicalTexture);
    if (!tileDrawState.identityTexture) {
        GLLegacyGLES1_flush();
        glMatrixMode(GL_TEXTURE); glad_glPopMatrix(); glMatrixMode((GLenum)matrixMode);
    }
    return true;
}

static bool tilesDraw(GLenum mode,const GLES1Vertex* in,size_t count) {
    if(logicalPage<0 || (mode==GL_QUADS && (count%4 || quadFastOption==0)))return false;
    if(!bsProfileEnabled || !bsProfileTiming)return tilesDrawImpl(mode,in,count);
    uint64_t nestedStart=bsProfile.ns[BS_PERF_SUBMIT]+bsProfile.ns[BS_PERF_BIND];
    uint64_t start=BSProfile_clockNs();bool result=tilesDrawImpl(mode,in,count);
    uint64_t elapsed=BSProfile_clockNs()-start;
    uint64_t nested=bsProfile.ns[BS_PERF_SUBMIT]+bsProfile.ns[BS_PERF_BIND]-nestedStart;
    BSProfile_add(BS_PERF_TILE_CPU,elapsed>nested?elapsed-nested:0);
    return result;
}

/* Called only after a real surface/capture OOM and retirement of its failed
 * object. Make room once; retained CPU tiles remain available for later reload. */
bool GLLegacyGLES1_reclaimTextureStorage(uint64_t bytes) {
    if(tileAtlasEnabled || !tileResidentCount(0))return false;
    GLLegacyGLES1_prepareTextureUpdate();uint64_t freed=0;
    while(freed<bytes) {
        int victim=-1;
        for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i)if(tileSlots[i].texture &&
            (victim<0 || tileSlots[i].used<tileSlots[victim].used))victim=(int)i;
        if(victim<0)break;
        unsigned count=1;int group=tileSharedGroup(victim);
        if(group>=0)count=tileSharedImages[group].third>=0?4:tileSharedImages[group].second>=0?2:1;
        unsigned side=compressedHalfResolution?64:128;
        // Paletted RGBA4 expands to native RGBA4444 in this driver.
        freed+=(uint64_t)count*side*side*2;
        if(group>=0)tileSharedDiscardSlot(victim);
        else {tileForgetSlot(victim);glDeleteTextures(1,&tileSlots[victim].texture);memset(&tileSlots[victim],0,sizeof(tileSlots[victim]));if(bsProfileEnabled)--bsProfile.residentTiles;}
    }
    if(!freed)return false;
    unsigned resident=tileResidentCount(0);tileCacheNoGrow=true;fullPairRefill=0;
    if(tileMemory.gpuProbeCeiling<tileCacheSlotLimit)tileMemory.gpuProbeCeiling=tileCacheSlotLimit;
    if(tileCacheSlotLimit>resident)tileCacheSlotLimit=resident?resident:1;
    tileMemoryOOM(false,0);
    if(bsProfileEnabled)fprintf(stderr,"SURFACE capture reclaimed=%llu KiB resident=%u; bounded GPU recovery pending\n",(unsigned long long)((freed+1023)/1024),resident);
    return true;
}
