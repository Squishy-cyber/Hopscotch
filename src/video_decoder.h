#ifndef BS_VIDEO_DECODER_H
#define BS_VIDEO_DECODER_H
#include <stdbool.h>
#include <stdint.h>
typedef struct BSVideoDecoder BSVideoDecoder;
enum { BS_VIDEO_CLOSED=0, BS_VIDEO_PREPARING=1, BS_VIDEO_PLAYING=2, BS_VIDEO_PAUSED=3 };
BSVideoDecoder* BSVideoDecoder_open(const char* path, int* width, int* height);
bool BSVideoDecoder_start(BSVideoDecoder* v, int width, int height, bool audio);
void BSVideoDecoder_close(BSVideoDecoder* v);
bool BSVideoDecoder_pump(BSVideoDecoder* v, uint8_t* rgba, bool* started, bool* ended);
int BSVideoDecoder_status(BSVideoDecoder* v);
double BSVideoDecoder_position(BSVideoDecoder* v);
double BSVideoDecoder_duration(BSVideoDecoder* v);
void BSVideoDecoder_pause(BSVideoDecoder* v, bool pause);
void BSVideoDecoder_seek(BSVideoDecoder* v, double milliseconds);
void BSVideoDecoder_loop(BSVideoDecoder* v, bool loop);
bool BSVideoDecoder_isLooping(BSVideoDecoder* v);
void BSVideoDecoder_readAudio(BSVideoDecoder* v, float* stereo, unsigned frames);
#endif
