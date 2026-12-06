/* The LF2000 client-array path allocates a private copy for every active
 * attribute on every draw. Retire bounded batches before this transient work
 * can accumulate. No GPU texture capacity or framebuffer state is changed. */
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#define GLES1_CLIENT_STREAM_BYTES 8192u
#define GLES1_CLIENT_STREAM_DRAWS 8u
/* auto fails closed until the renderer recognizes the asset metadata. The
 * dense sign/wave scenes keep the tested strict budget. Ordinary scenes keep
 * their pre-workaround submission path; unusually large single batches are
 * still bounded separately, regardless of which scene produced them. */
static struct {int option;unsigned draws;size_t bytes;bool sceneKnown,sceneDense;} gles1ClientStream={.option=-1};
static void gles1ClientStreamRetired(void){gles1ClientStream.draws=0;gles1ClientStream.bytes=0;}
static void gles1ClientStreamReset(void){
    if(gles1ClientStream.draws && glad_glFinish)glad_glFinish();
    gles1ClientStreamRetired();gles1ClientStream.option=-1;
    gles1ClientStream.sceneKnown=gles1ClientStream.sceneDense=false;
}
static bool gles1ClientStreamEnabled(void){
    if(gles1ClientStream.option<0){
        const char* v=getenv("BUTTERSCOTCH_GLES_STREAM_BUDGET");
        gles1ClientStream.option=(!v || !*v || !strcmp(v,"0") || !glad_glFinish)?0:!strcmp(v,"auto")?2:1;
    }
    return gles1ClientStream.option==1 || (gles1ClientStream.option==2 &&
        (!gles1ClientStream.sceneKnown || gles1ClientStream.sceneDense));
}
static void gles1ClientStreamDrain(void){
    uint64_t started=BSProfile_start();
    // Do not call the adapter flush here: its current batch is still being
    // submitted. This raw completion retires only previously issued draws.
    glad_glFinish();gles1ClientStreamRetired();
    if(bsProfileEnabled)++bsProfile.clientStreamDrains;
    BSProfile_end(BS_PERF_STREAM_DRAIN,started);
}
static size_t gles1ClientStreamChunk(GLenum mode,size_t count,size_t stride){
    unsigned group=mode==GL_TRIANGLES?3u:mode==GL_LINES?2u:mode==GL_POINTS?1u:0u;
    // Connected primitives cannot be split without changing their joins or
    // topology. Keep them intact and retire work on either side if oversized.
    if(!group)return count;
    size_t limit=GLES1_CLIENT_STREAM_BYTES/stride;limit-=limit%group;
    if(limit<group)limit=group;
    return count<limit?count:limit;
}
static void gles1ClientStreamBefore(size_t bytes){
    if(bytes>GLES1_CLIENT_STREAM_BYTES || gles1ClientStream.draws>=GLES1_CLIENT_STREAM_DRAWS ||
       gles1ClientStream.bytes>GLES1_CLIENT_STREAM_BYTES-bytes)gles1ClientStreamDrain();
}
static void gles1ClientStreamAfter(size_t bytes){
    ++gles1ClientStream.draws;gles1ClientStream.bytes+=bytes;
    if(bsProfileEnabled && bsProfile.clientStreamPeakBytes<gles1ClientStream.bytes)
        bsProfile.clientStreamPeakBytes=gles1ClientStream.bytes;
    if(bytes>GLES1_CLIENT_STREAM_BYTES){
        if(bsProfileEnabled)++bsProfile.clientStreamOversized;
        gles1ClientStreamDrain();
    }
}
