/* Cold pairing is transactional: encode and compare both palettes first,
 * retire queued references, delete the old single, then allocate its pair.
 * No in-place texture writes, cross-object reordering, or extra quantization. */
static int tileSharedGroup(int slot) {
    return slot >= 0 && slot < TILE_CACHE_MAX_SLOTS && tileSharedOwners[slot]
        ? (int)tileSharedOwners[slot] - 1 : -1;
}
static void tileSharedConfigure(void) {
    const char *option = getenv("BUTTERSCOTCH_GLES_TEXTURE_SHARING");
    const char* full=getenv("BUTTERSCOTCH_GLES_FULLRES_SHARING");
    tileFullSharing=compressedFullResolutionLocked && full && *full && strcmp(full,"0");
    tileSharedEnabled = (compressedResolutionLocked || tileFullSharing) && option && *option && strcmp(option, "0");
    tileFullSharing=tileFullSharing && tileSharedEnabled;
    option = getenv("BUTTERSCOTCH_GLES_SHARED_SLICES");
    tileSharedQuadEnabled = tileSharedEnabled && option && !strcmp(option,"4");
    if (bsProfileEnabled) {bsProfile.sharedEnabled = tileSharedEnabled;bsProfile.sharedQuadEnabled=tileSharedQuadEnabled;}
}
static void tileSharedTouch(int slot) {
    int group = tileSharedGroup(slot);
    if (group < 0) return;
    GLES1SharedImage *image = &tileSharedImages[group];
    uint64_t used = ++tileClock;
    tileSlots[image->first].used = used;
    if (image->second >= 0) tileSlots[image->second].used = used;
    if (image->third >= 0) {tileSlots[image->third].used=used;tileSlots[image->fourth].used=used;}
}
static GLES1Vertex tileSharedRemap(GLES1Vertex vertex, int slot) {
    int group = tileSharedGroup(slot);
    if (group >= 0 && tileSharedImages[group].second >= 0) {
        GLES1SharedImage* image=&tileSharedImages[group];
        bool right=image->second==slot || image->fourth==slot;
        vertex.u=(vertex.u+(right?1.f:0.f))*.5f;
        if(image->third>=0)vertex.v=(vertex.v+(image->third==slot || image->fourth==slot?1.f:0.f))*.5f;
    }
    return vertex;
}
/* The caller has retired GPU references. */
static void tileSharedDiscardGroup(int index) {
    GLES1SharedImage old = tileSharedImages[index];
    if (!old.live) return;
    int slots[4] = {old.first, old.second, old.third, old.fourth};
    memset(&tileSharedImages[index], 0, sizeof(tileSharedImages[index]));
    for (unsigned i = 0; i < 4; ++i) if (slots[i] >= 0) {
        int slot = slots[i];
        if (tileSlots[slot].texture) tileForgetSlot(slot);
        else {
            GLES1TileSlot *s = &tileSlots[slot];
            tilePages[s->page].slots[(s->y*tilePages[s->page].columns+s->x)*4+s->clampS+s->clampT*2] = 0;
            ++tileEvictionSerial;
            if (bsProfileEnabled) ++bsProfile.tileEvictions;
        }
        memset(&tileSlots[slot], 0, sizeof(tileSlots[slot]));
        tileSharedOwners[slot] = 0;
        if (bsProfileEnabled) --bsProfile.residentTiles;
    }
    if (old.texture) GLLegacyGLES1_deleteTextures(1, &old.texture);
    if (bsProfileEnabled) {
        --bsProfile.sharedImages;
        if (old.third >= 0) --bsProfile.sharedQuads;
        else if (old.second >= 0) --bsProfile.sharedPairs;
    }
}
static void tileSharedDiscardSlot(int slot) {
    int group = tileSharedGroup(slot);
    if (group >= 0) tileSharedDiscardGroup(group);
}
static void tileSharedRetire(void) {
    tileFlush();
    GLLegacyGLES1_prepareTextureUpdate();
}
static void tileSharedReleaseAll(void) {
    bool retired = false;
    for (unsigned i = 0; i < TILE_CACHE_MAX_SLOTS; ++i) if (tileSharedImages[i].live) {
        if (!retired) { tileSharedRetire(); retired = true; }
        tileSharedDiscardGroup((int)i);
    }
}
static void tileSharedReset(void) {
    tileSharedReleaseAll();
    memset(tileSharedImages, 0, sizeof(tileSharedImages));
    memset(tileSharedOwners, 0, sizeof(tileSharedOwners));
    tileSharedEnabled = tileSharedBlocked = tileSharedQuadEnabled = tileSharedQuadBlocked = false;
    memset(&fullPairRecovery,0,sizeof(fullPairRecovery));memset(&fullQuadRecovery,0,sizeof(fullQuadRecovery));
    tileSharedRevision=0;tileFullSharing=false;fullPairBlocked=false;fullPairRefill=0;free(fullPairScratch);fullPairScratch=NULL;free(fullQuadScratch);fullQuadScratch=NULL;
    free(tileSharedNew); free(tileSharedPair);free(tileSharedQuad);free(tileSharedOther);tileSharedQuad=tileSharedOther=NULL;
    tileSharedNew = tileSharedPair = NULL;
    if (bsProfileEnabled) {
        bsProfile.sharedEnabled = bsProfile.sharedBlocked = false;
        bsProfile.sharedImages = bsProfile.sharedPairs = bsProfile.sharedQuads = 0;
        bsProfile.sharedQuadEnabled=bsProfile.sharedQuadBlocked=false;
    }
}
static bool fullAssetCompatible(int a,int b) {
    GLES1TilePage *x=&tilePages[a],*y=&tilePages[b];
    return x->ownedLogical && y->ownedLogical && x->minFilter==y->minFilter &&
        x->magFilter==y->magFilter && x->wrapS==y->wrapS && x->wrapT==y->wrapT;
}
static bool tileSharedHasPage(const GLES1SharedImage* im,int page) {
    int slots[4]={im->first,im->second,im->third,im->fourth};
    for(unsigned i=0;i<4;++i)if(slots[i]>=0 && tileSlots[slots[i]].page==page)return true;
    return false;
}
static void tileSharedForgetPage(int page) {
    bool retired = false;
    for (unsigned i = 0; i < TILE_CACHE_MAX_SLOTS; ++i) if (tileSharedImages[i].live &&
        tileSharedHasPage(&tileSharedImages[i],page)) {
        if (!retired) { tileSharedRetire(); retired = true; }
        tileSharedDiscardGroup((int)i);
    }
}
static bool tileSharedBuffers(void) {
    if (!tileSharedNew) tileSharedNew = malloc(4608);
    if (!tileSharedPair) tileSharedPair = malloc(8704);
    if (compressedUploadCapacity < 4608) {
        uint16_t *buffer = realloc(compressedUploadBuffer, 4608);
        if (!buffer) return false;
        compressedUploadBuffer = buffer; compressedUploadCapacity = 4608;
    }
    return tileSharedNew && tileSharedPair;
}
static void tileSharedEncode(uint16_t *encoded) {
    /* The source scratch is disposable after tileReadPixels. Forward reduction
     * is safe in place: every unread odd sample is ahead of the output cursor. */
    for (unsigned y = 0; y < 64; ++y) for (unsigned x = 0; x < 64; ++x)
        tilePixels[y*64+x] = tilePixels[(2*y+1)*128+2*x+1];
    encodeUploadPalette(tilePixels, 4096, encoded);
}
static bool tileSharedMerge(uint16_t* destination,const uint16_t *first, const uint16_t *second,int width,int height,bool vertical) {
    uint16_t colors[512], hashes[512] = {0};
    unsigned used = 0;
    memset(destination, 0, 512);
    uint8_t *out = (uint8_t *)(destination + 256);
    const uint16_t *inputs[2] = {first, second};
    for (unsigned cell = 0; cell < 2; ++cell) {
        const uint16_t *palette = inputs[cell];
        const uint8_t *indices = (const uint8_t *)(palette + 256);
        for (int y = 0; y < height; ++y) for (int x = 0; x < width; ++x) {
            uint16_t color = palette[indices[y*width+x]];
            unsigned hash = ((uint32_t)color * UINT32_C(2654435761)) >> 23;
            while (hashes[hash] && colors[hash] != color) hash = (hash + 1) & 511;
            if (!hashes[hash]) {
                if (used == 256) return false;
                destination[used] = colors[hash] = color;
                hashes[hash] = (uint16_t)++used;
            }
            out[(y+(vertical?cell*height:0))*(vertical?width:2*width)+x+(vertical?0:cell*width)] = (uint8_t)(hashes[hash] - 1);
        }
    }
    return true;
}
static bool tileSharedBuildPair(const uint16_t* first,const uint16_t* second) {
    return tileSharedMerge(tileSharedPair,first,second,64,64,false);
}
static GLenum tileSharedUploadHeight(GLuint *texture, int width, int height,const uint16_t *encoded) {
    tileClearPriorErrors();
    glGenTextures(1, texture);
    if (!*texture) return glGetError();
    gles1RawBindTexture(GL_TEXTURE_2D, *texture);
    size_t bytes = 0;
    GLenum error = uploadEncodedPaletteImage(width,height,encoded,&bytes);
    if (bsProfileEnabled) { ++bsProfile.uploads; bsProfile.uploadBytes += bytes; }
    return error;
}
static GLenum tileSharedUpload(GLuint* texture,int width,const uint16_t* encoded) {
    return tileSharedUploadHeight(texture,width,64,encoded);
}
static void tileSharedSampler(GLES1SharedImage *image, GLES1TilePage *page) {
    GLint min = page->minFilter == GL_NEAREST || page->minFilter == GL_NEAREST_MIPMAP_NEAREST ||
                page->minFilter == GL_NEAREST_MIPMAP_LINEAR ? GL_NEAREST : GL_LINEAR;
    if (image->minFilter != min || image->magFilter != page->magFilter) {
        gles1RawBindTexture(GL_TEXTURE_2D, image->texture);
        if (image->minFilter != min) gles1RawTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min);
        if (image->magFilter != page->magFilter) gles1RawTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, page->magFilter);
        image->minFilter = min; image->magFilter = page->magFilter;
    }
}
static void tileSharedSetSlot(int slot, int group, int page, int x, int y, int cs, int ct) {
    tileSlots[slot] = (GLES1TileSlot){.texture=tileSharedImages[group].texture,.page=page,.x=x,.y=y,.clampS=cs,.clampT=ct};
    tileSharedOwners[slot] = (uint16_t)(group + 1);
    tilePages[page].slots[(y*tilePages[page].columns+x)*4+cs+ct*2] = (int16_t)(slot + 1);
    if (bsProfileEnabled) ++bsProfile.residentTiles;
}
static int tileSharedCandidate(int page, int x, int y, int cs, int ct, int victimGroup) {
    int room=tileRoomPairCandidate(page,x,y,cs,ct,victimGroup);
    if(room>=0)return room;
    GLES1TilePage *p = &tilePages[page];
    int candidates[3] = {-1,-1,p->sharedRecent-1};
    if (x > 0) candidates[0] = p->slots[(y*p->columns+x-1)*4+cs+ct*2]-1;
    if (y > 0) candidates[1] = p->slots[((y-1)*p->columns+x)*4+cs+ct*2]-1;
    for (unsigned i = 0; i < 3; ++i) {
        int slot = candidates[i], group = tileSharedGroup(slot);
        if (group >= 0 && group != victimGroup && tileSharedImages[group].live &&
            tileSharedImages[group].second < 0 && tileSlots[slot].page == page &&
            tileSlots[slot].clampS == cs && tileSlots[slot].clampT == ct) return group;
    }
    if(tileFullSharing && p->ownedLogical) {
        int newest=-1;
        for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i) {
            GLES1SharedImage* im=&tileSharedImages[i];
            if(!im->live || im->second>=0 || (int)i==victimGroup)continue;
            GLES1TileSlot* s=&tileSlots[im->first];
            if(s->clampS==cs && s->clampT==ct && fullAssetCompatible(page,s->page) &&
               (newest<0 || s->used>tileSlots[tileSharedImages[newest].first].used))newest=(int)i;
        }
        return newest;
    }
    return -1;
}
#include "gles1_quad_shared_impl.h"
static GLuint tileBindShared(int page, int x, int y, int cs, int ct) {
    GLES1TilePage *p = &tilePages[page];
    size_t key = (size_t)(y*p->columns+x)*4+cs+ct*2;
    int slot = p->slots[key]-1;
    if (slot >= 0) {
        int group = tileSharedGroup(slot);
        if (group < 0) return 0;
        if (bsProfileEnabled) ++bsProfile.tileHits;
        tileSharedSampler(&tileSharedImages[group], p);
        tileSharedTouch(slot);
        return tileSharedImages[group].texture;
    }
    if (bsProfileEnabled) ++bsProfile.tileMisses;
    ++tileIndividualMissSerial;
    int empty = -1, oldest = -1;
    for (unsigned i = 0; i < TILE_CACHE_MAX_SLOTS; ++i) {
        if (!tileSlots[i].texture) { if (empty < 0) empty = (int)i; }
        else if (oldest < 0 || tileSlots[i].used < tileSlots[oldest].used) oldest = (int)i;
    }
    bool recovering = tileCacheNoGrow && oldest < 0;
    if (recovering && tileAssetFrameNumber < tileRecoveryAfterFrame) return 0;
    bool canAdd = tileResidentCount(0) < tileCacheSlotLimit;
    if (!canAdd && tileMemoryMaybeGrow()) canAdd = true;
    slot = (!tileCacheNoGrow || recovering) && canAdd && empty >= 0 ? empty : oldest;
    if (slot < 0) return 0;
    if (!tileSharedBuffers()) {
        /* These buffers are allocated before the first shared image. If they
         * cannot fit, keep the working individual path instead of dropping
         * sprites merely because an optional optimization lacked scratch RAM. */
        for (unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i)if(tileSharedImages[i].live)return 0;
        free(tileSharedNew);free(tileSharedPair);tileSharedNew=tileSharedPair=NULL;
        tileSharedEnabled=false;tileSharedBlocked=true;
        --tileIndividualMissSerial;
        if(bsProfileEnabled){--bsProfile.tileMisses;++bsProfile.sharedFallbacks;bsProfile.sharedEnabled=false;bsProfile.sharedBlocked=true;
            fprintf(stderr,"GLES1: texture sharing scratch unavailable; using individual 64px textures\n");}
        return tileBindIndividual(page,x,y,cs,ct);
    }
    if (!tileReadPixels(page,x,y,cs,ct)) return 0;
    tileSharedEncode(tileSharedNew);
    int victim = tileSharedGroup(slot);
    int candidate = tileSharedBlocked ? -1 : tileSharedCandidate(page,x,y,cs,ct,victim);
    bool paired = false;
    if (candidate >= 0) {
        GLES1TileSlot *buddy = &tileSlots[tileSharedImages[candidate].first];
        if (tileReadPixels(buddy->page,buddy->x,buddy->y,buddy->clampS,buddy->clampT)) {
            tileSharedEncode(compressedUploadBuffer);
            paired = tileSharedBuildPair(compressedUploadBuffer, tileSharedNew);
            if (!paired && bsProfileEnabled) ++bsProfile.sharedPaletteRejects;
        }
    }
    uint64_t uploadStart = BSProfile_start();
    if (victim >= 0 || paired) tileSharedRetire(); else GLLegacyGLES1_flush();
    if (victim >= 0) tileSharedDiscardGroup(victim);
    if (paired) {
        GLES1SharedImage *group = &tileSharedImages[candidate];
        int buddy = group->first;
        GLuint old = group->texture;
        GLLegacyGLES1_deleteTextures(1, &old);
        group->texture = tileSlots[buddy].texture = 0;
        GLuint texture = 0;
        GLenum error = tileSharedUpload(&texture,128,tileSharedPair);
        if (texture && error == GL_NO_ERROR) {
            group->texture = texture; group->second = (int16_t)slot;group->revision=++tileSharedRevision;
            group->minFilter = group->magFilter = 0;
            tileSlots[buddy].texture = texture;
            tileSharedSetSlot(slot,candidate,page,x,y,cs,ct);
            gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            tileSharedSampler(group,p); tileSharedTouch(slot);
            if (bsProfileEnabled) { ++bsProfile.sharedPairs; ++bsProfile.sharedBuilds; }
            BSProfile_end(BS_PERF_TILE_UPLOAD,uploadStart);
            return tileSharedTryQuad(candidate);
        }
        if (texture) GLLegacyGLES1_deleteTextures(1,&texture);
        tileSharedBlocked = true;
        if (bsProfileEnabled) {
            ++bsProfile.sharedFallbacks; bsProfile.sharedBlocked = true;
            fprintf(stderr,"GLES1: 128x64 texture sharing probe failed error=0x%04x; retaining individual 64px fallback\n",error);
        }
        /* The old single was retired to keep peak GPU storage bounded. Restore
         * it from the staged bytes before falling back for the incoming tile. */
        texture = 0;
        error = tileSharedUpload(&texture,64,compressedUploadBuffer);
        if (texture && error == GL_NO_ERROR) {
            group->texture = tileSlots[buddy].texture = texture;group->revision=++tileSharedRevision;
            group->minFilter = group->magFilter = 0;
            gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            tileSharedSampler(group,p);
        } else {
            if (texture) GLLegacyGLES1_deleteTextures(1,&texture);
            tileSharedDiscardGroup(candidate);
        }
    }
    GLuint texture = 0;
    GLenum error = tileSharedUpload(&texture,64,tileSharedNew);
    if (!texture || error != GL_NO_ERROR) {
        tileReportUploadError("shared-path single",error,64,64,texture);
        if (texture) GLLegacyGLES1_deleteTextures(1,&texture);
        texture = 0; tileCacheNoGrow = true; tileRecoveryAfterFrame = tileAssetFrameNumber+60;
        /* Match the existing bounded single-image recovery: release one older
         * group and retry once, rather than growing a second GPU cache. */
        int retry = -1;
        for (unsigned i = 0; i < TILE_CACHE_MAX_SLOTS; ++i) if (tileSlots[i].texture &&
            (retry < 0 || tileSlots[i].used < tileSlots[retry].used)) retry = (int)i;
        if (retry >= 0) {
            tileSharedRetire(); tileSharedDiscardSlot(retry);
            error = tileSharedUpload(&texture,64,tileSharedNew);
        }
        if (!texture || error != GL_NO_ERROR) {
            if (texture) GLLegacyGLES1_deleteTextures(1,&texture);
            BSProfile_end(BS_PERF_TILE_UPLOAD,uploadStart); return 0;
        }
    }
    int group = -1;
    for (unsigned i = 0; i < TILE_CACHE_MAX_SLOTS; ++i) if (!tileSharedImages[i].live) { group = (int)i; break; }
    if (group < 0) { GLLegacyGLES1_deleteTextures(1,&texture); BSProfile_end(BS_PERF_TILE_UPLOAD,uploadStart); return 0; }
    tileSharedImages[group] = (GLES1SharedImage){.texture=texture,.first=(int16_t)slot,.second=-1,.third=-1,.fourth=-1,.revision=++tileSharedRevision,.live=true};
    tileSharedSetSlot(slot,group,page,x,y,cs,ct);
    gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
    gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    tileSharedSampler(&tileSharedImages[group],p); tileSharedTouch(slot);
    p->sharedRecent = slot+1;
    if (bsProfileEnabled) ++bsProfile.sharedImages;
    if (recovering) tileCacheNoGrow = false;
    BSProfile_end(BS_PERF_TILE_UPLOAD,uploadStart);
    return texture;
}

#include "gles1_fullres_shared_impl.h"
