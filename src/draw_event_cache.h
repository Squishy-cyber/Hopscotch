#ifndef BS_DRAW_EVENT_CACHE_H
#define BS_DRAW_EVENT_CACHE_H
#include "event_table.h"
#include "performance.h"
#include <string.h>

/* Resolved event tables are immutable after Runner startup. A pass-local cache
 * avoids scanning the same object's CSR entries for each grass/scenery instance.
 * Cache results only; execute every script in its original instance order. */
typedef struct {
    int32_t slot;
    struct {uint32_t tag;int32_t code,owner;} entries[32];
} DrawEventCache;
static inline void DrawEventCache_init(DrawEventCache* cache,int32_t slot) {
    memset(cache,0,sizeof(*cache));cache->slot=slot;
}
static inline int32_t DrawEventCache_lookup(DrawEventCache* cache,const ResolvedEventTable* table,
                                            int32_t object,int32_t* owner) {
    if((uint32_t)object>=(uint32_t)table->objectCount || cache->slot<0)
        return ResolvedEventTable_lookup(table,object,cache->slot,owner);
    unsigned index=(uint32_t)object&31u;uint32_t tag=(uint32_t)object+1u;
    if(cache->entries[index].tag==tag) {
        if(bsProfileEnabled)++bsProfile.drawDispatchHits;
        if(owner)*owner=cache->entries[index].owner;
        return cache->entries[index].code;
    }
    if(bsProfileEnabled)++bsProfile.drawDispatchMisses;
    int32_t resolvedOwner=-1;
    int32_t code=ResolvedEventTable_lookup(table,object,cache->slot,&resolvedOwner);
    cache->entries[index].tag=tag;cache->entries[index].code=code;cache->entries[index].owner=resolvedOwner;
    if(owner)*owner=resolvedOwner;return code;
}
#endif
