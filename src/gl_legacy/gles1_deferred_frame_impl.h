/* Raw logical draws, not VM events, are deferred. A read/dependency can execute
 * them once without calling game scripts again. Only proven full overwrites
 * discard history; partial/incremental frames keep their earlier commands. */
#define FRAME_JOURNAL_VERTICES 8192u
/* Dense wave scripts exceed1024 logical calls before any tile culling. This
 * adds only20KiB of lazy CPU metadata; the existing384KiB hard bound,8192
 * vertices,64 states and dependency/overflow fallbacks remain in force. */
#define FRAME_JOURNAL_PACKETS 2048u
#define FRAME_JOURNAL_STATES 64u
static const GLenum frameCaps[]={GL_TEXTURE_2D,GL_BLEND,GL_ALPHA_TEST,GL_SCISSOR_TEST,
    GL_DEPTH_TEST,GL_STENCIL_TEST,GL_CULL_FACE,GL_LIGHTING,GL_FOG,GL_COLOR_LOGIC_OP,
    GL_SAMPLE_ALPHA_TO_ONE,GL_SAMPLE_COVERAGE,GL_SAMPLE_ALPHA_TO_COVERAGE,GL_MULTISAMPLE,GL_DITHER};
typedef struct {
    float model[16],projection[16],texture[16],clear[4];
    GLint viewport[4],scissor[4],matrixMode,shade;
    GLfloat lineWidth,pointSize,alphaRef;
    GLenum srcRGB,dstRGB,srcAlpha,dstAlpha,equation,alphaFunc;
    GLuint logical,framebuffer;
    unsigned caps,blendKind;
    GLint env;
    GLboolean mask[4];
    bool supported;
} DeferredFrameState;
typedef struct {
    GLuint texture,target;
    uint16_t state,first,count,mode;
    bool clear,overwrite,keep;
} DeferredFramePacket;
typedef struct {
    GLES1Vertex vertices[FRAME_JOURNAL_VERTICES];
    DeferredFramePacket packets[FRAME_JOURNAL_PACKETS];
    DeferredFrameState states[FRAME_JOURNAL_STATES];
    unsigned vertexCount,packetCount,stateCount,currentState;
    bool dirty;
} DeferredFrameJournal;
typedef char DeferredFrameBudget[sizeof(DeferredFrameJournal)<=384u*1024u?1:-1];
static DeferredFrameJournal* frameJournal;
static GLES1Vertex* frameReplayVertices;
static size_t frameReplayCapacity;
static bool frameRecording,frameReplay,frameRequested,frameCancelled,frameAllocFailed;
static unsigned frameGuardTicks;
static GLuint frameApplication,frameHost,frameAppTexture,frameFramebuffer;
static int frameRoom=-1,frameAppW,frameAppH,frameHostW,frameHostH;
static struct {GLuint fbo,texture;} frameAttachments[64];

static bool frameRoot(GLuint fbo){return frameApplication && (fbo==frameApplication || fbo==frameHost);}
static bool framePending(void){return frameJournal && frameJournal->packetCount;}
bool GLLegacyGLES1_drawingSuppressed(void){return false;} // Raw geometry must remain available for a late dependency.
bool GLLegacyGLES1_frameDeferring(void){return !frameReplay && (frameRecording || framePending());}
static void gles1JournalDirty(void){if(frameJournal && !frameReplay)frameJournal->dirty=true;}

static bool frameSnapshot(DeferredFrameState* s){
    memset(s,0,sizeof(*s));
    glGetFloatv(GL_MODELVIEW_MATRIX,s->model);glGetFloatv(GL_PROJECTION_MATRIX,s->projection);
    glGetFloatv(GL_TEXTURE_MATRIX,s->texture);glGetFloatv(GL_COLOR_CLEAR_VALUE,s->clear);
    glGetFloatv(GL_LINE_WIDTH,&s->lineWidth);glGetFloatv(GL_POINT_SIZE,&s->pointSize);
    glGetIntegerv(GL_VIEWPORT,s->viewport);glGetIntegerv(GL_SCISSOR_BOX,s->scissor);
    glGetIntegerv(GL_MATRIX_MODE,&s->matrixMode);glGetIntegerv(GL_SHADE_MODEL,&s->shade);
    for(unsigned i=0;i<sizeof(frameCaps)/sizeof(frameCaps[0]);++i)if(glIsEnabled(frameCaps[i]))s->caps|=1u<<i;
    GLint active=GL_TEXTURE0,samples=0;glGetIntegerv(GL_ACTIVE_TEXTURE,&active);glGetIntegerv(GL_SAMPLES,&samples);
    s->supported=active==GL_TEXTURE0 && samples==0 && !(s->caps&0x1ff0u) &&
        s->viewport[2]>0 && s->viewport[3]>0 && s->viewport[2]<=4096 && s->viewport[3]<=4096;
    s->logical=logicalTexture;s->framebuffer=frameFramebuffer;
    // The adapter recognizes both common and separate-alpha blend modes.
    // Unrecognized factors take the immediate path before they can be queued.
    if(!gles1StateCache.blendKnown)s->supported=false;
    s->blendKind=gles1StateCache.blendKnown?gles1StateCache.blendKind:1;
    if(gles1StateCache.blendKnown){s->srcRGB=gles1StateCache.srcRGB;s->dstRGB=gles1StateCache.dstRGB;
        s->srcAlpha=gles1StateCache.srcAlpha;s->dstAlpha=gles1StateCache.dstAlpha;}
    else{GLint src,dst;glGetIntegerv(GL_BLEND_SRC,&src);glGetIntegerv(GL_BLEND_DST,&dst);
        s->srcRGB=s->srcAlpha=(GLenum)src;s->dstRGB=s->dstAlpha=(GLenum)dst;}
    s->equation=gles1StateCache.equation?gles1StateCache.equation:GL_FUNC_ADD;
    if(s->equation!=GL_FUNC_ADD)s->supported=false;
    if(gles1StateCache.alphaKnown){s->alphaFunc=gles1StateCache.alphaFunc;s->alphaRef=gles1StateCache.alphaRef;}
    else{GLint f;glGetIntegerv(GL_ALPHA_TEST_FUNC,&f);s->alphaFunc=(GLenum)f;glGetFloatv(GL_ALPHA_TEST_REF,&s->alphaRef);}
    if(gles1StateCache.maskKnown)memcpy(s->mask,gles1StateCache.mask,sizeof(s->mask));
    else glGetBooleanv(GL_COLOR_WRITEMASK,s->mask);
    if(gles1StateCache.envKnown)s->env=gles1StateCache.envMode;
    else glGetTexEnviv(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,&s->env);
    if(s->env!=GL_MODULATE && s->env!=GL_REPLACE)s->supported=false;
    return s->supported;
}
static void frameApply(const DeferredFrameState* s,bool restoreBinding){
    GLLegacyGLES1_flush();glad_glBindFramebuffer(GL_FRAMEBUFFER,s->framebuffer);frameFramebuffer=s->framebuffer;
    if(bsProfileEnabled)bsProfileTargets.currentFramebuffer=s->framebuffer;
    for(unsigned i=0;i<sizeof(frameCaps)/sizeof(frameCaps[0]);++i){
        if(s->caps&(1u<<i))GLLegacyGLES1_enable(frameCaps[i]);else GLLegacyGLES1_disable(frameCaps[i]);}
    if(s->blendKind==2)GLLegacyGLES1_blendFuncSeparate(s->srcRGB,s->dstRGB,s->srcAlpha,s->dstAlpha);
    else GLLegacyGLES1_blendFunc(s->srcRGB,s->dstRGB);
    GLLegacyGLES1_blendEquation(s->equation);GLLegacyGLES1_alphaFunc(s->alphaFunc,s->alphaRef);
    GLLegacyGLES1_colorMask(s->mask[0],s->mask[1],s->mask[2],s->mask[3]);
    GLLegacyGLES1_texEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,s->env);
    glad_glViewport(s->viewport[0],s->viewport[1],s->viewport[2],s->viewport[3]);
    glad_glScissor(s->scissor[0],s->scissor[1],s->scissor[2],s->scissor[3]);
    glad_glClearColor(s->clear[0],s->clear[1],s->clear[2],s->clear[3]);
    glad_glLineWidth(s->lineWidth);glad_glPointSize(s->pointSize);glad_glShadeModel((GLenum)s->shade);
    glad_glMatrixMode(GL_MODELVIEW);glad_glLoadMatrixf(s->model);
    glad_glMatrixMode(GL_PROJECTION);glad_glLoadMatrixf(s->projection);
    glad_glMatrixMode(GL_TEXTURE);glad_glLoadMatrixf(s->texture);glad_glMatrixMode((GLenum)s->matrixMode);
    if(restoreBinding)GLLegacyGLES1_bindTexture(GL_TEXTURE_2D,s->logical);
    tileDrawState.dirty=true;
}
static void frameExecute(void){
    if(frameReplay || !framePending())return;
    DeferredFrameState caller;frameSnapshot(&caller);frameReplay=true;GLLegacyGLES1_flush();
    GLES1Vertex* savedVertices=vertices;size_t savedCount=vertexCount,savedCapacity=vertexCapacity;
    GLenum savedPrimitive=primitive;GLES1Vertex savedCurrent=current;
    bool layerActive=tileLayerActive,layerAllowed=tileLayerAllowed;
    unsigned depth=tileGeometryCache.depth;tileLayerActive=tileLayerAllowed=false;tileGeometryCache.depth=0;
    vertices=frameReplayVertices;vertexCapacity=frameReplayCapacity;vertexCount=0;
    unsigned lastState=UINT_MAX;
    for(unsigned i=0;i<frameJournal->packetCount;++i){
        DeferredFramePacket* p=&frameJournal->packets[i];
        if(p->state!=lastState){frameApply(&frameJournal->states[p->state],false);lastState=p->state;}
        if(p->clear){GLLegacyGLES1_flush();glad_glClear(GL_COLOR_BUFFER_BIT);continue;}
        GLLegacyGLES1_bindTexture(GL_TEXTURE_2D,p->texture);
        /* Admission reserves the largest packet including quad expansion;
         * completing a read never needs a fresh vertex allocation. */
        memcpy(vertices,frameJournal->vertices+p->first,p->count*sizeof(*vertices));
        vertexCount=p->count;primitive=p->mode;uint64_t adapterStart=BSProfile_start();gles1EndImpl();BSProfile_end(BS_PERF_ADAPTER,adapterStart);
        if(bsProfileEnabled)++bsProfile.deferredExecuted;
    }
    GLLegacyGLES1_flush();frameReplayVertices=vertices;frameReplayCapacity=vertexCapacity;
    vertices=savedVertices;vertexCount=savedCount;vertexCapacity=savedCapacity;primitive=savedPrimitive;current=savedCurrent;
    tileLayerActive=layerActive;tileLayerAllowed=layerAllowed;tileGeometryCache.depth=depth;
    frameApply(&caller,true);frameJournal->packetCount=frameJournal->vertexCount=frameJournal->stateCount=0;
    frameJournal->dirty=true;frameReplay=false;
}
static void frameDependency(void){
    if(frameReplay)return;
    frameGuardTicks=2;
    if(frameRecording){frameCancelled=true;frameRequested=false;frameRecording=false;if(bsProfileEnabled)++bsProfile.deferredCancelled;}
    frameExecute();
}
static bool frameReferences(GLuint texture){
    if(!texture || !framePending())return false;
    if(texture==frameAppTexture)return true; // Target storage as well as sampled storage.
    for(unsigned i=0;i<frameJournal->packetCount;++i)
        if(!frameJournal->packets[i].clear && frameJournal->packets[i].texture==texture)return true;
    return false;
}
void GLLegacyGLES1_frameResource(GLuint texture,bool all){
    if(!frameReplay && framePending() && (all || frameReferences(texture)))frameDependency();
}
void GLLegacyGLES1_frameTextureWrite(void){GLLegacyGLES1_frameResource(physicalTexture,false);}
void GLLegacyGLES1_frameTextureUnit(GLenum unit){if(unit!=GL_TEXTURE0)frameDependency();}
static GLuint frameAttachment(GLuint fbo){
    if(fbo==frameApplication)return frameAppTexture;
    for(unsigned i=0;i<64;++i)if(frameAttachments[i].fbo==fbo)return frameAttachments[i].texture;
    return 0;
}
void GLLegacyGLES1_frameAttachment(GLenum target,GLenum attachment,GLuint texture){
    if(frameReplay || target!=GL_FRAMEBUFFER || attachment!=GL_COLOR_ATTACHMENT0)return;
    if(frameRoot(frameFramebuffer))GLLegacyGLES1_frameResource(0,true);
    unsigned slot=64;
    for(unsigned i=0;i<64;++i){if(frameAttachments[i].fbo==frameFramebuffer){slot=i;break;}if(!frameAttachments[i].fbo && slot==64)slot=i;}
    if(slot<64){frameAttachments[slot].fbo=frameFramebuffer;frameAttachments[slot].texture=texture;}
}
static void frameTargetWrite(GLuint source){
    if(frameReplay || !framePending() || frameRoot(frameFramebuffer))return;
    GLuint destination=frameAttachment(frameFramebuffer);
    if(!destination || source==frameAppTexture || frameReferences(destination))frameDependency();
}
void GLLegacyGLES1_frameReadback(void){
    if(frameReplay)return;
    if(frameRoot(frameFramebuffer)){if(bsProfileEnabled)++bsProfile.deferredReadbacks;frameDependency();}
}
void GLLegacyGLES1_bindFramebuffer(GLenum target,GLuint framebuffer){
    GLLegacyGLES1_flush();glad_glBindFramebuffer(target,framebuffer);
    if(target==GL_FRAMEBUFFER){frameFramebuffer=framebuffer;tileDrawState.dirty=true;gles1JournalDirty();}
}
/* Binding has one owner even during replay or implicit driver unbinds. */
GLuint GLLegacyGLES1_framebufferBinding(void){return frameFramebuffer;}
void GLLegacyGLES1_deleteFramebuffers(GLsizei count,const GLuint* framebuffers){
    if(count<=0){glad_glDeleteFramebuffers(count,framebuffers);return;}
    GLLegacyGLES1_frameResource(0,true);GLLegacyGLES1_flush();
    bool unbind=false;GLint viewport[4];
    for(GLsizei n=0;n<count;++n){
        GLuint fbo=framebuffers[n];if(!fbo)continue;
        if(fbo==frameApplication || fbo==frameHost)frameDependency();
        for(unsigned i=0;i<64;++i)if(frameAttachments[i].fbo==fbo)
            frameAttachments[i].fbo=frameAttachments[i].texture=0;
        if(fbo==frameApplication){frameApplication=frameAppTexture=0;frameAppW=frameAppH=0;}
        if(fbo==frameHost)frameHost=0;
        if(fbo==frameFramebuffer)unbind=true;
    }
    if(unbind)glGetIntegerv(GL_VIEWPORT,viewport);
    glad_glDeleteFramebuffers(count,framebuffers);
    if(unbind){
        frameFramebuffer=0;
        if(bsProfileEnabled)bsProfileTargets.currentFramebuffer=0;
        /* Binding/deleting an LF2000 FBO can reset the viewport to storage
         * dimensions. Deletion itself must retain the caller's viewport. */
        glad_glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);
        tileDrawState.dirty=true;gles1JournalDirty();
    }
}
void GLLegacyGLES1_frameTargets(int room,GLuint application,GLuint host){
    if(frameReplay)return;
    if(frameRoom!=room || frameApplication!=application || frameHost!=host){
        frameExecute();frameRoom=room;frameApplication=application;frameHost=host;
    }
}
void GLLegacyGLES1_frameTargetInfo(GLuint texture,int aw,int ah,int hw,int hh){
    if((frameAppTexture!=texture || frameAppW!=aw || frameAppH!=ah || frameHostW!=hw || frameHostH!=hh) && framePending())frameDependency();
    frameAppTexture=texture;frameAppW=aw;frameAppH=ah;frameHostW=hw;frameHostH=hh;
}
void GLLegacyGLES1_frameTick(int room){
    if(frameRoom!=room){frameExecute();frameGuardTicks=0;frameRoom=room;}
    else if(frameGuardTicks)--frameGuardTicks;
}
bool GLLegacyGLES1_frameSkipSafe(void){return frameApplication && !frameAllocFailed && !frameGuardTicks;}
void GLLegacyGLES1_frameSkip(bool skip){
    GLLegacyGLES1_flush();frameRequested=skip;frameCancelled=false;
    frameRecording=skip || framePending();if(frameJournal)frameJournal->dirty=true;
}
static bool frameFullMask(const DeferredFrameState* s){return s->mask[0] && s->mask[1] && s->mask[2] && s->mask[3];}
static bool frameFullQuad(const DeferredFrameState* s,GLenum mode,const GLES1Vertex* in,size_t count){
    if((s->caps&((1u<<1)|(1u<<2)|(1u<<3))) || !frameFullMask(s) || !s->supported)return false;
    int w=s->framebuffer==frameApplication?frameAppW:frameHostW,h=s->framebuffer==frameApplication?frameAppH:frameHostH;
    if(w<=0 || h<=0 || w>1024 || h>1024 || s->viewport[0]!=0 || s->viewport[1]!=0 || s->viewport[2]!=w || s->viewport[3]!=h)return false;
    const GLES1Vertex* q[4];
    if(mode==GL_QUADS && count==4){for(unsigned i=0;i<4;++i)q[i]=in+i;}
    else if(mode==GL_TRIANGLES && count==6 && !memcmp(in,in+3,sizeof(*in)) && !memcmp(in+2,in+4,sizeof(*in))){q[0]=in;q[1]=in+1;q[2]=in+2;q[3]=in+5;}
    else return false;
    float xy[4][2];
    for(unsigned i=0;i<4;++i){
        float v[4]={q[i]->x,q[i]->y,q[i]->z,1},world[4],clip[4];
        for(unsigned r=0;r<4;++r){world[r]=0;for(unsigned c=0;c<4;++c)world[r]+=s->model[c*4+r]*v[c];}
        for(unsigned r=0;r<4;++r){clip[r]=0;for(unsigned c=0;c<4;++c)clip[r]+=s->projection[c*4+r]*world[c];}
        if(clip[3]!=1 || !isfinite(clip[0]) || !isfinite(clip[1]) || !isfinite(clip[2]) || fabsf(clip[2])>1 || fabsf(clip[0])>4 || fabsf(clip[1])>4)return false;
        xy[i][0]=clip[0];xy[i][1]=clip[1];
    }
    bool rect=xy[0][0]==xy[3][0] && xy[1][0]==xy[2][0] && xy[0][1]==xy[1][1] && xy[2][1]==xy[3][1];
    bool rotated=xy[0][1]==xy[3][1] && xy[1][1]==xy[2][1] && xy[0][0]==xy[1][0] && xy[2][0]==xy[3][0];
    /* Non-multisampled pixel centers, with a conservative 3/8-pixel margin.
     * This accepts normal glOrthof roundoff at the target edges. */
    return (rect || rotated) && fminf(xy[0][0],xy[2][0])<=-1+.25f/w && fmaxf(xy[0][0],xy[2][0])>=1-.25f/w &&
        fminf(xy[0][1],xy[2][1])<=-1+.25f/h && fmaxf(xy[0][1],xy[2][1])>=1-.25f/h;
}
static bool frameEnsure(size_t count){
    if(!frameJournal){frameJournal=calloc(1,sizeof(*frameJournal));if(!frameJournal){frameAllocFailed=true;frameDependency();return false;}frameJournal->dirty=true;}
    if(count>FRAME_JOURNAL_VERTICES || frameJournal->vertexCount+count>FRAME_JOURNAL_VERTICES ||
       frameJournal->packetCount==FRAME_JOURNAL_PACKETS){
        if(bsProfileEnabled)++bsProfile.deferredOverflows;frameDependency();return false;}
    if(frameReplayCapacity<count*3/2+6){
        size_t capacity=count*3/2+6;GLES1Vertex* grown=realloc(frameReplayVertices,capacity*sizeof(*grown));
        if(!grown){frameDependency();return false;}frameReplayVertices=grown;frameReplayCapacity=capacity;
    }
    if(frameJournal->dirty){
        DeferredFrameState state;
        if(!frameSnapshot(&state)){frameDependency();return false;}
        state.logical=0; // Texture IDs belong to packets, not reusable state.
        if(frameJournal->stateCount && !memcmp(&state,&frameJournal->states[frameJournal->currentState],sizeof(state))) {
            frameJournal->dirty=false;return true;
        }
        if(frameJournal->stateCount==FRAME_JOURNAL_STATES){if(bsProfileEnabled)++bsProfile.deferredOverflows;frameDependency();return false;}
        frameJournal->currentState=frameJournal->stateCount;frameJournal->states[frameJournal->stateCount++]=state;frameJournal->dirty=false;
    }
    return true;
}
static bool gles1JournalDraw(GLenum mode,const GLES1Vertex* in,size_t count,GLuint texture){
    if(frameReplay || !count)return false;
    if(!frameRoot(frameFramebuffer)){frameTargetWrite(texture);return false;}
    if(!frameRecording){if(framePending())frameDependency();return false;}
    if(frameFramebuffer==frameApplication && texture==frameAppTexture){frameDependency();return false;}
    if(!frameEnsure(count))return false;
    unsigned first=frameJournal->vertexCount;memcpy(frameJournal->vertices+first,in,count*sizeof(*in));frameJournal->vertexCount+=(unsigned)count;
    DeferredFrameState* state=&frameJournal->states[frameJournal->currentState];
    frameJournal->packets[frameJournal->packetCount++]=(DeferredFramePacket){.texture=texture,.target=frameFramebuffer,
        .state=(uint16_t)frameJournal->currentState,.first=(uint16_t)first,.count=(uint16_t)count,.mode=(uint16_t)mode,
        .overwrite=frameFullQuad(state,mode,in,count)};
    if(bsProfileEnabled)++bsProfile.deferredRecorded;return true;
}
static bool gles1JournalClear(GLbitfield bits){
    if(frameReplay)return false;
    if(!frameRoot(frameFramebuffer)){frameTargetWrite(0);return false;}
    if(!frameRecording){if(framePending())frameDependency();return false;}
    if(bits!=GL_COLOR_BUFFER_BIT){frameDependency();return false;}
    if(frameJournal)frameJournal->dirty=true;
    if(!frameEnsure(0))return false;
    DeferredFrameState* s=&frameJournal->states[frameJournal->currentState];
    frameJournal->packets[frameJournal->packetCount++]=(DeferredFramePacket){.target=frameFramebuffer,
        .state=(uint16_t)frameJournal->currentState,.clear=true,.overwrite=!(s->caps&(1u<<3)) && frameFullMask(s)};
    return true;
}
static void gles1JournalSubmitBarrier(GLuint texture){
    if(frameReplay)return;
    if(!frameRoot(frameFramebuffer)){frameTargetWrite(texture);return;}
    if(framePending() || frameRecording)frameDependency(); // Unknown direct path: complete work before executing it.
}
static void framePrune(void){
    if(!framePending())return;
    bool needApp=true,needHost=true;
    for(unsigned i=frameJournal->packetCount;i>0;--i){
        DeferredFramePacket* p=&frameJournal->packets[i-1];bool* needed=p->target==frameApplication?&needApp:&needHost;
        p->keep=*needed;
        if(p->keep){if(p->overwrite)*needed=false;if(!p->clear && p->texture==frameAppTexture)needApp=true;}
        else if(bsProfileEnabled)++bsProfile.deferredDiscarded;
    }
    unsigned packets=0,verts=0,states=0;uint16_t remap[FRAME_JOURNAL_STATES];
    for(unsigned i=0;i<FRAME_JOURNAL_STATES;++i)remap[i]=UINT16_MAX;
    for(unsigned i=0;i<frameJournal->packetCount;++i)if(frameJournal->packets[i].keep)remap[frameJournal->packets[i].state]=0;
    // Compact in ascending old-state order so no retained state is overwritten.
    for(unsigned i=0;i<frameJournal->stateCount;++i)if(remap[i]!=UINT16_MAX){remap[i]=(uint16_t)states;frameJournal->states[states++]=frameJournal->states[i];}
    for(unsigned i=0;i<frameJournal->packetCount;++i){DeferredFramePacket p=frameJournal->packets[i];if(!p.keep)continue;
        p.state=remap[p.state];
        if(p.count){memmove(frameJournal->vertices+verts,frameJournal->vertices+p.first,p.count*sizeof(GLES1Vertex));p.first=(uint16_t)verts;verts+=p.count;}
        frameJournal->packets[packets++]=p;
    }
    frameJournal->packetCount=packets;frameJournal->vertexCount=verts;frameJournal->stateCount=states;
    frameJournal->currentState=states?states-1:0;frameJournal->dirty=true;
}
#include "gles1_framebuffer_probe.h"
bool GLLegacyGLES1_frameComplete(bool requested){
    if(frameReplay)return false;
    GLLegacyGLES1_flush();framePrune();bool skipped=requested && frameRequested && !frameCancelled;
    frameRecording=false;frameRequested=false;
    if(!skipped)frameExecute();
#ifndef BS_PROFILE_COMPILED_OUT
    if(!skipped)frameProbePresentation();
#endif
    return skipped;
}
static void gles1ResetFrameSkip(void){
    frameExecute();free(frameJournal);frameJournal=NULL;free(frameReplayVertices);frameReplayVertices=NULL;frameReplayCapacity=0;
    frameRecording=frameReplay=frameRequested=frameCancelled=frameAllocFailed=false;frameGuardTicks=0;
    frameApplication=frameHost=frameAppTexture=frameFramebuffer=0;frameRoom=-1;
    memset(frameAttachments,0,sizeof(frameAttachments));
}
