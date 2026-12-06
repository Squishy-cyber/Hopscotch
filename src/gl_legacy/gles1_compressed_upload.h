#include <limits.h>
#include "gles1_palette_quantize.h"
#include "gles1_palette_format.h"
/* Preserve the existing RGBA4444 conversion/quantizer, but use exact 4-bit
 * indices when all addressed colors fit. No filtering or new reduction. */
#ifndef GL_PALETTE4_RGBA4_OES
#define GL_PALETTE4_RGBA4_OES 0x8B93
#endif
#ifndef GL_PALETTE8_RGBA4_OES
#define GL_PALETTE8_RGBA4_OES 0x8B98
#endif

static uint16_t* compressedUploadBuffer;
static size_t compressedUploadCapacity;
/* Canonical8 scratch also stages rollback images in the shared64 allocator.
 * A separate bounded buffer keeps every caller's encoded input immutable. */
static uint16_t* compressedFormatBuffer;
static size_t compressedFormatCapacity;
static bool compressedTileUploads;
/* A useful first upload probes the actual driver. A format rejection disables
 * palette4 for the process lifetime, including game/cache resets. OOM never
 * disables a supported format or bypasses existing residency recovery. */
static bool compressedPalette4Unsupported;
static bool compressedPalette4Requested(void) {
    const char* value=getenv("BUTTERSCOTCH_GLES_PALETTE4");
    return !value || !*value || strcmp(value,"0")!=0;
}
static bool compressedHalfResolution;
static bool compressedResolutionLocked; // Fixed 64px policy; sharing requires this.
static bool compressedFullResolutionLocked;

bool GLLegacyGLES1_compressedTilesRequested(void) {
    const char* value = getenv("BUTTERSCOTCH_GLES_COMPRESSED_TILES");
    return !value || !*value || strcmp(value, "0") != 0;
}

static void encodeUploadPalette(const uint16_t* pixels, size_t count, uint16_t* palette) {
    uint8_t* indices = (uint8_t*)(palette + 256);
    uint16_t colors[512], slots[512] = {0};
    unsigned used = 0;
    memset(palette, 0, 256 * sizeof(*palette));
    for (size_t i = 0; i < count; ++i) {
        uint16_t color = pixels[i];
        unsigned hash = ((uint32_t)color * UINT32_C(2654435761)) >> 23;
        while (slots[hash] && colors[hash] != color) hash = (hash + 1) & 511;
        if (!slots[hash]) {
            if (used == 256) break;
            palette[used] = colors[hash] = color;
            slots[hash] = ++used;
        }
        indices[i] = (uint8_t)(slots[hash] - 1);
        if (i + 1 == count) return;
    }

    if(gles1PaletteQuantize(pixels,count,palette))return;

    /* Reserve a separate RGB palette for every alpha value present, so
     * quantization never changes coverage or promotes translucent texels. */
    unsigned alphaMask = 0;
    for (size_t i = 0; i < count; ++i) alphaMask |= 1u << (pixels[i] & 15);
    unsigned alphaCount = (unsigned)__builtin_popcount(alphaMask);
    unsigned rgbBits = 8;
    while ((alphaCount << rgbBits) > 256) --rgbBits;
    unsigned greenBits = (rgbBits + 2) / 3;
    unsigned redBits = (rgbBits + 1) / 3;
    unsigned blueBits = rgbBits - greenBits - redBits;
    unsigned redMax = (1u << redBits) - 1;
    unsigned greenMax = (1u << greenBits) - 1;
    unsigned blueMax = (1u << blueBits) - 1;
    unsigned base[16], next = 0;
    for (unsigned a = 0; a < 16; ++a) {
        if (!(alphaMask & (1u << a))) continue;
        base[a] = next;
        for (unsigned r = 0; r <= redMax; ++r)
            for (unsigned g = 0; g <= greenMax; ++g)
                for (unsigned b = 0; b <= blueMax; ++b)
                    palette[next++] = (uint16_t)(((r * 15 / redMax) << 12) |
                                               ((g * 15 / greenMax) << 8) |
                                               ((b * 15 / blueMax) << 4) | a);
    }
    unsigned red[16], green[16], blue[16];
    for (unsigned i = 0; i < 16; ++i) {
        red[i] = ((i * redMax + 7) / 15) << (greenBits + blueBits);
        green[i] = ((i * greenMax + 7) / 15) << blueBits;
        blue[i] = (i * blueMax + 7) / 15;
    }
    for (size_t i = 0; i < count; ++i) {
        uint16_t p = pixels[i];
        indices[i] = (uint8_t)(base[p & 15] + red[p >> 12] + green[(p >> 8) & 15] + blue[(p >> 4) & 15]);
    }
}

static bool compressedUploadReserve(size_t required) {
    if(compressedUploadCapacity>=required)return true;
    uint16_t* buffer=realloc(compressedUploadBuffer,required);
    if(!buffer)return false;
    compressedUploadBuffer=buffer;compressedUploadCapacity=required;return true;
}
static bool compressedFormatReserve(size_t required) {
    if(compressedFormatCapacity>=required)return true;
    uint16_t* buffer=realloc(compressedFormatBuffer,required);
    if(!buffer)return false;
    compressedFormatBuffer=buffer;compressedFormatCapacity=required;return true;
}
/* Returns the final GL error, including the retry's error on unsupported4.
 * Counts are exact OES payload lengths; an odd tail has a zero low nibble.
 * Canonical input remains intact for the shared allocator's rollback path. */
static GLenum uploadPaletteView(int width,int height,Gles1PaletteView view,size_t* uploadedBytes) {
    if(width<=0 || height<=0 || (size_t)width>SIZE_MAX/(size_t)height)return GL_INVALID_VALUE;
    size_t count=(size_t)width*(size_t)height;
    if(count>(size_t)INT_MAX-512u)return GL_INVALID_VALUE;
    Gles1PaletteView original=view;
    bool allow4=!compressedPalette4Unsupported && compressedPalette4Requested();
    if(allow4 && view.bits==GLES1_PALETTE8_BITS &&
       compressedFormatReserve(gles1PaletteBytes(count,GLES1_PALETTE4_BITS))) {
        /* A scratch allocation failure simply retains the working8 format.
         * Complex images fail the exact color-fit test early. */
        if(gles1Palette4From8(compressedFormatBuffer,view.data,count))
            view=(Gles1PaletteView){compressedFormatBuffer,gles1PaletteBytes(count,GLES1_PALETTE4_BITS),GLES1_PALETTE4_BITS};
    }
    if(allow4 && view.bits==GLES1_PALETTE4_BITS) {
        *uploadedBytes=gles1PaletteBytes(count,GLES1_PALETTE4_BITS);
        glCompressedTexImage2D(GL_TEXTURE_2D,0,GL_PALETTE4_RGBA4_OES,width,height,0,(GLsizei)*uploadedBytes,view.data);
        GLenum error=glGetError();
        if(error!=GL_INVALID_ENUM && error!=GL_INVALID_VALUE && error!=GL_INVALID_OPERATION)return error;
        compressedPalette4Unsupported=true;
        /* Re-issue8 on this fresh object without discarding neighbors. If8
         * was the input, reuse it directly and avoid another allocation. */
        if(original.bits==GLES1_PALETTE8_BITS)view=original;
    }
    if(view.bits==GLES1_PALETTE4_BITS) {
        bool own=view.data==compressedFormatBuffer;
        if(!compressedFormatReserve(gles1PaletteBytes(count,GLES1_PALETTE8_BITS)))return GL_OUT_OF_MEMORY;
        if(own)view.data=compressedFormatBuffer;
        gles1Palette8From4(compressedFormatBuffer,view.data,count);
        view.data=compressedFormatBuffer;
    }
    *uploadedBytes=gles1PaletteBytes(count,GLES1_PALETTE8_BITS);
    glCompressedTexImage2D(GL_TEXTURE_2D,0,GL_PALETTE8_RGBA4_OES,width,height,0,(GLsizei)*uploadedBytes,view.data);
    return glGetError();
}
static GLenum uploadEncodedPaletteImage(int width,int height,const uint16_t* encoded,size_t* uploadedBytes) {
    return uploadPaletteView(width,height,(Gles1PaletteView){encoded,0,GLES1_PALETTE8_BITS},uploadedBytes);
}
static GLenum uploadEncodedTileImage(int side,const uint16_t* encoded,size_t* uploadedBytes) {
    return uploadEncodedPaletteImage(side,side,encoded,uploadedBytes);
}

static GLenum uploadTileImageCached(int side,const uint16_t* pixels,size_t* uploadedBytes,const TileCpuKey* key) {
    if(side<=0 || (size_t)side>SIZE_MAX/(size_t)side)return GL_INVALID_VALUE;
    size_t count=(size_t)side*(size_t)side;
    if(count>(size_t)INT_MAX-512u)return GL_INVALID_VALUE;
    if(compressedTileUploads) {
        uint16_t reduced[(GLES1_TILE_SIZE/2)*(GLES1_TILE_SIZE/2)];
        if(compressedHalfResolution && side==GLES1_TILE_SIZE) {
            /* Existing title-specific sampling policy is deliberately unchanged. */
            int reducedSide=side/2;
            for(int y=0;y<reducedSide;++y)for(int x=0;x<reducedSide;++x)
                reduced[y*reducedSide+x]=pixels[(2*y+1)*side+2*x+1];
            side=reducedSide;count=(size_t)side*(size_t)side;pixels=reduced;
        }
        /* Full128 source/revision/wrap keys cannot describe64 or another
         * image shape. Never reuse a different resolution's encoded bytes. */
        if(side!=128 || compressedHalfResolution)key=NULL;
        Gles1PaletteView cached=tileCpuPaletteViewGet(key);
        if(cached.data)return uploadPaletteView(side,side,cached,uploadedBytes);
        const uint16_t* prepared=tilePreparedGet(key);
        if(prepared)return uploadEncodedTileImage(side,prepared,uploadedBytes);
        if(!compressedUploadReserve(gles1PaletteBytes(count,GLES1_PALETTE8_BITS)))return GL_OUT_OF_MEMORY;
        encodeUploadPalette(pixels,count,compressedUploadBuffer);
        tileCpuPaletteStore(key,compressedUploadBuffer);
        return uploadEncodedTileImage(side,compressedUploadBuffer,uploadedBytes);
    }
    *uploadedBytes=count*sizeof(*pixels);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,side,side,0,GL_RGBA,GL_UNSIGNED_SHORT_4_4_4_4,pixels);
    return glGetError();
}
static GLenum uploadTileImage(int side,const uint16_t* pixels,size_t* uploadedBytes) {
    return uploadTileImageCached(side,pixels,uploadedBytes,NULL);
}
