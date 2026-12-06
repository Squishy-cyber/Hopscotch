#ifndef BS_MA_EMBEDDED_VFS_H
#define BS_MA_EMBEDDED_VFS_H
/* Resource-manager streams over a bounded AUDO entry. File reads use pread, so
 * audio worker threads never move the parser's shared FILE cursor. Ordinary
 * external paths retain miniaudio's default VFS behavior. */
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(__linux__)
#include <unistd.h>
#include <errno.h>
#include <sys/stat.h>
#endif

typedef struct {
    ma_vfs_callbacks cb; /* Must be first. */
    ma_default_vfs standard;
    bool enabled;
} BSEmbeddedVFS;

#define BS_EMBEDDED_AUDIO_STREAM_MIN (1024u * 1024u)
#define BS_EMBEDDED_AUDIO_PREFIX "bs-audo-range:"

#if defined(__linux__)
typedef struct {
    bool range;
    ma_vfs_file standard;
    int fd;
    uint64_t offset, size, cursor;
} BSEmbeddedFile;

static ma_result bsEmbeddedOpen(ma_vfs *raw, const char *path, ma_uint32 mode, ma_vfs_file *result) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)calloc(1, sizeof(*file));
    if (!file) return MA_OUT_OF_MEMORY;
    ma_result status;
    if (!strncmp(path, BS_EMBEDDED_AUDIO_PREFIX, strlen(BS_EMBEDDED_AUDIO_PREFIX))) {
        int source = -1, consumed = 0;
        unsigned long long offset = 0, size = 0;
        struct stat st;
        if (mode != MA_OPEN_MODE_READ ||
            sscanf(path + strlen(BS_EMBEDDED_AUDIO_PREFIX), "%d:%llu:%llu%n", &source, &offset, &size, &consumed) != 3 ||
            path[strlen(BS_EMBEDDED_AUDIO_PREFIX) + consumed] || source < 0 ||
            size == 0 || offset > INT64_MAX || size > INT64_MAX - offset ||
            fstat(source, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 0 ||
            offset + size > (unsigned long long)st.st_size) {
            free(file); return MA_INVALID_ARGS;
        }
        file->fd = dup(source);
        if (file->fd < 0) { free(file); return MA_ERROR; }
        file->range = true; file->offset = offset; file->size = size;
        status = MA_SUCCESS;
    } else status = ma_vfs_open((ma_vfs *)&vfs->standard, path, mode, &file->standard);
    if (status != MA_SUCCESS) { free(file); return status; }
    *result = (ma_vfs_file)file;
    return MA_SUCCESS;
}
static ma_result bsEmbeddedOpenW(ma_vfs *raw, const wchar_t *path, ma_uint32 mode, ma_vfs_file *result) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)calloc(1, sizeof(*file));
    if (!file) return MA_OUT_OF_MEMORY;
    ma_result status = ma_vfs_open_w((ma_vfs *)&vfs->standard, path, mode, &file->standard);
    if (status != MA_SUCCESS) { free(file); return status; }
    *result = (ma_vfs_file)file;
    return MA_SUCCESS;
}
static ma_result bsEmbeddedClose(ma_vfs *raw, ma_vfs_file handle) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)handle;
    ma_result status = file->range ? (close(file->fd) == 0 ? MA_SUCCESS : MA_ERROR) :
        ma_vfs_close((ma_vfs *)&vfs->standard, file->standard);
    free(file); return status;
}
static ma_result bsEmbeddedRead(ma_vfs *raw, ma_vfs_file handle, void *out, size_t bytes, size_t *readBytes) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)handle;
    if (!file->range) return ma_vfs_read((ma_vfs *)&vfs->standard, file->standard, out, bytes, readBytes);
    if (readBytes) *readBytes = 0;
    uint64_t left = file->size - file->cursor;
    if ((uint64_t)bytes > left) bytes = (size_t)left;
    if (bytes == 0) return left == 0 ? MA_AT_END : MA_SUCCESS;
    size_t done = 0;
    while (done < bytes) {
        size_t request = bytes - done;
        if (request > 1024u * 1024u) request = 1024u * 1024u;
        ssize_t count;
        do { count = pread(file->fd, (unsigned char *)out + done, request,
                           (off_t)(file->offset + file->cursor)); } while (count < 0 && errno == EINTR);
        if (count < 0) { if (readBytes) *readBytes = done; return MA_ERROR; }
        if (count == 0) break;
        file->cursor += (uint64_t)count; done += (size_t)count;
    }
    if (readBytes) *readBytes = done;
    return done == 0 ? MA_AT_END : MA_SUCCESS;
}
static ma_result bsEmbeddedWrite(ma_vfs *raw, ma_vfs_file handle, const void *data, size_t bytes, size_t *written) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)handle;
    if (file->range) { if (written) *written = 0; return MA_INVALID_OPERATION; }
    return ma_vfs_write((ma_vfs *)&vfs->standard, file->standard, data, bytes, written);
}
static ma_result bsEmbeddedSeek(ma_vfs *raw, ma_vfs_file handle, ma_int64 delta, ma_seek_origin origin) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)handle;
    if (!file->range) return ma_vfs_seek((ma_vfs *)&vfs->standard, file->standard, delta, origin);
    uint64_t start;
    if (origin == ma_seek_origin_start) start = 0;
    else if (origin == ma_seek_origin_current) start = file->cursor;
    else if (origin == ma_seek_origin_end) start = file->size;
    else return MA_INVALID_ARGS;
    if (delta < 0) {
        uint64_t magnitude = (uint64_t)(-(delta + 1)) + 1;
        if (magnitude > start) return MA_BAD_SEEK;
        file->cursor = start - magnitude;
    } else {
        if ((uint64_t)delta > file->size - start) return MA_BAD_SEEK;
        file->cursor = start + (uint64_t)delta;
    }
    return MA_SUCCESS;
}
static ma_result bsEmbeddedTell(ma_vfs *raw, ma_vfs_file handle, ma_int64 *cursor) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)handle;
    if (!file->range) return ma_vfs_tell((ma_vfs *)&vfs->standard, file->standard, cursor);
    *cursor = (ma_int64)file->cursor; return MA_SUCCESS;
}
static ma_result bsEmbeddedInfo(ma_vfs *raw, ma_vfs_file handle, ma_file_info *info) {
    BSEmbeddedVFS *vfs = (BSEmbeddedVFS *)raw;
    BSEmbeddedFile *file = (BSEmbeddedFile *)handle;
    if (!file->range) return ma_vfs_info((ma_vfs *)&vfs->standard, file->standard, info);
    info->sizeInBytes = file->size; return MA_SUCCESS;
}
#endif

static ma_result bsEmbeddedVFSInit(BSEmbeddedVFS *vfs) {
    memset(vfs, 0, sizeof(*vfs));
#if defined(__linux__)
    const char *option = getenv("BUTTERSCOTCH_EMBEDDED_AUDIO_STREAM");
    if (!option || !*option || !strcmp(option, "0")) return MA_SUCCESS;
    ma_result result = ma_default_vfs_init(&vfs->standard, NULL);
    if (result != MA_SUCCESS) return result;
    vfs->cb.onOpen = bsEmbeddedOpen; vfs->cb.onOpenW = bsEmbeddedOpenW;
    vfs->cb.onClose = bsEmbeddedClose; vfs->cb.onRead = bsEmbeddedRead;
    vfs->cb.onWrite = bsEmbeddedWrite; vfs->cb.onSeek = bsEmbeddedSeek;
    vfs->cb.onTell = bsEmbeddedTell; vfs->cb.onInfo = bsEmbeddedInfo;
    vfs->enabled = true;
#endif
    return MA_SUCCESS;
}
static bool bsEmbeddedPath(BSEmbeddedVFS *vfs, FILE *source, uint64_t offset, uint64_t bytes, char *out, size_t capacity) {
#if defined(__linux__)
    if (!vfs->enabled || !source || bytes < BS_EMBEDDED_AUDIO_STREAM_MIN) return false;
    int descriptor = fileno(source);
    if (descriptor < 0) return false;
    int count = snprintf(out, capacity, BS_EMBEDDED_AUDIO_PREFIX "%d:%llu:%llu", descriptor,
                         (unsigned long long)offset, (unsigned long long)bytes);
    return count > 0 && (size_t)count < capacity;
#else
    (void)vfs; (void)source; (void)offset; (void)bytes; (void)out; (void)capacity;
    return false;
#endif
}
#endif
