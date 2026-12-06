#ifndef BS_GLES1_PALETTE_FORMAT_H
#define BS_GLES1_PALETTE_FORMAT_H
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

/* OES_compressed_paletted_texture: 16/256 native RGBA4444 entries, then
 * indices. The first texel occupies the HIGH nibble, including odd counts.
 * These helpers only rearrange existing colors; they never quantize pixels. */
#define GLES1_PALETTE4_BITS 4u
#define GLES1_PALETTE8_BITS 8u
typedef struct {const uint16_t* data;size_t bytes;unsigned bits;} Gles1PaletteView;
static inline size_t gles1PaletteBytes(size_t count,unsigned bits) {
    return bits==GLES1_PALETTE4_BITS?32u+count/2u+(count&1u):512u+count;
}
/* Safe when output==input. A failed fit leaves output untouched. Only colors
 * addressed by texels count: padding in the unused palette is irrelevant. */
static inline bool gles1Palette4From8(uint16_t* output,const uint16_t* input,size_t count) {
    const uint8_t* indices=(const uint8_t*)(input+256);
    uint8_t remap[256],seen[256]={0};uint16_t colors[16];unsigned used=0;
    for(size_t i=0;i<count;++i) {
        unsigned index=indices[i];if(seen[index])continue;
        uint16_t color=input[index];unsigned slot=0;
        while(slot<used && colors[slot]!=color)++slot;
        if(slot==used){if(used==16)return false;colors[used++]=color;}
        remap[index]=(uint8_t)slot;seen[index]=1;
    }
    memset(output,0,32);memcpy(output,colors,used*sizeof(*colors));
    uint8_t* packed=(uint8_t*)(output+16);
    for(size_t i=0;i<count;i+=2) {
        uint8_t high=remap[indices[i]];
        uint8_t low=i+1<count?remap[indices[i+1]]:0;
        packed[i/2]=(uint8_t)((high<<4)|low);
    }
    return true;
}
/* Backwards index expansion also permits output==input for driver rollback. */
static inline void gles1Palette8From4(uint16_t* output,const uint16_t* input,size_t count) {
    uint16_t colors[16];memcpy(colors,input,sizeof(colors));
    const uint8_t* packed=(const uint8_t*)(input+16);
    uint8_t* indices=(uint8_t*)(output+256);
    for(size_t i=count;i>0;--i) {
        size_t texel=i-1;unsigned byte=packed[texel/2];
        indices[texel]=(uint8_t)((texel&1u)?(byte&15u):(byte>>4));
    }
    memset(output,0,512);memcpy(output,colors,sizeof(colors));
}
#endif
