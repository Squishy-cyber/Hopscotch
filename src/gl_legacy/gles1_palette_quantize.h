#ifndef BS_GLES1_PALETTE_QUANTIZE_H
#define BS_GLES1_PALETTE_QUANTIZE_H
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
/* Cold-path weighted RGB boxes, separated by exact four-bit alpha. The
 * full-resolution texel grid is unchanged. Workspace is bounded and released
 * before the upload; allocation failure retains the previous encoder. */
typedef struct {unsigned first,end,weight,score,axis;} GLES1PaletteBox;
typedef struct {uint32_t counts[65536];uint16_t ids[65536];uint8_t map[65536];} GLES1PaletteWorkspace;
static void gles1PaletteMeasure(GLES1PaletteBox* box,const GLES1PaletteWorkspace* ws) {
    unsigned low[3]={15,15,15},high[3]={0},weight=0;
    for(unsigned i=box->first;i<box->end;++i) {
        unsigned id=ws->ids[i];weight+=ws->counts[id];
        for(unsigned c=0;c<3;++c){unsigned v=(id>>(4+c*4))&15;if(v<low[c])low[c]=v;if(v>high[c])high[c]=v;}
    }
    box->weight=weight;box->score=0;box->axis=0;
    for(unsigned c=0;c<3;++c){unsigned range=high[c]-low[c],score=range*range*weight;
        if(score>box->score){box->score=score;box->axis=c;}}
}
static bool gles1PaletteQuantize(const uint16_t* pixels,size_t count,uint16_t* output) {
    if(!count || count>65536)return false;
    GLES1PaletteWorkspace* ws=calloc(1,sizeof(*ws));if(!ws)return false;
    for(size_t i=0;i<count;++i)++ws->counts[pixels[i]];
    GLES1PaletteBox boxes[256];unsigned used=0,end=0;
    for(unsigned alpha=0;alpha<16;++alpha) {
        unsigned first=end;
        for(unsigned rgb=0;rgb<4096;++rgb){unsigned id=(rgb<<4)|alpha;if(ws->counts[id])ws->ids[end++]=(uint16_t)id;}
        if(end>first){boxes[used]=(GLES1PaletteBox){.first=first,.end=end};gles1PaletteMeasure(&boxes[used++],ws);}
    }
    while(used<256) {
        unsigned best=0;for(unsigned i=1;i<used;++i)if(boxes[i].score>boxes[best].score)best=i;
        GLES1PaletteBox* box=&boxes[best];if(!box->score)break;
        unsigned histogram[16]={0},shift=4+4*box->axis;
        for(unsigned i=box->first;i<box->end;++i)histogram[(ws->ids[i]>>shift)&15]+=ws->counts[ws->ids[i]];
        unsigned left=0,cut=0,error=UINT_MAX;
        for(unsigned i=0;i<15;++i){left+=histogram[i];if(!left || left==box->weight)continue;
            unsigned d=left*2>box->weight?left*2-box->weight:box->weight-left*2;
            if(d<error){error=d;cut=i;}}
        unsigned a=box->first,b=box->end;
        while(a<b){if(((ws->ids[a]>>shift)&15)<=cut)++a;
            else {uint16_t swap=ws->ids[a];ws->ids[a]=ws->ids[--b];ws->ids[b]=swap;}}
        if(a==box->first || a==box->end){free(ws);return false;}
        boxes[used]=(GLES1PaletteBox){.first=a,.end=box->end};box->end=a;
        gles1PaletteMeasure(box,ws);gles1PaletteMeasure(&boxes[used++],ws);
    }
    memset(output,0,512);
    for(unsigned i=0;i<used;++i) {
        GLES1PaletteBox* box=&boxes[i];uint64_t sum[3]={0};
        unsigned alpha=ws->ids[box->first]&15;
        for(unsigned j=box->first;j<box->end;++j){unsigned id=ws->ids[j],n=ws->counts[id];ws->map[id]=(uint8_t)i;
            for(unsigned c=0;c<3;++c)sum[c]+=((id>>(4+c*4))&15)*n;}
        unsigned color=alpha;
        for(unsigned c=0;c<3;++c)color|=(unsigned)((sum[c]+box->weight/2)/box->weight)<<(4+c*4);
        output[i]=(uint16_t)color;
    }
    uint8_t* indices=(uint8_t*)(output+256);
    for(size_t i=0;i<count;++i)indices[i]=ws->map[pixels[i]];
    free(ws);return true;
}
#endif
