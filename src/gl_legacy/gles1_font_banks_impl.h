/* Immutable source-local glyph banks. They use the existing virtual-page
 * backing file and 192-slot GPU LRU, never relocate resident atlas pixels. */
#define FONT_BANK_COUNT 8u
#define FONT_BANK_GLYPHS 128u
typedef struct {
    uintptr_t font;uint64_t revision;
    unsigned count,first;int source,page,minFilter,magFilter,wrapS,wrapT;
    GLES1FontRect rect[FONT_BANK_GLYPHS];
    uint16_t dx[FONT_BANK_GLYPHS],dy[FONT_BANK_GLYPHS];
    unsigned cells;
} GLES1FontBank;
static GLES1FontBank fontBanks[FONT_BANK_COUNT];
static unsigned fontBankCount;
static int fontBankOption=-1;
static bool fontBankNoGrow;
static void fontBanksReset(void){fontBankCount=0;fontBankOption=-1;fontBankNoGrow=false;memset(fontBanks,0,sizeof(fontBanks));}

static bool fontBankCopy(int source,const GLES1FontRect* rect,int dx,int dy){
    const GLES1TilePage* p=&tilePages[source];
    int xs[126],ys[126],xt[3],yt[3],nx=0,ny=0;
    int width=rect->w+2,height=rect->h+2;
    for(int i=0;i<width;++i){
        xs[i]=tileAssetCoordinate(rect->x+i-1,p->width,p->wrapS);int t=xs[i]/126;
        bool found=false;for(int j=0;j<nx;++j)if(xt[j]==t)found=true;
        if(!found){if(nx==3)return false;xt[nx++]=t;}
    }
    for(int i=0;i<height;++i){
        ys[i]=tileAssetCoordinate(rect->y+i-1,p->height,p->wrapT);int t=ys[i]/126;
        bool found=false;for(int j=0;j<ny;++j)if(yt[j]==t)found=true;
        if(!found){if(ny==3)return false;yt[ny++]=t;}
    }
    for(int by=0;by<ny;++by)for(int bx=0;bx<nx;++bx){
        if(!tileReadPixels(source,xt[bx],yt[by],0,0))return false;
        for(int y=0;y<height;++y)if(ys[y]/126==yt[by]){
            const uint16_t* src=tilePixels+(ys[y]%126+1)*128;
            // dx/dy point at the glyph's logical origin; subtracting one for
            // its gutter and adding the virtual cell gutter cancel exactly.
            uint16_t* dst=tileAssetPixels+(dy+y)*128+dx;
            for(int x=0;x<width;++x)if(xs[x]/126==xt[bx])dst[x]=src[xs[x]%126+1];
        }
    }
    return true;
}

/* The compressed bank must not introduce an additional RGB quantization
 * step by combining more than the upload palette can represent exactly. */
static bool fontBankExactPalette(const uint16_t* pixels){
    uint16_t colors[512],slots[512]={0};unsigned used=0;
    for(unsigned i=0;i<GLES1_TILE_SIZE*GLES1_TILE_SIZE;++i){
        uint16_t color=pixels[i];unsigned hash=((uint32_t)color*UINT32_C(2654435761))>>23;
        while(slots[hash] && colors[hash]!=color)hash=(hash+1)&511;
        if(!slots[hash]){if(used==256)return false;colors[hash]=color;slots[hash]=(uint16_t)++used;}
    }
    return true;
}

static bool fontBankBuild(GLES1FontBank* bank,const GLES1FontRect* rects){
    int cell=0,x=0,y=0,rowHeight=0,maxCell=-1;
    unsigned n=bank->count-bank->first;if(n>128)n=128;
    for(unsigned i=0;i<n;++i){
        GLES1FontRect r=rects[i];bank->rect[i]=r;bank->dx[i]=bank->dy[i]=UINT16_MAX;
        const GLES1TilePage* p=&tilePages[bank->source];
        if(r.w<=0 || r.h<=0 || r.w>124 || r.h>124 || r.x<0 || r.y<0 ||
           r.x>p->width-r.w || r.y>p->height-r.h)continue;
        int w=r.w+2,h=r.h+2;
        if(x+w>126){x=0;y+=rowHeight;rowHeight=0;}
        if(y+h>126){++cell;x=y=rowHeight=0;}
        if(cell>=16)continue;
        bank->dx[i]=(uint16_t)((cell%4)*126+x+1);bank->dy[i]=(uint16_t)((cell/4)*126+y+1);
        x+=w;if(h>rowHeight)rowHeight=h;maxCell=cell;
    }
    if(maxCell<0)return false;
    bank->cells=(unsigned)maxCell+1;
    int usedCols=maxCell>=3?4:maxCell+1,usedRows=maxCell/4+1;
    int width=1,height=1;while(width<usedCols*126)width*=2;while(height<usedRows*126)height*=2;
    int columns=(width+125)/126,rows=(height+125)/126;
    int16_t* slots=calloc((size_t)columns*rows*4,sizeof(*slots));
    if(!slots){fontBankNoGrow=true;return false;}
    if(fseek(tileFile,0,SEEK_END)){free(slots);fontBankNoGrow=true;return false;}
    long offset=ftell(tileFile);if(offset<0){free(slots);fontBankNoGrow=true;return false;}
    bool ok=true;uint64_t started=BSProfile_start();
    for(int ty=0;ty<rows && ok;++ty)for(int tx=0;tx<columns && ok;++tx){
        memset(tileAssetPixels,0,sizeof(tileAssetPixels));
        for(unsigned i=0;i<n && ok;++i)if(bank->dx[i]!=UINT16_MAX && bank->dx[i]/126==tx && bank->dy[i]/126==ty)
            ok=fontBankCopy(bank->source,&bank->rect[i],bank->dx[i]%126,bank->dy[i]%126);
        if(ok && compressedFullResolutionLocked && !fontBankExactPalette(tileAssetPixels)){
            // This font keeps its source path. Other fonts remain eligible.
            BSProfile_end(BS_PERF_TILE_BUILD,started);
            tileAssetRollback(offset);free(slots);return false;
        }
        if(ok)ok=fseek(tileFile,offset+(long)(ty*columns+tx)*sizeof(tileAssetPixels),SEEK_SET)==0 &&
            fwrite(tileAssetPixels,1,sizeof(tileAssetPixels),tileFile)==sizeof(tileAssetPixels);
    }
    BSProfile_end(BS_PERF_TILE_BUILD,started);
    if(!ok){clearerr(tileFile);tileAssetRollback(offset);free(slots);fontBankNoGrow=true;return false;}
    GLES1TilePage* pages=realloc(tilePages,(tilePageCount+1)*sizeof(*pages));
    if(!pages){tileAssetRollback(offset);free(slots);fontBankNoGrow=true;return false;}tilePages=pages;
    GLuint logical=0;glGenTextures(1,&logical);
    if(!logical){tileAssetRollback(offset);free(slots);fontBankNoGrow=true;return false;}
    bank->page=(int)tilePageCount++;
    tilePages[bank->page]=(GLES1TilePage){.logical=logical,.ownedLogical=true,.revision=++tileContentSerial,
        .width=width,.height=height,.columns=columns,.rows=rows,.offset=offset,.slots=slots,
        .minFilter=bank->minFilter,.magFilter=bank->magFilter,.wrapS=GL_REPEAT,.wrapT=GL_REPEAT};
    ++tilePageGeneration;if(bsProfileEnabled)++bsProfile.fontBankBuilds;
    if(GLLegacyGLES1_preloadBegin()){
        for(unsigned c=0;c<bank->cells;++c)GLLegacyGLES1_preloadRect(logical,
            (float)((c%4)*126)/width,(float)((c/4)*126)/height,
            (float)((c%4+1)*126)/width,(float)((c/4+1)*126)/height);
        GLLegacyGLES1_preloadEnd();
    }
    return true;
}

// 0 requests the source rectangles once; 1 returns a packed glyph; -1 keeps
// the original source. A failed/unsupported bank is remembered until reset.
int GLLegacyGLES1_fontGlyph(GLuint source,uintptr_t font,unsigned count,unsigned index,
                          const GLES1FontRect* request,const GLES1FontRect* rects,
                          GLuint* texture,float* u0,float* v0,float* u1,float* v1){
    if(fontBankOption<0){const char* v=getenv("BUTTERSCOTCH_GLES_FONT_BANKS");fontBankOption=v && *v && strcmp(v,"0");}
    // Full-resolution virtual banks are independent of physical atlases.
    // Keep the 64px path unchanged: moving glyphs would change sample parity.
    if(!fontBankOption || !(tileAtlasEnabled || compressedFullResolutionLocked) || !tileFile || index>=count || !request || request->w<=0 || request->h<=0 ||
       request->w>124 || request->h>124)return -1;
    // Decline cold packing while the current color is proved invisible.
    // This only selects the original glyph path, never suppresses a draw.
    if(gles1VerticesInvisible(&current,1))return -1;
    tileRefreshDrawState();if(!tileDrawState.identityTexture)return -1;
    int page=tileFindPage(source);if(page<0 || tilePages[page].ownedLogical || tilePages[page].pakFailed)return -1;
    const GLES1TilePage* p=&tilePages[page];unsigned first=(index/128)*128;
    GLES1FontBank* bank=NULL;
    for(unsigned i=0;i<fontBankCount;++i){GLES1FontBank* b=&fontBanks[i];
        if(b->font==font && b->source==page && b->revision==p->revision && b->count==count && b->first==first &&
           b->minFilter==p->minFilter && b->magFilter==p->magFilter && b->wrapS==p->wrapS && b->wrapT==p->wrapT){bank=b;break;}}
    if(!bank){
        if(fontBankNoGrow || fontBankCount==FONT_BANK_COUNT)return -1;
        if(!rects)return 0;
        bank=&fontBanks[fontBankCount++];
        *bank=(GLES1FontBank){.font=font,.revision=p->revision,.count=count,.first=first,.source=page,.page=-1,
            .minFilter=p->minFilter,.magFilter=p->magFilter,.wrapS=p->wrapS,.wrapT=p->wrapT};
        if(!fontBankBuild(bank,rects)){if(bsProfileEnabled)++bsProfile.fontBankFallbacks;return -1;}
    }
    unsigned i=index-first;
    if(bank->page<0 || bank->dx[i]==UINT16_MAX || memcmp(&bank->rect[i],request,sizeof(*request)))return -1;
    const GLES1TilePage* packed=&tilePages[bank->page];
    *texture=packed->logical;*u0=(float)bank->dx[i]/packed->width;*v0=(float)bank->dy[i]/packed->height;
    *u1=(float)(bank->dx[i]+request->w)/packed->width;*v1=(float)(bank->dy[i]+request->h)/packed->height;
    if(bsProfileEnabled)++bsProfile.fontBankHits;return 1;
}
