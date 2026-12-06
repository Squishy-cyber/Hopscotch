#include <time.h>
#include <sys/utsname.h>
static unsigned tileCacheSlotLimit=TILE_CACHE_SLOTS;
static struct {
    bool enabled,checked,valid,pressure,trim,oom,retryPending,gpuProbePending,oomSnapshot,roomKnown,roomCredit;
    int room;
    unsigned healthy,lowSamples,criticalSamples,growthFloor,gpuProbeCeiling;
    unsigned probeFailures,probeFailureResidents,externalUsed;bool externalKnown,probeFailureFootprintKnown;
    uint64_t externalBytes,probeFailureExternalBytes,probeFailureNativeBytes;
    struct {GLuint texture;uint64_t bytes;} external[128];
    uint64_t rssKiB,availableKiB,checkedMs,ramGrowAfterMs,gpuRetryAfterMs;
    uint64_t gpuProbeAfterMs,gpuProbeBackoffMs,gpuOomTotal,gpuProbeAttempts,gpuProbeSuccesses;
} tileMemory;
static uint64_t tileMemoryNow(void) {
    struct timespec t;if(clock_gettime(CLOCK_MONOTONIC,&t))return 0;
    return (uint64_t)t.tv_sec*1000+t.tv_nsec/1000000;
}
static bool tileMemoryReadFiles(const char* status,const char* meminfo,uint64_t* rss,uint64_t* available) {
    FILE* f=fopen(status,"r");if(!f)return false;
    char line[256];unsigned long long n;bool haveRSS=false,haveAvailable=false,haveFree=false;
    while(fgets(line,sizeof(line),f))if(sscanf(line,"VmRSS: %llu kB",&n)==1){*rss=n;haveRSS=true;break;}
    fclose(f);f=fopen(meminfo,"r");if(!f)return false;
    uint64_t freeKiB=0,buffers=0,cached=0,reclaim=0,shared=0,dirty=0,total=0;
    while(fgets(line,sizeof(line),f)) {
        if(sscanf(line,"MemAvailable: %llu kB",&n)==1){*available=n;haveAvailable=true;}
        else if(sscanf(line,"MemFree: %llu kB",&n)==1){freeKiB=n;haveFree=true;}
        else if(sscanf(line,"MemTotal: %llu kB",&n)==1)total=n;
        else if(sscanf(line,"Buffers: %llu kB",&n)==1)buffers=n;
        else if(sscanf(line,"Cached: %llu kB",&n)==1)cached=n;
        else if(sscanf(line,"SReclaimable: %llu kB",&n)==1)reclaim=n;
        else if(sscanf(line,"Shmem: %llu kB",&n)==1)shared=n;
        else if(sscanf(line,"Dirty: %llu kB",&n)==1)dirty+=n;
        else if(sscanf(line,"Writeback: %llu kB",&n)==1)dirty+=n;
    }
    fclose(f);
    if(!haveAvailable){uint64_t gross=freeKiB+buffers+cached+reclaim;*available=gross>shared+dirty?gross-shared-dirty:0;}
    if(total&&*available>total)*available=total;
    return haveRSS&&(haveAvailable||haveFree);
}
static bool tileMemoryRead(uint64_t* rss,uint64_t* available){return tileMemoryReadFiles("/proc/self/status","/proc/meminfo",rss,available);}
#ifndef GLES1_MEMORY_NOW
#define GLES1_MEMORY_NOW tileMemoryNow
#endif
#ifndef GLES1_MEMORY_READ
#define GLES1_MEMORY_READ tileMemoryRead
#endif
/* Two small diagnostic-only snapshots per game: startup and first confirmed
 * OOM. Buddy orders distinguish total free RAM from contiguous high-order
 * blocks. Do not read the vmem sysfs dump: that handler emits unbounded printk
 * output and dereferences other processes while holding its allocator lock. */
static void tileMemoryDiagnostic(const char* stage,GLuint failedObject) {
    if(!bsProfileEnabled)return;
    struct utsname system;
    if(!uname(&system))fprintf(stderr,"GPU SYSTEM: stage=%s kernel=%s\n",stage,system.release);
    FILE* stats=fopen("/proc/vmstat","r");
    if(stats){char key[80];unsigned long long value;
        while(fscanf(stats,"%79s %llu",key,&value)==2)
            if(!strcmp(key,"compact_stall") || !strcmp(key,"compact_success") || !strcmp(key,"compact_fail"))
                fprintf(stderr,"GPU SYSTEM: stage=%s %s=%llu\n",stage,key,value);
        fclose(stats);
    }
    uint64_t rss=0,available=0;bool valid=GLES1_MEMORY_READ(&rss,&available);
    fprintf(stderr,"GPU MEMORY: stage=%s resident=%u limit=%u external_KiB=%llu ram_valid=%d rss_KiB=%llu available_KiB=%llu\n",
        stage,tileResidentCount(failedObject),tileCacheSlotLimit,(unsigned long long)(tileMemory.externalBytes/1024),valid,
        (unsigned long long)rss,(unsigned long long)available);
    FILE* f=fopen("/proc/buddyinfo","r");
    if(!f){fprintf(stderr,"GPU MEMORY: buddyinfo unavailable\n");return;}
    char line[256];unsigned lines=0;
    while(lines++<4 && fgets(line,sizeof(line),f)) {
        size_t len=strlen(line);bool complete=len && line[len-1]=='\n';
        if(!complete){int ch;while((ch=fgetc(f))!=EOF && ch!='\n'){} }
        fprintf(stderr,"GPU MEMORY: buddy %s%s",line,complete?"":" [truncated]\n");
    }
    fclose(f);
}
static void tileMemoryReset(void) {
    memset(&tileMemory,0,sizeof(tileMemory));tileCacheSlotLimit=TILE_CACHE_SLOTS;
    tileMemory.gpuProbeBackoffMs=1000;tileMemory.externalKnown=true;
    const char* v=getenv("BUTTERSCOTCH_GLES_RAM_CACHE");tileMemory.enabled=v&&*v&&strcmp(v,"0");
}
static void tileMemoryPoll(void) {
    if(!tileMemory.enabled)return;
    uint64_t now=GLES1_MEMORY_NOW();
    if(tileMemory.checked&&now-tileMemory.checkedMs<1000)return;
    tileMemory.checked=true;tileMemory.checkedMs=now;
    tileMemory.valid=GLES1_MEMORY_READ(&tileMemory.rssKiB,&tileMemory.availableKiB);
    if(!tileMemory.valid){tileMemory.healthy=tileMemory.lowSamples=tileMemory.criticalSamples=0;return;}
    /* RSS limits growth; only low system headroom causes RAM-driven eviction.
     * A large game with 24 MiB available must not lose a healthy texture cache. */
    if(tileMemory.availableKiB<8u*1024) {
        tileMemory.pressure=true;tileMemory.healthy=0;++tileMemory.lowSamples;
        tileMemory.criticalSamples=tileMemory.availableKiB<6u*1024?tileMemory.criticalSamples+1:0;
        if(tileMemory.lowSamples>=2&&tileCacheSlotLimit>128){
            tileCacheSlotLimit-=16;tileMemory.trim=true;
            if(bsProfileEnabled)fprintf(stderr,"RAM CACHE: trim limit=%u KiB available=%llu KiB\n",tileCacheSlotLimit*32,(unsigned long long)tileMemory.availableKiB);
        }
        if(tileMemory.ramGrowAfterMs<now+10000)tileMemory.ramGrowAfterMs=now+10000;
    } else if(tileMemory.availableKiB>=16u*1024) {
        tileMemory.lowSamples=tileMemory.criticalSamples=0;
        if(tileMemory.healthy<3)++tileMemory.healthy;
        if(tileMemory.healthy>=3)tileMemory.pressure=false;
    } else tileMemory.healthy=tileMemory.lowSamples=tileMemory.criticalSamples=0;
}
static bool tileMemoryMaybeGrow(void) {
    if(!tileMemory.enabled||tileCacheNoGrow||tileCacheSlotLimit>=TILE_CACHE_MAX_SLOTS)return false;
    tileMemoryPoll();uint64_t now=GLES1_MEMORY_NOW();
    if(!tileMemory.valid||tileMemory.pressure||tileMemory.healthy<3||tileMemory.rssKiB>64u*1024||
       tileMemory.availableKiB<16u*1024||now<tileMemory.ramGrowAfterMs||now<tileMemory.gpuRetryAfterMs)return false;
    tileMemory.growthFloor=tileCacheSlotLimit;tileCacheSlotLimit+=16;tileMemory.ramGrowAfterMs=now+1000;
    if(bsProfileEnabled)fprintf(stderr,"RAM CACHE: growth probe limit=%u KiB rss=%llu available=%llu KiB\n",tileCacheSlotLimit*32,(unsigned long long)tileMemory.rssKiB,(unsigned long long)tileMemory.availableKiB);
    return true;
}
/* A real GPU limit is distinct from a RAM cap. Preserve residents while
 * allowing sparse proofs that a transient allocation limit has recovered. */
static void tileMemoryOOM(bool atlas,GLuint failedObject) {
    ++tileMemory.gpuOomTotal;
    if(bsProfileEnabled && !tileMemory.oomSnapshot){tileMemory.oomSnapshot=true;tileMemoryDiagnostic("first-oom",failedObject);}
    uint64_t now=GLES1_MEMORY_NOW();
    if(tileMemory.gpuProbeCeiling<tileCacheSlotLimit)tileMemory.gpuProbeCeiling=tileCacheSlotLimit;
    if(!tileMemory.gpuProbePending) {
        uint64_t delay=tileMemory.gpuProbeBackoffMs?tileMemory.gpuProbeBackoffMs:1000;
        tileMemory.gpuProbePending=true;tileMemory.gpuProbeAfterMs=now+delay;
        tileMemory.gpuProbeBackoffMs=delay<15000?delay*2:30000;
    }
    /* Repeated replacement failures must not continually postpone a pending
     * capacity probe. RAM pressure may defer it, but cannot erase its deadline. */
    if(!tileMemory.enabled)return;
    unsigned resident=tileResidentCount(failedObject),limit=tileCacheSlotLimit>16?tileCacheSlotLimit-16:16;
    unsigned occupied=atlas?limit:(resident+15)/16*16;if(occupied<16)occupied=16;
    if(tileMemory.growthFloor&&limit>tileMemory.growthFloor)limit=tileMemory.growthFloor;
    unsigned safeFloor=resident<tileCacheSlotLimit?resident:tileCacheSlotLimit;
    limit=limit<occupied?limit:occupied;
    /* A failed extra allocation does not invalidate already-resident images.
     * Preserve that proven footprint, while respecting a pending lower RAM
     * cap. A texture OOM does not measure the draw-command heap: subtracting
     * a guessed command reserve here evicts valid images and can turn a
     * fitting working set into continuous upload/eviction churn. Surface
     * OOM recovery separately reclaims its measured native storage. */
    tileCacheSlotLimit=limit<safeFloor?safeFloor:limit;tileMemory.growthFloor=0;
    tileMemory.trim=tileMemory.oom=tileMemory.retryPending=true;
    uint64_t deadline=now+30000;
    if(tileMemory.gpuRetryAfterMs<deadline)tileMemory.gpuRetryAfterMs=deadline;
    if(bsProfileEnabled)fprintf(stderr,"RAM CACHE: GPU OOM limit=%u KiB; bounded capacity retry pending\n",tileCacheSlotLimit*32);
}
/* Only completed non-cache images enter this bounded registry. Tracking net
 * live storage prevents a same-size capture replacement from masquerading as
 * new headroom. Cache victim/repacking deletes never enter this registry. */
void GLLegacyGLES1_trackTextureStorage(GLuint texture,uint64_t bytes) {
    if(!texture || !bytes)return;
    unsigned freeSlot=tileMemory.externalUsed;
    for(unsigned i=0;i<tileMemory.externalUsed;++i) {
        if(tileMemory.external[i].texture==texture) {
            tileMemory.externalBytes-=tileMemory.external[i].bytes;
            tileMemory.external[i].bytes=bytes;tileMemory.externalBytes+=bytes;return;
        }
        if(!tileMemory.external[i].texture && freeSlot==tileMemory.externalUsed)freeSlot=i;
    }
    if(freeSlot<128) {
        if(freeSlot==tileMemory.externalUsed)++tileMemory.externalUsed;
        tileMemory.external[freeSlot].texture=texture;tileMemory.external[freeSlot].bytes=bytes;
        tileMemory.externalBytes+=bytes;
    } else tileMemory.externalKnown=false; // Unknown live storage cannot prove a net release.
}
static void tileMemoryStorageDeleted(GLuint texture) {
    if(!texture)return;
    for(unsigned i=0;i<tileMemory.externalUsed;++i)if(tileMemory.external[i].texture==texture) {
        tileMemory.externalBytes-=tileMemory.external[i].bytes;
        tileMemory.external[i].texture=0;tileMemory.external[i].bytes=0;
        while(tileMemory.externalUsed && !tileMemory.external[tileMemory.externalUsed-1].texture)--tileMemory.externalUsed;
        return;
    }
}
/* Native pixel storage, not the driver's full heap usage. Individual/shared
 * cells have exact equal-area storage; partially occupied 512px atlases do
 * not. Unknown external images or atlas storage cannot prove a net release. */
static bool tileMemoryNativeFootprint(unsigned resident,uint64_t* bytes) {
    *bytes=0;
    if(!tileMemory.externalKnown || tileAtlasImageCount())return false;
    unsigned side=compressedTileUploads && compressedHalfResolution?64u:128u;
    uint64_t cacheBytes=(uint64_t)resident*side*side*2;
    if(tileMemory.externalBytes>UINT64_MAX-cacheBytes)return false;
    *bytes=tileMemory.externalBytes+cacheBytes;return true;
}
static void tileMemoryProbeFailed(unsigned resident) {
    if(tileMemory.probeFailures<3)++tileMemory.probeFailures;
    tileMemory.probeFailureResidents=resident;
    tileMemory.probeFailureExternalBytes=tileMemory.externalBytes;
    tileMemory.probeFailureFootprintKnown=tileMemoryNativeFootprint(resident,&tileMemory.probeFailureNativeBytes);
    if(tileMemory.probeFailures==3 && bsProfileEnabled)
        fprintf(stderr,"RAM CACHE: capacity retries suspended at %u resident cells; waiting for released GPU storage\n",resident);
}
/* A different scene can have different driver allocations even at the same
 * pixel footprint. Offer ONE exploratory proof after a room transition, with
 * the existing deadline/RAM gates. No timer-only retries in a stable room. */
static void tileMemoryRoom(int room) {
    if(tileMemory.roomKnown && tileMemory.room!=room && compressedFullResolutionLocked) {
        if(tileMemory.probeFailures>=3 && tileMemory.gpuProbePending)tileMemory.roomCredit=true;
        if(fullPairRecovery.pending)fullPairRecovery.roomCredit=true;
        if(fullQuadRecovery.pending)fullQuadRecovery.roomCredit=true;
    }
    tileMemory.room=room;tileMemory.roomKnown=true;
}
static bool tileMemoryTakeProbe(bool applicationReady,unsigned resident) {
    if(!applicationReady || !tileMemory.gpuProbePending || GLES1_MEMORY_NOW()<tileMemory.gpuProbeAfterMs)return false;
    unsigned side=compressedTileUploads && compressedHalfResolution?64u:128u;
    uint64_t cellBytes=(uint64_t)side*side*2;
    bool releasedResidents=resident<=tileMemory.probeFailureResidents && tileMemory.probeFailureResidents-resident>=2;
    bool releasedExternal=tileMemory.externalKnown && tileMemory.externalBytes<=tileMemory.probeFailureExternalBytes &&
        tileMemory.probeFailureExternalBytes-tileMemory.externalBytes>=cellBytes;
    uint64_t nativeBytes=0;
    bool known=tileMemory.probeFailureFootprintKnown && tileMemoryNativeFootprint(resident,&nativeBytes);
    uint64_t netReleased=known && nativeBytes<=tileMemory.probeFailureNativeBytes?
        tileMemory.probeFailureNativeBytes-nativeBytes:0;
    /* A surface may consume exactly the cache cells reclaimed for it. Neither
     * resource class shrinking alone proves free GPU storage. After three
     * failed probes require a net release at the original two-cell/one-image
     * thresholds. Empty-cache recovery remains retryable without a proof. */
    bool headroom=(releasedResidents && netReleased>=2*cellBytes) || (releasedExternal && netReleased>=cellBytes);
    if(resident && tileMemory.probeFailures>=3 && !headroom && !tileMemory.roomCredit)return false;
    /* A parser-heavy game may have high RSS and ample system headroom. The
     * RSS ceiling limits optional cache growth, not recovery of the first
     * renderable cell after a surface reclaim emptied the cache. Keep the
     * normal deadline, measured headroom, pressure and stability checks. */
    tileMemoryPoll();
    if(tileMemory.enabled && (!tileMemory.valid || tileMemory.pressure || tileMemory.healthy<3 ||
        tileMemory.availableKiB<16u*1024 || (resident && tileMemory.rssKiB>64u*1024) || GLES1_MEMORY_NOW()<tileMemory.ramGrowAfterMs))return false;
    tileMemory.roomCredit=false;tileMemory.gpuProbePending=false;++tileMemory.gpuProbeAttempts;
    return true;
}
static void tileMemoryProbeSucceeded(unsigned resident) {
    ++tileMemory.gpuProbeSuccesses;
    // Refilling already-proven storage is not proof that the failed ceiling
    // increased. Retain its failure streak until genuine capacity is added.
    if(!tileMemory.probeFailures || resident>tileMemory.probeFailureResidents) {
        tileMemory.probeFailures=0;tileMemory.probeFailureResidents=0;
        tileMemory.probeFailureExternalBytes=tileMemory.probeFailureNativeBytes=0;
        tileMemory.probeFailureFootprintKnown=false;tileMemory.roomCredit=false;
    }
    if(resident>tileCacheSlotLimit) {
        unsigned limit=(resident+15)/16*16;
        if(limit>tileMemory.gpuProbeCeiling)limit=tileMemory.gpuProbeCeiling;
        if(limit<resident)limit=resident;
        tileCacheSlotLimit=limit;
    }
    tileCacheNoGrow=false;tileMemory.gpuProbePending=false;
    tileMemory.retryPending=tileMemory.oom=tileMemory.trim=false;tileMemory.gpuRetryAfterMs=GLES1_MEMORY_NOW();
}
static void tileMemoryProbeDeferred(void) {
    /* A malformed/unsupported individual upload must not consume the only
     * recovery opportunity created by a previous, unrelated OOM. */
    tileMemory.gpuProbePending=true;tileMemory.gpuProbeAfterMs=GLES1_MEMORY_NOW()+1000;
}
