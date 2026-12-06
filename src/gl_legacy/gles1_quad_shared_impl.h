/* Promote two complete pairs only. The pixel area remains four dense cells.
 * Both GPU objects are retired before allocation; encoded copies restore the
 * pairs if the larger object cannot be allocated. No in-place GPU writes. */
static GLuint tileSharedTryQuad(int index) {
    GLES1SharedImage* left=&tileSharedImages[index];
    int page=tileSlots[left->first].page;
    GLES1TilePage* p=&tilePages[page];
    int other=tileSharedQuadEnabled && !tileSharedQuadBlocked?tileRoomQuadCandidate(index):-1;
    int recent=p->sharedPairRecent-1;
    int recentGroup=tileSharedGroup(recent);
    if(other<0 && tileSharedQuadEnabled && !tileSharedQuadBlocked && recentGroup>=0 && recentGroup!=index) {
        GLES1SharedImage* right=&tileSharedImages[recentGroup];
        if(right->live && right->second>=0 && right->third<0 &&
           tileSlots[right->first].page==page &&
           tileSlots[right->first].clampS==tileSlots[left->first].clampS &&
           tileSlots[right->first].clampT==tileSlots[left->first].clampT)other=recentGroup;
    }
    if(other<0){p->sharedPairRecent=left->first+1;return left->texture;}
    if(!tileSharedQuad)tileSharedQuad=malloc(16896);
    if(!tileSharedOther)tileSharedOther=malloc(8704);
    if(!tileSharedQuad || !tileSharedOther) {
        free(tileSharedQuad);free(tileSharedOther);tileSharedQuad=tileSharedOther=NULL;
        tileSharedQuadBlocked=true;
        if(bsProfileEnabled){++bsProfile.sharedQuadFallbacks;bsProfile.sharedQuadBlocked=true;}
        return left->texture;
    }
    GLES1SharedImage* right=&tileSharedImages[other];
    GLES1TileSlot* a=&tileSlots[right->first];GLES1TileSlot* b=&tileSlots[right->second];
    if(!tileReadPixels(a->page,a->x,a->y,a->clampS,a->clampT))return left->texture;
    tileSharedEncode(tileSharedNew);
    if(!tileReadPixels(b->page,b->x,b->y,b->clampS,b->clampT))return left->texture;
    tileSharedEncode(compressedUploadBuffer);
    if(!tileSharedMerge(tileSharedOther,tileSharedNew,compressedUploadBuffer,64,64,false) ||
       !tileSharedMerge(tileSharedQuad,tileSharedPair,tileSharedOther,128,64,true)) {
        if(bsProfileEnabled)++bsProfile.sharedQuadRejects;
        p->sharedPairRecent=left->first+1;return left->texture;
    }
    GLES1SharedImage originals[2]={*left,*right};
    const uint16_t* encoded[2]={tileSharedPair,tileSharedOther};
    int groups[2]={index,other};
    uint64_t uploadStart=BSProfile_start();
    tileSharedRetire();
    for(unsigned i=0;i<2;++i) {
        GLLegacyGLES1_deleteTextures(1,&tileSharedImages[groups[i]].texture);
        tileSharedImages[groups[i]].texture=0;
        tileSlots[originals[i].first].texture=tileSlots[originals[i].second].texture=0;
    }
    GLuint texture=0;GLenum error=tileSharedUploadHeight(&texture,128,128,tileSharedQuad);
    if(texture && error==GL_NO_ERROR) {
        *left=originals[0];left->texture=texture;
        left->third=originals[1].first;left->fourth=originals[1].second;
        left->minFilter=left->magFilter=0;left->revision=++tileSharedRevision;
        memset(right,0,sizeof(*right));
        int slots[4]={left->first,left->second,left->third,left->fourth};
        for(unsigned i=0;i<4;++i){tileSharedOwners[slots[i]]=(uint16_t)(index+1);tileSlots[slots[i]].texture=texture;}
        gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
        gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        tileSharedSampler(left,p);tileSharedTouch(left->first);p->sharedPairRecent=0;
        if(bsProfileEnabled){--bsProfile.sharedImages;bsProfile.sharedPairs-=2;++bsProfile.sharedQuads;++bsProfile.sharedQuadBuilds;}
        BSProfile_end(BS_PERF_TILE_UPLOAD,uploadStart);
        return texture;
    }
    if(texture)GLLegacyGLES1_deleteTextures(1,&texture);
    tileSharedQuadBlocked=true;
    if(bsProfileEnabled){++bsProfile.sharedQuadFallbacks;bsProfile.sharedQuadBlocked=true;
        fprintf(stderr,"GLES1: four-slice allocation failed error=0x%04x; restoring pairs and disabling four-slice probes\n",error);}
    for(unsigned i=0;i<2;++i) {
        GLES1SharedImage* image=&tileSharedImages[groups[i]];
        texture=0;error=tileSharedUpload(&texture,128,encoded[i]);
        if(texture && error==GL_NO_ERROR) {
            image->texture=texture;image->minFilter=image->magFilter=0;image->revision=++tileSharedRevision;
            tileSlots[image->first].texture=tileSlots[image->second].texture=texture;
            gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            gles1RawTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
            tileSharedSampler(image,p);
        } else {
            if(texture)GLLegacyGLES1_deleteTextures(1,&texture);
            tileSharedDiscardGroup(groups[i]);
        }
    }
    BSProfile_end(BS_PERF_TILE_UPLOAD,uploadStart);
    return tileSharedImages[index].texture;
}
