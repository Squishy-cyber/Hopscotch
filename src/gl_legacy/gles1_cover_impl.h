/* Discard only copied, unsubmitted color work. Every existing state/resource
 * barrier still drains the queue, so scripts, surfaces and readbacks retain
 * their ordering. No prior frame or previously submitted draw is inferred. */
static int gles1CoverOption=-1;
static void gles1CoverReset(void){gles1CoverOption=-1;}
static bool gles1CoverEnabled(void){
    if(gles1CoverOption<0){const char* v=getenv("BUTTERSCOTCH_GLES_OPAQUE_COVER");gles1CoverOption=v && *v && strcmp(v,"0");}
    return gles1CoverOption!=0;
}
static bool gles1CoverState(void){
    return gles1CoverEnabled() && gles1CapabilityKnown(GL_DEPTH_TEST,false) &&
        gles1CapabilityKnown(GL_STENCIL_TEST,false) && gles1StateCache.maskKnown &&
        gles1StateCache.mask[0] && gles1StateCache.mask[1] && gles1StateCache.mask[2] && gles1StateCache.mask[3];
}
static bool gles1OpaqueCover(GLenum mode,const GLES1Vertex* v,size_t count,GLuint texture){
    bool quad=mode==GL_QUADS && count==4;
    if((!quad && (mode!=GL_TRIANGLES || count!=6)) || !gles1CoverState() || tileDrawState.dirty || tileDrawState.empty ||
       !gles1CapabilityKnown(GL_ALPHA_TEST,false) || !gles1CapabilityKnown(GL_SCISSOR_TEST,false) ||
       !gles1CapabilityKnown(GL_CULL_FACE,false) || !gles1CapabilityKnown(GL_LIGHTING,false) ||
       !gles1CapabilityKnown(GL_COLOR_LOGIC_OP,false) || !gles1CapabilityKnown(GL_SAMPLE_COVERAGE,false) ||
       !gles1CapabilityKnown(GL_SAMPLE_ALPHA_TO_COVERAGE,false))return false;
    if(!gles1CapabilityKnown(GL_TEXTURE_2D,false) &&
       !(gles1CapabilityKnown(GL_TEXTURE_2D,true) && gles1WhiteTexture && texture==gles1WhiteTexture &&
         gles1StateCache.envKnown && gles1StateCache.envMode==GL_MODULATE))return false;
    bool blended=gles1CapabilityKnown(GL_BLEND,true);
    if(blended && !gles1TransparencyReplace())return false;
    if(!blended && !gles1CapabilityKnown(GL_BLEND,false))return false;
    const float* m=tileDrawState.matrix;
    if(m[3]!=0 || m[7]!=0 || m[11]!=0 || m[15]!=1)return false;
    float xy[6][2],z=0;
    for(unsigned i=0;i<6;++i){
        static const unsigned order[6]={0,1,2,0,2,3};
        const GLES1Vertex* p=v+(quad?order[i]:i);
        if(!isfinite(p->x)||!isfinite(p->y)||!isfinite(p->z)||!isfinite(p->a)||!isfinite(p->u)||!isfinite(p->v) ||
           !isfinite(p->r)||!isfinite(p->g)||!isfinite(p->b) || (blended && p->a<1))return false;
        xy[i][0]=m[0]*p->x+m[4]*p->y+m[8]*p->z+m[12];
        xy[i][1]=m[1]*p->x+m[5]*p->y+m[9]*p->z+m[13];
        float zi=m[2]*p->x+m[6]*p->y+m[10]*p->z+m[14];
        if(!isfinite(xy[i][0])||!isfinite(xy[i][1])||!isfinite(zi)||zi < -1 || zi > 1)return false;
        if(i && zi!=z)return false;z=zi;
    }
    if(xy[0][0]!=xy[3][0] || xy[0][1]!=xy[3][1] || xy[2][0]!=xy[4][0] || xy[2][1]!=xy[4][1])return false;
    bool horizontal=xy[0][1]==xy[1][1] && xy[1][0]==xy[2][0] && xy[2][1]==xy[5][1] && xy[5][0]==xy[0][0];
    bool vertical=xy[0][0]==xy[1][0] && xy[1][1]==xy[2][1] && xy[2][0]==xy[5][0] && xy[5][1]==xy[0][1];
    return (horizontal || vertical) && fminf(xy[0][0],xy[2][0])<=-1 && fmaxf(xy[0][0],xy[2][0])>=1 &&
        fminf(xy[0][1],xy[2][1])<=-1 && fmaxf(xy[0][1],xy[2][1])>=1;
}
static void gles1CoverDiscard(void){
    if(bsProfileEnabled){bsProfile.coverBatches+=(drawBatchCount!=0)+(deferredCount!=0);bsProfile.coverVertices+=drawBatchCount+deferredCount+packetVertexCount;bsProfile.coverBatches+=packetBatchCount;}
    drawBatchCount=deferredCount=packetBatchCount=packetVertexCount=0;drawFlushReason=0;
}
void GLLegacyGLES1_clear(GLbitfield bits){
    if(gles1JournalClear(bits))return;
    if((drawBatchCount || deferredCount || packetBatchCount) && (bits&GL_COLOR_BUFFER_BIT) &&
       !(bits&~(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT|GL_STENCIL_BUFFER_BIT)) &&
       gles1CoverState() && gles1CapabilityKnown(GL_SCISSOR_TEST,false)){
        gles1CoverDiscard();if(bsProfileEnabled)++bsProfile.coverClears;
    }else GLLegacyGLES1_flush();
    glad_glClear(bits);
}
