/* One-time, in-place preparation of external Ogg Vorbis music. This executable
 * exits before the runner starts: no encoder or extra PCM cache stays resident.
 * Originals are replaced only after a complete mono encode and decode check.
 */
#define _POSIX_C_SOURCE 200809L
#define _XOPEN_SOURCE 700
#define _FILE_OFFSET_BITS 64
#include <vorbis/vorbisenc.h>
#include <vorbis/vorbisfile.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#ifndef O_NOFOLLOW
#define O_NOFOLLOW 0
#endif
#ifndef O_DIRECTORY
#define O_DIRECTORY 0
#endif

static const char tempSuffix[] = ".butterscotch-mono.tmp";
static volatile sig_atomic_t interrupted;
static bool quiet;
static void onSignal(int signo) { interrupted = signo; }
static void note(const char *fmt, ...) {
    if (quiet) return;
    va_list ap;
    va_start(ap, fmt);
    fputs("AUDIO PREP: ", stderr);
    vfprintf(stderr, fmt, ap);
    fputc('\n', stderr);
    va_end(ap);
}
static char *join(const char *a, const char *b) {
    size_t na = strlen(a), nb = strlen(b);
    if (na > SIZE_MAX - nb - 2) return NULL;
    char *p = malloc(na + nb + 2);
    if (p) { memcpy(p, a, na); p[na] = '/'; memcpy(p + na + 1, b, nb + 1); }
    return p;
}
static bool isOgg(const char *name) {
    size_t n = strlen(name);
    return n >= 4 && strcasecmp(name + n - 4, ".ogg") == 0;
}
typedef struct { char **paths; size_t count, capacity; } Files;
static int collect(Files *files, const char *dir, unsigned depth) {
    if (depth > 64 || interrupted) return -1;
    DIR *d = opendir(dir);
    if (!d) return -1;
    int status = 0;
    struct dirent *e;
    errno = 0;
    while (!interrupted && (e = readdir(d)) != NULL) {
        if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, "..")) continue;
        char *path = join(dir, e->d_name);
        struct stat st;
        if (!path || lstat(path, &st) != 0) { free(path); status = -1; break; }
        if (S_ISDIR(st.st_mode)) {
            if (collect(files, path, depth + 1) != 0) status = -1;
        } else if (S_ISREG(st.st_mode) && isOgg(e->d_name)) {
            if (files->count == files->capacity) {
                size_t cap = files->capacity ? files->capacity * 2 : 32;
                if (cap < files->capacity || cap > SIZE_MAX / sizeof(*files->paths)) {
                    free(path); status = -1; break;
                }
                char **p = realloc(files->paths, cap * sizeof(*p));
                if (!p) { free(path); status = -1; break; }
                files->paths = p; files->capacity = cap;
            }
            files->paths[files->count++] = path;
            path = NULL;
        }
        free(path);
        if (status != 0) break;
        errno = 0;
    }
    if (errno || interrupted) status = -1;
    closedir(d);
    return status;
}
static int comparePaths(const void *a, const void *b) {
    return strcmp(*(char *const *)a, *(char *const *)b);
}
static int openVorbis(const char *path, OggVorbis_File *vf, struct stat *st) {
    int fd = open(path, O_RDONLY | O_NOFOLLOW);
    if (fd < 0) return -1;
    struct stat s;
    if (fstat(fd, &s) || !S_ISREG(s.st_mode)) { close(fd); return -1; }
    FILE *f = fdopen(fd, "rb");
    if (!f) { close(fd); return -1; }
    if (ov_open(f, vf, NULL, 0) != 0) { fclose(f); return -1; }
    if (st) *st = s;
    return 0;
}
static int probe(const char *path) {
    OggVorbis_File vf;
    if (openVorbis(path, &vf, NULL) != 0) return -1;
    vorbis_info *info = ov_info(&vf, 0);
    int channels = info ? info->channels : -1;
    if (ov_streams(&vf) != 1) channels = -1;
    ov_clear(&vf);
    return channels;
}
static int writePage(FILE *f, ogg_page *page) {
    if (interrupted || fwrite(page->header, 1, (size_t)page->header_len, f) != (size_t)page->header_len ||
        fwrite(page->body, 1, (size_t)page->body_len, f) != (size_t)page->body_len) return -1;
    return 0;
}
static int drainEncoder(FILE *out, vorbis_dsp_state *dsp, vorbis_block *block, ogg_stream_state *stream, bool *eos) {
    ogg_packet packet;
    ogg_page page;
    int result;
    while ((result = vorbis_analysis_blockout(dsp, block)) == 1) {
        if (interrupted || vorbis_analysis(block, NULL) != 0 || vorbis_bitrate_addblock(block) != 0) return -1;
        while (vorbis_bitrate_flushpacket(dsp, &packet) == 1) {
            if (ogg_stream_packetin(stream, &packet) != 0) return -1;
            while (ogg_stream_pageout(stream, &page) != 0) {
                if (writePage(out, &page) != 0) return -1;
                if (ogg_page_eos(&page)) *eos = true;
            }
        }
    }
    return result < 0 ? -1 : 0;
}
static int validate(const char *path, long rate, ogg_int64_t expected, vorbis_comment *comments) {
    OggVorbis_File vf;
    if (openVorbis(path, &vf, NULL) != 0) return -1;
    int status = -1;
    vorbis_info *vi = ov_info(&vf, 0);
    if (ov_streams(&vf) != 1 || !vi || vi->channels != 1 || vi->rate != rate || ov_pcm_total(&vf, -1) != expected) goto done;
    vorbis_comment *vc = ov_comment(&vf, 0);
    if (!vc || vc->comments != comments->comments) goto done;
    for (int i = 0; i < comments->comments; ++i) {
        if (vc->comment_lengths[i] != comments->comment_lengths[i] ||
            memcmp(vc->user_comments[i], comments->user_comments[i], (size_t)vc->comment_lengths[i]) != 0) goto done;
    }
    ogg_int64_t total = 0;
    long got = 0;
    int section;
    float **pcm;
    while (!interrupted && (got = ov_read_float(&vf, &pcm, 4096, &section)) > 0) total += got;
    if (!interrupted && got == 0 && total == expected) status = 0;
done:
    ov_clear(&vf);
    return status;
}
static bool sameSource(const struct stat *a, const struct stat *b) {
    return S_ISREG(b->st_mode) && a->st_dev == b->st_dev && a->st_ino == b->st_ino &&
        a->st_size == b->st_size && a->st_mtim.tv_sec == b->st_mtim.tv_sec &&
        a->st_mtim.tv_nsec == b->st_mtim.tv_nsec && a->st_ctim.tv_sec == b->st_ctim.tv_sec &&
        a->st_ctim.tv_nsec == b->st_ctim.tv_nsec;
}
/* A pending batch owns this reserved temporary suffix. No completed original is
 * removed when cleaning an interrupted conversion. Symlinks are never followed.
 */
static int removeStale(const char *temp) {
    struct stat st;
    if (lstat(temp, &st) != 0) return errno == ENOENT ? 0 : -1;
    if (!S_ISREG(st.st_mode)) return -1;
    return unlink(temp);
}
static int convert(const char *path, bool resume) {
    int status = -1;
    OggVorbis_File input;
    struct stat before, after;
    if (openVorbis(path, &input, &before) != 0) return -1;
    vorbis_info *source = ov_info(&input, 0);
    int channels = source ? source->channels : 0;
    long rate = source ? source->rate : 0;
    size_t length = strlen(path);
    char *temp = malloc(length + sizeof(tempSuffix));
    FILE *output = NULL;
    bool tempOwned = false, infoReady = false, commentsReady = false;
    bool dspReady = false, blockReady = false, streamReady = false;
    vorbis_info info;
    vorbis_comment comments;
    vorbis_dsp_state dsp;
    vorbis_block block;
    ogg_stream_state stream;
    if (!temp) goto done;
    memcpy(temp, path, length); memcpy(temp + length, tempSuffix, sizeof(tempSuffix));
    if (resume && removeStale(temp) != 0) goto done;
    if (ov_streams(&input) != 1 || channels < 1 || channels > 8 || rate <= 0) goto done;
    if (channels == 1) { status = 0; goto done; }
    ogg_int64_t expected = ov_pcm_total(&input, -1);
    if (expected <= 0) goto done;
    vorbis_comment *original = ov_comment(&input, 0);
    if (!original) goto done;
    vorbis_comment_init(&comments); commentsReady = true;
    size_t commentBytes = 0;
    for (int i = 0; i < original->comments; ++i) {
        int len = original->comment_lengths[i];
        if (len < 0 || (size_t)len > 1024 * 1024 - commentBytes ||
            memchr(original->user_comments[i], '\0', (size_t)len) != NULL) goto done;
        commentBytes += (size_t)len;
        vorbis_comment_add(&comments, original->user_comments[i]);
    }
    vorbis_info_init(&info); infoReady = true;
    /* Quality 3 VBR: compact music without changing playback rate or samples. */
    if (vorbis_encode_init_vbr(&info, 1, rate, 0.3f) != 0) goto done;
    if (vorbis_analysis_init(&dsp, &info) != 0) goto done;
    dspReady = true;
    if (vorbis_block_init(&dsp, &block) != 0) goto done;
    blockReady = true;
    if (ogg_stream_init(&stream, (int)(before.st_ino ^ before.st_size ^ 0x42534d31)) != 0) goto done;
    streamReady = true;
    int fd = open(temp, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW, 0600);
    if (fd < 0) goto done;
    tempOwned = true;
    output = fdopen(fd, "wb");
    if (!output) { close(fd); goto done; }
    ogg_packet headers[3];
    if (vorbis_analysis_headerout(&dsp, &comments, &headers[0], &headers[1], &headers[2]) != 0) goto done;
    for (int i = 0; i < 3; ++i) if (ogg_stream_packetin(&stream, &headers[i]) != 0) goto done;
    ogg_page page;
    while (ogg_stream_flush(&stream, &page) != 0) if (writePage(output, &page) != 0) goto done;
    ogg_int64_t decoded = 0;
    long got = 0;
    int section;
    float **pcm;
    bool eos = false;
    while (!interrupted && (got = ov_read_float(&input, &pcm, 1024, &section)) > 0) {
        if (section != 0) goto done;
        float **mono = vorbis_analysis_buffer(&dsp, (int)got);
        if (!mono) goto done;
        float scale = 1.0f / (float)channels;
        for (long i = 0; i < got; ++i) {
            float sum = 0;
            for (int c = 0; c < channels; ++c) sum += pcm[c][i];
            mono[0][i] = sum * scale;
        }
        decoded += got;
        if (vorbis_analysis_wrote(&dsp, (int)got) != 0 || drainEncoder(output, &dsp, &block, &stream, &eos) != 0) goto done;
    }
    if (interrupted || got < 0 || decoded != expected || vorbis_analysis_wrote(&dsp, 0) != 0 ||
        drainEncoder(output, &dsp, &block, &stream, &eos) != 0) goto done;
    while (ogg_stream_flush(&stream, &page) != 0) {
        if (writePage(output, &page) != 0) goto done;
        if (ogg_page_eos(&page)) eos = true;
    }
    if (!eos || fflush(output) != 0 || fchmod(fileno(output), before.st_mode & 0777) != 0) goto done;
    struct timespec times[2] = { before.st_atim, before.st_mtim };
    if (futimens(fileno(output), times) != 0 || fsync(fileno(output)) != 0) goto done;
    if (fclose(output) != 0) { output = NULL; goto done; }
    output = NULL;
    if (validate(temp, rate, expected, &comments) != 0 || interrupted ||
        lstat(path, &after) != 0 || !sameSource(&before, &after)) goto done;
    if (rename(temp, path) != 0) goto done;
    tempOwned = false;
    /* Make the replacement durable before marking the batch complete. */
    char *slash = strrchr(temp, '/');
    if (slash) {
        *slash = '\0';
        int dir = open(temp, O_RDONLY | O_DIRECTORY | O_NOFOLLOW);
        if (dir >= 0) { (void)fsync(dir); close(dir); }
    }
    status = 1;
done:
    if (output) fclose(output);
    if (tempOwned) unlink(temp);
    if (streamReady) ogg_stream_clear(&stream);
    if (blockReady) vorbis_block_clear(&block);
    if (dspReady) vorbis_dsp_clear(&dsp);
    if (commentsReady) vorbis_comment_clear(&comments);
    if (infoReady) vorbis_info_clear(&info);
    free(temp);
    ov_clear(&input);
    return status;
}
static int stateWrite(int fd, const char *text) {
    size_t n = strlen(text);
    return lseek(fd, 0, SEEK_SET) < 0 || write(fd, text, n) != (ssize_t)n ||
        ftruncate(fd, (off_t)n) != 0 || fsync(fd) != 0 ? -1 : 0;
}
int main(int argc, char **argv) {
    const char *directory = NULL;
    for (int i = 1; i < argc; ++i) {
        if (!strcmp(argv[i], "--quiet")) quiet = true;
        else if (!directory) directory = argv[i];
        else { fprintf(stderr, "Usage: %s [--quiet] GAME_DIRECTORY\n", argv[0]); return 2; }
    }
    if (!directory) { fprintf(stderr, "Usage: %s [--quiet] GAME_DIRECTORY\n", argv[0]); return 2; }
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa)); sa.sa_handler = onSignal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, NULL); sigaction(SIGTERM, &sa, NULL); sigaction(SIGXFSZ, &sa, NULL);
    char *root = realpath(directory, NULL);
    if (!root) { note("cannot open game directory"); return 1; }
    Files files = {0};
    int exitCode = 1, state = -1;
    if (collect(&files, root, 0) != 0) { note("cannot list game audio"); goto done; }
    if (files.count == 0) { exitCode = 0; goto done; }
    qsort(files.paths, files.count, sizeof(*files.paths), comparePaths);
    char *statePath = join(root, ".butterscotch-mono.state");
    if (!statePath) goto done;
    state = open(statePath, O_RDWR | O_CREAT | O_NOFOLLOW, 0600);
    free(statePath);
    struct stat stateStat;
    if (state < 0 || fstat(state, &stateStat) != 0 || !S_ISREG(stateStat.st_mode) || flock(state, LOCK_EX) != 0) {
        note("cannot lock audio preparation state"); goto done;
    }
    char saved[8] = {0};
    ssize_t n = read(state, saved, sizeof(saved) - 1);
    bool pending = n == 7 && !memcmp(saved, "pending", 7);
    int first = probe(files.paths[0]);
    if (!pending && first == 1) {
        note("first Ogg is mono; leaving all audio unchanged"); exitCode = 0; goto done;
    }
    if (!pending && first < 1) { note("first Ogg is not a supported Vorbis stream; leaving originals unchanged"); goto done; }
    if (stateWrite(state, "pending\n") != 0) { note("cannot save preparation state"); goto done; }
    note("%s %zu Ogg files in place; preserving sample rates and loop tags", pending ? "resuming" : "preparing", files.count);
    size_t changed = 0, errors = 0;
    /* Convert the gate file last. A power cut cannot make an unfinished batch
     * look complete merely because its first file has become mono already. */
    for (size_t step = 0; step < files.count && !interrupted; ++step) {
        size_t index = (step + 1) % files.count;
        if (index == 0 && errors) break;
        int result = convert(files.paths[index], pending);
        if (result < 0) { ++errors; note("kept original after conversion failure: %s", files.paths[index]); }
        else if (result > 0) ++changed;
        if (!quiet && result > 0) note("prepared %zu/%zu: %s", step + 1, files.count, files.paths[index]);
    }
    if (!errors && !interrupted && stateWrite(state, "ready\n") == 0) exitCode = 0;
    note("converted=%zu errors=%zu%s", changed, errors, interrupted ? " interrupted (will resume)" : "");
done:
    if (state >= 0) close(state);
    for (size_t i = 0; i < files.count; ++i) free(files.paths[i]);
    free(files.paths); free(root);
    return interrupted ? 128 + interrupted : exitCode;
}
