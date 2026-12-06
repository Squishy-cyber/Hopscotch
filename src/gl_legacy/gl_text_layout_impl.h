/* Regular-font metrics are immutable parsed assets. Cache owned string bytes
 * and local glyph positions only; all texture names/UVs are resolved live.
 * Dynamic sprite fonts retain their existing resolution/kerning path. */
#define GL_TEXT_LAYOUT_SLOTS 64u
#define GL_TEXT_LAYOUT_BUDGET 65536u
#define GL_TEXT_LAYOUT_BYTES 512u
#define GL_TEXT_LAYOUT_GLYPHS 192u
typedef struct {uint32_t glyph;float x,y;} GlPreparedGlyph;
typedef struct {
    bool valid;uint64_t used;uint32_t hash;
    const FontGlyph* glyphs;uint32_t glyphCount;
    int halign,valign,ascender;float stride;
    size_t length;unsigned count;
    char* text;GlPreparedGlyph* glyph;size_t bytes;
} GlPreparedText;
static GlPreparedText glTextLayouts[GL_TEXT_LAYOUT_SLOTS];
static uint64_t glTextLayoutClock;
static size_t glTextLayoutBytes;
static GlPreparedGlyph glTextBuildScratch[GL_TEXT_LAYOUT_GLYPHS];
static int glTextLayoutOption=-1;
static void glTextLayoutReset(void){for(unsigned i=0;i<GL_TEXT_LAYOUT_SLOTS;++i)free(glTextLayouts[i].text);memset(glTextLayouts,0,sizeof(glTextLayouts));glTextLayoutBytes=0;glTextLayoutClock=0;glTextLayoutOption=-1;}

static bool glTextLayoutBuild(GlPreparedText* out,Font* font,const char* text,int length,int halign,int valign,float stride){
    int lineCount=TextUtils_countLines(text,length),lineStart=0;
    float totalHeight=(float)lineCount*stride;
    float offset=valign==1?-totalHeight/2.f:valign==2?-totalHeight:0;
    float cursorY=offset-(float)font->ascenderOffset;
    out->count=0;
    for(int line=0;line<lineCount;++line){
        int end=lineStart;while(end<length && !TextUtils_isNewlineChar(text[end]))++end;
        int len=end-lineStart;
        float width=(halign==1 || halign==2)?TextUtils_measureLineWidth(font,text+lineStart,len):0;
        float cursorX=halign==1?-width/2.f:halign==2?-width:0;
        int pos=0;uint16_t ch=0;bool has=pos<len;
        if(has)ch=TextUtils_decodeUtf8(text+lineStart,len,&pos);
        while(has){
            FontGlyph* g=TextUtils_findGlyph(font,ch);
            uint16_t next=0;bool hasNext=pos<len;if(hasNext)next=TextUtils_decodeUtf8(text+lineStart,len,&pos);
            if(g){
                bool drew=g->sourceWidth!=0 && g->sourceHeight!=0;
                if(drew){
                    if(out->count==GL_TEXT_LAYOUT_GLYPHS || g<font->glyphs || g>=font->glyphs+font->glyphCount)return false;
                    out->glyph[out->count++]=(GlPreparedGlyph){(uint32_t)(g-font->glyphs),cursorX+g->offset,cursorY};
                }
                cursorX+=g->shift;
                if(drew && hasNext){float k=TextUtils_getKerningOffset(g,next);cursorX+=k;}
            }
            ch=next;has=hasNext;
        }
        cursorY+=stride;
        lineStart=end<length?TextUtils_skipNewline(text,end,length):end;
    }
    return true;
}

static GlPreparedText* glPreparedText(Font* font,const char* text,int halign,int valign,float separation){
    size_t length=strnlen(text,GL_TEXT_LAYOUT_BYTES+1);if(length>GL_TEXT_LAYOUT_BYTES)return NULL;
    float stride=separation<0?TextUtils_lineStride(font):separation/(font->scaleY!=0?font->scaleY:1.f);
    if(!isfinite(stride))return NULL;
    uint32_t hash=2166136261u;for(size_t i=0;i<length;++i)hash=(hash^(uint8_t)text[i])*16777619u;
    unsigned oldest=0;
    for(unsigned i=0;i<GL_TEXT_LAYOUT_SLOTS;++i){GlPreparedText* p=&glTextLayouts[i];
        if(p->valid && p->hash==hash && p->length==length && p->glyphs==font->glyphs && p->glyphCount==font->glyphCount &&
           p->halign==halign && p->valign==valign && p->ascender==font->ascenderOffset && p->stride==stride && !memcmp(p->text,text,length)){
            p->used=++glTextLayoutClock;if(bsProfileEnabled)++bsProfile.textLayoutHits;return p;}
        if(!p->valid || (glTextLayouts[oldest].valid && p->used<glTextLayouts[oldest].used))oldest=i;
    }
    if(bsProfileEnabled)++bsProfile.textLayoutMisses;
    GlPreparedText built={.glyph=glTextBuildScratch};
    uint64_t started=BSProfile_start();bool ok=glTextLayoutBuild(&built,font,text,(int)length,halign,valign,stride);
    BSProfile_end(BS_PERF_TEXT_PREPARE,started);if(!ok)return NULL;
    size_t offset=(length+1+7u)&~(size_t)7u,bytes=offset+built.count*sizeof(GlPreparedGlyph);
    GlPreparedText* p=&glTextLayouts[oldest];
    if(p->valid){glTextLayoutBytes-=p->bytes;free(p->text);memset(p,0,sizeof(*p));}
    while(glTextLayoutBytes+bytes>GL_TEXT_LAYOUT_BUDGET){
        GlPreparedText* victim=NULL;
        for(unsigned i=0;i<GL_TEXT_LAYOUT_SLOTS;++i)if(glTextLayouts[i].valid && (!victim || glTextLayouts[i].used<victim->used))victim=&glTextLayouts[i];
        if(!victim)return NULL;
        glTextLayoutBytes-=victim->bytes;free(victim->text);memset(victim,0,sizeof(*victim));
    }
    char* storage=malloc(bytes);if(!storage)return NULL;
    p->text=storage;p->glyph=(GlPreparedGlyph*)(storage+offset);p->bytes=bytes;p->count=built.count;
    memcpy(p->glyph,built.glyph,built.count*sizeof(GlPreparedGlyph));glTextLayoutBytes+=bytes;
    p->glyphs=font->glyphs;p->glyphCount=font->glyphCount;p->hash=hash;p->length=length;
    p->halign=halign;p->valign=valign;p->ascender=font->ascenderOffset;p->stride=stride;
    memcpy(p->text,text,length+1);p->valid=true;p->used=++glTextLayoutClock;
    if(bsProfileEnabled)++bsProfile.textLayoutBuilds;return p;
}

static bool glDrawPreparedText(Renderer* renderer,const char* text,float x,float y,float xscale,float yscale,
                               float angle,float separation,uint32_t color,float alpha){
    if(glTextLayoutOption<0){const char* v=getenv("BUTTERSCOTCH_TEXT_LAYOUT_CACHE");glTextLayoutOption=v && *v && strcmp(v,"0");}
    // Keep nonuniform gradient arithmetic in the original path: byte-color
    // rounding at interpolation boundaries is observable. Uniform colored
    // text already routes here through the existing exact quantization path.
    if(!glTextLayoutOption || !text || !isfinite(x)||!isfinite(y)||!isfinite(xscale)||!isfinite(yscale)||!isfinite(angle))return false;
    GLLegacyRenderer* gl=(GLLegacyRenderer*)renderer;DataWin* dw=renderer->dataWin;
    if(renderer->drawFont<0 || (uint32_t)renderer->drawFont>=dw->font.count)return false;
    Font* font=&dw->font.fonts[renderer->drawFont];if(font->isSpriteFont)return false;
    uint64_t setup=BSProfile_start();GlFontState state;bool resolved=false;
    GlPreparedText* layout=glPreparedText(font,text,renderer->drawHalign,renderer->drawValign,separation);
    BSProfile_end(BS_PERF_TEXT_SETUP,setup);if(!layout)return false;
    float sx=xscale*font->scaleX,sy=yscale*font->scaleY;bool unrotated=angle==0;
    Matrix4f transform;if(!unrotated)Matrix4f_setTransform2D(&transform,x,y,sx,sy,-angle*((float)M_PI/180.f));
    bool runs=glTextRunsEnabled();unsigned run=0;GLuint runTexture=0;
    if(layout->count)glColor4f((float)BGR_R(color)/255.f,(float)BGR_G(color)/255.f,(float)BGR_B(color)/255.f,alpha);
    for(unsigned i=0;i<layout->count;++i){
        const GlPreparedGlyph* prepared=&layout->glyph[i];FontGlyph* g=&font->glyphs[prepared->glyph];
        float l=prepared->x,t=prepared->y,r=l+(float)g->sourceWidth,b=t+(float)g->sourceHeight;
        float px[4],py[4];
        if(unrotated){px[0]=x+l*sx;py[0]=y+t*sy;px[1]=x+r*sx;py[1]=py[0];px[2]=px[1];py[2]=y+b*sy;px[3]=px[0];py[3]=py[2];}
        else{Matrix4f_transformPoint(&transform,l,t,&px[0],&py[0]);Matrix4f_transformPoint(&transform,r,t,&px[1],&py[1]);
            Matrix4f_transformPoint(&transform,r,b,&px[2],&py[2]);Matrix4f_transformPoint(&transform,l,b,&px[3],&py[3]);}
        const float bounds[8]={px[0],py[0],px[1],py[1],px[2],py[2],px[3],py[3]};
        if(!GLLegacyGLES1_quadVisible(bounds)){if(bsProfileEnabled)++bsProfile.textGlyphCulled;continue;}
        if(!resolved){if(!glResolveFontState(gl,dw,font,&state))return true;resolved=true;}
        GLuint texture;int32_t tpag;float u0,v0,u1,v1,unusedX,unusedY;
        if(!glResolveGlyph(gl,dw,&state,g,0,0,&texture,&tpag,&u0,&v0,&u1,&v1,&unusedX,&unusedY))continue;
        if(run && runTexture!=texture){glEnd();run=0;if(bsProfileEnabled){++bsProfile.textRuns;++bsProfile.fontTextureBreaks;}}
        if(!run){glBindTexture(GL_TEXTURE_2D,texture);glBegin(GL_QUADS);runTexture=texture;}
        for(unsigned j=0;j<4;++j){
            glTexCoord2f(j==1||j==2?u1:u0,j>=2?v1:v0);glVertex2f(px[j],py[j]);
        }
        if(!runs || ++run==16){glEnd();run=0;if(runs && bsProfileEnabled)++bsProfile.textRuns;}
        if(bsProfileEnabled){++bsProfile.textGlyphs;if(unrotated)++bsProfile.textUnrotatedGlyphs;
            if(g->character>=128){++bsProfile.textUnicodeGlyphs;if(font->glyphsSorted)++bsProfile.textUnicodeBinaryGlyphs;}}
    }
    if(run){glEnd();if(bsProfileEnabled)++bsProfile.textRuns;}
    return true;
}
