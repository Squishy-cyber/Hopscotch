/* A bounded CPU cache of complete visible grid sections. Live source cells and
 * renderer metadata are compared byte-for-byte by the caller's key. Geometry
 * is replayed only under the exact clipping/texture transform and live shared
 * image revisions. No game scripts, tile sorting, or overlap tests are skipped. */
#define TILE_STATIC_RUNS 16u
#define TILE_STATIC_VERTICES 176u
#define TILE_STATIC_PACKETS (TILE_STATIC_VERTICES/3u)
#define TILE_STATIC_KEY_BYTES 256u
typedef struct {uint64_t revision;uint16_t group,first,count;} TileStaticPacket;
typedef struct {
    GLES1Vertex vertices[TILE_STATIC_VERTICES];
    TileStaticPacket packets[TILE_STATIC_PACKETS];
    uint8_t key[TILE_STATIC_KEY_BYTES];
    float state[68];
    const void* tag;
    uint64_t seen,observedFrame,pageRevision;
    GLES1Vertex after;
    GLuint logical;
    int page;
    GLint sampler[4];
    unsigned keyBytes,vertexCount,packetCount;
    bool observed,valid,unfit;
} TileStaticRun;
typedef char TileStaticRunBudget[sizeof(TileStaticRun)*TILE_STATIC_RUNS<=128u*1024u?1:-1];
static TileStaticRun* tileStaticRuns;
static TileStaticRun* tileStaticCapture;
static bool tileStaticFailed,tileStaticUnfit;
static int tileStaticOption=-1;

bool GLLegacyGLES1_staticRunsEnabled(void) {
    if(tileStaticOption<0){const char* v=getenv("BUTTERSCOTCH_GLES_STATIC_TILE_RUNS");tileStaticOption=v && *v && strcmp(v,"0");}
    return tileStaticOption && tileSharedEnabled;
}
static void tileStaticReset(void) {
    free(tileStaticRuns);tileStaticRuns=NULL;tileStaticCapture=NULL;tileStaticFailed=tileStaticUnfit=false;tileStaticOption=-1;
}
static void tileStaticState(float state[68]) {
    memcpy(state,tileDrawState.matrix,16*sizeof(float));
    memcpy(state+16,tileDrawState.texture,16*sizeof(float));
    memcpy(state+32,tileDrawState.frustum,36*sizeof(float));
}
static bool tileStaticReferences(const TileStaticRun* run) {
    if(run->page<0 || (size_t)run->page>=tilePageCount || tilePages[run->page].revision!=run->pageRevision)return false;
    GLES1TilePage* p=&tilePages[run->page];
    GLint sampler[4]={p->minFilter,p->magFilter,p->wrapS,p->wrapT};
    if(memcmp(sampler,run->sampler,sizeof(sampler)))return false;
    for(unsigned i=0;i<run->packetCount;++i){
        const TileStaticPacket* packet=&run->packets[i];
        GLES1SharedImage* image=&tileSharedImages[packet->group];
        if(!image->live || !image->texture || image->revision!=packet->revision || tileSlots[image->first].page!=run->page)return false;
    }
    return true;
}
static void tileStaticCaptureFail(void){if(tileStaticCapture)tileStaticFailed=true;}
static void tileStaticRecord(GLenum mode,const GLES1Vertex* vertices,size_t count) {
    TileStaticRun* run=tileStaticCapture;
    if(!run || tileStaticFailed)return;
    int group=tileSharedGroup(batchSlot);
    if(mode!=GL_TRIANGLES || count%3 || group<0 || tileSlots[batchSlot].page!=run->page ||
       run->vertexCount+count>TILE_STATIC_VERTICES){tileStaticFailed=true;tileStaticUnfit=run->vertexCount+count>TILE_STATIC_VERTICES;return;}
    GLES1SharedImage* image=&tileSharedImages[group];
    TileStaticPacket* last=run->packetCount?&run->packets[run->packetCount-1]:NULL;
    if(last && last->group==group && last->revision==image->revision)last->count+=(uint16_t)count;
    else {
        if(run->packetCount==TILE_STATIC_PACKETS){tileStaticFailed=tileStaticUnfit=true;return;}
        run->packets[run->packetCount++]=(TileStaticPacket){.revision=image->revision,
            .group=(uint16_t)group,.first=(uint16_t)run->vertexCount,.count=(uint16_t)count};
    }
    memcpy(run->vertices+run->vertexCount,vertices,count*sizeof(*vertices));run->vertexCount+=(unsigned)count;
}

/* 0 normal draw, 1 capture this normal draw, 2 replayed complete section. */
int GLLegacyGLES1_staticRunBegin(GLuint logical,const void* tag,const void* key,unsigned keyBytes,
                                float x,float y,float width,float height) {
    if(GLLegacyGLES1_frameDeferring() || !GLLegacyGLES1_staticRunsEnabled() || tileStaticCapture || !tag || !key || keyBytes>TILE_STATIC_KEY_BYTES)return 0;
    tileRefreshDrawState();
    const float* m=tileDrawState.matrix;
    if(!tileDrawState.textured || !tileDrawState.identityTexture || tileDrawState.empty ||
       m[3]!=0 || m[7]!=0 || m[11]!=0 || m[15]!=1 ||
       !isfinite(x)||!isfinite(y)||!isfinite(width)||!isfinite(height)||
       floorf(x)!=x || floorf(y)!=y || floorf(width)!=width || floorf(height)!=height ||
       fabsf(x)>1048576 || fabsf(y)>1048576 || width<=0 || width>65536 || height<=0 || height>65536)return 0;
    int page=tileFindPage(logical);if(page<0)return 0;
    if(!tileStaticRuns){tileStaticRuns=calloc(TILE_STATIC_RUNS,sizeof(*tileStaticRuns));if(!tileStaticRuns){tileStaticOption=0;return 0;}}
    float state[68];tileStaticState(state);
    TileStaticRun* run=NULL;TileStaticRun* replacement=NULL;
    for(unsigned i=0;i<TILE_STATIC_RUNS;++i){
        TileStaticRun* item=&tileStaticRuns[i];
        if(item->tag==tag && item->logical==logical){run=item;break;}
        if(!item->tag){if(!replacement || replacement->tag)replacement=item;}
        else if((!replacement || (replacement->tag && item->seen<replacement->seen)) &&
                tileAssetFrameNumber>1 && item->seen<tileAssetFrameNumber-1)replacement=item;
    }
    if(!run){run=replacement;if(!run)return 0;run->observed=run->valid=run->unfit=false;}
    bool same=run->observed && run->logical==logical && run->tag==tag && run->keyBytes==keyBytes &&
        !memcmp(run->key,key,keyBytes) && !memcmp(run->state,state,sizeof(state));
    run->seen=tileAssetFrameNumber;
    if(same && run->valid && tileStaticReferences(run)) {
        GLLegacyGLES1_tileLayerRect(x,y,width,height,1,1);
        for(unsigned i=0;i<run->packetCount;++i){
            const TileStaticPacket* packet=&run->packets[i];GLES1SharedImage* image=&tileSharedImages[packet->group];
            tileSharedSampler(image,&tilePages[page]);tileSharedTouch(image->first);
            gles1SubmitTile(GL_TRIANGLES,run->vertices+packet->first,packet->count,image->texture);
        }
        current=run->after;GLLegacyGLES1_bindTexture(GL_TEXTURE_2D,run->logical);
        if(bsProfileEnabled){++bsProfile.staticRunHits;bsProfile.staticRunVertices+=run->vertexCount;}
        return 2;
    }
    if(same && run->unfit){if(bsProfileEnabled)++bsProfile.staticRunBypasses;return 0;}
    if(bsProfileEnabled){++bsProfile.staticRunMisses;if(run->valid)++bsProfile.staticRunInvalidations;}
    run->valid=false;
    if(!same) {
        run->unfit=false;
        run->tag=tag;run->logical=logical;run->keyBytes=keyBytes;memcpy(run->key,key,keyBytes);memcpy(run->state,state,sizeof(state));
        run->observed=true;run->observedFrame=tileAssetFrameNumber;
        return 0; // Admit only after an unchanged observation: animated rows do not rebuild a cache every frame.
    }
    if(run->observedFrame==tileAssetFrameNumber)return 0;
    run->page=page;run->pageRevision=tilePages[page].revision;
    run->sampler[0]=tilePages[page].minFilter;run->sampler[1]=tilePages[page].magFilter;
    run->sampler[2]=tilePages[page].wrapS;run->sampler[3]=tilePages[page].wrapT;
    run->packetCount=run->vertexCount=0;tileStaticCapture=run;tileStaticFailed=tileStaticUnfit=false;
    return 1;
}
void GLLegacyGLES1_staticRunEnd(void) {
    TileStaticRun* run=tileStaticCapture;if(!run)return;
    tileRefreshDrawState();
    float state[68];tileStaticState(state);
    /* Empty/cull-only sections need no retained commands and must not restore
     * an attribute or texture binding inherited from an earlier frame. */
    run->valid=run->vertexCount && !tileStaticFailed && !memcmp(state,run->state,sizeof(state)) && tileStaticReferences(run);
    run->unfit=tileStaticUnfit || (!run->vertexCount && !tileStaticFailed);
    run->after=current;run->observedFrame=tileAssetFrameNumber;
    if(bsProfileEnabled){if(run->valid)++bsProfile.staticRunBuilds;else ++bsProfile.staticRunAborts;}
    tileStaticCapture=NULL;
}
