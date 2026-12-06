/* The original two source triangles, clipping order, floating-point lerps,
 * cell UV remap and raster diagonal are preserved. Only uniform finite color
 * attributes are omitted from temporary clip storage. The caller has already
 * checked all position/UV fields and uniform RGBA once for the whole quad. */
static TileGeometryVertex tileWaveLerp(TileGeometryVertex a,TileGeometryVertex b,float t) {
    TileGeometryVertex v;
#define WAVE_LERP(f) v.f=a.f+(b.f-a.f)*t
    WAVE_LERP(x);WAVE_LERP(y);WAVE_LERP(z);WAVE_LERP(u);WAVE_LERP(v);
#undef WAVE_LERP
    return v;
}
static int tileWaveClip(const TileGeometryVertex* in,int count,TileGeometryVertex* out,
                        unsigned axis,bool lower,float bound) {
    if(!count)return 0;
    TileGeometryVertex prev=in[count-1];float pc=axis?prev.v:prev.u;
    float pd=lower?pc-bound:bound-pc;int n=0;
    for(int i=0;i<count;++i){TileGeometryVertex cur=in[i];float cc=axis?cur.v:cur.u;
        float cd=lower?cc-bound:bound-cc;
        if((pd<0)!=(cd<0)) {
            if(n>=GLES1_CLIP_VERTICES)return 0;
            out[n++]=tileWaveLerp(prev,cur,pd/(pd-cd));
        }
        if(cd>=0){if(n>=GLES1_CLIP_VERTICES)return 0;out[n++]=cur;}
        prev=cur;pd=cd;
    }
    return n;
}
static void tileDrawWaveCell(int page,const GLES1Vertex poly[3],float minU,float maxU,
                             float minV,float maxV,GLES1TileAxis x,GLES1TileAxis y) {
    TileGeometryVertex aStorage[GLES1_CLIP_VERTICES],bStorage[GLES1_CLIP_VERTICES];
    TileGeometryVertex* a=aStorage;TileGeometryVertex* b=bStorage;
    for(unsigned i=0;i<3;++i)a[i]=tileGeometryVertex(poly[i]);
    int n=3;
    for(unsigned plane=0;plane<4 && n;++plane) {
        if((plane==0 && minU>=x.low) || (plane==1 && maxU<=x.high) ||
           (plane==2 && minV>=y.low) || (plane==3 && maxV<=y.high))continue;
        float bound=plane<2?(plane==0?x.low:x.high):(plane==2?y.low:y.high);
        n=tileWaveClip(a,n,b,plane/2,!(plane&1),bound);
        TileGeometryVertex* swap=a;a=b;b=swap;
    }
    for(int i=1;i+1<n;++i) {
        if((a[i].x-a[0].x)*(a[i+1].y-a[0].y)==(a[i].y-a[0].y)*(a[i+1].x-a[0].x))continue;
        GLES1Vertex tri[3];int index[3]={0,i,i+1};
        for(unsigned j=0;j<3;++j){TileGeometryVertex v=a[index[j]];
            tri[j]=(GLES1Vertex){v.x,v.y,v.z,v.u,v.v,poly[0].r,poly[0].g,poly[0].b,poly[0].a};}
        tileEmit(page,GL_TRIANGLES,tri,3,x,y);
    }
}
