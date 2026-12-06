#ifndef BS_TILE_TRAVERSAL_CULL_H
#define BS_TILE_TRAVERSAL_CULL_H

#include <stdbool.h>
#include <stdint.h>
#include <float.h>
#include <math.h>

typedef struct { float left, top, right, bottom; bool valid; } TileCullRect;
typedef struct { uint32_t first, end; } TileCullRange;

/* The renderer can crop the source rectangle, but cropping only shrinks this
 * scaled destination. Negative scale and the float rounding of clipped origins
 * are covered. Invalid/unbounded geometry is conservatively retained. */
static inline TileCullRect tileCullRect(float x, float y, uint32_t w, uint32_t h,
                                       float sx, float sy) {
    float x1 = x + (float)w*sx, y1 = y + (float)h*sy;
    TileCullRect r = {x, y, x1, y1, false};
    if (!isfinite(x) || !isfinite(y) || !isfinite(x1) || !isfinite(y1)) return r;
    if (x1 < x) { r.left=x1; r.right=x; }
    if (y1 < y) { r.top=y1; r.bottom=y; }
    float magnitude = fabsf(x)+fabsf(y)+fabsf(x1)+fabsf(y1);
    float pad = 1.0f + 8.0f*FLT_EPSILON*magnitude;
    r.left-=pad; r.top-=pad; r.right+=pad; r.bottom+=pad;
    r.valid=isfinite(r.left)&&isfinite(r.top)&&isfinite(r.right)&&isfinite(r.bottom);
    return r;
}

static inline TileCullRect tileCullUnion(TileCullRect a, TileCullRect b) {
    if (!a.valid || !b.valid) { a.valid=false; return a; }
    if (b.left<a.left) a.left=b.left;
    if (b.top<a.top) a.top=b.top;
    if (b.right>a.right) a.right=b.right;
    if (b.bottom>a.bottom) a.bottom=b.bottom;
    return a;
}

static inline bool tileCullOutside(TileCullRect view, TileCullRect object) {
    return view.valid && object.valid && (object.right<view.left || object.left>view.right ||
           object.bottom<view.top || object.top>view.bottom);
}

static inline TileCullRange tileCullGridRange(float low, float high, float offset,
                                             uint32_t size, uint32_t count) {
    TileCullRange r={0,count};
    if (!size || !isfinite(low) || !isfinite(high) || !isfinite(offset) || low>high) return r;
    double pad=1.0+8.0*FLT_EPSILON*(fabs((double)low)+fabs((double)high)+fabs((double)offset));
    double first=floor(((double)low-offset-pad)/size)-1.0;
    double end=ceil(((double)high-offset+pad)/size)+1.0;
    /* Clamp in double before integer conversion, including cameras far outside
     * a map and very large legal unsigned grid dimensions. */
    r.first=first<=0?0:(first>=count?count:(uint32_t)first);
    r.end=end<=0?0:(end>=count?count:(uint32_t)end);
    if (r.end<r.first) r.end=r.first;
    return r;
}

#endif
