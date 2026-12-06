#ifndef BUTTERSCOTCH_PALETTE8_H
#define BUTTERSCOTCH_PALETTE8_H

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>

/* OES_compressed_paletted_texture: 256 RGBA8 entries, then row-major
 * unsigned-byte indices. No mipmaps. Quantization happens only at page load.
 * At most ~2.8 MB of histogram workspace, independent of image dimensions. */
typedef struct {
    uint32_t count;
    uint64_t sum[4];
} Palette8Bin;

typedef struct {
    uint32_t start, end;
    uint64_t weight, score;
    unsigned axis;
} Palette8Box;

static unsigned palette8Key(const uint8_t* p) {
    unsigned a = p[3] == 255 ? 15 : (p[3] >= 224 ? 14 : 1 + (p[3] >> 4));
    return (p[0] >> 4) | ((p[1] >> 4) << 4) | ((p[2] >> 4) << 8) | (a << 12);
}

static void palette8Measure(Palette8Box* box, const uint16_t* ids, const Palette8Bin* bins) {
    unsigned lo[4] = {15, 15, 15, 15}, hi[4] = {0};
    box->weight = 0;
    box->score = 0;
    box->axis = 0;
    for (uint32_t i = box->start; i < box->end; ++i) {
        unsigned key = ids[i];
        box->weight += bins[key].count;
        for (unsigned c = 0; c < 4; ++c) {
            unsigned v = (key >> (4 * c)) & 15;
            if (v < lo[c]) lo[c] = v;
            if (v > hi[c]) hi[c] = v;
        }
    }
    for (unsigned c = 0; c < 4; ++c) {
        uint64_t range = hi[c] - lo[c];
        uint64_t score = range * range * box->weight;
        if (score > box->score) { box->score = score; box->axis = c; }
    }
}

/* Returns malloc-owned palette+indices, or NULL. Fully transparent pixels
 * are canonicalized; hidden RGB never wastes palette entries. All other
 * colors are exact when the page has <=256 distinct visible RGBA colors.
 * Otherwise weighted median cut uses RGBA histogram bins and actual color
 * means. Transparent, translucent, and opaque texels stay in separate boxes. */
static uint8_t* palette8Encode(const uint8_t* rgba, int width, int height,
                               int paddedWidth, int paddedHeight, size_t* outSize,
                               bool* outExact) {
    if (!rgba || !outSize || !outExact || width <= 0 || height <= 0 ||
        paddedWidth < width || paddedHeight < height ||
        (size_t)width > SIZE_MAX / 4u / (size_t)height ||
        (size_t)paddedWidth > ((size_t)INT_MAX - 1024u) / (size_t)paddedHeight)
        return NULL;
    size_t texels = (size_t)paddedWidth * paddedHeight;
    size_t size = 1024u + texels;
    uint8_t* data = (uint8_t*)calloc(size, 1);
    if (!data) return NULL;
    uint8_t* indices = data + 1024u;
    uint32_t colors[512] = {0};
    uint16_t slots[512] = {0};
    unsigned count = 0;
    bool exact = true;
    for (int y = 0; y < height && exact; ++y) {
        for (int x = 0; x < width; ++x) {
            const uint8_t* p = rgba + ((size_t)y * width + x) * 4u;
            uint32_t color = p[3] ? (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
                              ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24) : 0;
            unsigned hash = (unsigned)((color * UINT32_C(2654435761)) >> 23);
            while (slots[hash] && colors[hash] != color) hash = (hash + 1) & 511;
            if (!slots[hash]) {
                if (count == 256) { exact = false; break; }
                colors[hash] = color;
                slots[hash] = (uint16_t)(++count);
                for (unsigned c = 0; c < 4; ++c) data[(count - 1) * 4 + c] = (uint8_t)(color >> (c * 8));
            }
            indices[(size_t)y * paddedWidth + x] = (uint8_t)(slots[hash] - 1);
        }
    }
    if (!exact) {
        Palette8Bin* bins = (Palette8Bin*)calloc(65536u, sizeof(Palette8Bin));
        uint16_t* ids = (uint16_t*)malloc(65536u * sizeof(uint16_t));
        uint8_t* lookup = (uint8_t*)calloc(65536u, 1);
        if (!bins || !ids || !lookup) {
            free(bins); free(ids); free(lookup); free(data); return NULL;
        }
        bool transparent = false;
        memset(data, 0, 1024u);
        for (size_t i = 0, n = (size_t)width * height; i < n; ++i) {
            const uint8_t* p = rgba + i * 4u;
            if (!p[3]) { transparent = true; continue; }
            Palette8Bin* bin = &bins[palette8Key(p)];
            bin->count++;
            for (unsigned c = 0; c < 4; ++c) bin->sum[c] += p[c];
        }
        uint32_t used = 0;
        for (unsigned key = 0; key < 65536; ++key)
            if (bins[key].count) ids[used++] = (uint16_t)key;
        // Alpha buckets 1..14 precede bucket 15, keeping opacity endpoints exact.
        uint32_t opaqueStart = 0;
        while (opaqueStart < used && (ids[opaqueStart] >> 12) != 15) opaqueStart++;
        Palette8Box boxes[256] = {0};
        unsigned boxCount = 0;
        if (opaqueStart) boxes[boxCount++] = (Palette8Box){.start = 0, .end = opaqueStart};
        if (opaqueStart < used) boxes[boxCount++] = (Palette8Box){.start = opaqueStart, .end = used};
        for (unsigned b = 0; b < boxCount; ++b) palette8Measure(&boxes[b], ids, bins);
        unsigned available = transparent ? 255 : 256;
        while (boxCount < available) {
            unsigned best = 0;
            for (unsigned b = 1; b < boxCount; ++b)
                if (boxes[b].score > boxes[best].score) best = b;
            Palette8Box* box = &boxes[best];
            if (!box->score) break;
            uint64_t weights[16] = {0};
            unsigned shift = box->axis * 4;
            for (uint32_t i = box->start; i < box->end; ++i)
                weights[(ids[i] >> shift) & 15] += bins[ids[i]].count;
            uint64_t cumulative = 0, difference = UINT64_MAX;
            unsigned split = 0;
            for (unsigned v = 0; v < 15; ++v) {
                cumulative += weights[v];
                if (!cumulative || cumulative == box->weight) continue;
                uint64_t twice = cumulative * 2;
                uint64_t delta = twice > box->weight ? twice - box->weight : box->weight - twice;
                if (delta < difference) { difference = delta; split = v; }
            }
            uint32_t mid = box->start;
            for (uint32_t i = box->start; i < box->end; ++i) {
                if (((ids[i] >> shift) & 15) <= split) {
                    uint16_t tmp = ids[mid]; ids[mid++] = ids[i]; ids[i] = tmp;
                }
            }
            if (mid == box->start || mid == box->end) break;
            boxes[boxCount] = (Palette8Box){.start = mid, .end = box->end};
            box->end = mid;
            palette8Measure(box, ids, bins);
            palette8Measure(&boxes[boxCount++], ids, bins);
        }
        for (unsigned b = 0; b < boxCount; ++b) {
            uint64_t sums[4] = {0};
            unsigned entry = b + (transparent ? 1 : 0);
            for (uint32_t i = boxes[b].start; i < boxes[b].end; ++i) {
                unsigned key = ids[i];
                lookup[key] = (uint8_t)entry;
                for (unsigned c = 0; c < 4; ++c) sums[c] += bins[key].sum[c];
            }
            for (unsigned c = 0; c < 4; ++c)
                data[entry * 4 + c] = (uint8_t)((sums[c] + boxes[b].weight / 2) / boxes[b].weight);
        }
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const uint8_t* p = rgba + ((size_t)y * width + x) * 4u;
                indices[(size_t)y * paddedWidth + x] = p[3] ? lookup[palette8Key(p)] : 0;
            }
        }
        free(bins); free(ids); free(lookup);
    }
    // POT padding repeats edge indices without another RGBA allocation.
    for (int y = 0; y < height; ++y) {
        uint8_t* row = indices + (size_t)y * paddedWidth;
        memset(row + width, row[width - 1], (size_t)(paddedWidth - width));
    }
    for (int y = height; y < paddedHeight; ++y)
        memcpy(indices + (size_t)y * paddedWidth,
               indices + (size_t)(height - 1) * paddedWidth, (size_t)paddedWidth);
    *outSize = size;
    *outExact = exact;
    return data;
}
#endif
