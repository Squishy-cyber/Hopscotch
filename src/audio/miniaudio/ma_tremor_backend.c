#include "ma_tremor_backend.h"

#if defined(BS_AUDIO_TREMOR)
#include "ivorbisfile.h"
#include <limits.h>
#include <string.h>

typedef struct {
    ma_default_vfs vfs;
    ma_vfs_file file;
    const unsigned char *memory;
    size_t size, cursor;
} BSTremorInput;

typedef struct {
    ma_data_source_base base;
    OggVorbis_File vorbis;
    ma_read_proc onRead;
    ma_seek_proc onSeek;
    ma_tell_proc onTell;
    void *input;
    ma_uint32 channels, sampleRate;
    ma_uint64 length;
    ma_result inputError;
    BSTremorInput *ownedInput;
} BSTremorDecoder;

static size_t bsTremorRead(void *out, size_t size, size_t count, void *input) {
    BSTremorDecoder *decoder = (BSTremorDecoder *)input;
    size_t bytesRead = 0;
    ma_result result;
    if (size == 0 || count > (size_t)-1 / size) return 0;
    result = decoder->onRead(decoder->input, out, size * count, &bytesRead);
    if (result != MA_SUCCESS && result != MA_AT_END) decoder->inputError = result;
    return bytesRead / size;
}

static int bsTremorSeek(void *input, ogg_int64_t offset, int whence) {
    BSTremorDecoder *decoder = (BSTremorDecoder *)input;
    ma_seek_origin origin;
    if (whence == SEEK_SET) origin = ma_seek_origin_start;
    else if (whence == SEEK_CUR) origin = ma_seek_origin_current;
    else if (whence == SEEK_END) origin = ma_seek_origin_end;
    else return -1;
    return decoder->onSeek(decoder->input, (ma_int64)offset, origin) == MA_SUCCESS ? 0 : -1;
}

static long bsTremorTell(void *input) {
    BSTremorDecoder *decoder = (BSTremorDecoder *)input;
    ma_int64 position = 0;
    if (decoder->onTell(decoder->input, &position) != MA_SUCCESS || position < 0 || position > LONG_MAX) return -1;
    return (long)position;
}

static ma_result bsTremorReadFrames(ma_data_source *source, void *out, ma_uint64 count, ma_uint64 *readFrames) {
    BSTremorDecoder *decoder = (BSTremorDecoder *)source;
    ma_uint64 done = 0;
    ma_uint32 frameBytes = decoder->channels * sizeof(ma_int16);
    ma_int16 discard[2048];
    unsigned holes = 0;
    ma_result result = MA_SUCCESS;
    if (readFrames) *readFrames = 0;
    if (out && count > (size_t)-1 / frameBytes) return MA_INVALID_ARGS;
    while (done < count) {
        ma_uint64 frames = count - done;
        void *buffer = out ? (void *)((char *)out + (size_t)done * frameBytes) : (void *)discard;
        int section = 0;
        long bytes;
        if (frames > INT_MAX / frameBytes) frames = INT_MAX / frameBytes;
        if (!out && frames > sizeof(discard) / frameBytes) frames = sizeof(discard) / frameBytes;
        bytes = ov_read(&decoder->vorbis, (char *)buffer, (int)(frames * frameBytes), &section);
        if (bytes == OV_HOLE && ++holes <= 32) continue;
        if (bytes < 0 || bytes % frameBytes != 0) { result = MA_INVALID_FILE; break; }
        if (bytes == 0) {
            result = decoder->inputError == MA_SUCCESS ? MA_AT_END : decoder->inputError;
            break;
        }
        done += (ma_uint64)bytes / frameBytes;
        holes = 0;
    }
    if (readFrames) *readFrames = done;
    return done > 0 ? MA_SUCCESS : result;
}

static ma_result bsTremorSeekFrames(ma_data_source *source, ma_uint64 frame) {
    BSTremorDecoder *decoder = (BSTremorDecoder *)source;
    if (frame > decoder->length || frame > INT64_MAX) return MA_BAD_SEEK;
    decoder->inputError = MA_SUCCESS;
    return ov_pcm_seek(&decoder->vorbis, (ogg_int64_t)frame) == 0 ? MA_SUCCESS : MA_BAD_SEEK;
}

static ma_result bsTremorFormat(ma_data_source *source, ma_format *format, ma_uint32 *channels,
                                ma_uint32 *sampleRate, ma_channel *map, size_t capacity) {
    BSTremorDecoder *decoder = (BSTremorDecoder *)source;
    if (format) *format = ma_format_s16;
    if (channels) *channels = decoder->channels;
    if (sampleRate) *sampleRate = decoder->sampleRate;
    if (map) ma_channel_map_init_standard(ma_standard_channel_map_vorbis, map, capacity, decoder->channels);
    return MA_SUCCESS;
}

static ma_result bsTremorCursor(ma_data_source *source, ma_uint64 *cursor) {
    ogg_int64_t value = ov_pcm_tell(&((BSTremorDecoder *)source)->vorbis);
    if (!cursor) return MA_INVALID_ARGS;
    if (value < 0) return MA_ERROR;
    *cursor = (ma_uint64)value;
    return MA_SUCCESS;
}

static ma_result bsTremorLength(ma_data_source *source, ma_uint64 *length) {
    if (!length) return MA_INVALID_ARGS;
    *length = ((BSTremorDecoder *)source)->length;
    return MA_SUCCESS;
}

static ma_data_source_vtable bsTremorDataVTable = {
    bsTremorReadFrames, bsTremorSeekFrames, bsTremorFormat, bsTremorCursor, bsTremorLength, NULL, 0
};

static ma_result bsTremorInit(void *unused, ma_read_proc read, ma_seek_proc seek, ma_tell_proc tell,
                            void *input, const ma_decoding_backend_config *config,
                            const ma_allocation_callbacks *allocations, ma_data_source **backend) {
    BSTremorDecoder *decoder;
    ma_data_source_config sourceConfig = ma_data_source_config_init();
    ov_callbacks callbacks = { bsTremorRead, bsTremorSeek, NULL, bsTremorTell };
    vorbis_info *info;
    ogg_int64_t length;
    int link;
    ma_result result;
    (void)unused; (void)config;
    if (!backend) return MA_INVALID_ARGS;
    *backend = NULL;
    /* Seekable callbacks are available for files, memory and the bounded AUDO
     * VFS. Leave other sources to the existing backends instead of buffering. */
    if (!read || !seek || !tell) return MA_NOT_IMPLEMENTED;
    decoder = (BSTremorDecoder *)ma_malloc(sizeof(*decoder), allocations);
    if (!decoder) return MA_OUT_OF_MEMORY;
    memset(decoder, 0, sizeof(*decoder));
    decoder->onRead = read; decoder->onSeek = seek; decoder->onTell = tell; decoder->input = input;
    /* No close callback: miniaudio owns the underlying memory/VFS handle. Both
     * successful teardown and failed probes must leave its ownership intact. */
    if (ov_open_callbacks(decoder, &decoder->vorbis, NULL, 0, callbacks) < 0) {
        ma_free(decoder, allocations);
        return MA_INVALID_FILE;
    }
    info = ov_info(&decoder->vorbis, 0);
    length = ov_pcm_total(&decoder->vorbis, -1);
    if (!info || info->channels <= 0 || info->channels > MA_MAX_CHANNELS ||
        info->rate <= 0 || (ma_uint64)info->rate > UINT32_MAX || length < 0) goto invalid;
    decoder->channels = (ma_uint32)info->channels;
    decoder->sampleRate = (ma_uint32)info->rate;
    decoder->length = (ma_uint64)length;
    /* A miniaudio data source has a fixed format. Chained streams with changing
     * format must fail at open, before any differently sized PCM is written. */
    for (link = 1; link < ov_streams(&decoder->vorbis); ++link) {
        info = ov_info(&decoder->vorbis, link);
        if (!info || info->channels != (int)decoder->channels || info->rate != (long)decoder->sampleRate) goto invalid;
    }
    if (decoder->inputError != MA_SUCCESS || ov_pcm_seek(&decoder->vorbis, 0) != 0) goto invalid;
    sourceConfig.vtable = &bsTremorDataVTable;
    result = ma_data_source_init(&sourceConfig, &decoder->base);
    if (result != MA_SUCCESS) { ov_clear(&decoder->vorbis); ma_free(decoder, allocations); return result; }
    *backend = (ma_data_source *)decoder;
    return MA_SUCCESS;
invalid:
    ov_clear(&decoder->vorbis);
    ma_free(decoder, allocations);
    return MA_INVALID_FILE;
}

static void bsTremorUninit(void *unused, ma_data_source *source, const ma_allocation_callbacks *allocations) {
    BSTremorDecoder *decoder = (BSTremorDecoder *)source;
    (void)unused;
    if (!decoder) return;
    ov_clear(&decoder->vorbis);
    ma_data_source_uninit(&decoder->base);
    if (decoder->ownedInput) {
        if (decoder->ownedInput->file) ma_vfs_close((ma_vfs *)&decoder->ownedInput->vfs, decoder->ownedInput->file);
        ma_free(decoder->ownedInput, allocations);
    }
    ma_free(decoder, allocations);
}

static ma_result bsTremorInputRead(void *raw, void *out, size_t count, size_t *readBytes) {
    BSTremorInput *input = (BSTremorInput *)raw;
    if (input->file) return ma_vfs_read((ma_vfs *)&input->vfs, input->file, out, count, readBytes);
    if (count > input->size - input->cursor) count = input->size - input->cursor;
    if (count) memcpy(out, input->memory + input->cursor, count);
    input->cursor += count;
    if (readBytes) *readBytes = count;
    return count ? MA_SUCCESS : MA_AT_END;
}

static ma_result bsTremorInputSeek(void *raw, ma_int64 delta, ma_seek_origin origin) {
    BSTremorInput *input = (BSTremorInput *)raw;
    size_t start;
    if (input->file) return ma_vfs_seek((ma_vfs *)&input->vfs, input->file, delta, origin);
    if (origin == ma_seek_origin_start) start = 0;
    else if (origin == ma_seek_origin_current) start = input->cursor;
    else if (origin == ma_seek_origin_end) start = input->size;
    else return MA_INVALID_ARGS;
    if (delta < 0) {
        ma_uint64 magnitude = (ma_uint64)(-(delta + 1)) + 1;
        if (magnitude > start) return MA_BAD_SEEK;
        input->cursor = start - (size_t)magnitude;
    } else {
        if ((ma_uint64)delta > input->size - start) return MA_BAD_SEEK;
        input->cursor = start + (size_t)delta;
    }
    return MA_SUCCESS;
}

static ma_result bsTremorInputTell(void *raw, ma_int64 *cursor) {
    BSTremorInput *input = (BSTremorInput *)raw;
    if (input->file) return ma_vfs_tell((ma_vfs *)&input->vfs, input->file, cursor);
    *cursor = (ma_int64)input->cursor;
    return MA_SUCCESS;
}

static ma_result bsTremorInitOwned(BSTremorInput *input, const ma_decoding_backend_config *config,
                                  const ma_allocation_callbacks *allocations, ma_data_source **backend) {
    ma_result result = bsTremorInit(NULL, bsTremorInputRead, bsTremorInputSeek, bsTremorInputTell,
                                    input, config, allocations, backend);
    if (result == MA_SUCCESS) ((BSTremorDecoder *)*backend)->ownedInput = input;
    else {
        if (input->file) ma_vfs_close((ma_vfs *)&input->vfs, input->file);
        ma_free(input, allocations);
    }
    return result;
}

static ma_result bsTremorInitFileCommon(const char *path, const wchar_t *pathW,
                                       const ma_decoding_backend_config *config,
                                       const ma_allocation_callbacks *allocations, ma_data_source **backend) {
    BSTremorInput *input = (BSTremorInput *)ma_malloc(sizeof(*input), allocations);
    ma_result result;
    if (!input) return MA_OUT_OF_MEMORY;
    memset(input, 0, sizeof(*input));
    result = ma_default_vfs_init(&input->vfs, allocations);
    if (result == MA_SUCCESS) result = path ? ma_vfs_open((ma_vfs *)&input->vfs, path, MA_OPEN_MODE_READ, &input->file) :
                                             ma_vfs_open_w((ma_vfs *)&input->vfs, pathW, MA_OPEN_MODE_READ, &input->file);
    if (result != MA_SUCCESS) { ma_free(input, allocations); return result; }
    return bsTremorInitOwned(input, config, allocations, backend);
}

static ma_result bsTremorInitFile(void *unused, const char *path, const ma_decoding_backend_config *config,
                                 const ma_allocation_callbacks *allocations, ma_data_source **backend) {
    (void)unused;
    return bsTremorInitFileCommon(path, NULL, config, allocations, backend);
}
static ma_result bsTremorInitFileW(void *unused, const wchar_t *path, const ma_decoding_backend_config *config,
                                  const ma_allocation_callbacks *allocations, ma_data_source **backend) {
    (void)unused;
    return bsTremorInitFileCommon(NULL, path, config, allocations, backend);
}
static ma_result bsTremorInitMemory(void *unused, const void *memory, size_t size,
                                   const ma_decoding_backend_config *config,
                                   const ma_allocation_callbacks *allocations, ma_data_source **backend) {
    BSTremorInput *input;
    (void)unused;
    if (!memory || !size) return MA_INVALID_ARGS;
#if SIZE_MAX > INT64_MAX
    if (size > INT64_MAX) return MA_INVALID_ARGS;
#endif
    input = (BSTremorInput *)ma_malloc(sizeof(*input), allocations);
    if (!input) return MA_OUT_OF_MEMORY;
    memset(input, 0, sizeof(*input));
    input->memory = (const unsigned char *)memory; input->size = size;
    return bsTremorInitOwned(input, config, allocations, backend);
}

ma_decoding_backend_vtable bsTremorBackendVTable = {
    bsTremorInit, bsTremorInitFile, bsTremorInitFileW, bsTremorInitMemory, bsTremorUninit
};
static ma_decoding_backend_vtable *bsAudioBackends[] = { &bsTremorBackendVTable };
#endif

ma_decoder_config bsAudioDecoderConfig(void) {
    ma_decoder_config config = ma_decoder_config_init_default();
#if defined(BS_AUDIO_TREMOR)
    config.ppCustomBackendVTables = bsAudioBackends;
    config.customBackendCount = 1;
#endif
    return config;
}

void bsAudioConfigureResourceManager(ma_resource_manager_config *config) {
#if defined(BS_AUDIO_TREMOR)
    config->ppCustomDecodingBackendVTables = bsAudioBackends;
    config->customDecodingBackendCount = 1;
#else
    (void)config;
#endif
}
