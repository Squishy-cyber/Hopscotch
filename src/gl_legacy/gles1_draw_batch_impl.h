/* Copied client vertices with explicit texture keys. Compatible consecutive
 * packets and conservatively disjoint A/B/A packets share a submission. */
#include <string.h>

#define GLES1_DRAW_BATCH_VERTICES 1536
static GLES1Vertex drawBatch[GLES1_DRAW_BATCH_VERTICES];
static size_t drawBatchCount;
static GLenum drawBatchMode;
static GLuint drawBatchTexture;
static int drawBatchOption = -1;
static unsigned drawFlushReason; /* 0 external barrier, 1 texture, 2 mode, 3 capacity */
static GLES1Vertex deferredBatch[GLES1_DRAW_BATCH_VERTICES];
static size_t deferredCount;
static GLuint deferredTexture;
static float deferredBounds[4];
static int disjointOption=-1;
static bool gles1OpaqueCover(GLenum,const GLES1Vertex*,size_t,GLuint);
static void gles1CoverDiscard(void);
static void gles1CoverReset(void);
static bool gles1BatchBounds(const GLES1Vertex* in,size_t count,float bounds[4]);

#include "gles1_tile_layer_batch.h"
#include "gles1_packet_batch_impl.h"

static void gles1FlushBatches(bool restoreBinding) {
    gles1FlushTileLayer();
    gles1FlushPacketBatch(restoreBinding);
    if (!drawBatchCount) return;
    if (bsProfileEnabled) {
        if(drawFlushReason==1)++bsProfile.flushTexture;
        else if(drawFlushReason==2)++bsProfile.flushMode;
        else if(drawFlushReason==3)++bsProfile.flushCapacity;
        else ++bsProfile.flushBarrier;
    }
    GLuint restore = physicalTexture;
    size_t count = drawBatchCount;
    size_t later=deferredCount;deferredCount=0;
    drawBatchCount = 0; /* Flush barriers must be safe against reentry. */
    gles1RawBindTexture(GL_TEXTURE_2D, drawBatchTexture);
    gles1SubmitNow(drawBatchMode, drawBatch, count);
    if(later) {
        if(bsProfileEnabled)++bsProfile.flushTexture;
        gles1RawBindTexture(GL_TEXTURE_2D,deferredTexture);
        gles1SubmitNow(GL_TRIANGLES,deferredBatch,later);
    }
    if(restoreBinding)gles1RawBindTexture(GL_TEXTURE_2D, restore);
}

void GLLegacyGLES1_flush(void) {gles1JournalDirty();gles1FlushBatches(true);}

/* The tile mapper already knows the physical texture key. It need not bind
 * that texture merely to enqueue copied vertices: binding happens at draw time.
 * Ordinary immediate-mode submissions keep the current binding via the wrapper. */
static void gles1SubmitKey(GLenum mode, const GLES1Vertex* in, size_t count, GLuint texture, bool restoreBinding) {
    gles1JournalSubmitBarrier(texture);
    if (bsProfileEnabled) ++bsProfile.drawRequests;
    if((drawBatchCount || deferredCount || packetBatchCount) && gles1OpaqueCover(mode,in,count,texture))gles1CoverDiscard();
    if (drawBatchOption < 0) {
        const char* value = getenv("BUTTERSCOTCH_GLES_BATCH");
        drawBatchOption = !value || strcmp(value, "0") != 0;
        if (bsProfileEnabled)
            fprintf(stderr, "PERF: GLES draw batching=%s capacity=%u vertices\n",
                    drawBatchOption ? "on" : "off", (unsigned)GLES1_DRAW_BATCH_VERTICES);
    }
    if (drawBatchOption && gles1QueueTileLayer(mode, in, count, texture)) return;
    if (drawBatchOption && gles1QueuePacketBatch(mode,in,count,texture,restoreBinding)) return;
    bool independent = (mode == GL_QUADS && count % 4 == 0) ||
                       (mode == GL_TRIANGLES && count % 3 == 0) ||
                       (mode == GL_LINES && count % 2 == 0) || mode == GL_POINTS;
    if (!drawBatchOption || !independent || count > GLES1_DRAW_BATCH_VERTICES) {
        gles1FlushBatches(restoreBinding);
        if(bsProfileEnabled)++bsProfile.directDraws;
        GLuint restore=physicalTexture;
        gles1RawBindTexture(GL_TEXTURE_2D,texture);
        gles1SubmitNow(mode, in, count);
        if(restoreBinding)gles1RawBindTexture(GL_TEXTURE_2D,restore);
        return;
    }
    if(disjointOption<0) {
        const char* option=getenv("BUTTERSCOTCH_GLES_DISJOINT_BATCH");
        disjointOption=option && *option && strcmp(option,"0");
    }
    if(disjointOption && drawBatchCount && drawBatchMode==GL_TRIANGLES && mode==GL_TRIANGLES) {
        float bounds[4];
        if(deferredCount) {
            if(texture==deferredTexture && deferredCount+count<=GLES1_DRAW_BATCH_VERTICES && gles1BatchBounds(in,count,bounds)) {
                memcpy(deferredBatch+deferredCount,in,count*sizeof(*in));deferredCount+=count;
                deferredBounds[0]=fminf(deferredBounds[0],bounds[0]);deferredBounds[1]=fminf(deferredBounds[1],bounds[1]);
                deferredBounds[2]=fmaxf(deferredBounds[2],bounds[2]);deferredBounds[3]=fmaxf(deferredBounds[3],bounds[3]);return;
            }
            if(texture==drawBatchTexture && drawBatchCount+count<=GLES1_DRAW_BATCH_VERTICES &&
                gles1BatchBounds(in,count,bounds) &&
                (bounds[2]<deferredBounds[0] || bounds[0]>deferredBounds[2] || bounds[3]<deferredBounds[1] || bounds[1]>deferredBounds[3])) {
                memcpy(drawBatch+drawBatchCount,in,count*sizeof(*in));drawBatchCount+=count;
                if(bsProfileEnabled)++bsProfile.disjointMerges;return;
            }
            // Otherwise restore the original ordering before accepting new work.
            drawFlushReason=1;gles1FlushBatches(restoreBinding);drawFlushReason=0;
        } else if(texture!=drawBatchTexture && gles1BatchBounds(in,count,bounds)) {
            memcpy(deferredBatch,in,count*sizeof(*in));deferredCount=count;deferredTexture=texture;
            memcpy(deferredBounds,bounds,sizeof(bounds));return;
        }
    } else if(deferredCount)gles1FlushBatches(restoreBinding);
    if (drawBatchCount && (drawBatchMode != mode || drawBatchTexture != texture ||
                          drawBatchCount + count > GLES1_DRAW_BATCH_VERTICES)) {
        drawFlushReason=drawBatchTexture!=texture?1:drawBatchMode!=mode?2:3;
        gles1FlushBatches(restoreBinding);
        drawFlushReason=0;
    }
    drawBatchMode = mode;
    drawBatchTexture = texture;
    memcpy(drawBatch + drawBatchCount, in, count * sizeof(*in));
    drawBatchCount += count;
}

static void gles1SubmitForTexture(GLenum mode, const GLES1Vertex* in, size_t count, GLuint texture) {
    gles1SubmitKey(mode,in,count,texture,true);
}

/* Private tile-mapper scope only. Its callback restores logicalTexture before
 * returning to the renderer. Avoid redundant restore/rebind traffic between
 * its split primitives; public flushes and ordinary submissions still restore. */
static void gles1SubmitTile(GLenum mode, const GLES1Vertex* in, size_t count, GLuint texture) {
    gles1SubmitKey(mode,in,count,texture,false);
}

static void gles1Submit(GLenum mode, const GLES1Vertex* in, size_t count) {
    gles1SubmitForTexture(mode,in,count,physicalTexture);
}

static void gles1RawTexParameteri(GLenum target, GLenum pname, GLint value) {
    GLLegacyGLES1_flush();
    glad_glTexParameteri(target, pname, value);
}
