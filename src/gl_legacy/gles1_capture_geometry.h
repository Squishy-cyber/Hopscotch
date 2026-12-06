#ifndef GLES1_CAPTURE_GEOMETRY_H
#define GLES1_CAPTURE_GEOMETRY_H
#include <stdbool.h>
#include <math.h>
typedef struct {float x,y,w,h;int outputW,outputH;bool scaled;float textureY,textureH;} GLES1CaptureGeometry;
static bool gles1UndertaleCaptureTitle(const char* s) {
    if(!s)return false;while(*s==' ' || *s=='\t')++s;
    const char* expected="undertale";
    while(*expected){unsigned char c=(unsigned char)*s++;if(c>='A' && c<='Z')c+='a'-'A';if(c!=(unsigned char)*expected++)return false;}
    unsigned char c=(unsigned char)*s;return !(c>='A' && c<='Z') && !(c>='a' && c<='z');
}
/* Preserve ordinary surface pixel coordinates. The fixed-render app surface
 * additionally accepts a native-sized crop that cannot fit physical storage. */
static bool gles1CaptureGeometry(int x,int y,int w,int h,int physicalW,int physicalH,int nativeW,int nativeH,bool fixedApp,bool nativeCoordinates,GLES1CaptureGeometry* out) {
    if(x<0 || y<0 || w<=0 || h<=0 || physicalW<=0 || physicalH<=0)return false;
    bool fit=x<=physicalW && y<=physicalH && w<=physicalW-x && h<=physicalH-y;
    float sx=1,sy=1;
    if(!fit || (fixedApp && nativeCoordinates)) {
        if(!fixedApp || nativeW<=0 || nativeH<=0 || x>nativeW || y>nativeH || w>nativeW-x || h>nativeH-y ||
           physicalW>nativeW || physicalH>nativeH)return false;
        sx=(float)physicalW/nativeW;sy=(float)physicalH/nativeH;
    }
    *out=(GLES1CaptureGeometry){.x=x*sx,.y=y*sy,.w=w*sx,.h=h*sy,.outputW=(int)ceilf(w*sx),.outputH=(int)ceilf(h*sy),.scaled=sx!=1 || sy!=1};
    if(out->outputW<1)out->outputW=1;if(out->outputH<1)out->outputH=1;
    // FBO rows increase bottom-up. Ordinary sprite uploads use row zero as
    // their top row: reverse the source traversal when creating that sprite.
    out->textureY=physicalH-out->y;out->textureH=-out->h;
    return true;
}
#endif
