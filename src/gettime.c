#if defined(__linux__) && !defined(_GNU_SOURCE)
#define _GNU_SOURCE
#endif
#include "gettime.h"
#include "performance.h"
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#ifdef __linux__
#include <sys/resource.h>
#endif

#if defined(PLATFORM_PS2)
#include <timer.h>
#elif defined(PLATFORM_PS3)
#include <sys/systime.h>
#elif defined(_WIN32)
#include <windows.h>
#elif defined(__APPLE__)
#include <mach/mach_time.h>
#else
#include <time.h>
#ifndef CLOCK_MONOTONIC
#include <sys/time.h>
#endif
#endif

uint64_t nowNanos(void) {
#if defined(PLATFORM_PS2)
    // kBUSCLK is bus clock ticks per second (~147 MHz).
    // Split to avoid u64 overflow in ticks * 1e9.
    uint64_t t = (uint64_t) GetTimerSystemTime();
    uint64_t clk = (uint64_t) kBUSCLK;
    uint64_t sec = t / clk;
    uint64_t rem = t % clk;
    return sec * 1000000000 + (rem * 1000000000) / clk;
#elif defined(PLATFORM_PS3)
    return ((double)__builtin_ppc_get_timebase()/(double)sysGetTimebaseFrequency());
#elif defined(_WIN32)
    static uint64_t freq = 0;
    if (freq == 0) {
        LARGE_INTEGER f;
        if (!QueryPerformanceFrequency(&f) || f.QuadPart == 0) {
            /* No high-res counter: fall back to GetTickCount (1 ms res). */
            return (int64_t)GetTickCount() * 1000000;
        }
        freq = (uint64_t)f.QuadPart;
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    uint64_t count = (uint64_t) now.QuadPart;
    uint64_t whole = count / freq;
    uint64_t frac  = count % freq;
    return whole * 1000000000 + frac * 1000000000 / freq;
#elif defined(__APPLE__)
    /*
     * clock_gettime() was only introduced in macOS 10.12 in 2016, this path works on every
     * macOS version, maybe even rhapsody. It is also actually accurate to nanosecond precision,
     * unlike clock_gettime(), which secretly truncates down to the nearest multiple of 1000.
     * It is probably also faster than clock_gettime(), since the kernel does all this same
     * logic behind the scenes, plus some other stuff. The only difference in behavior is that
     * it doesn't count time spent sleeping, which is probably undesirable for this anyway.
     */
    static double mach_time_factor = 0.0;
    if (mach_time_factor == 0.0) {
        mach_timebase_info_data_t machinfo;
        mach_timebase_info(&machinfo);
        mach_time_factor = (double)machinfo.numer / machinfo.denom;
    }
    return mach_absolute_time() * mach_time_factor;
#elif defined(CLOCK_MONOTONIC)
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000000000 + (uint64_t) ts.tv_nsec;
#else
    struct timeval tv;
    gettimeofday(&tv, NULL);
    return (uint64_t) tv.tv_sec * 1000000000 + (uint64_t) tv.tv_usec * 1000;
#endif
}

#ifndef BS_PROFILE_COMPILED_OUT
bool bsProfileEnabled, bsProfileGpuEnabled, bsProfileTiming;
static unsigned profileEvery=1,profileFrameOrdinal;
static uint64_t profileReportIntervalNs=UINT64_C(3000000000);
static uint64_t profileReadIntervalNs(const char* value) {
    unsigned ms=0;
    if(!value || !*value)return UINT64_C(3000000000);
    for(const unsigned char* p=(const unsigned char*)value;*p;++p) {
        if(*p<'0' || *p>'9' || ms>6000)return UINT64_C(3000000000);
        ms=ms*10+(*p-'0');if(ms>60000)return UINT64_C(3000000000);
    }
    return ms>=1000?(uint64_t)ms*1000000:UINT64_C(3000000000);
}

BSProfileStats bsProfile;
BSProfileTargets bsProfileTargets;
#include "stall_diagnostics_impl.h"
static uint64_t profileIntervalStart, profileLastGpu;
static unsigned profileDrawDepth;
static uint64_t profileDrawStart, profileDrawAdapterStart;
static uint64_t profileDrawDraws,profileDrawRequests,profileDrawVertices,profileDrawDriverNs;
static double profileClockCostNs;
typedef struct {
    int codeId;
    const char* name;
    uint64_t elapsed, other, calls, draws, requests, vertices, drawNs;
} BSProfileDrawHandler;
static BSProfileDrawHandler profileDrawHandlers[64];
static unsigned profileDrawHandlerCount;
static uint64_t profileDrawHandlerOverflow;
static int profileDrawHandlerActive = -1;
#ifdef __linux__
static struct rusage profileUsageStart;

static double profileCpuSeconds(struct timeval t) {
    return (double)t.tv_sec + (double)t.tv_usec / 1000000.0;
}
#endif

void BSProfile_reset(void) {
    profileFrameOrdinal=0;bsProfileTiming=bsProfileEnabled;
    unsigned resident = bsProfile.residentTiles;
    unsigned atlases = bsProfile.gpuAtlasTextures;
    unsigned sharedImages=bsProfile.sharedImages, sharedPairs=bsProfile.sharedPairs, sharedQuads=bsProfile.sharedQuads;
    bool sharedQuadEnabled=bsProfile.sharedQuadEnabled,sharedQuadBlocked=bsProfile.sharedQuadBlocked;
    bool sharedEnabled=bsProfile.sharedEnabled, sharedBlocked=bsProfile.sharedBlocked;
    unsigned lastTextureError = bsProfile.textureLastError;
    bool cacheAtlas=bsProfile.textureCacheAtlas;
    unsigned tileSide=bsProfile.textureTileSide;
    bool tileCompressed=bsProfile.textureTileCompressed;
    memset(&bsProfile, 0, sizeof(bsProfile));
    bsProfile.residentTiles = resident;
    bsProfile.gpuAtlasTextures = atlases;
    bsProfile.sharedImages=sharedImages;bsProfile.sharedPairs=sharedPairs;bsProfile.sharedQuads=sharedQuads;bsProfile.sharedQuadEnabled=sharedQuadEnabled;bsProfile.sharedQuadBlocked=sharedQuadBlocked;
    bsProfile.sharedEnabled=sharedEnabled;bsProfile.sharedBlocked=sharedBlocked;
    bsProfile.textureLastError = lastTextureError;
    bsProfile.textureCacheAtlas=cacheAtlas;
    bsProfile.textureTileSide=tileSide;
    bsProfile.textureTileCompressed=tileCompressed;
    profileDrawDepth = 0;
    profileDrawHandlerCount = 0;
    profileDrawHandlerOverflow = 0;
    profileDrawHandlerActive = -1;
    memset(profileDrawHandlers, 0, sizeof(profileDrawHandlers));
    if (!bsProfileEnabled) return;
    profileIntervalStart = profileLastGpu = BSProfile_clockNs();
#ifdef __linux__
    memset(&profileUsageStart, 0, sizeof(profileUsageStart));
    getrusage(RUSAGE_SELF, &profileUsageStart);
#endif
}

void BSProfile_init(void) {
    memset(&bsProfileTargets,0,sizeof(bsProfileTargets));
    const char* value = getenv("BUTTERSCOTCH_PROFILE");
    bsProfileEnabled = value && *value && strcmp(value, "0") != 0;
    value = getenv("BUTTERSCOTCH_PROFILE_GPU");
    bsProfileGpuEnabled = bsProfileEnabled && value && *value && strcmp(value, "0") != 0;
    value=getenv("BUTTERSCOTCH_PROFILE_EVERY");
    profileEvery=value?(unsigned)strtoul(value,NULL,10):1;
    if(profileEvery<1 || profileEvery>120)profileEvery=1;
    profileReportIntervalNs=profileReadIntervalNs(getenv("BUTTERSCOTCH_PROFILE_INTERVAL_MS"));
    BSProfile_reset();
    BSStall_init();
    if (bsProfileEnabled) {
        fprintf(stderr,"PERF: detailed timing every %u frame(s); counters/FPS cover every frame; timing averages use sampled frames\n",profileEvery);
        /* The launcher may enable profiling; these sparse reports bypass quiet mode. */
        fprintf(stderr, "PERF: detailed render profiling enabled; summaries every %.1fs; stages, events, text and GLES timers overlap. event_other excludes the GLES adapter, but is not VM-only.\n",profileReportIntervalNs/1e9);
        uint64_t clockStart = nowNanos();
        for (unsigned i = 0; i < 256; ++i) (void)nowNanos();
        profileClockCostNs = (nowNanos() - clockStart) / 257.0;
        fprintf(stderr, "PERF: estimated clock_read_us=%.3f; detailed timers add overhead.\n",
                profileClockCostNs / 1000.0);
        if (bsProfileGpuEnabled)
            fprintf(stderr, "PERF: glFinish probe enabled once per second; this changes CPU/GPU overlap. Present includes probe time.\n");
    }
}

void BSProfile_drawEventCodeBegin(int codeId, const char* name) {
    if (!bsProfileEnabled) return;
    ++bsProfile.drawEvents;
    if(!bsProfileTiming)return;
    if (profileDrawDepth++ == 0) {
        profileDrawHandlerActive = -1;
        if (codeId >= 0 && name) {
            unsigned i = 0;
            while (i < profileDrawHandlerCount && profileDrawHandlers[i].codeId != codeId) ++i;
            if (i < sizeof(profileDrawHandlers)/sizeof(profileDrawHandlers[0])) {
                if (i == profileDrawHandlerCount) {
                    ++profileDrawHandlerCount;
                    profileDrawHandlers[i].codeId = codeId;
                    profileDrawHandlers[i].name = name;
                }
                profileDrawHandlerActive = (int)i;
            } else ++profileDrawHandlerOverflow;
        }
        profileDrawStart = BSProfile_clockNs();
        profileDrawAdapterStart = bsProfile.ns[BS_PERF_ADAPTER];
        profileDrawDraws=bsProfile.draws;profileDrawRequests=bsProfile.drawRequests;
        profileDrawVertices=bsProfile.vertices;profileDrawDriverNs=bsProfile.ns[BS_PERF_GL_DRAW];
    }
}

void BSProfile_drawEventBegin(void) { BSProfile_drawEventCodeBegin(-1, NULL); }

void BSProfile_drawEventEnd(void) {
    if (!bsProfileEnabled || !bsProfileTiming || !profileDrawDepth) return;
    if (--profileDrawDepth == 0) {
        uint64_t elapsed = BSProfile_clockNs() - profileDrawStart;
        uint64_t adapter = bsProfile.ns[BS_PERF_ADAPTER] - profileDrawAdapterStart;
        BSProfile_add(BS_PERF_DRAW_EVENT, elapsed);
        /* Rendering builtins and state calls outside the adapter remain here. */
        uint64_t other = elapsed > adapter ? elapsed - adapter : 0;
        bsProfile.drawEventOtherNs += other;
        if (profileDrawHandlerActive >= 0) {
            BSProfileDrawHandler* handler = &profileDrawHandlers[profileDrawHandlerActive];
            handler->elapsed += elapsed;
            handler->other += other;
            ++handler->calls;
            handler->draws+=bsProfile.draws-profileDrawDraws;
            handler->requests+=bsProfile.drawRequests-profileDrawRequests;
            handler->vertices+=bsProfile.vertices-profileDrawVertices;
            handler->drawNs+=bsProfile.ns[BS_PERF_GL_DRAW]-profileDrawDriverNs;
        }
        profileDrawHandlerActive = -1;
    }
}

bool BSProfile_sampleGpu(void) {
    if (!bsProfileGpuEnabled || !bsProfileTiming) return false;
    uint64_t now = BSProfile_clockNs();
    if (now - profileLastGpu < 1000000000ull) return false;
    profileLastGpu = now;
    return true;
}

void BSProfile_frameEnd(uint64_t frameStart, int room) {
    if (!bsProfileEnabled) return;
    uint64_t now = BSProfile_clockNs();
    uint64_t frameNs = now - frameStart;
    if (frameNs > bsProfile.maxFrameNs) bsProfile.maxFrameNs = frameNs;
    ++bsProfile.frames;
    if(bsProfileTiming)++bsProfile.timedFrames;
    bsProfileTiming=(++profileFrameOrdinal%profileEvery)==0;
    uint64_t intervalNs = now - profileIntervalStart;
    if (intervalNs < profileReportIntervalNs) return;
    double seconds = (double)intervalNs / 1e9;
    double perFrameMs = 1.0 / ((bsProfile.timedFrames?bsProfile.timedFrames:1) * 1e6);
    double perTimedFrame=1.0/(bsProfile.timedFrames?bsProfile.timedFrames:1);
    fprintf(stderr,"PERF sampling: timed_frames=%llu total_frames=%llu every=%u\n",
            (unsigned long long)bsProfile.timedFrames,(unsigned long long)bsProfile.frames,profileEvery);
    double user = -1, system = -1, rss = -1, peak = -1;
    long minor = -1, major = -1;
#ifdef __linux__
    struct rusage usage;
    if (getrusage(RUSAGE_SELF, &usage) == 0) {
        user = 100.0 * (profileCpuSeconds(usage.ru_utime) - profileCpuSeconds(profileUsageStart.ru_utime)) / seconds;
        system = 100.0 * (profileCpuSeconds(usage.ru_stime) - profileCpuSeconds(profileUsageStart.ru_stime)) / seconds;
        peak = usage.ru_maxrss / 1024.0;
        minor = usage.ru_minflt - profileUsageStart.ru_minflt;
        major = usage.ru_majflt - profileUsageStart.ru_majflt;
    }
    FILE* status = fopen("/proc/self/status", "r");
    if (status) {
        char line[128];
        while (fgets(line, sizeof(line), status)) {
            unsigned long kb;
            if (sscanf(line, "VmRSS: %lu kB", &kb) == 1) { rss = kb / 1024.0; break; }
        }
        fclose(status);
    }
#endif
    fprintf(stderr, "PERF room=%d window=%.2fs frames=%llu fps=%.1f steps/s=%.1f cpu_usr=%.1f%% cpu_sys=%.1f%% rss=%.1fMiB peak=%.1fMiB faults=%ld/%ld(minor/major)\n",
            room, seconds, (unsigned long long)bsProfile.frames, bsProfile.rendered / seconds,
            bsProfile.steps / seconds, user, system, rss, peak, minor, major);
    fprintf(stderr, "PERF ms/frame: logic=%.2f audio=%.2f render=%.2f present=%.2f sleep=%.2f room=%.2f max_frame=%.2f max_logic=%.2f max_render=%.2f max_present=%.2f\n",
            bsProfile.ns[BS_PERF_STEP]*perFrameMs, bsProfile.ns[BS_PERF_AUDIO]*perFrameMs,
            bsProfile.ns[BS_PERF_RENDER]*perFrameMs, bsProfile.ns[BS_PERF_PRESENT]*perFrameMs,
            bsProfile.ns[BS_PERF_SLEEP]*perFrameMs, bsProfile.ns[BS_PERF_ROOM]*perFrameMs,
            bsProfile.maxFrameNs/1e6, bsProfile.maxNs[BS_PERF_STEP]/1e6,
            bsProfile.maxNs[BS_PERF_RENDER]/1e6, bsProfile.maxNs[BS_PERF_PRESENT]/1e6);
    fprintf(stderr, "PERF texture: hits=%llu misses=%llu evictions=%llu resident=%u read=%.2fMiB/s read_ms/frame=%.2f uploads=%llu upload=%.2fMiB/s upload_ms/frame=%.2f errors=%llu/%llu(read/upload) pages=%llu decode_ms=%.2f build_ms=%.2f requests/frame=%.1f draws/frame=%.1f vertices/frame=%.1f\n",
            (unsigned long long)bsProfile.tileHits, (unsigned long long)bsProfile.tileMisses,
            (unsigned long long)bsProfile.tileEvictions, bsProfile.residentTiles,
            bsProfile.readBytes / (seconds*1048576.0), bsProfile.ns[BS_PERF_TILE_READ]*perFrameMs,
            (unsigned long long)bsProfile.uploads, bsProfile.uploadBytes / (seconds*1048576.0),
            bsProfile.ns[BS_PERF_TILE_UPLOAD]*perFrameMs, (unsigned long long)bsProfile.readErrors,
            (unsigned long long)bsProfile.uploadErrors, (unsigned long long)bsProfile.pages,
            bsProfile.ns[BS_PERF_DECODE]/1e6, bsProfile.ns[BS_PERF_TILE_BUILD]/1e6,
            (double)bsProfile.drawRequests/bsProfile.frames,
            (double)bsProfile.draws/bsProfile.frames, (double)bsProfile.vertices/bsProfile.frames);
    fprintf(stderr, "PERF render stages ms/frame: views=%.2f gui=%.2f compose=%.2f draw_events=%.2f event_other=%.2f text=%.2f events/frame=%.1f text_calls/frame=%.1f\n",
            bsProfile.ns[BS_PERF_VIEWS]*perFrameMs, bsProfile.ns[BS_PERF_GUI]*perFrameMs,
            bsProfile.ns[BS_PERF_COMPOSE]*perFrameMs, bsProfile.ns[BS_PERF_DRAW_EVENT]*perFrameMs,
            bsProfile.drawEventOtherNs*perFrameMs, bsProfile.ns[BS_PERF_TEXT]*perFrameMs,
            (double)bsProfile.drawEvents/bsProfile.frames, (double)bsProfile.textCalls/bsProfile.frames);
    fprintf(stderr, "PERF GLES ms/frame: adapter=%.2f tile_cpu=%.2f state=%.2f bind=%.2f submit=%.2f draw_call=%.2f state_refreshes/frame=%.1f bind_calls/frame=%.1f bind_skips/frame=%.1f state_skips/frame=%.1f texture_syncs/frame=%.1f\n",
            bsProfile.ns[BS_PERF_ADAPTER]*perFrameMs, bsProfile.ns[BS_PERF_TILE_CPU]*perFrameMs,
            bsProfile.ns[BS_PERF_STATE]*perFrameMs, bsProfile.ns[BS_PERF_BIND]*perFrameMs,
            bsProfile.ns[BS_PERF_SUBMIT]*perFrameMs, bsProfile.ns[BS_PERF_GL_DRAW]*perFrameMs,
            (double)bsProfile.stateRefreshes/bsProfile.frames,
            (double)bsProfile.bindCalls/bsProfile.frames, (double)bsProfile.bindSkips/bsProfile.frames,
            (double)bsProfile.stateSkips/bsProfile.frames, (double)bsProfile.textureSyncs/bsProfile.frames);
    fprintf(stderr,"PERF quad UV plans/frame: hits=%.1f misses=%.1f builds=%.1f bypasses=%.1f\n",
        (double)bsProfile.quadPlanHits/bsProfile.frames,(double)bsProfile.quadPlanMisses/bsProfile.frames,
        (double)bsProfile.quadPlanBuilds/bsProfile.frames,(double)bsProfile.quadPlanBypasses/bsProfile.frames);
    fprintf(stderr,"PERF encoded uploads: native_reads_skipped=%llu native_copy_KiB_saved=%llu\n",
        (unsigned long long)bsProfile.encodedNativeReadSkips,
        (unsigned long long)bsProfile.encodedNativeReadSkips*32);
    fprintf(stderr,"PERF texture admission: retained=%llu streamed=%llu promotions=%llu\n",
        (unsigned long long)bsProfile.admissionRetained,(unsigned long long)bsProfile.admissionStreamed,
        (unsigned long long)bsProfile.admissionPromotions);
    fprintf(stderr,"PERF client stream: enabled=%d copy_budget_KiB=8 draw_limit=8 drains/frame=%.1f drain_ms=%.2f splits/frame=%.1f peak_copy_KiB=%llu oversized=%llu\n",
            bsProfile.clientStreamEnabled,(double)bsProfile.clientStreamDrains/bsProfile.frames,
            bsProfile.ns[BS_PERF_STREAM_DRAIN]*perFrameMs,(double)bsProfile.clientStreamSplits/bsProfile.frames,
            (unsigned long long)((bsProfile.clientStreamPeakBytes+1023)/1024),(unsigned long long)bsProfile.clientStreamOversized);
    if (bsProfileGpuEnabled) {
        fprintf(stderr, "PERF GPU completion probe: samples=%llu wait_avg=%.2fms wait_max=%.2fms (not GPU utilization)\n",
                (unsigned long long)bsProfile.gpuSamples,
                bsProfile.gpuSamples ? bsProfile.ns[BS_PERF_GPU_WAIT]/(bsProfile.gpuSamples*1e6) : 0,
                bsProfile.maxNs[BS_PERF_GPU_WAIT]/1e6);
    }
    fprintf(stderr, "PERF tiles/frame: candidates=%.1f culled=%.1f chunks_culled=%.1f grid_cells=%.1f geometry_hits=%.1f geometry_misses=%.1f geometry_bypasses=%.1f atlas_textures=%u atlas_alloc_failures=%llu\n",
            (double)bsProfile.tileCandidates/bsProfile.frames, (double)bsProfile.tileCulled/bsProfile.frames,
            (double)bsProfile.tileChunksCulled/bsProfile.frames, (double)bsProfile.tileGridVisited/bsProfile.frames,
            (double)bsProfile.tileGeometryHits/bsProfile.frames, (double)bsProfile.tileGeometryMisses/bsProfile.frames,
            (double)bsProfile.tileGeometryBypasses/bsProfile.frames,
            bsProfile.gpuAtlasTextures, (unsigned long long)bsProfile.atlasAllocationFailures);
    fprintf(stderr, "PERF text CPU ms/frame: setup=%.2f prepare=%.2f glyphs=%.1f unrotated=%.1f width_passes=%.1f tile_fast=%.1f tile_general=%.1f string_borrows=%.1f string_copies=%.1f clocks=%.1f clock_est_ms=%.2f handler_overflow=%llu\n",
            bsProfile.ns[BS_PERF_TEXT_SETUP]*perFrameMs, bsProfile.ns[BS_PERF_TEXT_PREPARE]*perFrameMs,
            (double)bsProfile.textGlyphs/bsProfile.frames, (double)bsProfile.textUnrotatedGlyphs/bsProfile.frames,
            (double)bsProfile.textWidthPasses/bsProfile.frames, (double)bsProfile.tileFastTriangles/bsProfile.frames,
            (double)bsProfile.tileGeneralPrimitives/bsProfile.frames,
            (double)bsProfile.textStringBorrows/bsProfile.frames, (double)bsProfile.textStringCopies/bsProfile.frames,
            (double)bsProfile.clockReads/bsProfile.frames,
            bsProfile.clockReads*profileClockCostNs/(bsProfile.frames*1e6), (unsigned long long)profileDrawHandlerOverflow);
    fprintf(stderr,"PERF targets: native=%dx%d app=%dx%d storage=%dx%d screen=%dx%d app_view_max=%dx%d app_draws/frame=%.1f host_draws/frame=%.1f custom_draws/frame=%.1f custom_view_max=%dx%d\n",
            bsProfileTargets.nativeW,bsProfileTargets.nativeH,bsProfileTargets.appW,bsProfileTargets.appH,
            bsProfileTargets.storageW,bsProfileTargets.storageH,bsProfileTargets.screenW,bsProfileTargets.screenH,
            bsProfile.appViewportW,bsProfile.appViewportH,(double)bsProfile.appDraws/bsProfile.frames,
            (double)bsProfile.hostDraws/bsProfile.frames,(double)bsProfile.customDraws/bsProfile.frames,
            bsProfile.customViewportW,bsProfile.customViewportH);
    fprintf(stderr,"PERF batches/frame: texture=%.1f state_or_barrier=%.1f capacity=%.1f mode=%.1f direct=%.1f unicode=%.1f unicode_binary=%.1f disjoint_merges=%.1f\n",
            (double)bsProfile.flushTexture/bsProfile.frames,(double)bsProfile.flushBarrier/bsProfile.frames,
            (double)bsProfile.flushCapacity/bsProfile.frames,(double)bsProfile.flushMode/bsProfile.frames,
            (double)bsProfile.directDraws/bsProfile.frames,(double)bsProfile.textUnicodeGlyphs/bsProfile.frames,
            (double)bsProfile.textUnicodeBinaryGlyphs/bsProfile.frames,(double)bsProfile.disjointMerges/bsProfile.frames);
    fprintf(stderr,"PERF atlas cold/frame: stage_reuse=%.1f stage_rebuild=%.1f preload_cells=%.1f preload_groups=%.1f preload_skipped=%.1f preload_ms=%.2f\n",
            (double)bsProfile.atlasStageHits/bsProfile.frames,(double)bsProfile.atlasStageMisses/bsProfile.frames,
            (double)bsProfile.atlasPreloadCells/bsProfile.frames,(double)bsProfile.atlasPreloadGroups/bsProfile.frames,
            (double)bsProfile.atlasPreloadSkipped/bsProfile.frames,bsProfile.ns[BS_PERF_PRELOAD]*perFrameMs);
    fprintf(stderr,"PERF streaming/frame: camera_changes=%.1f grouped_evictions=%.1f protected_groups=%.1f animation_cells=%.1f\n",
            (double)bsProfile.atlasCameraChanges/bsProfile.frames,(double)bsProfile.atlasStreamEvictions/bsProfile.frames,
            (double)bsProfile.atlasProtectedGroups/bsProfile.frames,(double)bsProfile.atlasAnimationCells/bsProfile.frames);
    fprintf(stderr,"PERF render reuse/frame: atlas_queue_joins=%.1f page_lookup_hits=%.1f page_lookup_misses=%.1f view_bounds_hits=%.1f\n",
            (double)bsProfile.atlasQueueJoins/bsProfile.frames,(double)bsProfile.pageLookupHits/bsProfile.frames,
            (double)bsProfile.pageLookupMisses/bsProfile.frames,(double)bsProfile.viewBoundsHits/bsProfile.frames);
    fprintf(stderr,"PERF scenery/frame: instances=%.1f scripted=%.1f default=%.1f quad_tests=%.1f quad_culled=%.1f rect_frustum=%.1f dispatch_hits=%.1f dispatch_misses=%.1f\n",
            (double)bsProfile.drawInstances/bsProfile.frames,(double)bsProfile.drawScriptedInstances/bsProfile.frames,
            (double)bsProfile.drawDefaultInstances/bsProfile.frames,(double)bsProfile.quadCullQueries/bsProfile.frames,
            (double)bsProfile.quadCullRejected/bsProfile.frames,(double)bsProfile.rectFrustumChecks/bsProfile.frames,
            (double)bsProfile.drawDispatchHits/bsProfile.frames,(double)bsProfile.drawDispatchMisses/bsProfile.frames);
    fprintf(stderr,"PERF asset layers/frame: sprite_elements=%.1f tile_fast_lookups=%.1f element_steps=%.1f\n",
            (double)bsProfile.assetSpriteElements/bsProfile.frames,(double)bsProfile.assetTileFastLookups/bsProfile.frames,
            (double)bsProfile.assetElementSteps/bsProfile.frames);
    fprintf(stderr,"PERF tile grouping/frame: triangles=%.1f cells=%.1f runs_saved=%.1f\n",
            (double)bsProfile.tileGroupedTriangles/bsProfile.frames,(double)bsProfile.tileGroupedCells/bsProfile.frames,
            (double)bsProfile.tileGroupRunsSaved/bsProfile.frames);
    fprintf(stderr,"PERF tile assets: hits=%llu builds=%llu errors=%llu entries=%llu ordinary=%llu backing_KiB=%llu recycles=%llu\n",
            (unsigned long long)bsProfile.tileAssetHits,(unsigned long long)bsProfile.tileAssetBuilds,
            (unsigned long long)bsProfile.tileAssetErrors,(unsigned long long)bsProfile.tileAssetEntries,
            (unsigned long long)bsProfile.tileAssetOrdinaryEntries,(unsigned long long)(bsProfile.tileAssetBackingBytes/1024),
            (unsigned long long)bsProfile.tileAssetRecycles);
    fprintf(stderr,"PERF texture pak: hits=%llu misses=%llu builds=%llu errors=%llu tile_reads=%llu ram_hits=%llu\n",
            (unsigned long long)bsProfile.pakHits,(unsigned long long)bsProfile.pakMisses,
            (unsigned long long)bsProfile.pakBuilds,(unsigned long long)bsProfile.pakErrors,(unsigned long long)bsProfile.pakTileReads,(unsigned long long)bsProfile.pakRamHits);
    fprintf(stderr,"PERF warm CPU/frame: quad_fast=%.1f pointer_skips=%.1f text_runs=%.1f uniform_text=%.1f\n",
            (double)bsProfile.quadFast/bsProfile.frames,(double)bsProfile.pointerSkips/bsProfile.frames,
            (double)bsProfile.textRuns/bsProfile.frames,(double)bsProfile.textUniformColors/bsProfile.frames);
    fprintf(stderr,"PERF transparency/frame: zero_requests=%.1f empty_batches=%.1f opaque_batches=%.1f\n",
            (double)bsProfile.alphaZeroRequests/bsProfile.frames,(double)bsProfile.alphaEmptyBatches/bsProfile.frames,
            (double)bsProfile.alphaOpaqueBatches/bsProfile.frames);
    fprintf(stderr,"PERF text reuse: layout_hits=%llu layout_misses=%llu layout_builds=%llu glyphs_culled=%llu font_hits=%llu font_builds=%llu font_fallbacks=%llu font_texture_breaks=%llu\n",
            (unsigned long long)bsProfile.textLayoutHits,(unsigned long long)bsProfile.textLayoutMisses,
            (unsigned long long)bsProfile.textLayoutBuilds,(unsigned long long)bsProfile.textGlyphCulled,(unsigned long long)bsProfile.fontBankHits,
            (unsigned long long)bsProfile.fontBankBuilds,(unsigned long long)bsProfile.fontBankFallbacks,
            (unsigned long long)bsProfile.fontTextureBreaks);
    fprintf(stderr,"PERF opaque cover/frame: batches=%.1f vertices=%.1f clears=%.1f\n",
            (double)bsProfile.coverBatches/bsProfile.frames,(double)bsProfile.coverVertices/bsProfile.frames,
            (double)bsProfile.coverClears/bsProfile.frames);
    fprintf(stderr,"PERF GPU texture health: prior_errors=%llu oom=%llu invalid=%llu other=%llu recovery_attempts=%llu last_error=0x%04x\n",
            (unsigned long long)bsProfile.texturePriorErrors,(unsigned long long)bsProfile.textureOOM,
            (unsigned long long)bsProfile.textureInvalid,(unsigned long long)bsProfile.textureOtherErrors,
            (unsigned long long)bsProfile.textureRecoveryAttempts,bsProfile.textureLastError);
    fprintf(stderr,"PERF atlas recovery: attempts=%llu fallback_resets=%llu\n",
            (unsigned long long)bsProfile.atlasRecoveryAttempts,(unsigned long long)bsProfile.atlasFallbackResets);
    fprintf(stderr,"PERF cache policy: mode=%s resident=%u atlas_images=%u pressure_fallbacks=%llu tile_size=%u compressed=%u\n",
            bsProfile.textureCacheAtlas?"atlas":"individual",bsProfile.residentTiles,bsProfile.gpuAtlasTextures,
            (unsigned long long)bsProfile.atlasPressureFallbacks,bsProfile.textureTileSide,
            (unsigned)bsProfile.textureTileCompressed);
    fprintf(stderr,"PERF cache recovery: limit=%u no_grow=%u probe_pending=%u probe_ms=%llu oom_total=%llu probes=%llu successes=%llu ram_valid=%u ram_pressure=%u ram_available_KiB=%llu native_pixels_KiB=%llu external_KiB=%llu footprint_known=%u\n",
            bsProfile.cacheLimitSlots,(unsigned)bsProfile.cacheNoGrow,(unsigned)bsProfile.cacheProbePending,
            (unsigned long long)bsProfile.cacheProbeDelayMs,(unsigned long long)bsProfile.cacheOomTotal,
            (unsigned long long)bsProfile.cacheProbeAttempts,(unsigned long long)bsProfile.cacheProbeSuccesses,
            (unsigned)bsProfile.cacheRamValid,(unsigned)bsProfile.cacheRamPressure,
            (unsigned long long)bsProfile.cacheRamAvailableKiB,
            (unsigned long long)(bsProfile.cacheNativePixelBytes/1024),
            (unsigned long long)(bsProfile.cacheExternalBytes/1024),(unsigned)bsProfile.cacheFootprintKnown);
    fprintf(stderr,"PERF texture RAM: used_KiB=%llu limit_KiB=%llu max_KiB=%llu hits=%llu misses=%llu palette_hits=%llu palette_misses=%llu pak_palettes=%llu grows=%llu trims=%llu alloc_failures=%llu\n",
            (unsigned long long)(bsProfile.cpuTextureBytes/1024),(unsigned long long)(bsProfile.cpuTextureLimit/1024),
            (unsigned long long)(bsProfile.cpuTextureMaximum/1024),(unsigned long long)bsProfile.cpuTextureHits,
            (unsigned long long)bsProfile.cpuTextureMisses,(unsigned long long)bsProfile.cpuPaletteHits,
            (unsigned long long)bsProfile.cpuPaletteMisses,(unsigned long long)bsProfile.cpuPakPalettes,(unsigned long long)bsProfile.cpuTextureGrows,
            (unsigned long long)bsProfile.cpuTextureTrims,(unsigned long long)bsProfile.cpuTextureAllocationFailures);
    fprintf(stderr,"PERF texture sharing: enabled=%u images=%u pairs=%u builds=%llu palette_rejects=%llu fallbacks=%llu blocked=%u\n",
            (unsigned)bsProfile.sharedEnabled,bsProfile.sharedImages,bsProfile.sharedPairs,
            (unsigned long long)bsProfile.sharedBuilds,(unsigned long long)bsProfile.sharedPaletteRejects,
            (unsigned long long)bsProfile.sharedFallbacks,(unsigned)bsProfile.sharedBlocked);
    fprintf(stderr,"PERF tile layer batching/frame: packets=%.1f driver_draws=%.1f flushes=%.1f\n",
            (double)bsProfile.tileLayerPackets/bsProfile.frames,(double)bsProfile.tileLayerDraws/bsProfile.frames,
            (double)bsProfile.tileLayerFlushes/bsProfile.frames);
    fprintf(stderr,"PERF four-slice sharing: enabled=%u quads=%u builds=%llu rejects=%llu fallbacks=%llu blocked=%u\n",
            (unsigned)bsProfile.sharedQuadEnabled,bsProfile.sharedQuads,(unsigned long long)bsProfile.sharedQuadBuilds,
            (unsigned long long)bsProfile.sharedQuadRejects,(unsigned long long)bsProfile.sharedQuadFallbacks,(unsigned)bsProfile.sharedQuadBlocked);
    fprintf(stderr,"PERF ordered packets/frame: packets=%.1f draws=%.1f merges=%.1f overlap_edges=%.1f capacity=%.1f fallbacks=%.1f\n",
            (double)bsProfile.packetBatchPackets/bsProfile.frames,(double)bsProfile.packetBatchDraws/bsProfile.frames,
            (double)bsProfile.packetBatchMerges/bsProfile.frames,(double)bsProfile.packetBatchOverlapEdges/bsProfile.frames,
            (double)bsProfile.packetBatchCapacity/bsProfile.frames,(double)bsProfile.packetBatchFallbacks/bsProfile.frames);
    fprintf(stderr,"PERF geometry contexts: hits=%llu misses=%llu\n",
            (unsigned long long)bsProfile.geometryContextHits,(unsigned long long)bsProfile.geometryContextMisses);
    fprintf(stderr,"PERF static tile runs: hits=%llu misses=%llu builds=%llu invalidations=%llu aborts=%llu vertices=%llu\n",
            (unsigned long long)bsProfile.staticRunHits,(unsigned long long)bsProfile.staticRunMisses,(unsigned long long)bsProfile.staticRunBuilds,
            (unsigned long long)bsProfile.staticRunInvalidations,(unsigned long long)bsProfile.staticRunAborts,(unsigned long long)bsProfile.staticRunVertices);
    fprintf(stderr,"PERF adaptive pacing: enabled=%u active=%u guarded=%u target=%.1f presented=%llu skipped=%llu suppressed=%llu/%llu full_ms=%.2f skip_ms=%.2f\n",
            (unsigned)bsProfile.adaptiveEnabled,(unsigned)bsProfile.adaptiveActive,(unsigned)bsProfile.adaptiveGuarded,
            bsProfile.adaptivePeriod?1e9/bsProfile.adaptivePeriod:0,(unsigned long long)bsProfile.presented,(unsigned long long)bsProfile.adaptiveSkipped,
            (unsigned long long)bsProfile.suppressedDraws,(unsigned long long)bsProfile.suppressedClears,bsProfile.adaptiveFullWork/1e6,bsProfile.adaptiveSkipWork/1e6);
    fprintf(stderr,"PERF deferred frames: queued=%llu executed=%llu overwritten=%llu readbacks=%llu cancellations=%llu capacity_fallbacks=%llu view_culled=%llu\n",
            (unsigned long long)bsProfile.deferredRecorded,(unsigned long long)bsProfile.deferredExecuted,
            (unsigned long long)bsProfile.deferredDiscarded,(unsigned long long)bsProfile.deferredReadbacks,
            (unsigned long long)bsProfile.deferredCancelled,(unsigned long long)bsProfile.deferredOverflows,(unsigned long long)bsProfile.deferredViewCulled);
    fprintf(stderr,"PERF quad grouping: quads=%llu cells=%llu static_run_bypasses=%llu\n",
            (unsigned long long)bsProfile.quadGrouped,(unsigned long long)bsProfile.quadGroupedCells,(unsigned long long)bsProfile.staticRunBypasses);
    fprintf(stderr,"PERF wave strips/frame: quads=%.1f cells=%.1f dependency_edges_saved=%.1f\n",
            (double)bsProfile.waveStripQuads/bsProfile.frames,(double)bsProfile.waveStripCells/bsProfile.frames,
            (double)bsProfile.packetAxisSeparated/bsProfile.frames);
    fprintf(stderr,"PERF wave plans/frame: hits=%.1f misses=%.1f builds=%.1f bypasses=%.1f\n",
            (double)bsProfile.wavePlanHits/bsProfile.frames,(double)bsProfile.wavePlanMisses/bsProfile.frames,
            (double)bsProfile.wavePlanBuilds/bsProfile.frames,(double)bsProfile.wavePlanBypasses/bsProfile.frames);
    fprintf(stderr,"PERF quad split cache: hits=%llu misses=%llu builds=%llu unfit=%llu pieces=%llu\n",
            (unsigned long long)bsProfile.quadSplitHits,(unsigned long long)bsProfile.quadSplitMisses,
            (unsigned long long)bsProfile.quadSplitBuilds,(unsigned long long)bsProfile.quadSplitUnfit,(unsigned long long)bsProfile.quadSplitPieces);
    int ranked[3] = {-1,-1,-1};
    for (int rank=0;rank<3;++rank) {
        int best=-1;
        for (unsigned i=0;i<profileDrawHandlerCount;++i) {
            if (!profileDrawHandlers[i].calls || (int)i==ranked[0] || (int)i==ranked[1]) continue;
            if (best<0 || profileDrawHandlers[i].other>profileDrawHandlers[best].other ||
                (profileDrawHandlers[i].other==profileDrawHandlers[best].other && profileDrawHandlers[i].elapsed>profileDrawHandlers[best].elapsed)) best=(int)i;
        }
        if (best<0) break;
        ranked[rank]=best;
        BSProfileDrawHandler* handler=&profileDrawHandlers[best];
        fprintf(stderr,"PERF Draw #%d code=%d name=%.72s total_ms/frame=%.2f outside_adapter_ms/frame=%.2f calls/frame=%.1f\n",
                rank+1,handler->codeId,handler->name,handler->elapsed*perFrameMs,handler->other*perFrameMs,
                (double)handler->calls*perTimedFrame);
    }
    int renderRanked[3]={-1,-1,-1};
    for(int rank=0;rank<3;++rank) {
        int best=-1;
        for(unsigned i=0;i<profileDrawHandlerCount;++i) {
            if(!profileDrawHandlers[i].calls || (int)i==renderRanked[0] || (int)i==renderRanked[1])continue;
            if(best<0 || profileDrawHandlers[i].elapsed>profileDrawHandlers[best].elapsed)best=(int)i;
        }
        if(best<0)break;renderRanked[rank]=best;BSProfileDrawHandler* h=&profileDrawHandlers[best];
        fprintf(stderr,"PERF Render #%d code=%d name=%.72s total_ms/frame=%.2f driver_ms/frame=%.2f draws/frame=%.1f packets/frame=%.1f vertices/frame=%.1f calls/frame=%.1f\n",
                rank+1,h->codeId,h->name,h->elapsed*perFrameMs,h->drawNs*perFrameMs,
                (double)h->draws*perTimedFrame,(double)h->requests*perTimedFrame,
                (double)h->vertices*perTimedFrame,(double)h->calls*perTimedFrame);
    }
    BSStall_report();
    fflush(stderr);
    BSProfile_reset();
}

#endif /* BS_PROFILE_COMPILED_OUT: real frame clock above is always retained. */
