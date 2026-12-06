/* Cache UV-only clipping operations, never translated positions, colors,
 * pixels, physical texture IDs or a changed triangulation. Replaying the same
 * parent/lerp DAG on live XYZ preserves the original arithmetic order. */
#define TILE_WAVE_PLAN_ENTRIES 32u
#define TILE_WAVE_PLAN_NODES 128u
#define TILE_WAVE_PLAN_TRIANGLES 48u
typedef struct {float u0,u1,v0,v1;int width,height;GLint wrapS,wrapT;} TileWavePlanKey;
typedef struct {float u,v,t;uint8_t a,b;} TileWavePlanNode;
typedef struct {uint16_t x,y;uint8_t node[3];float uv[3][2];} TileWavePlanTriangle;
typedef struct {
    TileWavePlanKey key;
    TileWavePlanNode nodes[TILE_WAVE_PLAN_NODES];
    TileWavePlanTriangle triangles[TILE_WAVE_PLAN_TRIANGLES];
    struct {uint8_t first,count;} ranges[16];
    uint16_t baseX,baseY;unsigned columns;
    uint32_t hash,used;unsigned nodeCount,triangleCount;
    bool observed,valid,unfit;
} TileWavePlan;
typedef char TileWavePlanBudget[sizeof(TileWavePlan)*TILE_WAVE_PLAN_ENTRIES<=128u*1024u?1:-1];
static TileWavePlan* tileWavePlans;
static TileWavePlan* tileWaveLastPlan;
static uint32_t tileWavePlanClock;
static int tileWavePlanOption=-1,tileQuadPlanOption=-1;
static bool tileQuadPlansEnabled(void) {
    if(tileQuadPlanOption<0){const char* v=getenv("BUTTERSCOTCH_GLES_QUAD_PLANS");tileQuadPlanOption=v && *v && strcmp(v,"0");}
    return tileQuadPlanOption!=0;
}
#define TILE_PLAN_COUNT(quad,event) do {if(bsProfileEnabled){ \
    if(quad)++bsProfile.quadPlan##event;else ++bsProfile.wavePlan##event;}} while(0)
static bool tileWavePlanAllocationFailed;
static void tileWavePlanReset(void) {
    free(tileWavePlans);tileWavePlans=tileWaveLastPlan=NULL;tileWavePlanClock=0;
    tileWavePlanOption=tileQuadPlanOption=-1;tileWavePlanAllocationFailed=false;
}
static bool tileWavePlanClip(TileWavePlan* plan,uint8_t* indices,int* count,
                             unsigned axis,bool lower,float bound) {
    if(!*count)return true;
    uint8_t out[GLES1_CLIP_VERTICES];int n=0;
    uint8_t previous=indices[*count-1];TileWavePlanNode prev=plan->nodes[previous];
    float pc=axis?prev.v:prev.u,pd=lower?pc-bound:bound-pc;
    for(int i=0;i<*count;++i) {
        uint8_t current=indices[i];TileWavePlanNode cur=plan->nodes[current];
        float cc=axis?cur.v:cur.u,cd=lower?cc-bound:bound-cc;
        if((pd<0)!=(cd<0)) {
            if(n>=GLES1_CLIP_VERTICES)return false;
            float t=pd/(pd-cd);unsigned existing=plan->nodeCount;
            // Adjacent cells often request the identical ordered edge lerp.
            // Share only bit-identical operations; reversed edges stay distinct.
            for(unsigned j=4;j<plan->nodeCount;++j)if(plan->nodes[j].a==previous && plan->nodes[j].b==current &&
                !memcmp(&plan->nodes[j].t,&t,sizeof(t))){existing=j;break;}
            if(existing==plan->nodeCount) {
                if(plan->nodeCount==TILE_WAVE_PLAN_NODES)return false;
                TileGeometryVertex a={0,0,0,prev.u,prev.v},b={0,0,0,cur.u,cur.v};
                TileGeometryVertex v=tileWaveLerp(a,b,t);
                plan->nodes[plan->nodeCount++]=(TileWavePlanNode){v.u,v.v,t,previous,current};
            }
            out[n++]=(uint8_t)existing;
        }
        if(cd>=0){if(n>=GLES1_CLIP_VERTICES)return false;out[n++]=current;}
        previous=current;prev=cur;pd=cd;
    }
    memcpy(indices,out,(size_t)n);*count=n;return true;
}
static bool tileWavePlanBuild(TileWavePlan* plan,const GLES1Vertex q[4],const TileGroupCell* cells,unsigned count) {
    if(!count || count>16)return false;
    plan->nodeCount=4;plan->triangleCount=0;
    for(unsigned i=0;i<4;++i)plan->nodes[i]=(TileWavePlanNode){q[i].u,q[i].v,0,0,0};
    float minU=fminf(q[0].u,q[1].u),maxU=fmaxf(q[0].u,q[1].u);
    float minV=fminf(q[0].v,q[3].v),maxV=fmaxf(q[0].v,q[3].v);
    unsigned minX=UINT_MAX,minY=UINT_MAX,maxX=0,maxY=0;
    for(unsigned cell=0;cell<count;++cell) {
        unsigned x=gles1TileAxis(cells[cell].u,plan->key.width,tileWrapMode(plan->key.wrapS)).tile;
        unsigned y=gles1TileAxis(cells[cell].v,plan->key.height,tileWrapMode(plan->key.wrapT)).tile;
        if(x<minX)minX=x;if(x>maxX)maxX=x;if(y<minY)minY=y;if(y>maxY)maxY=y;
    }
    plan->baseX=(uint16_t)minX;plan->baseY=(uint16_t)minY;plan->columns=maxX-minX+1;
    if(plan->columns*(maxY-minY+1)>16)return false;
    for(unsigned cell=0;cell<count;++cell) {
        GLES1TileAxis x=gles1TileAxis(cells[cell].u,plan->key.width,tileWrapMode(plan->key.wrapS));
        GLES1TileAxis y=gles1TileAxis(cells[cell].v,plan->key.height,tileWrapMode(plan->key.wrapT));
        unsigned range=(y.tile-plan->baseY)*plan->columns+x.tile-plan->baseX;
        plan->ranges[range].first=(uint8_t)plan->triangleCount;
        for(unsigned t=0;t<2;++t) {
            uint8_t vertices[GLES1_CLIP_VERTICES]={0,(uint8_t)(t+1),(uint8_t)(t+2)};int n=3;
            for(unsigned plane=0;plane<4 && n;++plane) {
                if((plane==0 && minU>=x.low) || (plane==1 && maxU<=x.high) ||
                   (plane==2 && minV>=y.low) || (plane==3 && maxV<=y.high))continue;
                float bound=plane<2?(plane==0?x.low:x.high):(plane==2?y.low:y.high);
                if(!tileWavePlanClip(plan,vertices,&n,plane/2,!(plane&1),bound))return false;
            }
            // Keep all fan triangles. Degeneracy is checked on live XYZ at
            // replay time, exactly where the ordinary clipper checks it.
            for(int i=1;i+1<n;++i) {
                if(plan->triangleCount==TILE_WAVE_PLAN_TRIANGLES)return false;
                TileWavePlanTriangle* dst=&plan->triangles[plan->triangleCount++];
                *dst=(TileWavePlanTriangle){(uint16_t)x.tile,(uint16_t)y.tile,{vertices[0],vertices[i],vertices[i+1]}};
                for(unsigned j=0;j<3;++j){TileWavePlanNode node=plan->nodes[dst->node[j]];
                    GLES1Vertex local={0,0,0,node.u,node.v,0,0,0,0};local=gles1TileRemap(local,x,y);
                    dst->uv[j][0]=local.u;dst->uv[j][1]=local.v;}

            }
        }
        plan->ranges[range].count=(uint8_t)(plan->triangleCount-plan->ranges[range].first);
    }
    return plan->triangleCount!=0;
}
static TileWavePlan* tileWavePlanReuse(TileWavePlan* p,const GLES1Vertex q[4],const TileGroupCell* cells,unsigned count,bool quad) {
    p->used=++tileWavePlanClock;
    if(p->valid){TILE_PLAN_COUNT(quad,Hits);return p;}
    if(p->unfit){TILE_PLAN_COUNT(quad,Bypasses);return NULL;}
    TILE_PLAN_COUNT(quad,Misses);
    p->valid=tileWavePlanBuild(p,q,cells,count);p->unfit=!p->valid;
    if(!p->valid){TILE_PLAN_COUNT(quad,Bypasses);return NULL;}
    TILE_PLAN_COUNT(quad,Builds);return p;
}
static TileWavePlan* tileWavePlanGetKind(const GLES1TilePage* page,const GLES1Vertex q[4],
                                   const TileGroupCell* cells,unsigned count,bool quad) {
    if(tileWavePlanOption<0){const char* v=getenv("BUTTERSCOTCH_GLES_WAVE_PLANS");tileWavePlanOption=!v || strcmp(v,"0");}
    if(!tileWavePlanOption || tileWavePlanAllocationFailed)return NULL;
    // The immediate 2D API supplies zero Z. Other geometry keeps the original
    // full XYZ clipper, so cached intermediate Z can remain exact positive zero.
    uint32_t zBits;memcpy(&zBits,&q[0].z,sizeof(zBits));if(zBits)return NULL;

    TileWavePlanKey key={q[0].u,q[1].u,q[0].v,q[3].v,page->width,page->height,page->wrapS,page->wrapT};
    // Repeated source rows are normally consecutive across the background grid.
    if(tileWaveLastPlan && !memcmp(&tileWaveLastPlan->key,&key,sizeof(key)))
        return tileWavePlanReuse(tileWaveLastPlan,q,cells,count,quad);
    uint32_t hash=2166136261u;
    for(size_t i=0;i<sizeof(key);i+=4){uint32_t word;memcpy(&word,(const uint8_t*)&key+i,4);hash=(hash^word)*16777619u;}
    hash^=hash>>16;
    if(!tileWavePlans){tileWavePlans=calloc(TILE_WAVE_PLAN_ENTRIES,sizeof(*tileWavePlans));
        if(!tileWavePlans){tileWavePlanAllocationFailed=true;return NULL;}}
    unsigned bucket=(hash&7u)*4u;TileWavePlan* replacement=NULL;
    for(unsigned i=bucket;i<bucket+4;++i){TileWavePlan* p=&tileWavePlans[i];
        if(p->observed && p->hash==hash && !memcmp(&p->key,&key,sizeof(key))) {
            tileWaveLastPlan=p;return tileWavePlanReuse(p,q,cells,count,quad);
        }
        if(!replacement || !p->observed || (replacement->observed && p->used<replacement->used))replacement=p;
    }
    TILE_PLAN_COUNT(quad,Misses);
    memset(replacement,0,sizeof(*replacement));replacement->key=key;replacement->hash=hash;
    replacement->observed=true;replacement->used=++tileWavePlanClock;tileWaveLastPlan=replacement;
    // Build only after observing a repeated UV key. One-off animated or
    // streaming strips keep the ordinary clipper without plan compilation.
    return NULL;
}
/* The same UV-only operation graph serves thin strips and wider rectangles.
 * Keep the old helper for strip callers/tests; only counter attribution differs. */
static TileWavePlan* tileWavePlanGet(const GLES1TilePage* page,const GLES1Vertex q[4],
                                    const TileGroupCell* cells,unsigned count) {
    return tileWavePlanGetKind(page,q,cells,count,false);
}
static void tileWavePlanEvaluate(const TileWavePlan* plan,const GLES1Vertex q[4],TileGeometryVertex* out) {
    for(unsigned i=0;i<4;++i)out[i]=tileGeometryVertex(q[i]);
    for(unsigned i=4;i<plan->nodeCount;++i){TileWavePlanNode node=plan->nodes[i];
        TileGeometryVertex a=out[node.a],b=out[node.b];
        out[i]=(TileGeometryVertex){a.x+(b.x-a.x)*node.t,a.y+(b.y-a.y)*node.t,
            0.0f,node.u,node.v};
    }
}
static void tileWavePlanCell(int page,const TileWavePlan* plan,const TileGeometryVertex* vertices,
                             const GLES1Vertex* tint,GLES1TileAxis x,GLES1TileAxis y) {
    if(x.tile<plan->baseX || y.tile<plan->baseY)return;
    unsigned col=(unsigned)x.tile-plan->baseX,row=(unsigned)y.tile-plan->baseY;
    if(col>=plan->columns)return;
    unsigned range=row*plan->columns+col;if(range>=16)return;
    unsigned first=plan->ranges[range].first,end=first+plan->ranges[range].count;
    uint64_t active=0;unsigned total=0;
    for(unsigned i=first;i<end;++i){const TileWavePlanTriangle* p=&plan->triangles[i];
        TileGeometryVertex a=vertices[p->node[0]],b=vertices[p->node[1]],c=vertices[p->node[2]];
        if((b.x-a.x)*(c.y-a.y)==(b.y-a.y)*(c.x-a.x))continue;
        active|=UINT64_C(1)<<i;total+=3;
    }
    if(!total)return;
    if(tileGeometryCache.capture || tileQuadSplitCapture) {
        for(unsigned i=first;i<end;++i)if(active&(UINT64_C(1)<<i)) {
            const TileWavePlanTriangle* p=&plan->triangles[i];GLES1Vertex triangle[3];
            for(unsigned j=0;j<3;++j){TileGeometryVertex v=vertices[p->node[j]];
                triangle[j]=(GLES1Vertex){v.x,v.y,v.z,v.u,v.v,tint->r,tint->g,tint->b,tint->a};}
            tileEmit(page,GL_TRIANGLES,triangle,3,x,y);
        }
        return;
    }
    if(!tileSelectBatch(page,GL_TRIANGLES,(int)total,x.tile,y.tile))return;
    // Local cell UVs are immutable geometry. Only the physical atlas transform
    // is applied here, through the current slot owner; no GPU ID is cached.
    for(unsigned i=first;i<end;++i)if(active&(UINT64_C(1)<<i)) {
        const TileWavePlanTriangle* p=&plan->triangles[i];
        for(unsigned j=0;j<3;++j){TileGeometryVertex v=vertices[p->node[j]];
            GLES1Vertex vertex={v.x,v.y,v.z,p->uv[j][0],p->uv[j][1],tint->r,tint->g,tint->b,tint->a};
            tileBatch[tileBatchCount++]=tileAtlasRemap(vertex,batchSlot);
        }
    }
}
