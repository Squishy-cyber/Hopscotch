/* Small repeatedly sampled motifs can straddle several virtual cells spread
 * across atlases. Cache a source-local page in the SAME 192-slot GPU LRU; this
 * changes neither geometry nor the per-frame atlas payload budget. */
#define TILE_ASSET_COUNT 40u
#define TILE_ASSET_ORDINARY_COUNT 32u
#define TILE_ASSET_TILED_COUNT 8u
#define TILE_ASSET_BACKING_LIMIT (2u*1024u*1024u)
#define TILE_ASSET_SIZE 256
typedef struct {
    uint64_t revision;
    int page,x,y,w,h,minFilter,magFilter,wrapS,wrapT;
} TileAssetKey;
static struct {TileAssetKey key;int page;uint64_t capacity,used;bool ordinary;} tileAssets[TILE_ASSET_COUNT];
static uint64_t tileAssetRecycleFrame;
typedef struct {TileAssetKey key;uint64_t frame;unsigned count;} TileAssetFrequency;
static TileAssetFrequency tileAssetFrequency[16],tileAssetFullFrequency[64];
static unsigned tileAssetCount,tileAssetOrdinaryCount,tileAssetTiledCount;
static uint64_t tileAssetBackingBytes;
static uint64_t tileAssetFrameNumber;
/* Reserve expanded ordinary-crop backing for a working set that repeatedly
 * exceeds GPU residency, rather than filling the pool
 * with warm title/menu sprites before a pressured battle is reached. */
static struct {
    uint64_t misses,evictions,clock,lastPressureFrame,untilFrame;
    unsigned frames;
} tileAssetPressure;
static int tileAssetOption=-1;
static bool tileAssetNoGrow;
/* Remember unsuitable motifs independently; one high-color crop must not
 * disable other exact, compact assets or rebuild itself every draw. */
static struct {TileAssetKey key;uint64_t used;} tileAssetRejected[16];
static uint64_t tileAssetRejectClock;
static uint16_t tileAssetPixels[GLES1_TILE_SIZE*GLES1_TILE_SIZE];

static void tileAssetReset(void) {
    tileAssetCount=tileAssetOrdinaryCount=tileAssetTiledCount=0;tileAssetBackingBytes=0;tileAssetRecycleFrame=0;
    tileAssetFrameNumber=0;tileAssetOption=-1;tileAssetNoGrow=false;
    memset(&tileAssetPressure,0,sizeof(tileAssetPressure));
    tileAssetPressure.misses=tileIndividualMissSerial;
    tileAssetPressure.evictions=tileEvictionSerial;tileAssetPressure.clock=tileClock;
    memset(tileAssets,0,sizeof(tileAssets));memset(tileAssetFrequency,0,sizeof(tileAssetFrequency));
    memset(tileAssetFullFrequency,0,sizeof(tileAssetFullFrequency));
    memset(tileAssetRejected,0,sizeof(tileAssetRejected));tileAssetRejectClock=0;
}
static void tileAssetFrame(void) {
    ++tileAssetFrameNumber;
    bool valid=tileIndividualMissSerial>=tileAssetPressure.misses &&
        tileEvictionSerial>=tileAssetPressure.evictions && tileClock>=tileAssetPressure.clock;
    bool activity=tileClock!=tileAssetPressure.clock;
    uint64_t misses=valid?tileIndividualMissSerial-tileAssetPressure.misses:0;
    uint64_t evictions=valid?tileEvictionSerial-tileAssetPressure.evictions:0;
    tileAssetPressure.misses=tileIndividualMissSerial;
    tileAssetPressure.evictions=tileEvictionSerial;tileAssetPressure.clock=tileClock;
    if(!valid || tileAssetFrameNumber-tileAssetPressure.lastPressureFrame>32)tileAssetPressure.frames=0;
    // Hidden steps generate no GPU texture activity. Fully warm textured
    // frames do, and must break a sequence of unrelated cold-load spikes.
    if(activity) {
        if(valid && misses>=8 && evictions>=8) {
            if(tileAssetPressure.frames<3)++tileAssetPressure.frames;
            tileAssetPressure.lastPressureFrame=tileAssetFrameNumber;
            if(tileAssetPressure.frames>=3)tileAssetPressure.untilFrame=tileAssetFrameNumber+32;
        } else tileAssetPressure.frames=0;
    }
    if(bsProfileEnabled) {
        bsProfile.tileAssetEntries=tileAssetCount;
        bsProfile.tileAssetOrdinaryEntries=tileAssetOrdinaryCount;
        bsProfile.tileAssetBackingBytes=tileAssetBackingBytes;
    }
}
static bool tileAssetKeyEqual(const TileAssetKey* a,const TileAssetKey* b) {
    return a->revision==b->revision && a->page==b->page && a->x==b->x && a->y==b->y &&
        a->w==b->w && a->h==b->h && a->minFilter==b->minFilter && a->magFilter==b->magFilter &&
        a->wrapS==b->wrapS && a->wrapT==b->wrapT;
}
static int tileAssetCoordinate(int p,int size,GLint wrap) {
    if(p<0)return wrap==GL_REPEAT?size-1:0;
    if(p>=size)return wrap==GL_REPEAT?0:size-1;
    return p;
}

static void tileAssetRollback(long offset) {
    // Unreferenced partial append data can be discarded. If shrinking fails,
    // retain live records and stop growth until reset closes the temp file.
    if(ftruncate(fileno(tileFile),offset)!=0){clearerr(tileFile);tileAssetNoGrow=true;}
}

static bool tileAssetExactPalette(void) {
    uint16_t colors[512],slots[512]={0};unsigned used=0;
    for(unsigned i=0;i<GLES1_TILE_SIZE*GLES1_TILE_SIZE;++i){
        uint16_t color=tileAssetPixels[i];unsigned hash=((uint32_t)color*UINT32_C(2654435761))>>23;
        while(slots[hash] && colors[hash]!=color)hash=(hash+1)&511;
        if(!slots[hash]){if(used==256)return false;colors[hash]=color;slots[hash]=(uint16_t)++used;}
    }
    return true;
}
static void tileAssetReject(const TileAssetKey* key) {
    unsigned oldest=0;
    for(unsigned i=0;i<16;++i){if(!tileAssetRejected[i].used){oldest=i;break;}if(tileAssetRejected[i].used<tileAssetRejected[oldest].used)oldest=i;}
    tileAssetRejected[oldest].key=*key;tileAssetRejected[oldest].used=++tileAssetRejectClock;
}

static bool tileAssetWrite(const TileAssetKey* key,int width,int height,int columns,int rows,long offset,bool exact,bool* rejected,uint16_t* staged) {
    GLES1TilePage* p=&tilePages[key->page];
    for(int ty=0;ty<rows;++ty)for(int tx=0;tx<columns;++tx) {
        int xs[128],ys[128],xt[3],yt[3],nx=0,ny=0;
        for(int i=0;i<128;++i) {
            // Beyond the content gutter no generated UV can sample the page.
            // Reuse its last gutter texel instead of reading unrelated assets.
            int x=tx*GLES1_TILE_CORE+i-1,y=ty*GLES1_TILE_CORE+i-1;
            if(x>key->w)x=key->w;if(y>key->h)y=key->h;
            xs[i]=tileAssetCoordinate(key->x+x,p->width,key->wrapS);
            ys[i]=tileAssetCoordinate(key->y+y,p->height,key->wrapT);
            int cx=xs[i]/GLES1_TILE_CORE,cy=ys[i]/GLES1_TILE_CORE;
            bool found=false;for(int j=0;j<nx;++j)if(xt[j]==cx)found=true;
            if(!found){if(nx==3)return false;xt[nx++]=cx;}
            found=false;for(int j=0;j<ny;++j)if(yt[j]==cy)found=true;
            if(!found){if(ny==3)return false;yt[ny++]=cy;}
        }
        for(int by=0;by<ny;++by)for(int bx=0;bx<nx;++bx) {
            if(!tileReadPixels(key->page,xt[bx],yt[by],0,0))return false;
            for(int y=0;y<128;++y)if(ys[y]/GLES1_TILE_CORE==yt[by]) {
                const uint16_t* src=tilePixels+(ys[y]%GLES1_TILE_CORE+1)*128;
                for(int x=0;x<128;++x)if(xs[x]/GLES1_TILE_CORE==xt[bx])
                    tileAssetPixels[y*128+x]=src[xs[x]%GLES1_TILE_CORE+1];
            }
        }
        if(exact && !tileAssetExactPalette()){*rejected=true;return false;}
        if(staged)memcpy(staged+(size_t)(ty*columns+tx)*GLES1_TILE_SIZE*GLES1_TILE_SIZE,
                         tileAssetPixels,sizeof(tileAssetPixels));
        else if(fseek(tileFile,offset+(long)(ty*columns+tx)*sizeof(tileAssetPixels),SEEK_SET) ||
                fwrite(tileAssetPixels,1,sizeof(tileAssetPixels),tileFile)!=sizeof(tileAssetPixels))return false;
    }
    (void)width;(void)height;return true;
}

/* Reuse only ordinary crops that have not been requested for64 logic steps.
 * Pinned tiled assets keep stable logical storage for static-run callers.
 * Reservations never move or grow: the temporary file and metadata stay bounded. */
static int tileAssetVictim(uint64_t bytes) {
    if(tileAssetRecycleFrame==tileAssetFrameNumber)return -1;
    int oldest=-1;
    for(unsigned i=0;i<tileAssetCount;++i)if(tileAssets[i].ordinary &&
       tileAssets[i].capacity>=bytes && tileAssetFrameNumber>=tileAssets[i].used &&
       tileAssetFrameNumber-tileAssets[i].used>=64 &&
       (oldest<0 || tileAssets[i].used<tileAssets[oldest].used))oldest=(int)i;
    return oldest;
}
static void tileAssetRetirePage(int page) {
    GLES1TilePage* p=&tilePages[page];
    // Complete old logical draws before invalidating pixels, including draws
    // recorded for a hidden frame. Physical objects are fenced before deletion.
    GLLegacyGLES1_frameResource(p->logical,false);GLLegacyGLES1_prepareTextureUpdate();
    unsigned before=tileResidentCount(0);tileCpuInvalidate(p->revision);
    if(tileSharedEnabled)tileSharedForgetPage(page);
    for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i)if(tileSlots[i].texture && tileSlots[i].page==page) {
        tileForgetSlot((int)i);glDeleteTextures(1,&tileSlots[i].texture);
        memset(&tileSlots[i],0,sizeof(tileSlots[i]));if(bsProfileEnabled)--bsProfile.residentTiles;
    }
    unsigned after=tileResidentCount(0);
    // Refilling storage we just retired is not a capacity probe. Preserve the
    // proven footprint instead of losing one resident cell on every recycle.
    if(tileFullSharing && tileCacheNoGrow && after<before && after<tileCacheSlotLimit) {
        fullPairRefill+=before-after;
        if(fullPairRefill>tileCacheSlotLimit-after)fullPairRefill=tileCacheSlotLimit-after;
    }
    memset(p->slots,0,(size_t)p->columns*p->rows*4*sizeof(*p->slots));
    free(p->pakEntries);p->pakEntries=NULL;
    if(p->pak){fclose(p->pak);p->pak=NULL;}
    p->pakFailed=true;p->revision=++tileContentSerial;++tilePageGeneration;
    tileAtlasInvalidateStage();tileGeometryReset();
}

bool GLLegacyGLES1_compactSpriteRect(GLuint* logical,float* u0,float* v0,float* u1,float* v1,bool tiled) {
    if(tileAssetOption<0){const char* value=getenv("BUTTERSCOTCH_GLES_TILE_ASSETS");tileAssetOption=value && *value && strcmp(value,"0");}
    bool full128=compressedFullResolutionLocked && !compressedHalfResolution;
    if(!tileAssetOption || (!tileAtlasEnabled && !full128) || !tileFile)return false;
    int source=tileFindPage(*logical);if(source<0)return false;
    GLES1TilePage* p=&tilePages[source];if(p->pakFailed || p->ownedLogical)return false;
    tileRefreshDrawState();if(!tileDrawState.identityTexture)return false;
    float l=*u0*p->width,t=*v0*p->height,r=*u1*p->width,b=*v1*p->height;
    if(!isfinite(l)||!isfinite(t)||!isfinite(r)||!isfinite(b)||l<0||t<0||r>p->width||b>p->height||r<=l||b<=t)return false;
    int x=(int)l,y=(int)t,w=(int)(r-l),h=(int)(b-t);
    if(l!=x || t!=y || r!=x+w || b!=y+h || w>TILE_ASSET_SIZE || h>TILE_ASSET_SIZE)return false;
    // Full128 compaction packs one sampled cell, including the source
    // gutter, without changing the sprite geometry or reducing texels.
    if(full128 && (w>124 || h>124))return false;
    GLES1TileAxis ax=gles1TileAxis(l,p->width,tileWrapMode(p->wrapS)),ay=gles1TileAxis(t,p->height,tileWrapMode(p->wrapT));
    if(r<=ax.high && b<=ay.high)return false; // Already one virtual cell.
    TileAssetKey key={.revision=p->revision,.page=source,.x=x,.y=y,.w=w,.h=h,
        .minFilter=p->minFilter,.magFilter=p->magFilter,.wrapS=p->wrapS,.wrapT=p->wrapT};
    if(full128)for(unsigned i=0;i<16;++i)if(tileAssetRejected[i].used && tileAssetKeyEqual(&tileAssetRejected[i].key,&key)){
        tileAssetRejected[i].used=++tileAssetRejectClock;return false;
    }
    int page=-1;
    for(unsigned i=0;i<tileAssetCount;++i)if((!full128 || !tiled || !tileAssets[i].ordinary) &&
       tileAssetKeyEqual(&tileAssets[i].key,&key)) {
        page=tileAssets[i].page;tileAssets[i].used=tileAssetFrameNumber;break;
    }
    if(page>=0) {if(bsProfileEnabled)++bsProfile.tileAssetHits;}
    else {
        if(tileAssetNoGrow || (full128 && tiled && tileAssetTiledCount>=TILE_ASSET_TILED_COUNT))return false;
        bool append=tileAssetCount<(full128?TILE_ASSET_COUNT:8u) &&
            (tiled || (full128?tileAssetOrdinaryCount<TILE_ASSET_ORDINARY_COUNT:tileAssetCount<4u));
        if(!append && (!full128 || tiled))return false;
        if(full128 && !tiled) {
            if(!tileAssetPressure.untilFrame || tileAssetFrameNumber>tileAssetPressure.untilFrame)return false;
            // Extra virtual crops do not reserve GPU storage. Still require
            // healthy system RAM before growing their CPU/file backing beyond
            // the previous four-sprite budget; cached hits stay usable above.
            if(tileAssetOrdinaryCount>=4 && (!tileMemory.valid || tileMemory.pressure ||
               tileMemory.healthy<3 || tileMemory.availableKiB<24u*1024 || tileMemory.rssKiB>64u*1024))return false;
        }
        if(!tiled) {
            if(full128) {
                /* A sprite drawn once per frame is still repeated work. For the
                 * full-resolution path accumulate eight uses across recent frames,
                 * not eight uses in a single frame. Expire/replace only
                 * bounded candidate metadata. */
                const uint64_t window=32;
                unsigned candidate=64,oldest=0;
                bool matching=false;
                for(unsigned i=0;i<64;++i) {
                    bool recent=tileAssetFullFrequency[i].count &&
                        tileAssetFrameNumber-tileAssetFullFrequency[i].frame<=window;
                    if(recent && tileAssetKeyEqual(&tileAssetFullFrequency[i].key,&key)) {
                        candidate=i;matching=true;break;
                    }
                    if(!recent && candidate==64)candidate=i;
                    if(tileAssetFullFrequency[i].frame<tileAssetFullFrequency[oldest].frame ||
                       (tileAssetFullFrequency[i].frame==tileAssetFullFrequency[oldest].frame &&
                        tileAssetFullFrequency[i].count<tileAssetFullFrequency[oldest].count))oldest=i;
                }
                if(candidate==64)candidate=oldest;
                if(!matching) {
                    tileAssetFullFrequency[candidate].key=key;
                    tileAssetFullFrequency[candidate].frame=tileAssetFrameNumber;
                    tileAssetFullFrequency[candidate].count=0;
                }
                if(tileAssetFullFrequency[candidate].count<8)++tileAssetFullFrequency[candidate].count;
                if(tileAssetFullFrequency[candidate].count<8)return false;
            } else {
                uint32_t mixed=(uint32_t)source*2654435761u ^ (uint32_t)x*2246822519u ^ (uint32_t)y*3266489917u ^ (uint32_t)w*33u ^ (uint32_t)h;
                mixed^=mixed>>16;unsigned hash=mixed&15u;
                for(unsigned probe=0;probe<16;++probe) {
                    unsigned i=(hash+probe)&15u;
                    if(!tileAssetFrequency[i].count || tileAssetFrequency[i].frame!=tileAssetFrameNumber || tileAssetKeyEqual(&tileAssetFrequency[i].key,&key)){hash=i;break;}
                }
                if(tileAssetFrequency[hash].frame!=tileAssetFrameNumber || !tileAssetKeyEqual(&tileAssetFrequency[hash].key,&key)) {
                    tileAssetFrequency[hash].key=key;tileAssetFrequency[hash].frame=tileAssetFrameNumber;tileAssetFrequency[hash].count=0;
                }
                if(++tileAssetFrequency[hash].count<8)return false;
            }
        }
        // Generated full128 pages are virtual: their GPU storage is still a
        // fixed128pxcell. Exact logical bounds keep <=124pxcrops in ONE backing
        // cell instead of reserving2-4cells for unused power-of-two padding.
        // The returned UVs still map to the same0..w/0..htexel endpoints.
        int width=w,height=h;
        if(!full128){width=height=1;while(width<w)width*=2;while(height<h)height*=2;}
        int columns=(width+GLES1_TILE_CORE-1)/GLES1_TILE_CORE,rows=(height+GLES1_TILE_CORE-1)/GLES1_TILE_CORE;
        uint64_t backingBytes=(uint64_t)columns*rows*sizeof(tileAssetPixels);
        if(full128 && (tileAssetBackingBytes>TILE_ASSET_BACKING_LIMIT ||
           backingBytes>TILE_ASSET_BACKING_LIMIT-tileAssetBackingBytes))append=false;
        int victim=-1;
        if(!append) {
            if(!full128 || tiled || !tileFullSharing || tileAtlasEnabled ||
               (victim=tileAssetVictim(backingBytes))<0)return false;
        }
        int16_t* slots=calloc((size_t)columns*rows*4,sizeof(*slots));if(!slots){tileAssetNoGrow=true;return false;}
        long offset;
        uint16_t* staged=NULL;
        if(victim>=0) {
            offset=tilePages[tileAssets[victim].page].offset;
            staged=malloc((size_t)backingBytes);if(!staged){free(slots);return false;}
        } else {
            if(fseek(tileFile,0,SEEK_END)){free(slots);return false;}offset=ftell(tileFile);
            if(offset<0){free(slots);return false;}
        }
        uint64_t start=BSProfile_start();
        bool rejected=false;
        bool written=tileAssetWrite(&key,width,height,columns,rows,offset,full128,&rejected,staged);
        BSProfile_end(BS_PERF_TILE_BUILD,start);
        if(!written) {
            clearerr(tileFile);if(victim<0)tileAssetRollback(offset);free(staged);free(slots);
            if(rejected){tileAssetReject(&key);return false;}
            tileAssetNoGrow=true;if(bsProfileEnabled)++bsProfile.tileAssetErrors;return false;
        }
        GLuint texture=0;
        if(victim>=0) {
            page=tileAssets[victim].page;texture=tilePages[page].logical;
            tileAssetRetirePage(page);tileAssets[victim].key.revision=0;
            // A failed write leaves this retired entry invalid. Other cached
            // assets remain valid and this request falls back to its source.
            if(fseek(tileFile,offset,SEEK_SET) || fwrite(staged,1,(size_t)backingBytes,tileFile)!=(size_t)backingBytes) {
                clearerr(tileFile);free(staged);free(slots);tileAssetNoGrow=true;
                if(bsProfileEnabled)++bsProfile.tileAssetErrors;return false;
            }
            free(staged);free(tilePages[page].slots);tileAssetRecycleFrame=tileAssetFrameNumber;
        } else {
            GLES1TilePage* pages=realloc(tilePages,(tilePageCount+1)*sizeof(*pages));
            if(!pages){tileAssetNoGrow=true;tileAssetRollback(offset);free(slots);return false;}tilePages=pages;
            glGenTextures(1,&texture);
            if(!texture){tileAssetNoGrow=true;tileAssetRollback(offset);free(slots);return false;}
            page=(int)tilePageCount++;
        }
        tilePages[page]=(GLES1TilePage){.logical=texture,.ownedLogical=true,.revision=++tileContentSerial,
            .width=width,.height=height,.columns=columns,.rows=rows,.offset=offset,
            .minFilter=key.minFilter,.magFilter=key.magFilter,.wrapS=GL_REPEAT,.wrapT=GL_REPEAT,.slots=slots};
        unsigned entry=victim>=0?(unsigned)victim:tileAssetCount++;
        tileAssets[entry].key=key;tileAssets[entry].page=page;tileAssets[entry].used=tileAssetFrameNumber;
        if(victim<0) {
            tileAssets[entry].capacity=backingBytes;tileAssets[entry].ordinary=!tiled;
            if(tiled)++tileAssetTiledCount;else ++tileAssetOrdinaryCount;
            tileAssetBackingBytes+=backingBytes;
        } else if(bsProfileEnabled)++bsProfile.tileAssetRecycles;
        ++tilePageGeneration;
        if(bsProfileEnabled)++bsProfile.tileAssetBuilds;
    }
    *logical=tilePages[page].logical;*u0=*v0=0;
    *u1=(float)w/tilePages[page].width;*v1=(float)h/tilePages[page].height;return true;
}
