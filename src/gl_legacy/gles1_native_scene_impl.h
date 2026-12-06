/* LF2000 adapters for Cinnamon's guarded background fast paths (AGPLv3).
 * Dynamic surfaces, scaled texture pages and nonstandard render state fall back. */
static bool glNativeCullRect(Renderer* renderer,float out[4]) {
    if(!renderer || !renderer->runner || renderer->currentShader!=-1 ||
       renderer->CPortW<=0 || renderer->CPortH<=0 ||
       Runner_surfaceGetTarget(renderer->runner)!=renderer->runner->applicationSurfaceId)return false;
    const float* m=renderer->gmlMatrices[MATRIX_WORLD_VIEW_PROJECTION].m;
    if(m[1]!=0 || m[4]!=0 || m[3]!=0 || m[7]!=0 || m[15]<=0)return false;
    if(!GLLegacyGLES1_visibleBounds(&out[0],&out[1],&out[2],&out[3]))return false;
    for(unsigned i=0;i<4;++i)if(!isfinite(out[i]))return false;
    /* Outward rounding margin covers the inclusive tiled-area API and raster edges. */
    out[0]-=2;out[1]-=2;out[2]+=2;out[3]+=2;return true;
}
static const GLES1NativeAlphaRows* glNativeRows(Renderer* renderer,int32_t index,bool additive,bool full) {
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;float view[4];
    if(!glNativeCullRect(renderer,view) || index<0 || (uint32_t)index>=gl->originalTpagCount)return NULL;
    TexturePageItem* t=&renderer->dataWin->tpag.items[index];int page=t->texturePageId;
    if(!t->present || page<0 || (uint32_t)page>=gl->originalTexturePageCount ||
       t->sourceWidth!=t->targetWidth || t->sourceHeight!=t->targetHeight ||
       (full && (t->targetX || t->targetY || t->sourceWidth!=t->boundingWidth || t->sourceHeight!=t->boundingHeight)))return NULL;
    if(!GLLegacyRenderer_ensureTextureLoaded(gl,(uint32_t)page) ||
       gl->textureUvScaleX[page]!=1 || gl->textureUvScaleY[page]!=1)return NULL;
    return GLLegacyGLES1_nativeAlphaRows(gl->glTextures[page],t->sourceX,t->sourceY,t->sourceWidth,t->sourceHeight,additive);
}
static bool glNativeOpaqueRows(Renderer* renderer,int32_t index,float* top,float* bottom) {
    const GLES1NativeAlphaRows* rows=glNativeRows(renderer,index,false,true);
    if(!rows || rows->opaqueTop>=rows->opaqueBottom)return false;
    *top=(float)rows->opaqueTop;*bottom=(float)rows->opaqueBottom;return true;
}
static bool glNativeSparsePart(Renderer* renderer,int32_t index,float width,float height,
    float x,float y,uint32_t color,float alpha,const float* view) {
    if(!isfinite(width)||!isfinite(height)||!isfinite(x)||!isfinite(y)||!isfinite(alpha) ||
       width<=0 || height<=0 || width>1024 || height>1024 || alpha<0 || alpha>1)return false;
    const GLES1NativeAlphaRows* r=glNativeRows(renderer,index,true,false);if(!r)return false;
    int w=(int)width,h=(int)height;if(w>r->width || h>r->height)return false;
    unsigned area=0;
    for(int strip=0;strip*8<h;++strip) {
        int l=r->left[strip],rr=r->right[strip],hh=h-strip*8;if(hh>8)hh=8;
        if(l>=rr)continue;if(l>0)--l;if(rr<w)++rr;if(rr>w)rr=w;
        if(rr>l)area+=(unsigned)(rr-l)*(unsigned)hh;
    }
    /* Dense strips add CPU work without useful fill reduction. */
    if(area>(unsigned)w*(unsigned)h/2)return false;
    for(int strip=0;strip*8<h;++strip) {
        int left=r->left[strip],right=r->right[strip],top=strip*8,end=top+8;
        if(left>=right)continue;
        /* One source-texel outward padding, never overlap adjacent Y strips. */
        if(left>0)--left;if(right<w)++right;if(right>w)right=w;if(end>h)end=h;
        if(left>=right || (view && (x+right<view[0] || x+left>view[2] || y+end<view[1] || y+top>view[3])))continue;
        glDrawSpritePart(renderer,index,left,top,right-left,end-top,x+left,y+top,1,1,0,0,0,color,alpha);
    }
    return true;
}
static bool glNativeShadowPart(Renderer* renderer,int32_t index,float width,float height,
    float x,float y,uint32_t color,float alpha,bool shadowFollows) {
    if(!isfinite(width)||!isfinite(height)||!isfinite(x)||!isfinite(y)||!isfinite(alpha) ||
       width<=0 || height<=0 || width>1024 || height>1024 || alpha<0 || alpha>1 ||
       (shadowFollows && alpha!=1))return false;
    const GLES1NativeAlphaRows* r=glNativeRows(renderer,index,false,true);if(!r)return false;
    int w=(int)width,h=(int)height;if(w>r->width || h>r->height)return false;
    int top=r->visibleTop>0?r->visibleTop-1:0,bottom=r->visibleBottom+1;
    if(bottom>h)bottom=h;if(top>=bottom)return true;
    if(top==0 && bottom==h)return false;
    /* Crop transparent margins only. Covered opaque spans are handled by
     * native parallaxCoverY, where later drawing order is explicitly proved. */
    glDrawSpritePart(renderer,index,0,top,w,bottom-top,x,y+top,1,1,0,0,0,color,alpha);
    return true;
}
