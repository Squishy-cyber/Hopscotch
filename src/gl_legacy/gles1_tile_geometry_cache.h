/* CPU-only cache of pure tile split/remap results. No GL names or pixels are
 * retained, so GPU tile eviction and blending keep their normal semantics. */
#define TILE_GEOMETRY_BUCKETS 128u
#define TILE_GEOMETRY_WAYS 3u
#define TILE_GEOMETRY_PIECES 8u

typedef struct { float x, y, z, u, v; } TileGeometryVertex;
typedef struct {
    uint16_t x, y;
    TileGeometryVertex vertices[3];
} TileGeometryPiece;
typedef struct {
    int page;
    GLint wrapS, wrapT;
    TileGeometryVertex vertices[3];
} TileGeometryKey;
typedef char TileGeometryKeyWordLayoutCheck[sizeof(TileGeometryKey)==18u*sizeof(uint32_t)?1:-1];
typedef struct {
    TileGeometryKey key;
    uint32_t epoch, hash, used, pieceCount;
    TileGeometryPiece pieces[TILE_GEOMETRY_PIECES];
} TileGeometryEntry;

static TileGeometryEntry tileGeometryEntries[TILE_GEOMETRY_BUCKETS][TILE_GEOMETRY_WAYS];
static int tileGeometryOption = -1;
static bool tileGeometryContextsEnabled;
/* Keep four exact clipping/texture transforms across world/GUI/compose passes.
 * Entries retain the original single-bucket placement and local UV payload. */
typedef struct {
    float matrix[16], texture[16], frustum[6][6];
    uint32_t epoch, used;
} TileGeometryContext;
static TileGeometryContext tileGeometryContexts[4];
static struct {
    float matrix[16], texture[16], frustum[6][6];
    uint64_t seenVersion;
    uint32_t epoch, serial, clock, contextClock;
    unsigned depth;
    bool valid;
    TileGeometryEntry* capture;
    bool captureFailed;
} tileGeometryCache;
typedef char TileGeometryCacheBudgetCheck[
    sizeof(tileGeometryEntries) + sizeof(tileGeometryCache) + sizeof(tileGeometryContexts) <= 256u*1024u ? 1 : -1];

static void tileGeometryReadOption(void) {
    const char* value = getenv("BUTTERSCOTCH_TILE_GEOMETRY_CACHE");
    tileGeometryOption = !value || strcmp(value, "0") != 0;
    value = getenv("BUTTERSCOTCH_GLES_GEOMETRY_CONTEXTS");
    tileGeometryContextsEnabled = value && *value && strcmp(value,"0");
}
void GLLegacyGLES1_tileGeometryCacheBegin(void) {
    if (tileGeometryOption < 0) tileGeometryReadOption();
    ++tileGeometryCache.depth;
}
void GLLegacyGLES1_tileGeometryCacheEnd(void) {
    if (tileGeometryCache.depth) --tileGeometryCache.depth;
}

static void tileGeometryNewEpoch(void) {
    if (++tileGeometryCache.serial == 0) {
        memset(tileGeometryEntries, 0, sizeof(tileGeometryEntries));
        memset(tileGeometryContexts, 0, sizeof(tileGeometryContexts));
        tileGeometryCache.serial = 1;
    }
    tileGeometryCache.epoch = tileGeometryCache.serial;
}
static void tileGeometryReset(void) {
    tileGeometryReadOption();
    memset(tileGeometryContexts, 0, sizeof(tileGeometryContexts));
    tileGeometryNewEpoch();
    tileGeometryCache.depth = 0;
    tileGeometryCache.valid = false;
    tileGeometryCache.capture = NULL;
}
static bool tileGeometryEpochLive(uint32_t epoch) {
    if (!epoch) return false;
    if (!tileGeometryContextsEnabled) return epoch == tileGeometryCache.epoch;
    for (unsigned i=0;i<4;++i) if (tileGeometryContexts[i].epoch == epoch) return true;
    return false;
}
static void tileGeometryState(uint64_t version, const float matrix[16],
                              const float texture[16], const float* frustum) {
    if (tileGeometryCache.valid && tileGeometryCache.seenVersion == version) return;
    if (!tileGeometryCache.valid ||
        memcmp(tileGeometryCache.matrix, matrix, sizeof(tileGeometryCache.matrix)) ||
        memcmp(tileGeometryCache.texture, texture, sizeof(tileGeometryCache.texture)) ||
        memcmp(tileGeometryCache.frustum, frustum, sizeof(tileGeometryCache.frustum))) {
        TileGeometryContext* selected = NULL;
        if (tileGeometryContextsEnabled) {
            for (unsigned i=0;i<4;++i) {
                TileGeometryContext* context = &tileGeometryContexts[i];
                if (context->epoch && !memcmp(context->matrix,matrix,sizeof(context->matrix)) &&
                    !memcmp(context->texture,texture,sizeof(context->texture)) &&
                    !memcmp(context->frustum,frustum,sizeof(context->frustum))) {
                    selected = context;
                    if (bsProfileEnabled) ++bsProfile.geometryContextHits;
                    break;
                }
            }
        }
        if (selected) tileGeometryCache.epoch = selected->epoch;
        else {
            tileGeometryNewEpoch();
            if (tileGeometryContextsEnabled) {
                unsigned slot = 0;
                for (unsigned i=0;i<4;++i) {
                    if (!tileGeometryContexts[i].epoch) {slot=i;break;}
                    if (tileGeometryContexts[i].used < tileGeometryContexts[slot].used) slot=i;
                }
                selected = &tileGeometryContexts[slot];
                memcpy(selected->matrix,matrix,sizeof(selected->matrix));
                memcpy(selected->texture,texture,sizeof(selected->texture));
                memcpy(selected->frustum,frustum,sizeof(selected->frustum));
                selected->epoch = tileGeometryCache.epoch;
                if (bsProfileEnabled) ++bsProfile.geometryContextMisses;
            }
        }
        if (selected) selected->used = ++tileGeometryCache.contextClock;
        memcpy(tileGeometryCache.matrix, matrix, sizeof(tileGeometryCache.matrix));
        memcpy(tileGeometryCache.texture, texture, sizeof(tileGeometryCache.texture));
        memcpy(tileGeometryCache.frustum, frustum, sizeof(tileGeometryCache.frustum));
    }
    tileGeometryCache.valid = true;
    tileGeometryCache.seenVersion = version;
}
static TileGeometryVertex tileGeometryVertex(GLES1Vertex v) {
    TileGeometryVertex result = {v.x, v.y, v.z, v.u, v.v};
    return result;
}
static bool tileGeometryEligible(GLenum mode, const GLES1Vertex* in, int count) {
    if (!tileGeometryOption || !tileGeometryCache.depth || mode != GL_TRIANGLES || count != 3) return false;
    /* Tile colors are uniform. Reapply their live RGBA on replay rather than
     * baking a tint/alpha into the cached geometry. Gradients use the normal path. */
    for (int i = 1; i < 3; ++i)
        if (in[i].r != in[0].r || in[i].g != in[0].g ||
            in[i].b != in[0].b || in[i].a != in[0].a) return false;
    return true;
}
static TileGeometryEntry* tileGeometryFind(const TileGeometryKey* key, bool* hit) {
    uint32_t hash = 2166136261u;
    const unsigned char* bytes = (const unsigned char*)key;
    /* All key fields are 32-bit words with no padding. Byte-at-a-time FNV
     * creates a long dependent multiply chain for every triangle; mix words
     * instead, then avalanche float exponent/alignment patterns into the index.
     * The complete exact key comparison remains the correctness check. */
    for (size_t i = 0; i < sizeof(*key); i += sizeof(uint32_t)) {
        uint32_t word;memcpy(&word,bytes+i,sizeof(word));
        hash=(hash^word)*16777619u;
    }
    /* Equal input triangles under distinct view states need not compete for
     * the same three ways. Salt the existing single-bucket hash, with exact
     * context identity and full key comparison still required for a hit. */
    if (tileGeometryContextsEnabled) hash ^= tileGeometryCache.epoch * UINT32_C(0x9e3779b9);
    hash^=hash>>16;hash*=0x85ebca6bu;hash^=hash>>13;hash*=0xc2b2ae35u;hash^=hash>>16;
    TileGeometryEntry* ways = tileGeometryEntries[hash & (TILE_GEOMETRY_BUCKETS - 1u)];
    for (unsigned i = 0; i < TILE_GEOMETRY_WAYS; ++i) {
        if (ways[i].epoch == tileGeometryCache.epoch && ways[i].hash == hash &&
            !memcmp(&ways[i].key, key, sizeof(*key))) {
            ways[i].used = ++tileGeometryCache.clock;
            *hit = true; return &ways[i];
        }
    }
    unsigned slot=0;
    for(unsigned i=0;i<TILE_GEOMETRY_WAYS;++i) {
        if(!tileGeometryEpochLive(ways[i].epoch)){slot=i;break;}
        if(ways[i].used<ways[slot].used)slot=i;
    }
    TileGeometryEntry* entry = &ways[slot];
    entry->key = *key; entry->hash = hash;
    entry->used = ++tileGeometryCache.clock;
    entry->epoch = 0; entry->pieceCount = 0;
    *hit = false; return entry;
}
static void tileGeometryCaptureFail(void) {
    if (tileGeometryCache.capture) tileGeometryCache.captureFailed = true;
}
static void tileGeometryCapture(int x, int y, GLenum mode, const GLES1Vertex* vertices, int count) {
    TileGeometryEntry* entry = tileGeometryCache.capture;
    if (!entry || tileGeometryCache.captureFailed) return;
    if (mode != GL_TRIANGLES || count != 3 || entry->pieceCount >= TILE_GEOMETRY_PIECES) {
        tileGeometryCache.captureFailed = true; return;
    }
    TileGeometryPiece* piece = &entry->pieces[entry->pieceCount++];
    piece->x = (uint16_t)x; piece->y = (uint16_t)y;
    for (unsigned i = 0; i < 3; ++i) piece->vertices[i] = tileGeometryVertex(vertices[i]);
}
