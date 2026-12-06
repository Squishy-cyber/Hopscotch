#ifndef BS_PERFORMANCE_H
#define BS_PERFORMANCE_H

#include <stdbool.h>
#include <stdint.h>
#include "gettime.h"
#include "stall_diagnostics.h"

/* Runtime counters only: no GL queries or clock reads in disabled hot paths. */
typedef enum {
    BS_PERF_STEP, BS_PERF_AUDIO, BS_PERF_RENDER, BS_PERF_PRESENT,
    BS_PERF_SLEEP, BS_PERF_ROOM, BS_PERF_DECODE, BS_PERF_TILE_BUILD,
    BS_PERF_TILE_READ, BS_PERF_TILE_UPLOAD, BS_PERF_GPU_WAIT,
    BS_PERF_VIEWS, BS_PERF_GUI, BS_PERF_COMPOSE, BS_PERF_DRAW_EVENT,
    BS_PERF_TEXT, BS_PERF_ADAPTER, BS_PERF_TILE_CPU, BS_PERF_STATE,
    BS_PERF_BIND, BS_PERF_SUBMIT, BS_PERF_GL_DRAW,
    BS_PERF_TEXT_SETUP, BS_PERF_TEXT_PREPARE, BS_PERF_PRELOAD, BS_PERF_STREAM_DRAIN, BS_PERF_TIMER_COUNT
} BSProfileTimer;

typedef struct {
    uint64_t ns[BS_PERF_TIMER_COUNT], maxNs[BS_PERF_TIMER_COUNT];
    uint64_t frames, steps, rendered, maxFrameNs, timedFrames;
    uint64_t tileHits, tileMisses, tileEvictions, readBytes, uploadBytes;
    uint64_t uploads, readErrors, uploadErrors, pages, draws, vertices, gpuSamples;
    uint64_t texturePriorErrors, textureOOM, textureInvalid, textureOtherErrors, textureRecoveryAttempts;
    uint64_t atlasRecoveryAttempts,atlasFallbackResets,atlasPressureFallbacks;
    bool textureCacheAtlas;
    unsigned textureTileSide;
    bool textureTileCompressed;
    unsigned textureLastError;
    uint64_t drawEvents, drawEventOtherNs, textCalls, stateRefreshes, drawRequests;
    uint64_t bindCalls, bindSkips;
    uint64_t tileCandidates, tileCulled, tileChunksCulled, tileGridVisited;
    uint64_t tileGeometryHits, tileGeometryMisses, tileGeometryBypasses;
    uint64_t geometryContextHits,geometryContextMisses;
    uint64_t staticRunHits,staticRunMisses,staticRunBuilds,staticRunAborts,staticRunInvalidations,staticRunVertices,staticRunBypasses;
    uint64_t atlasAllocationFailures, stateSkips;
    uint64_t textureSyncs;
    uint64_t admissionRetained,admissionStreamed,admissionPromotions;
    uint64_t encodedNativeReadSkips;
    uint64_t clientStreamDrains,clientStreamSplits,clientStreamPeakBytes,clientStreamOversized;
    bool clientStreamEnabled;
    uint64_t atlasStageHits, atlasStageMisses, atlasPreloadCells, atlasPreloadGroups, atlasPreloadSkipped;
    uint64_t pakHits, pakMisses, pakBuilds, pakErrors, pakTileReads;
    uint64_t pakRamHits;
    uint64_t disjointMerges;
    uint64_t packetBatchPackets,packetBatchDraws,packetBatchMerges,packetBatchOverlapEdges;
    uint64_t packetBatchCapacity,packetBatchFallbacks;
    uint64_t quadFast,quadGrouped,quadGroupedCells;
    uint64_t waveStripQuads,waveStripCells,packetAxisSeparated;
    uint64_t deferredViewCulled;
    uint64_t wavePlanHits,wavePlanMisses,wavePlanBuilds,wavePlanBypasses;
    uint64_t quadPlanHits,quadPlanMisses,quadPlanBuilds,quadPlanBypasses;
    uint64_t quadSplitHits,quadSplitMisses,quadSplitBuilds,quadSplitUnfit,quadSplitPieces;
    uint64_t suppressedDraws,suppressedClears,adaptiveSkipped,presented;
    uint64_t deferredRecorded,deferredExecuted,deferredDiscarded,deferredReadbacks,deferredCancelled,deferredOverflows;
    uint64_t adaptivePeriod,adaptiveFullWork,adaptiveSkipWork;
    bool adaptiveEnabled,adaptiveActive,adaptiveGuarded;
    uint64_t alphaZeroRequests,alphaEmptyBatches,alphaOpaqueBatches;
    uint64_t pointerSkips;
    uint64_t textRuns,textUniformColors;
    uint64_t textLayoutHits,textLayoutMisses,textLayoutBuilds,textGlyphCulled;
    uint64_t fontBankHits,fontBankBuilds,fontBankFallbacks,fontTextureBreaks;
    uint64_t coverBatches,coverVertices,coverClears;
    uint64_t atlasCameraChanges,atlasStreamEvictions,atlasProtectedGroups,atlasAnimationCells;
    uint64_t atlasQueueJoins,pageLookupHits,pageLookupMisses,viewBoundsHits;
    uint64_t drawDispatchHits,drawDispatchMisses,drawInstances,drawScriptedInstances,drawDefaultInstances;
    uint64_t quadCullQueries,quadCullRejected,rectFrustumChecks;
    uint64_t assetElementSteps,assetTileFastLookups,assetSpriteElements;
    uint64_t tileGroupedTriangles,tileGroupedCells,tileGroupRunsSaved;
    uint64_t tileLayerPackets,tileLayerDraws,tileLayerFlushes;
    uint64_t tileAssetHits,tileAssetBuilds,tileAssetErrors,tileAssetRecycles;
    uint64_t tileAssetEntries,tileAssetOrdinaryEntries,tileAssetBackingBytes;
    uint64_t tileFastTriangles, tileGeneralPrimitives;
    uint64_t textGlyphs, textUnrotatedGlyphs, textWidthPasses, clockReads;
    uint64_t textStringBorrows, textStringCopies;
    uint64_t textUnicodeGlyphs, textUnicodeBinaryGlyphs;
    uint64_t flushTexture, flushMode, flushCapacity, flushBarrier, directDraws;
    uint64_t appDraws, hostDraws, customDraws;
    int appViewportW, appViewportH, customViewportW, customViewportH;
    unsigned gpuAtlasTextures;
    unsigned residentTiles;
    uint64_t cpuTextureBytes,cpuTextureLimit,cpuTextureMaximum,cpuTextureHits,cpuTextureMisses;
    uint64_t cpuPakPalettes;
    uint64_t cpuPaletteHits,cpuPaletteMisses,cpuTextureGrows,cpuTextureTrims,cpuTextureAllocationFailures;
    uint64_t cacheNativePixelBytes,cacheExternalBytes;
    bool cacheFootprintKnown;
    unsigned cacheLimitSlots;
    bool cacheNoGrow,cacheProbePending,cacheRamValid,cacheRamPressure;
    uint64_t cacheProbeDelayMs,cacheOomTotal,cacheProbeAttempts,cacheProbeSuccesses,cacheRamAvailableKiB;
    unsigned sharedImages, sharedPairs, sharedQuads;
    bool sharedQuadEnabled, sharedQuadBlocked;
    uint64_t sharedQuadBuilds,sharedQuadRejects,sharedQuadFallbacks;
    bool sharedEnabled, sharedBlocked;
    uint64_t sharedBuilds, sharedPaletteRejects, sharedFallbacks;
} BSProfileStats;

#ifdef BS_PROFILE_COMPILED_OUT
/* Constants let the compiler remove legacy guarded instrumentation while
 * required renderer/cache state continues to run normally. */
enum { bsProfileEnabled = 0, bsProfileGpuEnabled = 0, bsProfileTiming = 0 };
#else
extern bool bsProfileEnabled, bsProfileGpuEnabled, bsProfileTiming;
#endif
extern BSProfileStats bsProfile;
typedef struct {
    uint32_t appFramebuffer, currentFramebuffer;
    int appW, appH, storageW, storageH, screenW, screenH, nativeW, nativeH;
    int viewportW, viewportH;
} BSProfileTargets;
extern BSProfileTargets bsProfileTargets;

#ifdef BS_PROFILE_COMPILED_OUT
static inline void BSProfile_noteDraw(void) {}
static inline void BSProfile_init(void) {}
static inline void BSProfile_reset(void) {}
static inline void BSProfile_frameEnd(uint64_t start,int room) {(void)start;(void)room;}
static inline bool BSProfile_sampleGpu(void) {return false;}
static inline void BSProfile_drawEventBegin(void) {}
static inline void BSProfile_drawEventCodeBegin(int code,const char* name) {(void)code;(void)name;}
static inline void BSProfile_drawEventEnd(void) {}
static inline uint64_t BSProfile_clockNs(void) {return 0;}
static inline uint64_t BSProfile_start(void) {return 0;}
static inline void BSProfile_add(BSProfileTimer timer,uint64_t elapsed) {(void)timer;(void)elapsed;}
static inline void BSProfile_end(BSProfileTimer timer,uint64_t start) {(void)timer;(void)start;}
#else
static inline void BSProfile_noteDraw(void) {
    BSProfileTargets* t=&bsProfileTargets;
    if (t->currentFramebuffer==t->appFramebuffer && t->appFramebuffer) {
        ++bsProfile.appDraws;
        if (t->viewportW>0 && t->viewportH>0 &&
            (uint64_t)t->viewportW*t->viewportH>(uint64_t)bsProfile.appViewportW*bsProfile.appViewportH) {
            bsProfile.appViewportW=t->viewportW; bsProfile.appViewportH=t->viewportH;
        }
    } else if (!t->currentFramebuffer) ++bsProfile.hostDraws;
    else {
        ++bsProfile.customDraws;
        if (t->viewportW>0 && t->viewportH>0 &&
            (uint64_t)t->viewportW*t->viewportH>(uint64_t)bsProfile.customViewportW*bsProfile.customViewportH) {
            bsProfile.customViewportW=t->viewportW; bsProfile.customViewportH=t->viewportH;
        }
    }
}

void BSProfile_init(void);
void BSProfile_reset(void);
void BSProfile_frameEnd(uint64_t frameStart, int room);
bool BSProfile_sampleGpu(void);
void BSProfile_drawEventBegin(void);
void BSProfile_drawEventCodeBegin(int codeId, const char* name);
void BSProfile_drawEventEnd(void);

static inline uint64_t BSProfile_clockNs(void) {
    ++bsProfile.clockReads;
    return nowNanos();
}
static inline uint64_t BSProfile_start(void) {
    return bsProfileEnabled && bsProfileTiming ? BSProfile_clockNs() : 0;
}
static inline void BSProfile_add(BSProfileTimer timer, uint64_t elapsed) {
    if (bsProfileEnabled && bsProfileTiming) {
        bsProfile.ns[timer] += elapsed;
        if (elapsed > bsProfile.maxNs[timer]) bsProfile.maxNs[timer] = elapsed;
    }
}
static inline void BSProfile_end(BSProfileTimer timer, uint64_t start) {
    if (bsProfileEnabled && bsProfileTiming) BSProfile_add(timer, BSProfile_clockNs() - start);
}

#endif

#endif
