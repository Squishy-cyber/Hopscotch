#ifndef BS_GLES1_CPU_TEXTURE_CACHE_H
#define BS_GLES1_CPU_TEXTURE_CACHE_H
/* Optional system-RAM cache. It owns no GL objects and never changes pixels,
 * GPU residency or format. Revisions isolate source/derived virtual pages. */
#include "gles1_palette_format.h"
#define TILE_CPU_SLOTS 1024u
#define TILE_CPU_HINT_BUCKETS 128u
#define TILE_CPU_HINT_WAYS 4u
#ifndef TILE_CPU_LOOKUP_PROBE
#define TILE_CPU_LOOKUP_PROBE() ((void)0)
#endif
#define TILE_CPU_RAW_BYTES 32768u
#define TILE_CPU_PALETTE_BYTES 16896u
#define TILE_CPU_MIB (1024u*1024u)
typedef struct {uint64_t revision;unsigned x,y,clampS,clampT;} TileCpuKey;
/* One cold-read handoff survives without optional RAM cache allocations. */
static struct {TileCpuKey key;uint16_t data[8448];bool valid;} tilePrepared;
static uint64_t tilePakPaletteReuses;
static const uint16_t* tilePreparedGet(const TileCpuKey* key) {
    return key && tilePrepared.valid && key->revision==tilePrepared.key.revision && key->x==tilePrepared.key.x && key->y==tilePrepared.key.y &&
        key->clampS==tilePrepared.key.clampS && key->clampT==tilePrepared.key.clampT?tilePrepared.data:NULL;
}
typedef struct {
    uint64_t revision,used;
    unsigned x,y,clampS,clampT;
    uint16_t* pixels;
    uint16_t* palette;
    size_t paletteBytes;
    unsigned paletteBits;
} TileCpuEntry;
static struct {
    TileCpuEntry entries[TILE_CPU_SLOTS];
    uint16_t hints[TILE_CPU_HINT_BUCKETS][TILE_CPU_HINT_WAYS];
    size_t bytes,limit,maximum;
    uint64_t clock,checkedMs,cooldownMs;
    uint64_t hits,misses,paletteHits,paletteMisses,grows,trims,allocationFailures;
    bool checked;
} tileCpu;
static void tileCpuDrop(unsigned i) {
    TileCpuEntry* e=&tileCpu.entries[i];
    if(e->pixels){free(e->pixels);tileCpu.bytes-=TILE_CPU_RAW_BYTES;}
    if(e->palette){free(e->palette);tileCpu.bytes-=e->paletteBytes;}
    memset(e,0,sizeof(*e));
}
static int tileCpuOldest(int keep) {
    int found=-1;
    for(unsigned i=0;i<TILE_CPU_SLOTS;++i)if((int)i!=keep && tileCpu.entries[i].pixels &&
        (found<0 || tileCpu.entries[i].used<tileCpu.entries[found].used))found=(int)i;
    return found;
}
static bool tileCpuRoom(size_t extra,int keep) {
    if(extra>tileCpu.limit)return false;
    while(tileCpu.bytes>tileCpu.limit-extra) {
        int victim=tileCpuOldest(keep);if(victim<0)return false;tileCpuDrop((unsigned)victim);
    }
    return true;
}
static void tileCpuReset(void) {
    tilePrepared.valid=false;tilePakPaletteReuses=0;
    for(unsigned i=0;i<TILE_CPU_SLOTS;++i)tileCpuDrop(i);
    memset(&tileCpu,0,sizeof(tileCpu));
}
static void tileCpuInvalidate(uint64_t revision) {
    if(tilePrepared.key.revision==revision)tilePrepared.valid=false;
    for(unsigned i=0;i<TILE_CPU_SLOTS;++i)
        if(tileCpu.entries[i].pixels && tileCpu.entries[i].revision==revision)tileCpuDrop(i);
}
static bool tileCpuTitlePrefix(const char* s,const char* name) {
    if(!s)return false;
    while(*s==' ' || *s=='\t')++s;
    while(*name){unsigned char c=(unsigned char)*s++;if(c>='A' && c<='Z')c+='a'-'A';if(c!=(unsigned char)*name++)return false;}
    unsigned char c=(unsigned char)*s;return !(c>='A' && c<='Z') && !(c>='a' && c<='z');
}
static bool tileCpuUndertale(const char* s){return tileCpuTitlePrefix(s,"undertale");}
static bool tileCpuDeltarune(const char* s){return tileCpuTitlePrefix(s,"deltarune");}
static void tileCpuConfigure(bool ramEnabled,const char* file,const char* name,const char* title) {
    size_t mib=tileCpuUndertale(file)||tileCpuUndertale(name)||tileCpuUndertale(title)?32u:
        tileCpuDeltarune(file)||tileCpuDeltarune(name)||tileCpuDeltarune(title)?16u:0u;
    const char* value=getenv("BUTTERSCOTCH_GLES_CPU_TEXTURE_CACHE_MIB");
    if(value && *value && strcmp(value,"auto")) {
        char* end=NULL;unsigned long requested=strtoul(value,&end,10);
        if(end!=value && !*end)mib=requested>32?32:(size_t)requested;
    }
    tileCpu.maximum=ramEnabled?mib*TILE_CPU_MIB:0;
}
static void tileCpuUpdate(uint64_t now,bool valid,uint64_t rssKiB,uint64_t availableKiB,unsigned healthy,bool pressure) {
    if(!tileCpu.maximum)return;
    if(tileCpu.checked && tileCpu.checkedMs==now)return;
    tileCpu.checked=true;tileCpu.checkedMs=now;
    size_t target=0;
    if(valid) {
        /* Keep at least24MiB available and the process below64MiB RSS. Values
         * include this cache already, so subtract only the headroom shortfall. */
        int64_t byAvailable=(int64_t)tileCpu.bytes+((int64_t)availableKiB-24*1024)*1024;
        int64_t byRSS=(int64_t)tileCpu.bytes+(64*1024-(int64_t)rssKiB)*1024;
        if(byAvailable>0 && byRSS>0) {
            uint64_t safe=(uint64_t)(byAvailable<byRSS?byAvailable:byRSS);
            target=safe<tileCpu.maximum?(size_t)safe:tileCpu.maximum;
        }
        if(pressure)target=0;
    }
    if(target<tileCpu.limit) {
        tileCpu.limit=target;++tileCpu.trims;tileCpuRoom(0,-1);
    } else if(target>tileCpu.limit && healthy>=3 && availableKiB>=32*1024 && rssKiB<=56*1024 && now>=tileCpu.cooldownMs) {
        size_t step=tileCpu.limit+2*TILE_CPU_MIB;
        tileCpu.limit=step<target?step:target;++tileCpu.grows;
    }
}
/* A1KiB hint index accelerates repeated raw/palette lookups without owning
 * extra pixels or changing LRU. Every hint is validated against the live entry,
 * so eviction, slot reuse and source invalidation cannot return stale data.
 * Hash collisions fall back to the exact original bounded table scan. */
static int tileCpuFind(uint64_t revision,unsigned x,unsigned y) {
    uint32_t hash=(uint32_t)revision^(uint32_t)(revision>>32)^x*UINT32_C(0x9e3779b9)^y*UINT32_C(0x85ebca6b);
    uint16_t* hints=tileCpu.hints[hash&(TILE_CPU_HINT_BUCKETS-1)];
    for(unsigned way=0;way<TILE_CPU_HINT_WAYS;++way)if(hints[way]) {
        unsigned slot=(unsigned)hints[way]-1;
        if(slot>=TILE_CPU_SLOTS)continue;
        TILE_CPU_LOOKUP_PROBE();
        TileCpuEntry* e=&tileCpu.entries[slot];
        if(e->pixels && e->revision==revision && e->x==x && e->y==y) {
            uint16_t found=hints[way];
            for(unsigned j=way;j>0;--j)hints[j]=hints[j-1];hints[0]=found;
            return (int)slot;
        }
    }
    for(unsigned i=0;i<TILE_CPU_SLOTS;++i) {
        TILE_CPU_LOOKUP_PROBE();
        TileCpuEntry* e=&tileCpu.entries[i];
        if(e->pixels && e->revision==revision && e->x==x && e->y==y) {
            for(unsigned j=TILE_CPU_HINT_WAYS-1;j>0;--j)hints[j]=hints[j-1];
            hints[0]=(uint16_t)(i+1);return (int)i;
        }
    }
    return -1;
}
static void tileCpuAllocationFailed(void) {
    ++tileCpu.allocationFailures;tileCpu.limit/=2;tileCpuRoom(0,-1);
    tileCpu.cooldownMs=tileCpu.checkedMs+5000;
}
static bool tileCpuRead(uint64_t revision,unsigned x,unsigned y,uint16_t* pixels) {
    if(!tileCpu.limit)return false;
    int index=tileCpuFind(revision,x,y);
    if(index<0){++tileCpu.misses;return false;}
    TileCpuEntry* e=&tileCpu.entries[index];e->used=++tileCpu.clock;
    memcpy(pixels,e->pixels,TILE_CPU_RAW_BYTES);++tileCpu.hits;return true;
}
static void tileCpuStore(uint64_t revision,unsigned x,unsigned y,const uint16_t* pixels) {
    if(tileCpu.limit<TILE_CPU_RAW_BYTES)return;
    int index=tileCpuFind(revision,x,y);if(index>=0)return;
    for(unsigned i=0;i<TILE_CPU_SLOTS && index<0;++i)if(!tileCpu.entries[i].pixels)index=(int)i;
    if(index<0){index=tileCpuOldest(-1);tileCpuDrop((unsigned)index);}
    if(!tileCpuRoom(TILE_CPU_RAW_BYTES,-1))return;
    uint16_t* copy=malloc(TILE_CPU_RAW_BYTES);
    if(!copy){tileCpuAllocationFailed();return;}
    memcpy(copy,pixels,TILE_CPU_RAW_BYTES);
    tileCpu.entries[index]=(TileCpuEntry){.revision=revision,.used=++tileCpu.clock,.x=x,.y=y,.pixels=copy};
    tileCpu.bytes+=TILE_CPU_RAW_BYTES;
}
/* The format-aware uploader consumes compact entries directly. Legacy merge
 * callers receive an exact canonical8 view in one bounded compatibility
 * scratch buffer; they already snapshot it before resource barriers. */
static uint16_t tileCpuPaletteScratch[TILE_CPU_PALETTE_BYTES/2];
static Gles1PaletteView tileCpuPaletteViewGet(const TileCpuKey* key) {
    Gles1PaletteView missing={0};
    if(!key || !tileCpu.limit)return missing;
    int index=tileCpuFind(key->revision,key->x,key->y);
    if(index>=0) {
        TileCpuEntry* e=&tileCpu.entries[index];
        if(e->palette && e->clampS==key->clampS && e->clampT==key->clampT) {
            e->used=++tileCpu.clock;++tileCpu.paletteHits;
            return (Gles1PaletteView){e->palette,e->paletteBytes,e->paletteBits};
        }
    }
    ++tileCpu.paletteMisses;return missing;
}
static const uint16_t* tileCpuPaletteGet(const TileCpuKey* key) {
    Gles1PaletteView view=tileCpuPaletteViewGet(key);
    if(view.data && view.bits==GLES1_PALETTE4_BITS) {
        gles1Palette8From4(tileCpuPaletteScratch,view.data,128u*128u);
        return tileCpuPaletteScratch;
    }
    return view.data;
}
static void tileCpuPaletteStore(const TileCpuKey* key,const uint16_t* palette) {
    if(!key)return;
    int index=tileCpuFind(key->revision,key->x,key->y);if(index<0)return;
    /* Probe into fixed scratch before allocating, so each entry owns one
     * format only. Resize failure leaves the old allocation for normal
     * budget-pressure trimming; no partially encoded entry is published. */
    bool compact=gles1Palette4From8(tileCpuPaletteScratch,palette,128u*128u);
    unsigned bits=compact?GLES1_PALETTE4_BITS:GLES1_PALETTE8_BITS;
    size_t bytes=gles1PaletteBytes(128u*128u,bits);
    if(tileCpu.limit<TILE_CPU_RAW_BYTES+bytes)return;
    TileCpuEntry* e=&tileCpu.entries[index];
    if(!e->palette || e->paletteBytes!=bytes) {
        size_t extra=bytes>e->paletteBytes?bytes-e->paletteBytes:0;
        if(!tileCpuRoom(extra,index))return;
        size_t oldBytes=e->paletteBytes;
        uint16_t* copy=e->palette?realloc(e->palette,bytes):malloc(bytes);
        if(!copy){tileCpuAllocationFailed();return;}
        /* Failure trimming may evict this entry, so return immediately on
         * failure. A successful realloc publishes the pointer exactly once. */
        tileCpu.bytes-=oldBytes;
        e->palette=copy;e->paletteBytes=bytes;tileCpu.bytes+=bytes;
    }
    memcpy(e->palette,compact?tileCpuPaletteScratch:palette,bytes);
    e->paletteBits=bits;e->clampS=key->clampS;e->clampT=key->clampT;e->used=++tileCpu.clock;
}
#endif
