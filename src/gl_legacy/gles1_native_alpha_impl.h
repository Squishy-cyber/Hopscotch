/* Alpha metadata adapted from Cinnamon 78dac13e7b05; AGPLv3.
 * Read source tile backing, never GPU pixels, and never allocate a GPU image.
 * Keep this separate from GPU residency: eviction does not invalidate source. */
#include "gles1_native_alpha.h"
#define NATIVE_ALPHA_CACHE 16
static struct {
    unsigned logical;uint64_t revision,used;
    int x,y,width,height;bool valid;
    GLES1NativeAlphaRows rows;
} nativeAlphaCache[NATIVE_ALPHA_CACHE];
static uint64_t nativeAlphaClock;
void GLLegacyGLES1_nativeAlphaReset(void) {
    memset(nativeAlphaCache,0,sizeof(nativeAlphaCache));nativeAlphaClock=0;
}
static bool nativeAlphaState(bool additive) {
    /* Unknown state and separate/complex blend operations retain old drawing. */
    tileRefreshDrawState();
    if(!tileDrawState.identityTexture)return false;
    if(!gles1StateCache.blendKnown || gles1StateCache.blendKind!=1 ||
       !gles1StateCache.equationKnown || gles1StateCache.equation!=GL_FUNC_ADD ||
       gles1StateCache.srcRGB!=GL_SRC_ALPHA ||
       gles1StateCache.dstRGB!=(additive?GL_ONE:GL_ONE_MINUS_SRC_ALPHA) ||
       !gles1CapabilityKnown(GL_BLEND,true) ||
       !gles1CapabilityKnown(GL_TEXTURE_2D,true) ||
       !gles1CapabilityKnown(GL_CULL_FACE,false) ||
       !gles1CapabilityKnown(GL_DEPTH_TEST,false) ||
       !gles1CapabilityKnown(GL_STENCIL_TEST,false) ||
       !gles1CapabilityKnown(GL_LIGHTING,false) ||
       !gles1CapabilityKnown(GL_COLOR_LOGIC_OP,false) ||
       !gles1CapabilityKnown(GL_SAMPLE_ALPHA_TO_ONE,false) ||
       !gles1CapabilityKnown(GL_SAMPLE_COVERAGE,false) ||
       !gles1CapabilityKnown(GL_SAMPLE_ALPHA_TO_COVERAGE,false) ||
       !gles1StateCache.maskKnown || !gles1StateCache.mask[0] ||
       !gles1StateCache.mask[1] || !gles1StateCache.mask[2] || !gles1StateCache.mask[3] ||
       !gles1StateCache.envKnown || gles1StateCache.envMode!=GL_MODULATE)
        return false;
    if(!gles1CapabilityKnown(GL_ALPHA_TEST,false) &&
       !(gles1CapabilityKnown(GL_ALPHA_TEST,true) && gles1StateCache.alphaKnown &&
         gles1StateCache.alphaFunc==GL_GREATER && gles1StateCache.alphaRef>=0 &&
         gles1StateCache.alphaRef<1))return false;
    return true;
}
const GLES1NativeAlphaRows* GLLegacyGLES1_nativeAlphaRows(unsigned logical,
    int x,int y,int width,int height,bool additive) {
    if(!nativeAlphaState(additive) || width<=0 || height<=0 || width>1024 || height>1024 || x<0 || y<0)
        return NULL;
    int page=tileFindPage(logical);if(page<0)return NULL;
    GLES1TilePage* p=&tilePages[page];
    if(p->ownedLogical || p->pakFailed || p->minFilter!=GL_NEAREST || p->magFilter!=GL_NEAREST ||
       x>p->width-width || y>p->height-height || compressedHalfResolution)return NULL;
    unsigned victim=0;
    for(unsigned i=0;i<NATIVE_ALPHA_CACHE;++i) {
        if(nativeAlphaCache[i].used && nativeAlphaCache[i].logical==logical &&
           nativeAlphaCache[i].revision==p->revision && nativeAlphaCache[i].x==x &&
           nativeAlphaCache[i].y==y && nativeAlphaCache[i].width==width && nativeAlphaCache[i].height==height) {
            nativeAlphaCache[i].used=++nativeAlphaClock;
            return nativeAlphaCache[i].valid?&nativeAlphaCache[i].rows:NULL;
        }
        if(nativeAlphaCache[i].used<nativeAlphaCache[victim].used)victim=i;
    }
    GLES1NativeAlphaRows* r=&nativeAlphaCache[victim].rows;
    memset(&nativeAlphaCache[victim],0,sizeof(nativeAlphaCache[victim]));
    nativeAlphaCache[victim].logical=logical;nativeAlphaCache[victim].revision=p->revision;
    nativeAlphaCache[victim].x=x;nativeAlphaCache[victim].y=y;
    nativeAlphaCache[victim].width=width;nativeAlphaCache[victim].height=height;
    nativeAlphaCache[victim].used=++nativeAlphaClock;
    r->width=width;r->height=height;r->visibleTop=height;
    for(unsigned i=0;i<128;++i)r->left[i]=(uint16_t)width;
    uint8_t opaque[1024];memset(opaque,1,(size_t)height);
    for(int ty=y/GLES1_TILE_CORE;ty<=(y+height-1)/GLES1_TILE_CORE;++ty)
    for(int tx=x/GLES1_TILE_CORE;tx<=(x+width-1)/GLES1_TILE_CORE;++tx) {
        if(!tileReadPixels(page,tx,ty,0,0))return NULL;
        int l=tx*GLES1_TILE_CORE,t=ty*GLES1_TILE_CORE;
        int x0=x>l?x:l,y0=y>t?y:t;
        int x1=x+width<l+GLES1_TILE_CORE?x+width:l+GLES1_TILE_CORE;
        int y1=y+height<t+GLES1_TILE_CORE?y+height:t+GLES1_TILE_CORE;
        for(int yy=y0;yy<y1;++yy)for(int xx=x0;xx<x1;++xx) {
            unsigned alpha=tilePixels[(yy-t+1)*GLES1_TILE_SIZE+xx-l+1]&15u;
            int row=yy-y,column=xx-x,strip=row/8;
            if(alpha!=15)opaque[row]=0;
            if(alpha) {
                if(row<r->visibleTop)r->visibleTop=row;
                if(row+1>r->visibleBottom)r->visibleBottom=row+1;
                if(column<r->left[strip])r->left[strip]=(uint16_t)column;
                if(column+1>r->right[strip])r->right[strip]=(uint16_t)(column+1);
            }
        }
    }
    int start=0;
    for(int yy=0;yy<height;++yy) {
        if(!opaque[yy])start=yy+1;
        else if(yy+1-start>r->opaqueBottom-r->opaqueTop){r->opaqueTop=start;r->opaqueBottom=yy+1;}
    }
    nativeAlphaCache[victim].valid=true;return r;
}
