/* Full128 cells retain the individual allocator/recovery policy. Optional
 * pairs share exact already-encoded colors, with no pixel reduction. */
static void fullSharingBlock(bool quad,GLenum error) {
    GLES1SharingRecovery* recovery=quad?&fullQuadRecovery:&fullPairRecovery;
    if(quad)tileSharedQuadBlocked=true;else fullPairBlocked=true;
    recovery->budget=0;recovery->active=false;
    /* Unsupported uploads remain disabled. Only a real OOM permits a sparse,
     * fenced re-test of this image size, without raising the residency cap. */
    recovery->pending=error==GL_OUT_OF_MEMORY;
    if(recovery->pending) {
        // Both original images are temporarily retired here. Include their
        // cells so a successful rollback cannot look like freed headroom.
        recovery->residentAtFailure=tileResidentCount(0)+(quad?4u:2u);
        recovery->roomCredit=false;recovery->probeSuccessesAtFailure=tileMemory.gpuProbeSuccesses;
        recovery->footprintKnown=tileMemoryNativeFootprint(recovery->residentAtFailure,&recovery->nativeBytesAtFailure);
        uint64_t delay=recovery->backoffMs?recovery->backoffMs:5000;
        recovery->afterMs=GLES1_MEMORY_NOW()+delay;
        recovery->backoffMs=delay<15000?delay*2:30000;
    }
}
static void fullSharingRecoveryFrame(void) {
    fullPairRecovery.budget=fullQuadRecovery.budget=0;
    if(!tileFullSharing || !tileApplicationSurfaceReady || tileMemory.pressure ||
       (tileMemory.enabled && (!tileMemory.valid || tileMemory.healthy<3 ||
        tileMemory.availableKiB<16u*1024 || tileMemory.rssKiB>64u*1024)))return;
    uint64_t now=GLES1_MEMORY_NOW();
    GLES1SharingRecovery* recovery[2]={&fullPairRecovery,&fullQuadRecovery};
    for(unsigned i=0;i<2;++i) {
        GLES1SharingRecovery* r=recovery[i];
        // Resident scans are only needed when a failed retry is due, never
        // for healthy sharing on every frame. A refill success alone cannot
        // prove growth when a surface consumed the reclaimed cache storage.
        if(r->pending && now>=r->afterMs) {
            uint64_t bytes=0,released=(i?4u:2u)*UINT64_C(32768);
            bool known=r->footprintKnown && tileMemoryNativeFootprint(tileResidentCount(0),&bytes);
            bool headroom=known && (r->roomCredit || (bytes<=r->nativeBytesAtFailure && r->nativeBytesAtFailure-bytes>=released) ||
                (tileMemory.gpuProbeSuccesses>r->probeSuccessesAtFailure && bytes>r->nativeBytesAtFailure));
            if(headroom) {
                r->roomCredit=false;r->pending=false;r->active=true;r->workAfterMs=now;
                memset(r->attempted,0,sizeof(r->attempted));
                if(i)tileSharedQuadBlocked=false;else fullPairBlocked=false;
                if(bsProfileEnabled){if(i)bsProfile.sharedQuadBlocked=false;else bsProfile.sharedBlocked=false;}
            }
        }
        /* Existing resident singles/pairs also need a chance to regroup.
         * Permit at most one such transaction per size per second; rejected
         * palettes are tried once per group revision, never every frame. */
        if(r->active && now>=r->workAfterMs) {r->budget=1;r->workAfterMs=now+1000;}
    }
}
static bool fullPairEncode(int slot,uint16_t* out) {
    GLES1TileSlot* s=&tileSlots[slot];
    TileCpuKey key={.revision=tilePages[s->page].revision,.x=(unsigned)s->x,.y=(unsigned)s->y,
        .clampS=(unsigned)s->clampS,.clampT=(unsigned)s->clampT};
    const uint16_t* ready=tileCpuPaletteGet(&key);
    if(ready){memcpy(out,ready,16896);return true;}
    if(!tileReadPixels(s->page,s->x,s->y,s->clampS,s->clampT))return false;
    ready=tilePreparedGet(&key);
    if(ready)memcpy(out,ready,16896);else encodeUploadPalette(tilePixels,16384,out);
    tileCpuPaletteStore(&key,out);return true;
}
/* Full128 four-cell images use 256x256 storage. Preserve each encoded cell's
 * colors and retire both pairs before allocation; never grow GPU texel area. */
static void fullQuadTry(int index) {
    GLES1SharedImage* left=&tileSharedImages[index];
    GLES1TileSlot* first=&tileSlots[left->first];GLES1TilePage* p=&tilePages[first->page];
    int roomOther=tileSharedQuadEnabled && !tileSharedQuadBlocked?tileRoomQuadCandidate(index):-1;
    int other=roomOther>=0?roomOther:tileSharedGroup(p->sharedPairRecent-1);p->sharedPairRecent=left->first+1;
    if(tileSharedQuadEnabled && !tileSharedQuadBlocked && p->ownedLogical) {
        // Source-local crops from different pages can share the same immutable
        // physical image. Keep their logical keys and exact per-cell UVs.
        if(other<0 || other==index)for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i) {
            GLES1SharedImage* candidate=&tileSharedImages[i];
            if((int)i!=index && candidate->live && candidate->second>=0 && candidate->third<0 &&
               fullAssetCompatible(first->page,tileSlots[candidate->first].page)) {other=(int)i;break;}
        }
    }
    if(!tileSharedQuadEnabled || tileSharedQuadBlocked || other<0 || other==index)return;
    GLES1SharedImage* right=&tileSharedImages[other];
    GLES1TileSlot* r=&tileSlots[right->first];
    if(!right->live || right->second<0 || right->third>=0 || (r->page!=first->page &&
       roomOther!=other && !fullAssetCompatible(r->page,first->page)) ||
       r->clampS!=first->clampS || r->clampT!=first->clampT)return;
    /* Four original palettes, two rebuilt pairs, then their exact union. */
    if(!fullQuadScratch)fullQuadScratch=malloc(4u*16896u+2u*33280u+66048u);
    if(!fullQuadScratch){tileSharedQuadBlocked=true;if(bsProfileEnabled){++bsProfile.sharedQuadFallbacks;bsProfile.sharedQuadBlocked=true;}return;}
    uint16_t* cells[4];for(unsigned i=0;i<4;++i)cells[i]=fullQuadScratch+i*8448;
    uint16_t* pairs[2]={fullQuadScratch+4*8448,fullQuadScratch+4*8448+16640};
    uint16_t* quad=pairs[1]+16640;
    int slots[4]={left->first,left->second,right->first,right->second};
    for(unsigned i=0;i<4;++i)if(!fullPairEncode(slots[i],cells[i]))return;
    if(!tileSharedMerge(pairs[0],cells[0],cells[1],128,128,false) ||
       !tileSharedMerge(pairs[1],cells[2],cells[3],128,128,false) ||
       !tileSharedMerge(quad,pairs[0],pairs[1],256,128,true)) {
        if(bsProfileEnabled)++bsProfile.sharedQuadRejects;return;
    }
    tileSharedRetire();GLES1SharedImage old[2]={*left,*right};int groups[2]={index,other};
    for(unsigned i=0;i<2;++i){GLLegacyGLES1_deleteTextures(1,&old[i].texture);tileSharedImages[groups[i]].texture=0;}
    for(unsigned i=0;i<4;++i)tileSlots[slots[i]].texture=0;
    GLuint texture=0;GLenum error=tileSharedUploadHeight(&texture,256,256,quad);
    if(texture && error==GL_NO_ERROR) {
        *left=old[0];left->texture=texture;left->third=old[1].first;left->fourth=old[1].second;
        left->revision=++tileSharedRevision;left->minFilter=left->magFilter=0;memset(right,0,sizeof(*right));
        for(unsigned i=0;i<4;++i){tileSlots[slots[i]].texture=texture;tileSharedOwners[slots[i]]=(uint16_t)(index+1);}
        gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);tileSharedSampler(left,p);tileSharedTouch(left->first);
        p->sharedPairRecent=0;
        if(bsProfileEnabled){--bsProfile.sharedImages;bsProfile.sharedPairs-=2;++bsProfile.sharedQuads;++bsProfile.sharedQuadBuilds;}
    } else {
        if(texture)GLLegacyGLES1_deleteTextures(1,&texture);fullSharingBlock(true,error);
        if(bsProfileEnabled){++bsProfile.sharedQuadFallbacks;bsProfile.sharedQuadBlocked=true;}
        for(unsigned i=0;i<2;++i) {
            texture=0;error=tileSharedUploadHeight(&texture,256,128,pairs[i]);
            if(texture && error==GL_NO_ERROR) {
                tileSharedImages[groups[i]]=old[i];GLES1SharedImage* im=&tileSharedImages[groups[i]];
                im->texture=texture;im->revision=++tileSharedRevision;im->minFilter=im->magFilter=0;
                tileSlots[im->first].texture=tileSlots[im->second].texture=texture;
                gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
                gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);tileSharedSampler(im,p);
            } else {
                if(texture)GLLegacyGLES1_deleteTextures(1,&texture);
                tileReportUploadError("full128 quad restore",error,256,128,0);
                tileSharedDiscardGroup(groups[i]);tileCacheNoGrow=true;fullPairRefill=0;
            }
        }
    }
}

static GLuint fullPairBind(int slot) {
    int group=tileSharedGroup(slot);
    bool warm=group>=0;
    GLES1TileSlot* s=&tileSlots[slot];GLES1TilePage* p=&tilePages[s->page];
    if(warm) {
        GLES1SharedImage* image=&tileSharedImages[group];
        tileSharedSampler(image,p);tileSharedTouch(slot);
        if(image->second>=0) {
            if(image->third<0 && !tileSharedQuadBlocked && fullQuadRecovery.budget &&
               fullQuadRecovery.attempted[group]!=image->revision) {
                fullQuadRecovery.budget=0;
                fullQuadTry(group);
                fullQuadRecovery.attempted[group]=tileSharedImages[group].revision;
            }
            return tileSlots[slot].texture;
        }
        if(fullPairBlocked || !fullPairRecovery.budget || fullPairRecovery.attempted[group]==image->revision)return s->texture;
        fullPairRecovery.budget=0;fullPairRecovery.attempted[group]=image->revision;
    } else {
        for(unsigned i=0;i<TILE_CACHE_MAX_SLOTS;++i)if(!tileSharedImages[i].live){group=(int)i;break;}
        if(group<0)return s->texture; // Metadata is at least as large as the slot table.
        tileSharedImages[group]=(GLES1SharedImage){.texture=s->texture,.minFilter=s->minFilter,.magFilter=s->magFilter,
            .first=(int16_t)slot,.second=-1,.third=-1,.fourth=-1,.revision=++tileSharedRevision,.live=true};
        tileSharedOwners[slot]=(uint16_t)(group+1);if(bsProfileEnabled)++bsProfile.sharedImages;
    }
    int other=fullPairBlocked?-1:tileSharedCandidate(s->page,s->x,s->y,s->clampS,s->clampT,group);
    p->sharedRecent=slot+1;
    if(other<0)return s->texture;
    if(!fullPairScratch)fullPairScratch=malloc(2u*16896u+33280u);
    if(!fullPairScratch){fullPairBlocked=true;if(bsProfileEnabled){++bsProfile.sharedFallbacks;bsProfile.sharedBlocked=true;}return s->texture;}
    uint16_t* a=fullPairScratch;uint16_t* b=a+8448;uint16_t* merged=b+8448;
    int buddy=tileSharedImages[other].first;
    if(!fullPairEncode(buddy,a) || !fullPairEncode(slot,b))return s->texture;
    if(!tileSharedMerge(merged,a,b,128,128,false)) {
        if(bsProfileEnabled)++bsProfile.sharedPaletteRejects;return s->texture;
    }
    uint64_t started=BSProfile_start();
    tileSharedRetire();
    GLES1SharedImage old[2]={tileSharedImages[other],tileSharedImages[group]};
    int groups[2]={other,group};const uint16_t* encoded[2]={a,b};
    for(unsigned i=0;i<2;++i){GLLegacyGLES1_deleteTextures(1,&old[i].texture);
        tileSharedImages[groups[i]].texture=0;tileSlots[old[i].first].texture=0;}
    GLuint texture=0;GLenum error=tileSharedUploadHeight(&texture,256,128,merged);
    if(texture && error==GL_NO_ERROR) {
        tileSharedImages[other]=old[0];GLES1SharedImage* paired=&tileSharedImages[other];
        paired->texture=texture;paired->second=(int16_t)slot;paired->revision=++tileSharedRevision;
        paired->minFilter=paired->magFilter=0;memset(&tileSharedImages[group],0,sizeof(tileSharedImages[group]));
        tileSharedOwners[slot]=(uint16_t)(other+1);tileSlots[buddy].texture=tileSlots[slot].texture=texture;
        gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        tileSharedSampler(paired,p);tileSharedTouch(slot);
        if(bsProfileEnabled){--bsProfile.sharedImages;++bsProfile.sharedPairs;++bsProfile.sharedBuilds;}
        fullQuadTry(other);
    } else {
        if(texture)GLLegacyGLES1_deleteTextures(1,&texture);fullSharingBlock(false,error);
        if(bsProfileEnabled){++bsProfile.sharedFallbacks;bsProfile.sharedBlocked=true;}
        for(unsigned i=0;i<2;++i) {
            texture=0;error=tileSharedUploadHeight(&texture,128,128,encoded[i]);
            if(texture && error==GL_NO_ERROR) {
                tileSharedImages[groups[i]]=old[i];GLES1SharedImage* single=&tileSharedImages[groups[i]];
                single->texture=texture;single->revision=++tileSharedRevision;single->minFilter=single->magFilter=0;
                tileSlots[single->first].texture=texture;
                gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
                gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);tileSharedSampler(single,p);
            } else {
                if(texture)GLLegacyGLES1_deleteTextures(1,&texture);
                tileReportUploadError("full128 pair restore",error,128,128,0);
                tileSharedDiscardGroup(groups[i]);tileCacheNoGrow=true;
            }
        }
    }
    if(warm)fullPairRecovery.attempted[group]=tileSharedImages[group].revision;
    BSProfile_end(BS_PERF_TILE_UPLOAD,started);return tileSlots[slot].texture;
}
