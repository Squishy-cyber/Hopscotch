/* Optional two/four-cell atlases for the locked 64px compressed path. Each object
 * owns one, two or four logical slots, always retired together. */
typedef struct {
    GLuint texture;
    GLint minFilter, magFilter;
    int16_t first, second, third, fourth;
    uint64_t revision;
    bool live;
} GLES1SharedImage;
static GLES1SharedImage tileSharedImages[TILE_CACHE_MAX_SLOTS];
static uint16_t tileSharedOwners[TILE_CACHE_MAX_SLOTS]; /* group + 1, zero is absent */
static bool tileFullSharing;
static uint16_t* fullPairScratch;
static uint16_t* fullQuadScratch;
static bool fullPairBlocked;
/* A larger allocation may fail transiently even though its original cells
 * restore successfully. Do not disable their batching for the entire run. */
typedef struct {
    bool pending,active,footprintKnown,roomCredit;
    unsigned budget,residentAtFailure;
    uint64_t probeSuccessesAtFailure,nativeBytesAtFailure;
    uint64_t afterMs,backoffMs,workAfterMs,attempted[TILE_CACHE_MAX_SLOTS];
} GLES1SharingRecovery;
static GLES1SharingRecovery fullPairRecovery,fullQuadRecovery;
static void fullSharingRecoveryFrame(void);
static unsigned fullPairRefill;
static bool tileSharedEnabled, tileSharedBlocked, tileSharedQuadEnabled, tileSharedQuadBlocked;
static uint64_t tileSharedRevision;
static uint16_t *tileSharedNew, *tileSharedPair, *tileSharedQuad, *tileSharedOther;
static void tileSharedReset(void);
static void tileSharedReleaseAll(void);
static void tileSharedDiscardSlot(int slot);
static void tileSharedForgetPage(int page);
static void tileSharedConfigure(void);
static void tileSharedTouch(int slot);
static GLES1Vertex tileSharedRemap(GLES1Vertex vertex, int slot);
static GLuint tileBindShared(int page, int x, int y, int clampS, int clampT);

