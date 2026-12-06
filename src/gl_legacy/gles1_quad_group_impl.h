/* Reorder only UV partitions inside ONE fully visible rectangular quad.
 * Preserve its two original source triangles and their exact interpolants.
 * Uniform RGBA and an affine rectangle/UV map make shared-edge samples agree;
 * no separate sprites, tile layers or general triangles are sorted here. */
static bool tileTryGroupedQuad(const GLES1Vertex* in){
    if(tileQuadGroupOption<0){const char* v=getenv("BUTTERSCOTCH_GLES_QUAD_GROUP");tileQuadGroupOption=v && *v && strcmp(v,"0");}
    if(!tileQuadGroupOption || tileGeometryCache.depth || (!tileSharedEnabled && !tileAtlasEnabled) ||
       !tileDrawState.identityTexture || tileGeometryCache.capture)return false;
    if(in[0].x!=in[3].x || in[1].x!=in[2].x || in[0].y!=in[1].y || in[2].y!=in[3].y ||
       in[0].u!=in[3].u || in[1].u!=in[2].u || in[0].v!=in[1].v || in[2].v!=in[3].v ||
       in[0].x==in[1].x || in[0].y==in[3].y || in[0].u==in[1].u || in[0].v==in[3].v)return false;
    for(unsigned i=0;i<4;++i)if(!gles1TileFinitePositionUV(in[i]) || in[i].z!=in[0].z ||
       in[i].r!=in[0].r || in[i].g!=in[0].g || in[i].b!=in[0].b || in[i].a!=in[0].a)return false;
    const float* m=tileDrawState.matrix;
    float det=m[0]*m[5]-m[4]*m[1];
    if(m[3]!=0 || m[7]!=0 || m[11]!=0 || m[15]!=1 || !isfinite(det) || fabsf(det)<1e-12f)return false;
    GLES1TilePage* page=&tilePages[logicalPage];GLES1Vertex q[4];
    for(unsigned i=0;i<4;++i){q[i]=in[i];q[i].u*=page->width;q[i].v*=page->height;}
    if(!tileQuadInside(q))return false;
    float minU=fminf(q[0].u,q[1].u),maxU=fmaxf(q[0].u,q[1].u);
    float minV=fminf(q[0].v,q[3].v),maxV=fmaxf(q[0].v,q[3].v);
    if(minU<0 || minV<0 || maxU>page->width || maxV>page->height)return false;
    int cs=page->wrapS!=GL_REPEAT,ct=page->wrapT!=GL_REPEAT;
    TileGroupCell cells[16];unsigned count=0;
    for(float v=minV;;){GLES1TileAxis y=gles1TileAxis(v,page->height,tileWrapMode(page->wrapT));
        for(float u=minU;;){GLES1TileAxis x=gles1TileAxis(u,page->width,tileWrapMode(page->wrapS));
            if(count==16)return false;
            int slot=page->slots[(size_t)(y.tile*page->columns+x.tile)*4+cs+ct*2]-1;
            if(slot<0 || !tileSlots[slot].texture)return false;
            cells[count++]=(TileGroupCell){u,v,tileSlots[slot].texture};
            if(x.high>=maxU || x.high<=u)break;u=x.high;}
        if(y.high>=maxV || y.high<=v)break;v=y.high;}
    if(count<2)return false;
    for(unsigned i=1;i<count;++i){TileGroupCell item=cells[i];unsigned j=i;
        while(j && cells[j-1].texture>item.texture){cells[j]=cells[j-1];--j;}cells[j]=item;}
    // One-image multi-cell quads also reuse the common visibility/split plan;
    // their copied pieces still collapse into the same single submission.
    tileFlush();
    // Undertale's real lava slices are two source texels thick. Keep their
    // changing keys out of the static split cache, without changing UV math.
    bool wave=gles1AxisBatchEnabled() && (maxU-minU<=2 || maxV-minV<=2) &&
        isfinite(in[0].r) && isfinite(in[0].g) && isfinite(in[0].b) && isfinite(in[0].a);
    for(unsigned i=0;wave && i<4;++i)
        if(fabsf(in[i].x)>1048576 || fabsf(in[i].y)>1048576)wave=false;
    /* Moving/repeated rectangles miss an XYZ-keyed split cache every frame.
     * Reuse UV clipping OPERATIONS instead, evaluating original ordered lerps
     * on current positions. Uniform color is exact for finite values except
     * negative zero, whose sign the nine-attribute clipper can change. */
    bool quadPlan=!wave && gles1AxisBatchEnabled() && tileQuadPlansEnabled();
    uint32_t zBits;memcpy(&zBits,&in[0].z,sizeof(zBits));if(zBits)quadPlan=false;
    const float color[4]={in[0].r,in[0].g,in[0].b,in[0].a};
    for(unsigned i=0;quadPlan && i<4;++i){
        uint32_t bits;memcpy(&bits,&color[i],sizeof(bits));
        if(!isfinite(color[i]) || bits==UINT32_C(0x80000000) ||
           (!(bits&UINT32_C(0x7f800000)) && (bits&UINT32_C(0x007fffff))))quadPlan=false;
    }
    bool usePlan=wave || quadPlan;
    bool splitHit=false;TileQuadSplitEntry* split=usePlan?NULL:tileQuadSplitFind(page,q,&splitHit);
    TileWavePlan* plan=usePlan?tileWavePlanGetKind(page,q,cells,count,quadPlan):NULL;
    TileGeometryVertex evaluated[TILE_WAVE_PLAN_NODES];
    if(plan)tileWavePlanEvaluate(plan,q,evaluated);
    GLES1Vertex triangles[2][3]={{q[0],q[1],q[2]},{q[0],q[2],q[3]}};
    for(unsigned i=0;i<count;++i){
        GLES1TileAxis x=gles1TileAxis(cells[i].u,page->width,tileWrapMode(page->wrapS));
        GLES1TileAxis y=gles1TileAxis(cells[i].v,page->height,tileWrapMode(page->wrapT));
        if(plan)tileWavePlanCell(logicalPage,plan,evaluated,in,x,y);
        else if(splitHit) {
            for(unsigned j=0;j<split->count;++j) {
                const TileGeometryPiece* piece=&split->pieces[j];
                if(piece->x!=x.tile || piece->y!=y.tile || !tileSelectBatch(logicalPage,GL_TRIANGLES,3,x.tile,y.tile))continue;
                for(unsigned v=0;v<3;++v) {
                    TileGeometryVertex local=piece->vertices[v];
                    GLES1Vertex vertex={local.x,local.y,local.z,local.u,local.v,in[0].r,in[0].g,in[0].b,in[0].a};
                    tileBatch[tileBatchCount++]=tileAtlasRemap(vertex,batchSlot);
                }
                if(bsProfileEnabled)++bsProfile.quadSplitPieces;
            }
        } else for(unsigned t=0;t<2;++t) {
            if(wave)tileDrawWaveCell(logicalPage,triangles[t],minU,maxU,minV,maxV,x,y);
            else tileDrawCell(logicalPage,GL_TRIANGLES,triangles[t],3,minU,maxU,minV,maxV,x,y);
        }
    }
    tileQuadSplitFinish();
    tileFlush();
    if(bsProfileEnabled){++bsProfile.quadGrouped;bsProfile.quadGroupedCells+=count;
        if(wave){++bsProfile.waveStripQuads;bsProfile.waveStripCells+=count;}}
    return true;
}
