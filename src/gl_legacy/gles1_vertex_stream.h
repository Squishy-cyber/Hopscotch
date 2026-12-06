#ifndef BS_GLES1_VERTEX_STREAM_H
#define BS_GLES1_VERTEX_STREAM_H
#include <stdint.h>
#include <stddef.h>

/* ES 1.0 core supports normalized unsigned-byte client colors. Positions
 * and UVs retain their float precision; only final color transport changes. */
typedef struct {
    float x, y, z, u, v;
    uint8_t rgba[4];
} GLES1StreamVertex;

static inline uint8_t gles1StreamColor(float value) {
    if (!(value > 0)) return 0;
    if (value >= 1) return 255;
    return (uint8_t)(value * 255.0f + 0.5f);
}
static inline void gles1PackStream(GLES1StreamVertex* out, const GLES1Vertex* in, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        out[i].x=in[i].x; out[i].y=in[i].y; out[i].z=in[i].z;
        out[i].u=in[i].u; out[i].v=in[i].v;
        out[i].rgba[0]=gles1StreamColor(in[i].r);
        out[i].rgba[1]=gles1StreamColor(in[i].g);
        out[i].rgba[2]=gles1StreamColor(in[i].b);
        out[i].rgba[3]=gles1StreamColor(in[i].a);
    }
}
/* Tight attribute arrays avoid drivers copying a full interleaved stride
 * separately for each attribute. One trailing guard element is retained. */
#define GLES1_STREAM_CAPACITY 1536
typedef struct {
    float positions[GLES1_STREAM_CAPACITY+1][3];
    float uv[GLES1_STREAM_CAPACITY+1][2];
    union {
        uint8_t bytes[GLES1_STREAM_CAPACITY+1][4];
        float floats[GLES1_STREAM_CAPACITY+1][4];
    } colors;
} GLES1AttributeStream;
static inline void gles1PackAttributes(GLES1AttributeStream* out, const GLES1Vertex* in, size_t count, bool byteColors) {
    if (byteColors) {
        float r=0,g=0,b=0,a=0;
        uint8_t rgba[4]={0,0,0,0};
        for (size_t i=0;i<count;++i) {
            memcpy(out->positions[i], &in[i].x, 3*sizeof(float));
            memcpy(out->uv[i], &in[i].u, 2*sizeof(float));
            // Sprite and glyph triangles normally repeat the same RGBA for
            // several vertices. Quantize once per live color run, not once
            // per vertex. NaNs never compare equal and retain clamp behavior.
            if (!i || in[i].r!=r || in[i].g!=g || in[i].b!=b || in[i].a!=a) {
                r=in[i].r;g=in[i].g;b=in[i].b;a=in[i].a;
                rgba[0]=gles1StreamColor(r);rgba[1]=gles1StreamColor(g);
                rgba[2]=gles1StreamColor(b);rgba[3]=gles1StreamColor(a);
            }
            memcpy(out->colors.bytes[i],rgba,sizeof(rgba));
        }
    } else {
        for (size_t i=0;i<count;++i) {
            memcpy(out->positions[i], &in[i].x, 3*sizeof(float));
            memcpy(out->uv[i], &in[i].u, 2*sizeof(float));
            memcpy(out->colors.floats[i], &in[i].r, 4*sizeof(float));
        }
    }
}
#endif
