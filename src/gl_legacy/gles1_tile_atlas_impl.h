/* Physical storage only: virtual tile keys and cached geometry retain local
 * 128px coordinates. A 512px image holds sixteen independently padded tiles.
 * Never subimage-update an atlas: LF2000's in-flight copy-on-write can leave a
 * stale GPU descriptor. Rebuild in staging and replace the retired GL object. */
#define TILE_ATLAS_SIZE 512
#define TILE_ATLAS_AXIS (TILE_ATLAS_SIZE / GLES1_TILE_SIZE)
#define TILE_ATLAS_CELLS (TILE_ATLAS_AXIS * TILE_ATLAS_AXIS)
#define TILE_ATLAS_COUNT (TILE_CACHE_MAX_SLOTS / TILE_ATLAS_CELLS)
/* Exact alpha coverage for 16x16 texel blocks. Two bits per block
 * distinguish fully clear/fully opaque from mixed or unknown. Includes the
 * sampling gutters; built only from bytes already read for an upload. */
typedef struct {uint64_t clear,opaque;} GLES1AlphaCoverage;
static GLES1AlphaCoverage gles1AlphaCoverage(const uint16_t* pixels) {
    GLES1AlphaCoverage result={0,0};
    if(!gles1TransparencyEnabled())return result;
    for(unsigned by=0;by<8;++by)for(unsigned bx=0;bx<8;++bx) {
        unsigned any=0,all=15;
        for(unsigned y=0;y<16;++y)for(unsigned x=0;x<16;++x) {
            unsigned a=pixels[(by*16+y)*GLES1_TILE_SIZE+bx*16+x]&15;
            any|=a;all&=a;
        }
        uint64_t bit=UINT64_C(1)<<(by*8+bx);
        if(!any)result.clear|=bit;
        if(all==15)result.opaque|=bit;
    }
    return result;
}

typedef struct {
    GLuint texture; GLint minFilter,magFilter;
    GLES1AlphaCoverage alpha[TILE_ATLAS_CELLS];
} GLES1TileAtlas;
static GLES1TileAtlas tileAtlases[TILE_ATLAS_COUNT];
static unsigned tileAtlasImageCount(void) {
    unsigned count=0;
    for(unsigned i=0;i<TILE_ATLAS_COUNT;++i)count+=tileAtlases[i].texture!=0;
    return count;
}

/* Two bounded CPU shadows eliminate sixteen neighbor reads when alternating
 * updates between two live atlases. sizeof(tileAtlasPixels) remains ONE upload,
 * independent of the number of shadows; no second GPU image is allocated. */
typedef struct {
    uint16_t pixels[TILE_ATLAS_SIZE*TILE_ATLAS_SIZE];
    GLES1AlphaCoverage alpha[TILE_ATLAS_CELLS];
    int atlas;uint64_t used;
} TileAtlasShadow;
static TileAtlasShadow tileAtlasShadows[2];
static unsigned tileAtlasShadowCurrent;
static uint64_t tileAtlasShadowClock;
#define tileAtlasPixels (tileAtlasShadows[tileAtlasShadowCurrent].pixels)
#define tileAtlasStaged (tileAtlasShadows[tileAtlasShadowCurrent].atlas)
#define tileAtlasStageAlpha (tileAtlasShadows[tileAtlasShadowCurrent].alpha)
typedef char TileAtlasShadowBudget[sizeof(tileAtlasShadows)<=1024u*1024u+1024u?1:-1];
static void tileAtlasSelectShadow(int index) {
    unsigned selected=0;
    for(unsigned i=0;i<2;++i) {
        if(tileAtlasShadows[i].atlas==index){selected=i;goto found;}
        if(tileAtlasShadows[i].used<tileAtlasShadows[selected].used)selected=i;
    }
found:
    tileAtlasShadowCurrent=selected;tileAtlasShadows[selected].used=++tileAtlasShadowClock;
}
typedef struct {int slot,page,x,y,clampS,clampT;} TileAtlasLoad;
static bool tileAtlasNoGrow;
static bool tileAtlasRequested,tileApplicationSurfaceReady,tileAtlasPreferIndividual;
static unsigned tileAtlasThrashFrames;
static uint64_t tileAtlasPressureMisses,tileAtlasPressureEvictions;
static uint64_t tilePressureIndividualMisses;
static unsigned compressedPressureFrames,compressedQuietFrames;
static bool compressedFullResolutionRetried;
static unsigned tileAtlasRecoveryTries;
static uint64_t tileAtlasFrameOrdinal,tileAtlasRecoveryFrame;
void GLLegacyGLES1_applicationSurfaceReady(bool ready) {tileApplicationSurfaceReady=ready;}
static void tileAtlasScheduleRecovery(void) {
    if(tileAtlasRequested && !tileAtlasPreferIndividual && tileAtlasRecoveryTries<2 && !tileAtlasRecoveryFrame)
        tileAtlasRecoveryFrame=tileAtlasFrameOrdinal+(tileAtlasRecoveryTries?60:2);
}
static int batchSlot;
static bool tileAtlasPlacement;
static uint64_t tileAtlasDemandMisses, tileAtlasSeenMisses;
static int tilePreloadRoom=-1, tilePreloadOption=-1;
static unsigned tilePreloadBudget, tilePreloadCount;
static uint64_t tilePreloadStart;
static bool tilePreloadActive, tilePreloadStreaming;
static uint64_t tileAtlasFrameStart, tileAtlasProtectAfter;
static unsigned tilePreloadDrawBudget;
static TileAtlasLoad tilePreloadHints[4];
static unsigned tilePreloadHintCount;
static struct {bool valid;float matrix[32];int port[4];} tilePreloadViews[8];
static TileAtlasLoad tilePreloadLoads[64];
static unsigned tilePreloadGroup[64];
static void tileAtlasLockIndividual(void) {
    tileAtlasEnabled = tileAtlasRequested = false;
    if(bsProfileEnabled)bsProfile.textureCacheAtlas=false;
    tileAtlasPreferIndividual = true;
    tileAtlasRecoveryFrame = 0;
    compressedFullResolutionRetried = true;
}
static void tileAtlasInvalidateStage(void) {
    for(unsigned i=0;i<2;++i)tileAtlasShadows[i].atlas=-1;
}

static void tileAtlasReset(void) {
    tileAtlasInvalidateStage();tileAtlasShadowCurrent=0;tileAtlasShadowClock=0;
    for(unsigned i=0;i<2;++i)tileAtlasShadows[i].used=0;
    tileAtlasPreferIndividual=false;tileAtlasThrashFrames=0;
    tileAtlasPressureMisses=tileAtlasPressureEvictions=0;
    tilePressureIndividualMisses=0;
    compressedPressureFrames=compressedQuietFrames=0;
    compressedFullResolutionRetried=false;
    tileAtlasDemandMisses=tileAtlasSeenMisses=0;
    tilePreloadRoom=-1;tilePreloadOption=-1;
    tilePreloadBudget=tilePreloadCount=tilePreloadHintCount=tilePreloadDrawBudget=0;tilePreloadActive=false;
    tileAtlasFrameStart=tileAtlasProtectAfter=0;
    memset(tilePreloadViews,0,sizeof(tilePreloadViews));
    for (int i=0;i<TILE_ATLAS_COUNT;++i)
        if (tileAtlases[i].texture) {GLLegacyGLES1_prepareTextureUpdate();break;}
    for (int i=0;i<TILE_ATLAS_COUNT;++i)
        if (tileAtlases[i].texture) glDeleteTextures(1,&tileAtlases[i].texture);
    if (!tileAtlasEnabled)
        for (int i=0;i<TILE_CACHE_MAX_SLOTS;++i)
            if (tileSlots[i].texture) glDeleteTextures(1,&tileSlots[i].texture);
    memset(tileAtlases,0,sizeof(tileAtlases));
    const char* value=getenv("BUTTERSCOTCH_TILE_ATLAS");
    /* The menu launcher enables safe rebuilds; a direct launch can opt out. */
    tileAtlasEnabled=value && *value && strcmp(value,"0")!=0;
    tileAtlasRequested=tileAtlasEnabled;tileApplicationSurfaceReady=false;
    tileAtlasRecoveryTries=0;tileAtlasFrameOrdinal=tileAtlasRecoveryFrame=0;
    value=getenv("BUTTERSCOTCH_ATLAS_PLACEMENT");
    tileAtlasPlacement=value && *value && strcmp(value,"0")!=0;
    value=getenv("BUTTERSCOTCH_ATLAS_STREAMING");
    tilePreloadStreaming=value && *value && strcmp(value,"0")!=0;
    tileAtlasNoGrow=false;
    if(bsProfileEnabled && tileAtlasEnabled)
        fprintf(stderr,"PERF: safe tile atlases=on size=%u cells=%u GPU_cap_KiB=%u staging_KiB=%u fresh_objects=1\n",
                TILE_ATLAS_SIZE,TILE_ATLAS_CELLS,
                tileCacheSlotLimit*32u,
                (unsigned)(2u*sizeof(tileAtlasPixels)/1024u));
    if (bsProfileEnabled) {bsProfile.gpuAtlasTextures=0;bsProfile.textureCacheAtlas=tileAtlasEnabled;}
}

static bool tileReadPixels(int page,int x,int y,int clampS,int clampT) {
    GLES1TilePage* p=&tilePages[page];
    if(p->pakFailed)return false;
    tilePrepared.valid=false;
    bool cpuCached=tileCpuRead(p->revision,(unsigned)x,(unsigned)y,tilePixels);
    if(!cpuCached && p->pakEntries && !p->pak) {
        TilePakHeader h;TilePakEntry* entries=NULL;
        FILE* pak=tilePakOpen(p->pakPageId,&h,&entries);
        if(!pak || h.tw!=(uint32_t)p->width || h.th!=(uint32_t)p->height) {
            if(pak)fclose(pak);free(entries);p->pakFailed=true;
            if(bsProfileEnabled)++bsProfile.pakErrors;return false;
        }
        free(p->pakEntries);p->pakEntries=entries;p->pak=pak;tilePakTrimHandles(page);
    }
    long offset=p->offset+(long)(y*p->columns+x)*(long)sizeof(tilePixels);
    uint64_t start=BSProfile_start();
    bool cached=cpuCached;
    bool ok=cached,indexedPrepared=false;
    if(!ok) {
        ok=p->pak?tilePakRead(p->pak,p->pakPageId,&p->pakEntries[y*p->columns+x],tilePixels,&cached):
            (fseek(tileFile,offset,SEEK_SET)==0 && fread(tilePixels,1,sizeof(tilePixels),tileFile)==sizeof(tilePixels));
        indexedPrepared=ok && p->pak && tilePakReadIndexed && compressedFullResolutionLocked;
        // Cache the original wrap gutters; request-specific clamps follow.
        if(ok)tileCpuStore(p->revision,(unsigned)x,(unsigned)y,tilePixels);
    }
    BSProfile_end(BS_PERF_TILE_READ,start);
    if (!ok) {
        if(p->pak) {p->pakFailed=true;if(bsProfileEnabled)++bsProfile.pakErrors;}
        if (bsProfileEnabled) ++bsProfile.readErrors;
        if (tileErrors++<8) logWarn("GLES1: tile backing read failed\n");
        clearerr(p->pak?p->pak:tileFile); return false;
    }
    if (bsProfileEnabled) {
        if(!cached)bsProfile.readBytes+=p->pak?p->pakEntries[y*p->columns+x].length:sizeof(tilePixels);
        if(cached)++bsProfile.pakRamHits;
        if(p->pak)++bsProfile.pakTileReads;
    }
    int validW=p->width-x*GLES1_TILE_CORE, validH=p->height-y*GLES1_TILE_CORE;
    if (clampS) for (int row=0;row<GLES1_TILE_SIZE;++row) {
        uint16_t* r=tilePixels+row*GLES1_TILE_SIZE;
        if (x==0) r[0]=r[1];
        if (validW<=GLES1_TILE_CORE)
            for (int col=validW+1;col<GLES1_TILE_SIZE;++col) r[col]=r[validW];
    }
    if (clampT) {
        if (y==0) memcpy(tilePixels,tilePixels+GLES1_TILE_SIZE,GLES1_TILE_SIZE*sizeof(uint16_t));
        if (validH<=GLES1_TILE_CORE)
            for (int row=validH+1;row<GLES1_TILE_SIZE;++row)
                memcpy(tilePixels+row*GLES1_TILE_SIZE,tilePixels+validH*GLES1_TILE_SIZE,GLES1_TILE_SIZE*sizeof(uint16_t));
    }
    if(indexedPrepared) {
        tilePrepared.key=(TileCpuKey){p->revision,(unsigned)x,(unsigned)y,(unsigned)clampS,(unsigned)clampT};
        memcpy(tilePrepared.data,&tilePakScratch,sizeof(tilePakScratch));
        uint8_t* indices=(uint8_t*)(tilePrepared.data+256);
        if(clampS)for(int row=0;row<128;++row){uint8_t* q=indices+row*128;
            if(x==0)q[0]=q[1];if(validW<=126)for(int col=validW+1;col<128;++col)q[col]=q[validW];}
        if(clampT){if(y==0)memcpy(indices,indices+128,128);
            if(validH<=126)for(int row=validH+1;row<128;++row)memcpy(indices+row*128,indices+validH*128,128);}
        tilePrepared.valid=true;++tilePakPaletteReuses;
        tileCpuPaletteStore(&tilePrepared.key,tilePrepared.data);
    }
    return true;
}

static void tileAtlasDiscard(int index) {
    for(unsigned i=0;i<2;++i)if(tileAtlasShadows[i].atlas==index)tileAtlasShadows[i].atlas=-1;
    GLES1TileAtlas* atlas=&tileAtlases[index];
    if (atlas->texture) glDeleteTextures(1,&atlas->texture);
    memset(atlas,0,sizeof(*atlas));
    for (int cell=0;cell<TILE_ATLAS_CELLS;++cell) {
        int slot=index*TILE_ATLAS_CELLS+cell;
        if (tileSlots[slot].texture) {
            tileForgetSlot(slot);
            if(bsProfileEnabled) --bsProfile.residentTiles;
        }
        memset(&tileSlots[slot],0,sizeof(tileSlots[slot]));
    }
}

static bool tileAtlasStageGroup(int index,const TileAtlasLoad* loads,int count) {
    tileAtlasSelectShadow(index);
    int first=index*TILE_ATLAS_CELLS;
    bool reuse=tileAtlasStaged==index;
    tileAtlasStaged=-1; // A partial failed read must never publish a valid shadow.
    if(!reuse) {
        memset(tileAtlasPixels,0,sizeof(tileAtlasPixels));
        for(int cell=0;cell<TILE_ATLAS_CELLS;++cell)
            tileAtlasStageAlpha[cell]=(GLES1AlphaCoverage){.clear=UINT64_MAX};
    }
    if(bsProfileEnabled) {if(reuse)++bsProfile.atlasStageHits;else ++bsProfile.atlasStageMisses;}
    for(int cell=0;cell<TILE_ATLAS_CELLS;++cell) {
        const TileAtlasLoad* load=NULL;
        for(int j=0;j<count;++j)if(loads[j].slot==first+cell){load=&loads[j];break;}
        GLES1TileSlot* resident=&tileSlots[first+cell];
        if(load) {
            if(!tileReadPixels(load->page,load->x,load->y,load->clampS,load->clampT)) return false;
        } else {
            if(reuse || !resident->texture) continue;
            if(!tileReadPixels(resident->page,resident->x,resident->y,
                               resident->clampS,resident->clampT)) return false;
        }
        tileAtlasStageAlpha[cell]=gles1AlphaCoverage(tilePixels);
        int dx=(cell%TILE_ATLAS_AXIS)*GLES1_TILE_SIZE;
        int dy=(cell/TILE_ATLAS_AXIS)*GLES1_TILE_SIZE;
        for(int row=0;row<GLES1_TILE_SIZE;++row)
            memcpy(tileAtlasPixels+(dy+row)*TILE_ATLAS_SIZE+dx,
                   tilePixels+row*GLES1_TILE_SIZE,GLES1_TILE_SIZE*sizeof(uint16_t));
    }
    tileAtlasStaged=index;
    return true;
}

static bool tileAtlasStage(int slot,int page,int x,int y,int clampS,int clampT) {
    TileAtlasLoad load={slot,page,x,y,clampS,clampT};
    return tileAtlasStageGroup(slot/TILE_ATLAS_CELLS,&load,1);
}

static bool tileAtlasReplace(int index) {
    GLES1TileAtlas* atlas=&tileAtlases[index];
    bool replacing=atlas->texture!=0;
    /* Submit copied client vertices and retire driver references BEFORE deleting
     * their texture. Delete first to keep peak GPU atlas storage within 6 MiB. */
    if(replacing)GLLegacyGLES1_prepareTextureUpdate();
    else GLLegacyGLES1_flush(); // A fresh object has no GPU references to retire.
    tileClearPriorErrors();
    if(atlas->texture) glDeleteTextures(1,&atlas->texture);
    GLuint texture=0;glGenTextures(1,&texture);
    size_t uploadedBytes = 0;
    GLenum error;
    if (texture) {
        gles1RawBindTexture(GL_TEXTURE_2D, texture);
        error = uploadTileImage(TILE_ATLAS_SIZE, tileAtlasPixels, &uploadedBytes);
    } else {
        error = glGetError();
    }
    if (bsProfileEnabled) {
        ++bsProfile.uploads;
        bsProfile.uploadBytes += uploadedBytes;
    }
    if(!texture || error!=GL_NO_ERROR) {
        if(texture) glDeleteTextures(1,&texture);
        /* The retired object is gone; invalidate EVERY cell referencing it.
         * Never leave neighbors mapped to a deleted/reused GL name. */
        atlas->texture=0;
        tileAtlasDiscard(index);
        if(bsProfileEnabled) {
            ++bsProfile.atlasAllocationFailures;
            if(replacing) --bsProfile.gpuAtlasTextures;
        }
        tileReportUploadError("safe atlas",error,TILE_ATLAS_SIZE,TILE_ATLAS_SIZE,texture);
        tileAtlasNoGrow=true;tileAtlasScheduleRecovery();
        return false;
    }
    *atlas=(GLES1TileAtlas){.texture=texture};
    memcpy(atlas->alpha,tileAtlasStageAlpha,sizeof(atlas->alpha));
    for(int cell=0;cell<TILE_ATLAS_CELLS;++cell) {
        GLES1TileSlot* resident=&tileSlots[index*TILE_ATLAS_CELLS+cell];
        if(resident->texture) resident->texture=texture;
    }
    gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    if(bsProfileEnabled && !replacing) ++bsProfile.gpuAtlasTextures;
    return true;
}

static GLuint tileBindIndividual(int page,int x,int y,int clampS,int clampT);
static int tileAtlasEmptySlot(int page,int x,int y,int needed) {
    int best=-1,bestScore=INT_MIN,fresh=-1,small=-1;
    for(int index=0;index<TILE_ATLAS_COUNT;++index) {
        int empty=-1,freeCount=0,matches=0,distance=INT_MAX;
        for(int cell=0;cell<TILE_ATLAS_CELLS;++cell) {
            int slot=index*TILE_ATLAS_CELLS+cell;GLES1TileSlot* s=&tileSlots[slot];
            if(!s->texture) {if(empty<0)empty=slot;++freeCount;continue;}
            if(s->page==page) {
                ++matches;int d=abs(s->x-x)+abs(s->y-y);if(d<distance)distance=d;
            }
        }
        if(empty<0)continue;
        if(!tileAtlases[index].texture) {if(!tileAtlasNoGrow && tileAtlasImageCount()<tileCacheSlotLimit/TILE_ATLAS_CELLS && fresh<0)fresh=empty;continue;}
        if(tileAtlasPlacement && freeCount<needed) {if(small<0)small=empty;continue;}
        int score=tileAtlasPlacement && matches?matches*65536-distance:0;
        if(best<0 || score>bestScore) {best=empty;bestScore=score;}
    }
    int result=best>=0?best:fresh>=0?fresh:small;
    if(result<0&&tileMemoryMaybeGrow())return tileAtlasEmptySlot(page,x,y,needed);
    return result;
}

static GLuint tileBindAtlas(int page,int x,int y,int clampS,int clampT) {
    GLES1TilePage* p=&tilePages[page];
    size_t key=(size_t)(y*p->columns+x)*4+clampS+clampT*2;
    int slot=p->slots[key]-1;
    if (bsProfileEnabled) {
        if(slot<0) ++bsProfile.tileMisses; else ++bsProfile.tileHits;
    }
    if (slot<0) {
        ++tileAtlasDemandMisses;
        bool ready=false;
        for(int attempt=0;attempt<2 && !ready;++attempt) {
            int oldest=-1;
            for(int i=0;i<TILE_CACHE_MAX_SLOTS;++i) {
                if(tileSlots[i].texture && (oldest<0 || tileSlots[i].used<tileSlots[oldest].used))oldest=i;
            }
            slot=tileAtlasEmptySlot(page,x,y,1);if(slot<0)slot=oldest;
            if(slot<0) {
                tileAtlasEnabled=false;tileAtlasScheduleRecovery();
                if(bsProfileEnabled)bsProfile.textureCacheAtlas=false;
                logWarn("GLES1: safe atlas allocation unavailable; using full-resolution individual tiles\n");
                if(bsProfileEnabled) --bsProfile.tileMisses;
                return tileBindIndividual(page,x,y,clampS,clampT);
            }
            // Finish ALL reads before changing live GPU objects or cache keys.
            if(!tileAtlasStage(slot,page,x,y,clampS,clampT)) return 0;
            uint64_t uploadStart=BSProfile_start();
            ready=tileAtlasReplace(slot/TILE_ATLAS_CELLS);
            BSProfile_end(BS_PERF_TILE_UPLOAD,uploadStart);
        }
        if(!ready) return 0;
        GLES1TileSlot* s=&tileSlots[slot];
        bool fresh=!s->texture;
        tileForgetSlot(slot);
        GLES1TileAtlas* atlas=&tileAtlases[slot/TILE_ATLAS_CELLS];
        s->texture=atlas->texture; s->page=page;s->x=x;s->y=y;s->clampS=clampS;s->clampT=clampT;
        p->slots[key]=(int16_t)(slot+1);
        if(bsProfileEnabled && fresh) ++bsProfile.residentTiles;
    }
    GLES1TileSlot* s=&tileSlots[slot];
    GLES1TileAtlas* atlas=&tileAtlases[slot/TILE_ATLAS_CELLS];
    GLint minFilter=(p->minFilter==GL_NEAREST || p->minFilter==GL_NEAREST_MIPMAP_NEAREST ||
                     p->minFilter==GL_NEAREST_MIPMAP_LINEAR)?GL_NEAREST:GL_LINEAR;
    if(atlas->minFilter!=minFilter || atlas->magFilter!=p->magFilter)gles1RawBindTexture(GL_TEXTURE_2D,atlas->texture);
    if(atlas->minFilter!=minFilter) gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,minFilter);
    if(atlas->magFilter!=p->magFilter) gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,p->magFilter);
    atlas->minFilter=minFilter;atlas->magFilter=p->magFilter;
    s->used=++tileClock;
    return atlas->texture;
}

static GLES1Vertex tileAtlasRemap(GLES1Vertex vertex,int slot) {
    if(tileSharedEnabled)return tileSharedRemap(vertex,slot);
    if(tileAtlasEnabled) {
        int cell=slot%TILE_ATLAS_CELLS;
        vertex.u=(vertex.u+(cell%TILE_ATLAS_AXIS))/TILE_ATLAS_AXIS;
        vertex.v=(vertex.v+(cell/TILE_ATLAS_AXIS))/TILE_ATLAS_AXIS;
    }
    return vertex;
}

/* Required, visible groups may replace cells unused since the previous frame.
 * Current/previous-frame cells and resident keys in the group stay protected.
 * Animation hints only occupy free cells in an upload already required. */
static bool tilePreloadSlotAvailable(int slot) {
    if(!tileAtlases[slot/TILE_ATLAS_CELLS].texture &&
       tileAtlasImageCount()>=tileCacheSlotLimit/TILE_ATLAS_CELLS)return false;
    return !tileSlots[slot].texture ||
        (tilePreloadStreaming && tileSlots[slot].used<=tileAtlasProtectAfter);
}

static int tilePreloadSelectAtlas(int page,int x,int y,int needed) {
    int empty=tileAtlasEmptySlot(page,x,y,needed);
    if(!tilePreloadStreaming)return empty;
    if(empty>=0) {
        int available=0,index=empty/TILE_ATLAS_CELLS;
        for(int cell=0;cell<TILE_ATLAS_CELLS;++cell)
            available+=tilePreloadSlotAvailable(index*TILE_ATLAS_CELLS+cell);
        if(available>=needed || !tileAtlases[index].texture)return empty;
    }
    int best=empty,bestCount=0,bestMatches=-1;
    uint64_t bestAge=UINT64_MAX;
    for(int index=0;index<TILE_ATLAS_COUNT;++index) {
        if(!tileAtlases[index].texture)continue;
        int available=0,first=-1,matches=0;uint64_t ages[TILE_ATLAS_CELLS];
        for(int cell=0;cell<TILE_ATLAS_CELLS;++cell) {
            int slot=index*TILE_ATLAS_CELLS+cell;GLES1TileSlot* s=&tileSlots[slot];
            if(s->texture && s->page==page)++matches;
            if(!tilePreloadSlotAvailable(slot))continue;
            int at=available++;
            while(at>0 && ages[at-1]>s->used){ages[at]=ages[at-1];--at;}
            ages[at]=s->used;if(first<0)first=slot;
        }
        if(!available)continue;
        // Compare the newest victim needed by the group. One ancient cell
        // must not make fifteen recently reused animation cells look cheap.
        uint64_t age=ages[(needed<available?needed:available)-1];
        int fit=available>=needed,oldFit=bestCount>=needed;
        if(best<0 || fit>oldFit || (fit==oldFit &&
           (age<bestAge || (age==bestAge && tileAtlasPlacement && matches>bestMatches)))) {
            best=first;bestCount=available;bestMatches=matches;bestAge=age;
        }
    }
    return best;
}

void GLLegacyGLES1_preloadView(int view,const float* model,const float* projection,
                              int x,int y,int w,int h) {
    if(!tilePreloadStreaming || view<0 || view>=8)return;
    int port[4]={x,y,w,h};
    if(!tilePreloadViews[view].valid ||
       memcmp(tilePreloadViews[view].matrix,model,16*sizeof(float)) ||
       memcmp(tilePreloadViews[view].matrix+16,projection,16*sizeof(float)) ||
       memcmp(tilePreloadViews[view].port,port,sizeof(port))) {
        tilePreloadBudget=256;
        if(bsProfileEnabled)++bsProfile.atlasCameraChanges;
    }
    tilePreloadViews[view].valid=true;
    memcpy(tilePreloadViews[view].matrix,model,16*sizeof(float));
    memcpy(tilePreloadViews[view].matrix+16,projection,16*sizeof(float));
    memcpy(tilePreloadViews[view].port,port,sizeof(port));
}
/* Caller has retired queued and in-flight draws and is in individual mode. */
static void tileReleaseIndividualImages(void) {
    if(tileSharedEnabled){tileSharedReleaseAll();return;}
    for (int slot = 0; slot < TILE_CACHE_MAX_SLOTS; ++slot) {
        GLES1TileSlot* entry = &tileSlots[slot];
        if (!entry->texture) continue;
        tileForgetSlot(slot);
        glDeleteTextures(1, &entry->texture);
        if (bsProfileEnabled) --bsProfile.residentTiles;
    }
    memset(tileSlots, 0, sizeof(tileSlots));
}

static void tileRestoreCompressedResolution(int room) {
    if (compressedResolutionLocked) return;
    GLLegacyGLES1_prepareTextureUpdate();
    tileReleaseIndividualImages();
    compressedHalfResolution = false;
    if (bsProfileEnabled) bsProfile.textureTileSide = GLES1_TILE_SIZE;
    compressedPressureFrames = compressedQuietFrames = 0;
    tileCacheNoGrow = false;
    tileRecoveryAfterFrame = 0;
    tileGeometryReset();
    fprintf(stderr, "GLES1: full-resolution compressed tiles restored in room %d\n", room);
}

static void tileUpdateCompressedResolution(int room, uint64_t misses, uint64_t evictions) {
    if(compressedFullResolutionLocked) {
        // RAM/GPU pressure still trims residency and retries allocations, but
        // it must never reduce another game's texel resolution.
        compressedPressureFrames = compressedQuietFrames = 0;
        return;
    }
    if (compressedResolutionLocked) {
        compressedHalfResolution = true;
        compressedPressureFrames = compressedQuietFrames = 0;
        compressedFullResolutionRetried = true;
        return;
    }
    bool roomChanged = room != tilePreloadRoom;
    if (roomChanged) {
        if (compressedHalfResolution && !tileMemory.pressure && GLES1_MEMORY_NOW()>=tileMemory.gpuRetryAfterMs) tileRestoreCompressedResolution(room);
        compressedPressureFrames = compressedQuietFrames = 0;
        compressedFullResolutionRetried = false;
        return;
    }
    if (!tileApplicationSurfaceReady) {
        compressedPressureFrames = compressedQuietFrames = 0;
        return;
    }
    bool pressured = (misses >= 32 && evictions >= 16) || tileMemory.criticalSamples>=2 || tileMemory.oom;
    if (compressedHalfResolution) {
        if (misses <= 2 && evictions == 0 && !tileMemory.pressure && GLES1_MEMORY_NOW()>=tileMemory.gpuRetryAfterMs) ++compressedQuietFrames;
        else compressedQuietFrames = 0;
        if (compressedQuietFrames >= 120 && !compressedFullResolutionRetried) {
            tileRestoreCompressedResolution(room);
            compressedFullResolutionRetried = true;
        }
        return;
    }
    if (pressured) ++compressedPressureFrames;
    else compressedPressureFrames = 0;
    if (compressedPressureFrames < 2) return;

    compressedHalfResolution = true;
    if (bsProfileEnabled) bsProfile.textureTileSide = GLES1_TILE_SIZE / 2;
    compressedPressureFrames = compressedQuietFrames = 0;
    tileAtlasPreferIndividual = true;
    tileAtlasRecoveryFrame = 0;
    tileCacheNoGrow = false;
    tileRecoveryAfterFrame = 0;
    if (tileAtlasEnabled) {
        tileAtlasThrashFrames = 2;
    } else {
        GLLegacyGLES1_prepareTextureUpdate();
        tileReleaseIndividualImages();
        tileGeometryReset();
    }
    tileMemory.oom=false;
    fprintf(stderr, "GLES1: sustained texture thrashing in room %d; compressed tiles now 64x64\n", room);
}

static void tileMemoryFrame(void) {
    tileMemoryPoll();
    fullSharingRecoveryFrame();
    if(((tileSharedEnabled && !tileFullSharing) || tileAtlasEnabled || !tileMemory.gpuProbePending) &&
       tileMemory.retryPending&&tileMemory.valid&&!tileMemory.pressure&&tileMemory.healthy>=3&&
       GLES1_MEMORY_NOW()>=tileMemory.gpuRetryAfterMs&&GLES1_MEMORY_NOW()>=tileMemory.ramGrowAfterMs) {
        tileMemory.retryPending=tileMemory.oom=tileMemory.gpuProbePending=false;
        tileCacheNoGrow=tileAtlasNoGrow=false;
    }
    if(!tileMemory.trim||tileBatchCount)return;
    bool retired=false;
    if(tileAtlasEnabled) {
        while(tileAtlasImageCount()>tileCacheSlotLimit/TILE_ATLAS_CELLS) {
            int victim=-1;uint64_t oldest=UINT64_MAX;
            for(unsigned i=0;i<TILE_ATLAS_COUNT;++i)if(tileAtlases[i].texture) {
                uint64_t newest=0;
                for(unsigned c=0;c<TILE_ATLAS_CELLS;++c)if(tileSlots[i*TILE_ATLAS_CELLS+c].texture&&tileSlots[i*TILE_ATLAS_CELLS+c].used>newest)newest=tileSlots[i*TILE_ATLAS_CELLS+c].used;
                if(victim<0||newest<oldest){victim=i;oldest=newest;}
            }
            if(victim<0)break;
            if(!retired){GLLegacyGLES1_prepareTextureUpdate();retired=true;}
            tileAtlasDiscard(victim);if(bsProfileEnabled)--bsProfile.gpuAtlasTextures;
        }
    } else {
        while(tileResidentCount(0)>tileCacheSlotLimit) {
            int victim=-1;
            for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i)if(tileSlots[i].texture&&(victim<0||tileSlots[i].used<tileSlots[victim].used))victim=i;
            if(victim<0)break;
            if(!retired){GLLegacyGLES1_prepareTextureUpdate();retired=true;}
            if(tileSharedEnabled){tileSharedDiscardSlot(victim);continue;}
            GLES1TileSlot* slot=&tileSlots[victim];tileForgetSlot(victim);
            glDeleteTextures(1,&slot->texture);memset(slot,0,sizeof(*slot));
            if(bsProfileEnabled)--bsProfile.residentTiles;
        }
    }
    tileMemory.trim=false;
}

void GLLegacyGLES1_preloadFrame(int room) {
    tileMemoryRoom(room);tileMemoryFrame();
    tileCpuUpdate(tileMemory.checkedMs,tileMemory.valid,tileMemory.rssKiB,
        tileMemory.availableKiB,tileMemory.healthy,tileMemory.pressure);
    if(bsProfileEnabled) {
        uint64_t now=GLES1_MEMORY_NOW();
        bsProfile.cacheLimitSlots=tileCacheSlotLimit;bsProfile.cacheNoGrow=tileCacheNoGrow;
        bsProfile.cacheProbePending=tileMemory.gpuProbePending;
        bsProfile.cacheProbeDelayMs=tileMemory.gpuProbePending && tileMemory.gpuProbeAfterMs>now?tileMemory.gpuProbeAfterMs-now:0;
        bsProfile.cacheOomTotal=tileMemory.gpuOomTotal;bsProfile.cacheProbeAttempts=tileMemory.gpuProbeAttempts;
        bsProfile.cacheProbeSuccesses=tileMemory.gpuProbeSuccesses;
        bsProfile.cacheRamValid=tileMemory.valid;bsProfile.cacheRamPressure=tileMemory.pressure;
        bsProfile.cacheRamAvailableKiB=tileMemory.availableKiB;
        bsProfile.cacheFootprintKnown=tileMemoryNativeFootprint(tileResidentCount(0),&bsProfile.cacheNativePixelBytes);
        bsProfile.cacheExternalBytes=tileMemory.externalBytes;
        bsProfile.cpuTextureBytes=tileCpu.bytes;bsProfile.cpuTextureLimit=tileCpu.limit;
        bsProfile.cpuTextureMaximum=tileCpu.maximum;bsProfile.cpuTextureHits=tileCpu.hits;
        bsProfile.cpuTextureMisses=tileCpu.misses;bsProfile.cpuPaletteHits=tileCpu.paletteHits;
        bsProfile.cpuPakPalettes=tilePakPaletteReuses;
        bsProfile.cpuPaletteMisses=tileCpu.paletteMisses;bsProfile.cpuTextureGrows=tileCpu.grows;
        bsProfile.cpuTextureTrims=tileCpu.trims;bsProfile.cpuTextureAllocationFailures=tileCpu.allocationFailures;
    }
    tileAdmissionRoom(room);
    tileAssetFrame();++tileAtlasFrameOrdinal;
    uint64_t frameMisses=tileAtlasDemandMisses-tileAtlasPressureMisses;
    uint64_t frameEvictions=tileEvictionSerial-tileAtlasPressureEvictions;
    /* Full-atlas rebuilding is a poor streaming path when the working set
     * repeatedly exceeds residency. Observe two complete pressured frames;
     * cold filling without eviction and healthy warm scenes do not qualify.
     * Switch once per run, before drawing, and latch out automatic promotion. */
    if(tileAtlasEnabled && tileApplicationSurfaceReady && frameMisses>=32 && frameEvictions>=16)
        ++tileAtlasThrashFrames;
    else tileAtlasThrashFrames=0;
    if (compressedTileUploads && !tileBatchCount) {
        uint64_t individualMisses = tileIndividualMissSerial - tilePressureIndividualMisses;
        tileUpdateCompressedResolution(room, frameMisses + individualMisses, frameEvictions);
    }
    if(tileAtlasThrashFrames>=2 && !tileBatchCount) {
        unsigned resident=0;for(int slot=0;slot<TILE_CACHE_MAX_SLOTS;++slot)if(tileSlots[slot].texture)++resident;
        GLLegacyGLES1_prepareTextureUpdate();
        for(int index=0;index<TILE_ATLAS_COUNT;++index)if(tileAtlases[index].texture) {
            tileAtlasDiscard(index);
            if(bsProfileEnabled)--bsProfile.gpuAtlasTextures;
        }
        tileAtlasEnabled=false;tileAtlasPreferIndividual=true;tileAtlasRecoveryFrame=0;
        tileCacheNoGrow=false;tileRecoveryAfterFrame=0;
        tileAtlasInvalidateStage();tileGeometryReset();tileAtlasThrashFrames=0;
        if(bsProfileEnabled){++bsProfile.atlasPressureFallbacks;bsProfile.textureCacheAtlas=false;}
        fprintf(stderr,"GLES1: persistent atlas streaming pressure; using individual tiles (resident=%u misses=%llu evictions=%llu)\n",
                resident,(unsigned long long)frameMisses,(unsigned long long)frameEvictions);
    }
    /* Do not discard an existing streaming individual cache just to repeat
     * the startup atlas experiment. Keep its names/keys and permit one fresh
     * capacity probe now that the application FBO has become usable. */
    if(!tileAtlasEnabled && tileAtlasRecoveryFrame && tileApplicationSurfaceReady && frameEvictions>=16) {
        tileAtlasPreferIndividual=true;tileAtlasRecoveryFrame=0;tileCacheNoGrow=false;
        if(bsProfileEnabled)++bsProfile.atlasPressureFallbacks;
        fprintf(stderr,"GLES1: retaining individual tile cache under streaming pressure; atlas promotion cancelled\n");
    }
    /* Retry a startup allocation limit only at a frame boundary after a valid
     * application FBO exists. Two attempts per run, with backoff; successful
     * warm caches never enter this path. Never mix individual/atlas UV spaces. */
    if(tileApplicationSurfaceReady && tileAtlasRecoveryFrame && tileAtlasFrameOrdinal>=tileAtlasRecoveryFrame && !tileBatchCount) {
        tileAtlasRecoveryFrame=0;++tileAtlasRecoveryTries;
        if(bsProfileEnabled)++bsProfile.atlasRecoveryAttempts;
        GLLegacyGLES1_prepareTextureUpdate();
        if(!tileAtlasEnabled) {
            tileReleaseIndividualImages();
            memset(tileAtlases,0,sizeof(tileAtlases));tileAtlasInvalidateStage();
            tileGeometryReset();tileAtlasEnabled=true;
            if(bsProfileEnabled){++bsProfile.atlasFallbackResets;bsProfile.textureCacheAtlas=true;}
        }
        tileAtlasNoGrow=tileCacheNoGrow=false;
        fprintf(stderr,"GLES1: retrying shared atlas allocation after framebuffer recovery (attempt=%u/2)\n",tileAtlasRecoveryTries);
    }
    tilePreloadBudget=(room!=tilePreloadRoom || tileAtlasSeenMisses!=tileAtlasDemandMisses)?256:0;
    tileAtlasProtectAfter=room!=tilePreloadRoom?tileClock:tileAtlasFrameStart;
    tileAtlasFrameStart=tileClock;
    tilePreloadDrawBudget=64;
    tilePreloadRoom=room;tileAtlasSeenMisses=tileAtlasDemandMisses;
    tileAtlasPressureMisses=tileAtlasDemandMisses;tileAtlasPressureEvictions=tileEvictionSerial;
    tilePressureIndividualMisses=tileIndividualMissSerial;
}

bool GLLegacyGLES1_preloadBegin(void) {
    if(tilePreloadOption<0) {
        const char* value=getenv("BUTTERSCOTCH_ATLAS_PRELOAD");
        tilePreloadOption=value && *value && strcmp(value,"0")!=0;
    }
    if(!tilePreloadOption || !tileAtlasEnabled || !tilePreloadBudget || tilePreloadActive || tileBatchCount) return false;
    bool empty=false;
    for(int i=0;i<TILE_CACHE_MAX_SLOTS;++i)
        if(tilePreloadSlotAvailable(i) && (!tileAtlasNoGrow || tileAtlases[i/TILE_ATLAS_CELLS].texture)) {empty=true;break;}
    if(!empty) return false;
    tilePreloadCount=tilePreloadHintCount=0;tilePreloadActive=true;tilePreloadStart=BSProfile_start();return true;
}

/* UVs address POT virtual pages. Convert to integer pixel bounds before the
 * 126px cell division: -ffast-math's reciprocal multiply can otherwise turn an
 * exact boundary such as 1512/126 into 11.999999 and request an extra row. */
static int tilePreloadFirst(float uv,int pixels) {return (int)(uv*pixels)/GLES1_TILE_CORE;}
static int tilePreloadLimit(float uv,int pixels) {return ((int)ceilf(uv*pixels)+GLES1_TILE_CORE-1)/GLES1_TILE_CORE;}

void GLLegacyGLES1_preloadRect(GLuint logical,float u0,float v0,float u1,float v1) {
    if(!tilePreloadActive || !tilePreloadBudget) return;
    unsigned group=tilePreloadBudget--;
    int page=tileFindPage(logical);if(page<0) return;
    if(!isfinite(u0)||!isfinite(v0)||!isfinite(u1)||!isfinite(v1)) return;
    float left=fminf(u0,u1),right=fmaxf(u0,u1),top=fminf(v0,v1),bottom=fmaxf(v0,v1);
    // Repeat/mirror excursions and degenerate rectangles use normal drawing.
    if(left<0 || top<0 || right>1 || bottom>1 || left>=right || top>=bottom) return;
    GLES1TilePage* p=&tilePages[page];
    int x0=tilePreloadFirst(left,p->width),y0=tilePreloadFirst(top,p->height);
    int x1=tilePreloadLimit(right,p->width),y1=tilePreloadLimit(bottom,p->height);
    if((x1-x0)*(y1-y0)>16) {if(bsProfileEnabled)++bsProfile.atlasPreloadSkipped;return;}
    int cs=p->wrapS!=GL_REPEAT,ct=p->wrapT!=GL_REPEAT;
    for(int y=y0;y<y1;++y)for(int x=x0;x<x1;++x) {
        int resident=p->slots[(y*p->columns+x)*4+cs+ct*2]-1;
        if(resident>=0) {
            if(tilePreloadStreaming)tileSlots[resident].used=++tileClock;
            continue;
        }
        bool duplicate=false;
        for(unsigned j=0;j<tilePreloadCount;++j) {
            TileAtlasLoad* r=&tilePreloadLoads[j];
            if(r->page==page && r->x==x && r->y==y && r->clampS==cs && r->clampT==ct){duplicate=true;break;}
        }
        if(duplicate) continue;
        if(tilePreloadCount==64) {if(bsProfileEnabled)++bsProfile.atlasPreloadSkipped;return;}
        tilePreloadGroup[tilePreloadCount]=group;
        tilePreloadLoads[tilePreloadCount++]=(TileAtlasLoad){-1,page,x,y,cs,ct};
    }
}

void GLLegacyGLES1_preloadEnd(void) {
    if(!tilePreloadActive) return;
    tilePreloadActive=false;
    unsigned next=0;
    while(next<tilePreloadCount) {
            unsigned seed=0;while(seed<tilePreloadCount && tilePreloadLoads[seed].slot!=-1)++seed;
            if(seed==tilePreloadCount)break;
            TileAtlasLoad first=tilePreloadLoads[seed];
            int needed=0;
            for(unsigned j=seed;j<tilePreloadCount && tilePreloadGroup[j]==tilePreloadGroup[seed];++j)
                if(tilePreloadLoads[j].slot==-1)++needed;
            int empty=tilePreloadSelectAtlas(first.page,first.x,first.y,needed);
            if(empty<0){if(bsProfileEnabled)++bsProfile.atlasProtectedGroups;break;}
            int index=empty/TILE_ATLAS_CELLS;
            int remaining=0;for(int cell=0;cell<16;++cell)remaining+=tilePreloadSlotAvailable(index*16+cell);
            TileAtlasLoad loads[16];int count=0;unsigned lastGroup=tilePreloadGroup[seed];
            for(int cell=0;cell<16 && next<tilePreloadCount;++cell) {
                int slot=-1;
                for(int c=0;c<16;++c) {
                    int candidate=index*16+c;if(!tilePreloadSlotAvailable(candidate))continue;
                    bool assigned=false;for(int j=0;j<count;++j)if(loads[j].slot==candidate)assigned=true;
                    if(assigned)continue;
                    if(slot<0 || (!tileSlots[candidate].texture && tileSlots[slot].texture) ||
                       ((!tileSlots[candidate].texture==!tileSlots[slot].texture) && tileSlots[candidate].used<tileSlots[slot].used))slot=candidate;
                }
                if(slot<0)break;
                int pick=-1;
                for(unsigned j=0;j<tilePreloadCount;++j) {
                    TileAtlasLoad* r=&tilePreloadLoads[j];if(r->slot!=-1)continue;
                    pick=(int)j;break;
                }
                if(pick<0)break;
                if(tileAtlasPlacement && count && tilePreloadGroup[pick]!=lastGroup) {
                    int groupSize=0;
                    for(unsigned j=(unsigned)pick;j<tilePreloadCount && tilePreloadGroup[j]==tilePreloadGroup[pick];++j)
                        if(tilePreloadLoads[j].slot==-1)++groupSize;
                    if(groupSize>remaining-count)break;
                }
                lastGroup=tilePreloadGroup[pick];
                loads[count]=tilePreloadLoads[pick];loads[count++].slot=slot;
                tilePreloadLoads[pick].slot=-2;++next;
            }
            if(!count) continue;
            int requiredCount=count;
            // A future frame never evicts or causes a second upload. Give all
            // required keys priority; use only otherwise empty physical cells.
            if(next==tilePreloadCount)for(unsigned hint=0;hint<tilePreloadHintCount && count<16;++hint) {
                TileAtlasLoad r=tilePreloadHints[hint];GLES1TilePage* p=&tilePages[r.page];
                if(p->slots[(r.y*p->columns+r.x)*4+r.clampS+r.clampT*2])continue;
                bool duplicate=false;for(int j=0;j<count;++j)
                    if(loads[j].page==r.page && loads[j].x==r.x && loads[j].y==r.y &&
                       loads[j].clampS==r.clampS && loads[j].clampT==r.clampT)duplicate=true;
                if(duplicate)continue;
                for(int cell=0;cell<16;++cell) {
                    int slot=index*16+cell;if(tileSlots[slot].texture)continue;
                    bool used=false;for(int j=0;j<count;++j)if(loads[j].slot==slot)used=true;
                    if(!used){r.slot=slot;loads[count++]=r;break;}
                }
            }
            if(!tileAtlasStageGroup(index,loads,count)) {
                if(bsProfileEnabled)bsProfile.atlasPreloadSkipped+=count;
                goto done;
            }
            uint64_t start=BSProfile_start();bool ok=tileAtlasReplace(index);
            BSProfile_end(BS_PERF_TILE_UPLOAD,start);
            if(!ok) {if(bsProfileEnabled)bsProfile.atlasPreloadSkipped+=count;goto done;}
            for(int j=0;j<count;++j) {
                TileAtlasLoad* r=&loads[j];GLES1TileSlot* s=&tileSlots[r->slot];
                bool fresh=!s->texture;tileForgetSlot(r->slot);
                if(bsProfileEnabled && !fresh)++bsProfile.atlasStreamEvictions;
                *s=(GLES1TileSlot){.texture=tileAtlases[index].texture,.page=r->page,.x=r->x,.y=r->y,
                    .clampS=r->clampS,.clampT=r->clampT,.used=++tileClock};
                GLES1TilePage* p=&tilePages[r->page];
                p->slots[(r->y*p->columns+r->x)*4+r->clampS+r->clampT*2]=(int16_t)(r->slot+1);
                if(bsProfileEnabled) {
                    if(fresh)++bsProfile.residentTiles;
                    ++bsProfile.atlasPreloadCells;
                    if(j>=requiredCount)++bsProfile.atlasAnimationCells;
                }
            }
            if(bsProfileEnabled)++bsProfile.atlasPreloadGroups;
        }
done:
    if(bsProfileEnabled)bsProfile.atlasPreloadSkipped+=tilePreloadCount-next;
    tilePreloadCount=0;
    gles1RawBindTexture(GL_TEXTURE_2D,logicalTexture);
    BSProfile_end(BS_PERF_PRELOAD,tilePreloadStart);
}

bool GLLegacyGLES1_preloadDrawBegin(GLuint logical,float u0,float v0,float u1,float v1) {
    if(tilePreloadStreaming) {
        if(!tilePreloadDrawBudget || tilePreloadActive || tileBatchCount)return false;
        int page=tileFindPage(logical);if(page<0)return false;
        if(!isfinite(u0)||!isfinite(v0)||!isfinite(u1)||!isfinite(v1))return false;
        float l=fminf(u0,u1),r=fmaxf(u0,u1),t=fminf(v0,v1),b=fmaxf(v0,v1);
        if(l<0 || t<0 || r>1 || b>1 || l>=r || t>=b)return false;
        GLES1TilePage* p=&tilePages[page];
        int x0=tilePreloadFirst(l,p->width),x1=tilePreloadLimit(r,p->width);
        int y0=tilePreloadFirst(t,p->height),y1=tilePreloadLimit(b,p->height);
        if((x1-x0)*(y1-y0)>16)return false;
        int cs=p->wrapS!=GL_REPEAT,ct=p->wrapT!=GL_REPEAT;bool missing=false;
        for(int y=y0;y<y1 && !missing;++y)for(int x=x0;x<x1;++x)
            if(!p->slots[(y*p->columns+x)*4+cs+ct*2]){missing=true;break;}
        if(!missing)return false;
        --tilePreloadDrawBudget;
        if(!tilePreloadBudget)tilePreloadBudget=1;
    }
    if(!GLLegacyGLES1_preloadBegin())return false;
    GLLegacyGLES1_preloadRect(logical,u0,v0,u1,v1);
    if(!tilePreloadCount){GLLegacyGLES1_preloadEnd();return false;}
    return true;
}

void GLLegacyGLES1_preloadHintRect(GLuint logical,float u0,float v0,float u1,float v1) {
    if(!tilePreloadActive || !tilePreloadStreaming || !tilePreloadCount)return;
    int page=tileFindPage(logical);if(page<0)return;
    if(!isfinite(u0)||!isfinite(v0)||!isfinite(u1)||!isfinite(v1) ||
       u0<0 || v0<0 || u1>1 || v1>1 || u0>=u1 || v0>=v1)return;
    GLES1TilePage* p=&tilePages[page];int cs=p->wrapS!=GL_REPEAT,ct=p->wrapT!=GL_REPEAT;
    int x0=tilePreloadFirst(u0,p->width),x1=tilePreloadLimit(u1,p->width);
    int y0=tilePreloadFirst(v0,p->height),y1=tilePreloadLimit(v1,p->height);
    if((x1-x0)*(y1-y0)>4)return;
    for(int y=y0;y<y1;++y)for(int x=x0;x<x1 && tilePreloadHintCount<4;++x)
        if(!p->slots[(y*p->columns+x)*4+cs+ct*2])
            tilePreloadHints[tilePreloadHintCount++]=(TileAtlasLoad){-1,page,x,y,cs,ct};
}

void GLLegacyGLES1_preloadDrawRect(GLuint logical,float u0,float v0,float u1,float v1) {
    if(GLLegacyGLES1_preloadDrawBegin(logical,u0,v0,u1,v1))GLLegacyGLES1_preloadEnd();
}
