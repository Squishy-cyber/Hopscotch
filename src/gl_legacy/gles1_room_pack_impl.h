/* Sunshine's room/TPAG affinity idea, applied to the existing bounded runtime
 * cell cache rather than rewriting game data or requiring a preprocessing tool.
 * Only the loaded room is inspected. Missing, dynamic or excess hints retain
 * the existing allocator, source-local pairing and individual fallback paths. */
#include "../data_win.h"
#include "gles1_room_pack.h"

#define TILE_ROOM_HINT_LIMIT 512u
#define TILE_ROOM_HINT_BUCKETS 64u
typedef struct {uint16_t page,x,y,w,h,next;} TileRoomHint;
static struct {
    TileRoomHint hints[TILE_ROOM_HINT_LIMIT];
    uint16_t buckets[TILE_ROOM_HINT_BUCKETS];
    unsigned count;
    int room,option;
} tileRoomPack={.room=-1,.option=-1};

static void tileRoomPackReset(void) {
    memset(&tileRoomPack,0,sizeof(tileRoomPack));
    tileRoomPack.room=tileRoomPack.option=-1;
}
static bool tileRoomPackEnabled(void) {
    if(tileRoomPack.option<0) {
        const char* value=getenv("BUTTERSCOTCH_GLES_ROOM_PACKING");
        tileRoomPack.option=!value || strcmp(value,"0");
    }
    return tileRoomPack.option!=0;
}
static void tileRoomHintTPAG(const DataWin* dw,int32_t index) {
    if(!dw || !dw->tpag.items || index<0 || (uint32_t)index>=dw->tpag.count ||
       tileRoomPack.count==TILE_ROOM_HINT_LIMIT)return;
    const TexturePageItem* t=&dw->tpag.items[index];
    if(t->texturePageId<0 || !t->sourceWidth || !t->sourceHeight)return;
    unsigned bucket=(unsigned)t->texturePageId&(TILE_ROOM_HINT_BUCKETS-1u);
    for(unsigned entry=tileRoomPack.buckets[bucket];entry;entry=tileRoomPack.hints[entry-1].next) {
        const TileRoomHint* h=&tileRoomPack.hints[entry-1];
        if(h->page==(unsigned)t->texturePageId && h->x==t->sourceX && h->y==t->sourceY &&
           h->w==t->sourceWidth && h->h==t->sourceHeight)return;
    }
    unsigned n=tileRoomPack.count++;
    tileRoomPack.hints[n]=(TileRoomHint){(uint16_t)t->texturePageId,t->sourceX,t->sourceY,
        t->sourceWidth,t->sourceHeight,tileRoomPack.buckets[bucket]};
    tileRoomPack.buckets[bucket]=(uint16_t)(n+1);
}
static void tileRoomHintSprite(const DataWin* dw,int32_t sprite) {
    if(!dw->sprt.sprites || sprite<0 || (uint32_t)sprite>=dw->sprt.count)return;
    const Sprite* s=&dw->sprt.sprites[sprite];
    if(!s->tpagIndices)return;
    for(uint32_t i=0;i<s->textureCount && tileRoomPack.count<TILE_ROOM_HINT_LIMIT;++i)
        tileRoomHintTPAG(dw,s->tpagIndices[i]);
}
static void tileRoomHintBackground(const DataWin* dw,int32_t background) {
    if(dw->bgnd.backgrounds && background>=0 && (uint32_t)background<dw->bgnd.count)
        tileRoomHintTPAG(dw,dw->bgnd.backgrounds[background].tpagIndex);
}
static void tileRoomHintTile(const DataWin* dw,const RoomTile* tile) {
    if(tile->useSpriteDefinition)tileRoomHintSprite(dw,tile->backgroundDefinition);
    else tileRoomHintBackground(dw,tile->backgroundDefinition);
}
void GLLegacyGLES1_roomTextureHints(const DataWin* dw,int32_t roomIndex) {
    memset(tileRoomPack.buckets,0,sizeof(tileRoomPack.buckets));
    tileRoomPack.count=0;tileRoomPack.room=-1;
    if(!tileRoomPackEnabled() || !dw || !dw->room.rooms || roomIndex<0 ||
       (uint32_t)roomIndex>=dw->room.count)return;
    const Room* room=&dw->room.rooms[roomIndex];
    if(!room->payloadLoaded)return;
    tileRoomPack.room=roomIndex;
    if(room->backgrounds)for(unsigned i=0;i<8;++i)if(room->backgrounds[i].enabled)
        tileRoomHintBackground(dw,room->backgrounds[i].backgroundDefinition);
    if(room->gameObjects && dw->objt.objects)for(uint32_t i=0;i<room->gameObjectCount;++i) {
        int32_t object=room->gameObjects[i].objectDefinition;
        if(object>=0 && (uint32_t)object<dw->objt.count)
            tileRoomHintSprite(dw,dw->objt.objects[object].spriteId);
    }
    if(room->tiles)for(uint32_t i=0;i<room->tileCount;++i)tileRoomHintTile(dw,&room->tiles[i]);
    if(room->layers)for(uint32_t i=0;i<room->layerCount;++i) {
        const RoomLayer* layer=&room->layers[i];
        if(layer->backgroundData)tileRoomHintSprite(dw,layer->backgroundData->spriteIndex);
        if(layer->tilesData)tileRoomHintBackground(dw,layer->tilesData->backgroundIndex);
        if(layer->assetsData) {
            const RoomLayerAssetsData* assets=layer->assetsData;
            if(assets->sprites)for(uint32_t j=0;j<assets->spriteCount;++j)
                tileRoomHintSprite(dw,assets->sprites[j].spriteIndex);
            if(assets->legacyTiles)for(uint32_t j=0;j<assets->legacyTileCount;++j)
                tileRoomHintTile(dw,&assets->legacyTiles[j]);
        }
    }
}

static bool tileRoomCellHinted(int page,int x,int y) {
    if(!tileRoomPack.count || page<0 || (size_t)page>=tilePageCount)return false;
    const GLES1TilePage* p=&tilePages[page];
    int sx=x*GLES1_TILE_CORE,sy=y*GLES1_TILE_CORE,w=GLES1_TILE_CORE,h=GLES1_TILE_CORE;
    if(p->ownedLogical) {
        bool found=false;
        for(unsigned i=0;i<tileAssetCount;++i)if(tileAssets[i].page==page) {
            const TileAssetKey* key=&tileAssets[i].key;
            if(key->page<0 || (size_t)key->page>=tilePageCount ||
               tilePages[key->page].revision!=key->revision)return false;
            p=&tilePages[key->page];
            if(sx>=key->w || sy>=key->h)return false;
            if(w>key->w-sx)w=key->w-sx;if(h>key->h-sy)h=key->h-sy;
            sx+=key->x;sy+=key->y;found=true;break;
        }
        if(!found)return false;
    }
    /* Re-registering a logical texture clears this identity until the game
     * TXTR loader supplies it again. Recycled IDs cannot inherit old hints. */
    if(!p->roomSourceValid)return false;
    unsigned bucket=p->roomSourcePage&(TILE_ROOM_HINT_BUCKETS-1u);
    for(unsigned entry=tileRoomPack.buckets[bucket];entry;entry=tileRoomPack.hints[entry-1].next) {
        const TileRoomHint* hint=&tileRoomPack.hints[entry-1];
        if(hint->page==p->roomSourcePage && sx<(int)hint->x+hint->w && sy<(int)hint->y+hint->h &&
           sx+w>hint->x && sy+h>hint->y)return true;
    }
    return false;
}
static bool tileRoomPagesCompatible(int a,int b) {
    const GLES1TilePage *x=&tilePages[a],*y=&tilePages[b];
    return x->minFilter==y->minFilter && x->magFilter==y->magFilter &&
        x->wrapS==y->wrapS && x->wrapT==y->wrapT;
}
static bool tileRoomCellsCompatible(int page,int x,int y,const GLES1TileSlot* other) {
    return tileRoomPagesCompatible(page,other->page) && tileRoomCellHinted(page,x,y) &&
        tileRoomCellHinted(other->page,other->x,other->y);
}
/* Cold candidate scans only. Stable slot order breaks equal-recency ties;
 * no pointer values, GL object IDs, wall-clock time or extra allocations. */
static int tileRoomPairCandidate(int page,int x,int y,int cs,int ct,int victim) {
    int best=-1;
    if(!tileRoomCellHinted(page,x,y))return -1;
    for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i) {
        const GLES1SharedImage* image=&tileSharedImages[i];
        if(!image->live || image->second>=0 || (int)i==victim)continue;
        const GLES1TileSlot* slot=&tileSlots[image->first];
        if(slot->clampS!=cs || slot->clampT!=ct || !tileRoomCellsCompatible(page,x,y,slot))continue;
        if(best<0 || slot->used>tileSlots[tileSharedImages[best].first].used)best=(int)i;
    }
    return best;
}
static bool tileRoomImageHinted(const GLES1SharedImage* image) {
    int slots[2]={image->first,image->second};
    for(unsigned i=0;i<2;++i) {
        if(slots[i]<0)return false;
        const GLES1TileSlot* s=&tileSlots[slots[i]];
        if(!tileRoomCellHinted(s->page,s->x,s->y))return false;
    }
    return true;
}
static int tileRoomQuadCandidate(int group) {
    const GLES1SharedImage* image=&tileSharedImages[group];
    if(!tileRoomImageHinted(image))return -1;
    const GLES1TileSlot* first=&tileSlots[image->first];
    int best=-1;
    for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i) {
        const GLES1SharedImage* other=&tileSharedImages[i];
        if((int)i==group || !other->live || other->second<0 || other->third>=0)continue;
        const GLES1TileSlot* s=&tileSlots[other->first];
        if(s->clampS!=first->clampS || s->clampT!=first->clampT ||
           !tileRoomPagesCompatible(first->page,s->page) || !tileRoomImageHinted(other))continue;
        if(best<0 || s->used>tileSlots[tileSharedImages[best].first].used)best=(int)i;
    }
    return best;
}
