#ifndef BS_GLES1_TILE_GEOMETRY_H
#define BS_GLES1_TILE_GEOMETRY_H
#include <math.h>
#include <float.h>
#include <stdbool.h>
#include <string.h>

#define GLES1_TILE_SIZE 128
#define GLES1_TILE_CORE (GLES1_TILE_SIZE - 2)
#define GLES1_CLIP_VERTICES 24

typedef struct {
    float x, y, z, u, v, r, g, b, a;
} GLES1Vertex;

typedef struct {
    float low, high, origin, sign, fixed;
    int tile;
    bool constant;
} GLES1TileAxis;

// wrap: 0 repeat, 1 clamp, 2 mirrored repeat. Bounds are in source texels.
static GLES1TileAxis gles1TileAxis(float p, int size, int wrap) {
    GLES1TileAxis a = {0};
    a.sign = 1;
    /* Almost all sprite/glyph UVs lie inside one source page. In this range
     * every wrap mode is identical: skip period division/floor and mirror
     * parity work, retaining the exact original cell-boundary calculation. */
    if(p>=0 && p<size) {
        /* Nonnegative finite quotient: truncation is exactly floor here.
         * Keep the original float division and pixel-boundary rounding. */
        a.tile=(int)(p/GLES1_TILE_CORE);
        int last=(size-1)/GLES1_TILE_CORE;if(a.tile>last)a.tile=last;
        a.low=a.origin=(float)(a.tile*GLES1_TILE_CORE);
        a.high=fminf(a.low+GLES1_TILE_CORE,(float)size);
        return a;
    }
    if (wrap == 1 && p < 0) {
        a.low = -FLT_MAX; a.high = 0; a.constant = true;
        return a;
    }
    if (wrap == 1 && p >= size) {
        a.tile = (size - 1) / GLES1_TILE_CORE;
        a.origin = (float)(a.tile * GLES1_TILE_CORE);
        a.low = (float)size; a.high = FLT_MAX;
        a.fixed = size - a.origin; a.constant = true;
        return a;
    }
    float period = wrap == 1 ? 0 : floorf(p / size);
    float base = period * size, local = p - base;
    bool mirror = wrap == 2 && fmodf(period, 2) != 0;
    if (mirror) {
        a.tile = (int)ceilf((size - local) / GLES1_TILE_CORE) - 1;
        if (a.tile < 0) a.tile = 0;
    } else {
        a.tile = (int)floorf(local / GLES1_TILE_CORE);
    }
    int last = (size - 1) / GLES1_TILE_CORE;
    if (a.tile > last) a.tile = last;
    float left = (float)(a.tile * GLES1_TILE_CORE);
    float right = fminf(left + GLES1_TILE_CORE, (float)size);
    if (mirror) {
        a.low = base + size - right; a.high = base + size - left;
        a.origin = base + size - left; a.sign = -1;
    } else {
        a.low = base + left; a.high = base + right; a.origin = base + left;
    }
    return a;
}

static GLES1Vertex gles1TileLerp(GLES1Vertex a, GLES1Vertex b, float t) {
    GLES1Vertex r;
#define TILE_LERP(f) r.f = a.f + (b.f - a.f) * t
    TILE_LERP(x); TILE_LERP(y); TILE_LERP(z); TILE_LERP(u); TILE_LERP(v);
    TILE_LERP(r); TILE_LERP(g); TILE_LERP(b); TILE_LERP(a);
#undef TILE_LERP
    return r;
}

// A plane is distance = x*nx + y*ny + z*nz + u*nu + v*nv + d.
static float gles1TileDistance(GLES1Vertex v, const float plane[6]) {
    return v.x*plane[0] + v.y*plane[1] + v.z*plane[2] +
           v.u*plane[3] + v.v*plane[4] + plane[5];
}

static int gles1TileClip(const GLES1Vertex* in, int count, GLES1Vertex* out, const float plane[6]) {
    if (!count) return 0;
    int n = 0;
    GLES1Vertex prev = in[count - 1];
    float pd = gles1TileDistance(prev, plane);
    for (int i = 0; i < count; ++i) {
        GLES1Vertex cur = in[i];
        float cd = gles1TileDistance(cur, plane);
        if ((pd < 0) != (cd < 0)) {
            if (n >= GLES1_CLIP_VERTICES) return 0;
            out[n++] = gles1TileLerp(prev, cur, pd / (pd - cd));
        }
        if (cd >= 0) {
            if (n >= GLES1_CLIP_VERTICES) return 0;
            out[n++] = cur;
        }
        prev = cur; pd = cd;
    }
    return n;
}

static bool gles1TileClipLine(GLES1Vertex* a, GLES1Vertex* b, const float plane[6]) {
    float da = gles1TileDistance(*a, plane), db = gles1TileDistance(*b, plane);
    if (da < 0 && db < 0) return false;
    if ((da < 0) != (db < 0)) {
        GLES1Vertex intersection = gles1TileLerp(*a, *b, da / (da - db));
        if (da < 0) *a = intersection; else *b = intersection;
    }
    return true;
}

/* Sparse UV planes dominate atlas splitting. Avoid evaluating all the zero
 * XYZ/other-UV coefficients for every edge. Exceptional nonfinite input keeps
 * the generic predicate, including its IEEE zero-times-infinity behavior. */
static bool gles1TileFinitePositionUV(GLES1Vertex v) {
    return isfinite(v.x)&&isfinite(v.y)&&isfinite(v.z)&&isfinite(v.u)&&isfinite(v.v);
}
static void gles1TileMakeUVPlane(unsigned axis,bool lower,float bound,float p[6]) {
    memset(p,0,6*sizeof(float));p[axis?4:3]=lower?1:-1;p[5]=lower?-bound:bound;
}
static float gles1TileUVDistance(GLES1Vertex v,unsigned axis,bool lower,float bound) {
    float coordinate=axis?v.v:v.u;return lower?coordinate-bound:bound-coordinate;
}
static int gles1TileClipUV(const GLES1Vertex* in,int count,GLES1Vertex* out,
                          unsigned axis,bool lower,float bound) {
    if(!count)return 0;
    for(int i=0;i<count;++i)if(!gles1TileFinitePositionUV(in[i])) {
        float plane[6];gles1TileMakeUVPlane(axis,lower,bound,plane);
        return gles1TileClip(in,count,out,plane);
    }
    int n=0;GLES1Vertex prev=in[count-1];
    float pd=gles1TileUVDistance(prev,axis,lower,bound);
    for(int i=0;i<count;++i) {
        GLES1Vertex cur=in[i];float cd=gles1TileUVDistance(cur,axis,lower,bound);
        if((pd<0)!=(cd<0)) {
            if(n>=GLES1_CLIP_VERTICES)return 0;
            out[n++]=gles1TileLerp(prev,cur,pd/(pd-cd));
        }
        if(cd>=0){if(n>=GLES1_CLIP_VERTICES)return 0;out[n++]=cur;}
        prev=cur;pd=cd;
    }
    return n;
}
static bool gles1TileClipLineUV(GLES1Vertex* a,GLES1Vertex* b,unsigned axis,bool lower,float bound) {
    if(!gles1TileFinitePositionUV(*a)||!gles1TileFinitePositionUV(*b)) {
        float plane[6];gles1TileMakeUVPlane(axis,lower,bound,plane);return gles1TileClipLine(a,b,plane);
    }
    float da=gles1TileUVDistance(*a,axis,lower,bound),db=gles1TileUVDistance(*b,axis,lower,bound);
    if(da<0 && db<0)return false;
    if((da<0)!=(db<0)) {
        GLES1Vertex intersection=gles1TileLerp(*a,*b,da/(da-db));
        if(da<0)*a=intersection;else*b=intersection;
    }
    return true;
}

static inline void gles1TileUVPlanes(GLES1TileAxis x, GLES1TileAxis y, float p[4][6]) {
    memset(p, 0, sizeof(float)*24);
    p[0][3] = 1; p[0][5] = -x.low;
    p[1][3] = -1; p[1][5] = x.high;
    p[2][4] = 1; p[2][5] = -y.low;
    p[3][4] = -1; p[3][5] = y.high;
}

static GLES1Vertex gles1TileRemap(GLES1Vertex v, GLES1TileAxis x, GLES1TileAxis y) {
    v.u = ((x.constant ? x.fixed : (v.u-x.origin)*x.sign) + 1) / GLES1_TILE_SIZE;
    v.v = ((y.constant ? y.fixed : (v.v-y.origin)*y.sign) + 1) / GLES1_TILE_SIZE;
    return v;
}
#endif
