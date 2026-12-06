/* Frequency admission only affects the individual cache's victim choice at a
 * proven GPU ceiling. Reserve one EXISTING single-cell slot for cold/overflow
 * uploads instead of letting a slightly oversized scan evict the whole warm
 * working set. No pixels, logical keys or GPU resources are retained here. */
static struct {
    uint8_t counts[4][256];unsigned samples,references,misses,scratchHits;int option,scratch,room;bool roomKnown;
} tileAdmission={.option=-1,.scratch=-1};
static void tileAdmissionReset(void) {
    memset(&tileAdmission,0,sizeof(tileAdmission));tileAdmission.option=tileAdmission.scratch=-1;
}
static bool tileAdmissionEnabled(void) {
    if(tileAdmission.option<0){const char* v=getenv("BUTTERSCOTCH_GLES_CACHE_ADMISSION");
        tileAdmission.option=v && *v && strcmp(v,"0");}
    return tileAdmission.option!=0;
}
static void tileAdmissionRoom(int room) {
    if(!tileAdmission.roomKnown || tileAdmission.room!=room) {
        memset(tileAdmission.counts,0,sizeof(tileAdmission.counts));tileAdmission.samples=0;
        tileAdmission.scratch=-1;tileAdmission.scratchHits=tileAdmission.references=tileAdmission.misses=0;tileAdmission.room=room;tileAdmission.roomKnown=true;
    }
}
static void tileAdmissionTrack(bool hit) {
    if(!hit)++tileAdmission.misses;
    if(++tileAdmission.references==64) {
        // A wholesale mid-room asset change must not take many frames to
        // displace stale frequent entries. Keep GPU storage, forget history.
        if(tileAdmission.misses>=48) {
            memset(tileAdmission.counts,0,sizeof(tileAdmission.counts));tileAdmission.samples=0;
            tileAdmission.scratch=-1;tileAdmission.scratchHits=0;
        }
        tileAdmission.references=tileAdmission.misses=0;
    }
}
static uint32_t tileAdmissionKey(const GLES1TileSlot* slot) {
    uint64_t revision=tilePages[slot->page].revision;
    uint32_t hash=(uint32_t)revision^(uint32_t)(revision>>32);
    hash^=(uint32_t)slot->x*UINT32_C(0x9e3779b9);hash^=(uint32_t)slot->y*UINT32_C(0x85ebca6b);
    hash^=(unsigned)(slot->clampS+slot->clampT*2)*UINT32_C(0xc2b2ae35);
    hash^=hash>>16;hash*=UINT32_C(0x7feb352d);hash^=hash>>15;return hash;
}
static unsigned tileAdmissionFrequency(uint32_t key) {
    unsigned frequency=255;
    for(unsigned i=0;i<4;++i){unsigned n=tileAdmission.counts[i][(key>>(i*8))&255];if(n<frequency)frequency=n;}
    return frequency;
}
static void tileAdmissionRecord(uint32_t key) {
    /* Decay on actual GPU-cache references, independent of profiling, elapsed
     * time or hidden logic frames. Collision estimates only affect performance. */
    if(++tileAdmission.samples==2048){
        for(unsigned i=0;i<4;++i)for(unsigned j=0;j<256;++j)tileAdmission.counts[i][j]>>=1;
        tileAdmission.samples=0;
    }
    for(unsigned i=0;i<4;++i){uint8_t* n=&tileAdmission.counts[i][(key>>(i*8))&255];if(*n<255)++*n;}
}
static bool tileAdmissionSingle(int slot) {
    if(slot<0 || !tileSlots[slot].texture)return false;
    if(!tileFullSharing)return true;
    int owner=tileSharedGroup(slot);
    return owner<0 || tileSharedImages[owner].second<0;
}
static int tileAdmissionOldest(int excluded) {
    int oldest=-1;
    for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i)if((int)i!=excluded && tileAdmissionSingle((int)i) &&
        (oldest<0 || tileSlots[i].used<tileSlots[oldest].used))oldest=(int)i;
    return oldest;
}
static int tileAdmissionVictim(int fallback,unsigned incoming) {
    // A grouped image, unproven spare capacity or tiny cache retains its old
    // allocator/recovery policy. In particular this never splits a live pair.
    if(!tileAdmissionSingle(fallback))return fallback;
    if(!tileAdmissionSingle(tileAdmission.scratch))tileAdmission.scratch=fallback;
    int regular=tileAdmissionOldest(tileAdmission.scratch);if(regular<0)return fallback;
    unsigned regularFrequency=tileAdmissionFrequency(tileAdmissionKey(&tileSlots[regular]));
    unsigned scratchFrequency=tileAdmissionFrequency(tileAdmissionKey(&tileSlots[tileAdmission.scratch]));
    if(tileAdmission.scratchHits && scratchFrequency>regularFrequency) {
        // Promote a repeatedly reused overflow tile by changing slot roles,
        // not moving pixels, reallocating storage or changing any GL binding.
        tileAdmission.scratch=regular;tileAdmission.scratchHits=0;
        if(bsProfileEnabled)++bsProfile.admissionPromotions;
        regular=tileAdmissionOldest(tileAdmission.scratch);if(regular<0)return fallback;
        regularFrequency=tileAdmissionFrequency(tileAdmissionKey(&tileSlots[regular]));
    }
    if(incoming>regularFrequency || (!incoming && !regularFrequency)) {
        if(bsProfileEnabled)++bsProfile.admissionRetained;
        return regular;
    }
    if(bsProfileEnabled)++bsProfile.admissionStreamed;
    return tileAdmission.scratch;
}
