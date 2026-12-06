#ifndef BS_GLES1_INDEXED_QUAD_STREAM_H
#define BS_GLES1_INDEXED_QUAD_STREAM_H

/* Immutable, zero-based indices are reused after rebasing the attribute
 * pointers for each chunk. The diagonal and both provoking vertices exactly
 * match the legacy a,b,c / a,c,d expansion, including gradient/flat shading. */
#define GLES1_QUAD_STREAM_VERTICES GLES1_STREAM_CAPACITY
_Static_assert(GLES1_QUAD_STREAM_VERTICES % 4 == 0, "whole quad stream");
_Static_assert(GLES1_QUAD_STREAM_VERTICES <= 65536, "16-bit quad indices");
static GLushort quadStreamIndices[GLES1_QUAD_STREAM_VERTICES / 4 * 6];
static bool quadStreamIndicesReady;
static int indexedQuadOption = -1;

static bool gles1IndexedQuadsEnabled(void) {
    if (indexedQuadOption < 0) {
        const char* value = getenv("BUTTERSCOTCH_GLES_INDEXED_QUADS");
        indexedQuadOption = value && *value ? strcmp(value,"0") != 0 :
            GLLegacyGLES1_compressedTilesRequested();
    }
    /* A missing entry point retains the original triangle submission path. */
    return indexedQuadOption && glad_glDrawElements;
}

static void gles1QuadStreamInit(void) {
    if (quadStreamIndicesReady) return;
    for (size_t q=0;q<GLES1_QUAD_STREAM_VERTICES/4;++q) {
        GLushort first=(GLushort)(q*4);
        GLushort* out=quadStreamIndices+q*6;
        out[0]=first;out[1]=first+1;out[2]=first+2;
        out[3]=first;out[4]=first+2;out[5]=first+3;
    }
    quadStreamIndicesReady=true;
}

/* Include index copies and an attribute guard vertex in the private driver
 * allocation budget. All arithmetic is bounded before multiplication. */
static size_t gles1QuadStreamBytes(size_t count,size_t stride) {
    if (!count || count%4 || count>GLES1_QUAD_STREAM_VERTICES ||
        stride>(SIZE_MAX-count/4*6*sizeof(GLushort))/(count+1)) return SIZE_MAX;
    return (count+1)*stride+count/4*6*sizeof(GLushort);
}

static size_t gles1QuadStreamChunk(size_t count,size_t stride,bool budget) {
    size_t chunk=count-count%4;
    if (chunk>GLES1_QUAD_STREAM_VERTICES) chunk=GLES1_QUAD_STREAM_VERTICES;
    if (budget) {
        if(stride>=GLES1_CLIENT_STREAM_BYTES)return 0;
        size_t limit=(GLES1_CLIENT_STREAM_BYTES-stride)/(stride+3);
        limit-=limit%4;
        if(chunk>limit)chunk=limit;
    }
    return chunk;
}
#endif
