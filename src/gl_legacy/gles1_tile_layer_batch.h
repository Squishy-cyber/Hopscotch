/* Bounded grouping inside a proven non-overlapping sequence of room tiles.
 * Vertices reuse the ordinary and deferred batch buffers. Only descriptors and
 * world-space bounds need additional storage (about 10 KiB). */
typedef struct {
    GLuint texture;
    GLenum mode;
    uint16_t first, count;
    bool emitted;
} TileLayerPacket;
static TileLayerPacket tileLayerPackets[GLES1_DRAW_BATCH_VERTICES / 3];
static float tileLayerBounds[128][4];
static size_t tileLayerPacketCount, tileLayerVertexCount, tileLayerBoundsCount;
static bool tileLayerActive, tileLayerAllowed;
static int tileLayerBatchOption = -1;
static bool gles1TileLayerTransformSafe(void);

static void gles1FlushTileLayer(void) {
    size_t packets = tileLayerPacketCount;
    if (!packets) return;
    tileLayerPacketCount = tileLayerVertexCount = 0;
    GLuint restore = physicalTexture;
    if (bsProfileEnabled) ++bsProfile.tileLayerFlushes;
    for (size_t i = 0; i < packets; ++i) {
        TileLayerPacket* first = &tileLayerPackets[i];
        if (first->emitted) continue;
        size_t count = 0;
        for (size_t j = i; j < packets; ++j) {
            TileLayerPacket* packet = &tileLayerPackets[j];
            if (packet->emitted || packet->texture != first->texture || packet->mode != first->mode) continue;
            memcpy(deferredBatch + count, drawBatch + packet->first, packet->count * sizeof(*drawBatch));
            count += packet->count;
            packet->emitted = true;
        }
        gles1RawBindTexture(GL_TEXTURE_2D, first->texture);
        uint64_t beforeDraws = bsProfileEnabled ? bsProfile.draws : 0;
        gles1SubmitNow(first->mode, deferredBatch, count);
        if (bsProfileEnabled) bsProfile.tileLayerDraws += bsProfile.draws - beforeDraws;
    }
    gles1RawBindTexture(GL_TEXTURE_2D, restore);
}

void GLLegacyGLES1_beginTileLayer(void) {
    GLLegacyGLES1_flush();
    if (tileLayerBatchOption < 0) {
        const char* option = getenv("BUTTERSCOTCH_GLES_TILE_LAYER_BATCH");
        tileLayerBatchOption = !option || strcmp(option, "0") != 0;
    }
    tileLayerActive = tileLayerBatchOption != 0;
    tileLayerAllowed = false;
    tileLayerBoundsCount = 0;
}

void GLLegacyGLES1_tileLayerRect(float x, float y, float width, float height, float sx, float sy) {
    if (!tileLayerActive) return;
    /* Exact integer endpoints and integral scales keep TPAG cropping
     * inside these bounds without float-rounding expansion. */
    bool valid = isfinite(x) && isfinite(y) && isfinite(width) && isfinite(height) &&
        fabsf(x) <= 1048576 && fabsf(y) <= 1048576 &&
        floorf(x) == x && floorf(y) == y && width > 0 && height > 0 &&
        width <= 65536 && height <= 65536 && floorf(width) == width && floorf(height) == height &&
        isfinite(sx) && isfinite(sy) && floorf(sx) == sx && floorf(sy) == sy &&
        fabsf(sx) >= 1 && fabsf(sx) <= 16 && fabsf(sy) >= 1 && fabsf(sy) <= 16 &&
        gles1TileLayerTransformSafe();
    if (!valid) {
        /* Flush only when leaving a reorderable run. Repeated fallback cells
         * should keep the ordinary consecutive-texture batch intact. */
        if (tileLayerAllowed) GLLegacyGLES1_flush();
        tileLayerAllowed = false;
        tileLayerBoundsCount = 0;
        return;
    }
    float x1 = x + width*sx, y1 = y + height*sy;
    float rect[4] = {fminf(x,x1), fminf(y,y1), fmaxf(x,x1), fmaxf(y,y1)};
    bool overlap = tileLayerBoundsCount == 128;
    for (size_t i = 0; i < tileLayerBoundsCount && !overlap; ++i) {
        const float* other = tileLayerBounds[i];
        overlap = rect[0] < other[2] && rect[2] > other[0] && rect[1] < other[3] && rect[3] > other[1];
    }
    if (!tileLayerAllowed || overlap) {
        GLLegacyGLES1_flush();
        tileLayerBoundsCount = 0;
    }
    memcpy(tileLayerBounds[tileLayerBoundsCount++], rect, sizeof(rect));
    tileLayerAllowed = true;
}

void GLLegacyGLES1_endTileLayer(void) {
    GLLegacyGLES1_flush();
    tileLayerActive = tileLayerAllowed = false;
    tileLayerBoundsCount = 0;
}

static void gles1ResetTileLayer(void) {
    tileLayerActive = tileLayerAllowed = false;
    tileLayerPacketCount = tileLayerVertexCount = tileLayerBoundsCount = 0;
    tileLayerBatchOption = -1;
}

static bool gles1QueueTileLayer(GLenum mode, const GLES1Vertex* vertices, size_t count, GLuint texture) {
    if (!tileLayerActive || !tileLayerAllowed) return false;
    if (!((mode==GL_TRIANGLES && count%3==0) || (mode==GL_QUADS && count%4==0)) ||
        count > GLES1_DRAW_BATCH_VERTICES) {
        GLLegacyGLES1_flush();
        return false;
    }
    if (drawBatchCount || deferredCount) GLLegacyGLES1_flush();
    if (tileLayerVertexCount + count > GLES1_DRAW_BATCH_VERTICES ||
        tileLayerPacketCount == GLES1_DRAW_BATCH_VERTICES / 3) gles1FlushTileLayer();
    TileLayerPacket* packet = &tileLayerPackets[tileLayerPacketCount++];
    *packet = (TileLayerPacket){.texture=texture, .mode=mode, .first=tileLayerVertexCount, .count=count};
    memcpy(drawBatch + tileLayerVertexCount, vertices, count * sizeof(*vertices));
    tileLayerVertexCount += count;
    if (bsProfileEnabled) ++bsProfile.tileLayerPackets;
    return true;
}
