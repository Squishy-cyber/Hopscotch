/* Unknown/dynamic textures and custom blend/texture state always use the
 * original path. Never infer opacity from the vertex color alone. */
static unsigned gles1AtlasAlphaBounds(float u0,float v0,float u1,float v1) {
    if(!tileDrawState.identityTexture || !tileAtlasEnabled)return 0;
    GLES1TileAtlas* atlas=NULL;
    for(int i=0;i<TILE_ATLAS_COUNT;++i)
        if(tileAtlases[i].texture && tileAtlases[i].texture==physicalTexture){atlas=&tileAtlases[i];break;}
    if(!atlas || (atlas->minFilter!=GL_NEAREST && atlas->minFilter!=GL_LINEAR) ||
       (atlas->magFilter!=GL_NEAREST && atlas->magFilter!=GL_LINEAR))return 0;
    if(!isfinite(u0)||!isfinite(v0)||!isfinite(u1)||!isfinite(v1) ||
       u0<0 || v0<0 || u1>1 || v1>1)return 0;
    // Outward full-texel padding includes nearest/linear footprints and UV
    // rounding at block boundaries. Physical atlases use CLAMP_TO_EDGE.
    int x0=(int)floorf(u0*TILE_ATLAS_SIZE)-1,y0=(int)floorf(v0*TILE_ATLAS_SIZE)-1;
    int x1=(int)floorf(u1*TILE_ATLAS_SIZE)+1,y1=(int)floorf(v1*TILE_ATLAS_SIZE)+1;
    if(x0<0)x0=0;if(y0<0)y0=0;
    if(x1>=TILE_ATLAS_SIZE)x1=TILE_ATLAS_SIZE-1;if(y1>=TILE_ATLAS_SIZE)y1=TILE_ATLAS_SIZE-1;
    bool clear=true,opaque=true;
    for(int y=y0/16;y<=y1/16;++y) {
        // Eight consecutive blocks within a cell are one byte of its mask.
        for(int x=x0/16;x<=x1/16;) {
            int end=x1/16;if(end>(x/8)*8+7)end=(x/8)*8+7;
            int slot=(y/8)*TILE_ATLAS_AXIS+x/8;
            uint64_t mask=((UINT64_C(1)<<(end-x+1))-1)<<((y%8)*8+x%8);
            clear=clear && (atlas->alpha[slot].clear&mask)==mask;
            opaque=opaque && (atlas->alpha[slot].opaque&mask)==mask;
            if(!clear && !opaque)return 0;
            x=end+1;
        }
    }
    return (clear?1u:0u)|(opaque?2u:0u);
}

// 1: framebuffer no-op, 2: replacement-equivalent opaque draw, 0: original.
static unsigned gles1TransparencyClassify(GLenum mode,const GLES1Vertex* in,size_t count) {
    bool quads=mode==GL_QUADS && count%4==0;
    if(!count || (mode!=GL_TRIANGLES && !quads) || !gles1TransparencyBlend() || !gles1TransparencyModulate())return 0;
    bool discard=gles1TransparencyDiscard(),replace=gles1TransparencyReplace();
    if(!discard && !replace)return 0;
    bool zero=true,one=true;
    float u0=in[0].u,u1=u0,v0=in[0].v,v1=v0;
    for(size_t i=0;i<count;++i) {
        if(!isfinite(in[i].a) || !isfinite(in[i].u) || !isfinite(in[i].v))return 0;
        zero=zero && in[i].a<=0;one=one && in[i].a>=1;
        u0=fminf(u0,in[i].u);u1=fmaxf(u1,in[i].u);v0=fminf(v0,in[i].v);v1=fmaxf(v1,in[i].v);
    }
    if(zero && discard)return 1;
    if(gles1CapabilityKnown(GL_TEXTURE_2D,false))return one && replace?2:0;
    unsigned alpha=gles1WhiteTexture && physicalTexture==gles1WhiteTexture?2:gles1AtlasAlphaBounds(u0,v0,u1,v1);
    if((alpha&1) && discard)return 1;
    if((alpha&2) && one && replace)return 2;
    // Distinct sprite islands can share an atlas while unrelated transparent
    // or opaque texels fill the space between them. Refine a bounded number
    // of triangles without changing any geometry or ordering. The first
    // mixed triangle ends the search in the usual partial-alpha case.
    if(!alpha && (quads ? count<=128 : count<=192 && count%3==0)) {
        bool clear=discard,opaque=one && replace;
        size_t triangles=quads?count/4*2:count/3;
        for(size_t i=0;i<triangles && (clear || opaque);++i) {
            const GLES1Vertex* a=in+(quads?i/2*4:i*3);
            const GLES1Vertex* b=a+(quads && i%2?2:1);
            const GLES1Vertex* c=a+(quads && i%2?3:2);
            float l=fminf(a->u,fminf(b->u,c->u));
            float r=fmaxf(a->u,fmaxf(b->u,c->u));
            float t=fminf(a->v,fminf(b->v,c->v));
            float bottom=fmaxf(a->v,fmaxf(b->v,c->v));
            unsigned part=gles1AtlasAlphaBounds(l,t,r,bottom);
            clear=clear && (part&1);opaque=opaque && (part&2);
        }
        if(clear)return 1;
        if(opaque)return 2;
    }
    return 0;
}
