/* Pure local split geometry for repeatedly identical multi-cell quads.
 * No physical texture IDs, atlas locations, pixels or draw states are retained.
 * The caller rechecks full visibility and live cells before every replay. */
/* Eight entries cannot admit a repeated24-quad working set: each first
 * observation is evicted before its second. This remains a small, optional
 * CPU-only allocation; no GPU texture or pixel memory is added. */
#define TILE_QUAD_SPLIT_ENTRIES 32u
#define TILE_QUAD_SPLIT_PIECES 32u
typedef struct {
    TileGeometryVertex input[4];
    uint64_t revision;
    int width,height;
    GLint wrapS,wrapT;
} TileQuadSplitKey;
typedef struct {
    TileQuadSplitKey key;
    TileGeometryPiece pieces[TILE_QUAD_SPLIT_PIECES];
    uint32_t hash,used;
    unsigned count;
    bool observed,valid,unfit;
} TileQuadSplitEntry;
typedef char TileQuadSplitBudget[sizeof(TileQuadSplitEntry)*TILE_QUAD_SPLIT_ENTRIES<=80u*1024u?1:-1];
static TileQuadSplitEntry* tileQuadSplits;
static TileQuadSplitEntry* tileQuadSplitCapture;
static uint32_t tileQuadSplitClock;
static int tileQuadSplitOption=-1;
static bool tileQuadSplitFailed;
static void tileQuadSplitReset(void) {
    free(tileQuadSplits);tileQuadSplits=NULL;tileQuadSplitCapture=NULL;
    tileQuadSplitClock=0;tileQuadSplitOption=-1;tileQuadSplitFailed=false;
}
static void tileQuadSplitCaptureFail(void) {
    if(tileQuadSplitCapture)tileQuadSplitFailed=true;
}
static void tileQuadSplitRecord(int x,int y,GLenum mode,const GLES1Vertex* vertices,int count) {
    TileQuadSplitEntry* entry=tileQuadSplitCapture;
    if(!entry || tileQuadSplitFailed)return;
    if(mode!=GL_TRIANGLES || count!=3 || entry->count==TILE_QUAD_SPLIT_PIECES) {
        entry->unfit=true;tileQuadSplitFailed=true;return;
    }
    TileGeometryPiece* piece=&entry->pieces[entry->count++];
    piece->x=(uint16_t)x;piece->y=(uint16_t)y;
    for(unsigned i=0;i<3;++i)piece->vertices[i]=tileGeometryVertex(vertices[i]);
}
static TileQuadSplitEntry* tileQuadSplitFind(const GLES1TilePage* page,const GLES1Vertex q[4],bool* hit) {
    *hit=false;
    if(tileQuadSplitOption<0) {
        const char* value=getenv("BUTTERSCOTCH_GLES_QUAD_SPLIT_CACHE");
        tileQuadSplitOption=!value || strcmp(value,"0");
    }
    if(!tileQuadSplitOption)return NULL;
    /* Uniform infinities would become NaNs in the original interpolation;
     * they must not be replaced with a cached finite-color replay. */
    if(!isfinite(q[0].r)||!isfinite(q[0].g)||!isfinite(q[0].b)||!isfinite(q[0].a))return NULL;
    TileQuadSplitKey key={0};
    for(unsigned i=0;i<4;++i)key.input[i]=tileGeometryVertex(q[i]);
    key.revision=page->revision;key.width=page->width;key.height=page->height;
    key.wrapS=page->wrapS;key.wrapT=page->wrapT;
    uint32_t hash=2166136261u;
    for(size_t i=0;i<sizeof(key);i+=4) {
        uint32_t word;memcpy(&word,(const unsigned char*)&key+i,4);hash=(hash^word)*16777619u;
    }
    if(!tileQuadSplits) {
        tileQuadSplits=calloc(TILE_QUAD_SPLIT_ENTRIES,sizeof(*tileQuadSplits));
        if(!tileQuadSplits){tileQuadSplitOption=0;return NULL;}
    }
    TileQuadSplitEntry* replacement=NULL;
    for(unsigned i=0;i<TILE_QUAD_SPLIT_ENTRIES;++i) {
        TileQuadSplitEntry* entry=&tileQuadSplits[i];
        if(entry->observed && entry->hash==hash && !memcmp(&entry->key,&key,sizeof(key))) {
            entry->used=++tileQuadSplitClock;
            if(entry->valid){*hit=true;if(bsProfileEnabled)++bsProfile.quadSplitHits;return entry;}
            if(entry->unfit){if(bsProfileEnabled)++bsProfile.quadSplitUnfit;return NULL;}
            if(bsProfileEnabled)++bsProfile.quadSplitMisses;
            entry->count=0;tileQuadSplitCapture=entry;tileQuadSplitFailed=false;return entry;
        }
        if(!replacement || !entry->observed || (replacement->observed && entry->used<replacement->used))replacement=entry;
    }
    if(bsProfileEnabled)++bsProfile.quadSplitMisses;
    memset(replacement,0,sizeof(*replacement));replacement->key=key;replacement->hash=hash;
    replacement->observed=true;replacement->used=++tileQuadSplitClock;
    // Observe an unchanged key twice before recording its normal draw.
    return NULL;
}
static void tileQuadSplitFinish(void) {
    TileQuadSplitEntry* entry=tileQuadSplitCapture;
    if(!entry)return;
    entry->valid=!tileQuadSplitFailed && entry->count;
    if(entry->valid && bsProfileEnabled)++bsProfile.quadSplitBuilds;
    tileQuadSplitCapture=NULL;
}
