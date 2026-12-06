/* A bounded extension of disjoint A/B/A batching. Descriptors and bounds reuse
 * the room-tile scratch tables; vertex payloads reuse drawBatch/deferredBatch.
 * An edge from every earlier overlapping packet preserves alpha/depth/stencil
 * order. Only ready packets with the same physical texture may move together. */
#define GLES1_PACKET_WINDOW 64u
static uint64_t packetDependencies[GLES1_PACKET_WINDOW];
static size_t packetBatchCount, packetVertexCount;
static int packetBatchOption = -1;
static bool packetRectExact[GLES1_PACKET_WINDOW];
static float packetRectBounds[GLES1_PACKET_WINDOW][4];
static bool gles1PacketAxisBounds(const GLES1Vertex*,size_t,float[4]);


static void gles1FlushPacketBatch(bool restoreBinding) {
    size_t packets = packetBatchCount;
    if (!packets) return;
    packetBatchCount = packetVertexCount = 0;
    uint64_t active = packets == 64 ? UINT64_MAX : (UINT64_C(1) << packets) - 1;
    GLuint restore = physicalTexture;
    unsigned submissions = 0;
    for (size_t i = 0; i < packets; ++i) {
        if (!(active & (UINT64_C(1) << i))) continue;
        TileLayerPacket* first = &tileLayerPackets[i];
        size_t count = 0;
        for (size_t j = i; j < packets; ++j) {
            uint64_t bit = UINT64_C(1) << j;
            TileLayerPacket* packet = &tileLayerPackets[j];
            if (!(active & bit) || packet->texture != first->texture || packet->mode != first->mode ||
                (packetDependencies[j] & active)) continue;
            memcpy(deferredBatch + count, drawBatch + packet->first, packet->count * sizeof(*drawBatch));
            count += packet->count;
            active &= ~bit;
        }
        /* The first remaining packet has no earlier live dependency. */
        gles1RawBindTexture(GL_TEXTURE_2D, first->texture);
        gles1SubmitNow(first->mode, deferredBatch, count);
        ++submissions;
    }
    if (bsProfileEnabled) {
        bsProfile.packetBatchDraws += submissions;
        bsProfile.packetBatchMerges += packets - submissions;
        bsProfile.flushTexture += submissions - 1;
    }
    if (restoreBinding) gles1RawBindTexture(GL_TEXTURE_2D, restore);
}

static bool gles1QueuePacketBatch(GLenum mode, const GLES1Vertex* in, size_t count,
                                 GLuint texture, bool restoreBinding) {
    if (packetBatchOption < 0) {
        const char* option = getenv("BUTTERSCOTCH_GLES_PACKET_BATCH");
        packetBatchOption = option && *option && strcmp(option,"0");
    }
    if (!packetBatchOption || tileLayerActive) return false;
    float bounds[4];
    if (!((mode==GL_TRIANGLES && count%3==0) || (mode==GL_QUADS && count%4==0)) ||
        !count || count > GLES1_DRAW_BATCH_VERTICES ||
        !gles1BatchBounds(in,count,bounds)) {
        gles1FlushPacketBatch(restoreBinding);
        if (bsProfileEnabled) ++bsProfile.packetBatchFallbacks;
        return false;
    }
    if (drawBatchCount || deferredCount) GLLegacyGLES1_flush();
    bool append = packetBatchCount && tileLayerPackets[packetBatchCount-1].texture == texture &&
        tileLayerPackets[packetBatchCount-1].mode == mode;
    if ((!append && packetBatchCount == GLES1_PACKET_WINDOW) || packetVertexCount + count > GLES1_DRAW_BATCH_VERTICES) {
        gles1FlushPacketBatch(restoreBinding);
        if (bsProfileEnabled) ++bsProfile.packetBatchCapacity;
        append = false;
    }
    float rect[4];
    bool exactRect=gles1AxisBatchEnabled() && gles1PacketAxisBounds(in,count,rect);
    uint64_t dependencies = 0;
    size_t previous = packetBatchCount - (append ? 1 : 0);
    for (size_t i = 0; i < previous; ++i) {
        const float* other = tileLayerBounds[i];
        /* Bounds already include a two-pixel raster/rounding margin. Touching
         * boxes are dependencies too; no seam ownership is inferred here. */
        if (!(bounds[2] < other[0] || bounds[0] > other[2] ||
              bounds[3] < other[1] || bounds[1] > other[3])) {
            const float* rb=packetRectBounds[i];
            if(exactRect && packetRectExact[i] &&
               (rect[2]<=rb[0] || rect[0]>=rb[2] || rect[3]<=rb[1] || rect[1]>=rb[3])) {
                if(bsProfileEnabled)++bsProfile.packetAxisSeparated;
                continue;
            }
            dependencies |= UINT64_C(1) << i;
            if (bsProfileEnabled) ++bsProfile.packetBatchOverlapEdges;
        }
    }
    if (append) {
        /* A glyph run should keep the full vertex capacity, rather than flush
         * after 64 tiny packets. No primitive moves across a texture boundary. */
        tileLayerPackets[previous].count += (uint16_t)count;
        packetDependencies[previous] |= dependencies;
        if(packetRectExact[previous] && exactRect) {
            float* rb=packetRectBounds[previous];
            rb[0]=fminf(rb[0],rect[0]);rb[1]=fminf(rb[1],rect[1]);
            rb[2]=fmaxf(rb[2],rect[2]);rb[3]=fmaxf(rb[3],rect[3]);
        } else packetRectExact[previous]=false;

        float* combined = tileLayerBounds[previous];
        combined[0]=fminf(combined[0],bounds[0]);combined[1]=fminf(combined[1],bounds[1]);
        combined[2]=fmaxf(combined[2],bounds[2]);combined[3]=fmaxf(combined[3],bounds[3]);
    } else {
        tileLayerPackets[packetBatchCount] = (TileLayerPacket){.texture=texture,
            .mode=mode,.first=(uint16_t)packetVertexCount,.count=(uint16_t)count};
        memcpy(tileLayerBounds[packetBatchCount],bounds,sizeof(bounds));
        packetRectExact[packetBatchCount]=exactRect;
        if(exactRect)memcpy(packetRectBounds[packetBatchCount],rect,sizeof(rect));
        packetDependencies[packetBatchCount++] = dependencies;
        if (bsProfileEnabled) ++bsProfile.packetBatchPackets;
    }
    memcpy(drawBatch + packetVertexCount,in,count*sizeof(*in));
    packetVertexCount += count;
    return true;
}

static void gles1ResetPacketBatch(void) {
    packetBatchCount = packetVertexCount = 0;
    packetBatchOption = -1;
}
