#ifndef BS_GLES1_SURFACE_GEOMETRY_H
#define BS_GLES1_SURFACE_GEOMETRY_H
#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int width,height,textureW,textureH;
    float scaleX,scaleY;
} GLES1SurfaceGeometry;
static bool gles1SurfaceDeltaruneTitle(const char* title){
    if(!title)return false;
    while(*title==' ' || *title=='\t')++title;
    const char* wanted="deltarune";
    while(*wanted){
        unsigned char c=(unsigned char)*title++;
        if(c>='A' && c<='Z')c+='a'-'A';
        if(c!=(unsigned char)*wanted++)return false;
    }
    unsigned char c=(unsigned char)*title;
    return !(c>='A' && c<='Z') && !(c>='a' && c<='z');
}
static bool gles1SurfaceCompactionRequested(bool packed,bool fixed,const char* file,const char* name,const char* title){
    return packed && fixed && (gles1SurfaceDeltaruneTitle(file) || gles1SurfaceDeltaruneTitle(name) || gles1SurfaceDeltaruneTitle(title));
}
static int gles1SurfaceGeometryPOT(int n){int p=1;while(p<n)p*=2;return p;}
/* Caller validates logical sizes (1..32768). Derivation is immutable for a
 * renderer: all surface creation, resize, sampling and readback consumers
 * must use the same compact flag. Content dimensions exclude POT padding. */
static GLES1SurfaceGeometry gles1SurfaceGeometry(bool compact,int w,int h,bool pot){
    GLES1SurfaceGeometry result={w,h,0,0,1.0f,1.0f};
    if(w<=0 || h<=0 || w>32768 || h>32768)return result;
    int width=w,height=h;
    for(;;){
        int tw=pot?gles1SurfaceGeometryPOT(width):width;
        int th=pot?gles1SurfaceGeometryPOT(height):height;
        uint64_t bytes=(uint64_t)(unsigned)tw*(unsigned)th*2u;
        if(!compact || (tw<=2048 && th<=2048 && bytes<=UINT64_C(1048576))){
            result=(GLES1SurfaceGeometry){width,height,tw,th,(float)width/w,(float)height/h};
            return result;
        }
        width=(width+1)/2;height=(height+1)/2;
    }
}
#endif
