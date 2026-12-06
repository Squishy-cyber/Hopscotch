/* FFmpeg decoding/scaling follows Retroleap's player-external player.c.
 * No SDL modes, device ownership, rendering or VM calls occur on this thread. */
#include "video_decoder.h"
#ifdef BS_FFMPEG_VIDEO
#include <libavformat/avformat.h>
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libswscale/swscale.h>
#include <libswresample/swresample.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#define VIDEO_QUEUE 4
#define AUDIO_RATE 32000
#define AUDIO_FRAMES 32000
struct BSVideoDecoder {
    AVFormatContext* format;
    AVCodecContext *video, *audio;
    AVFrame *vf, *af;
    AVPacket* packet;
    struct SwsContext* scale;
    struct SwrContext* resample;
    int vi, ai, width, height, stop;
    pthread_t thread;
    pthread_mutex_t mutex;
    pthread_cond_t condition;
    bool threadLive, audioEnabled, playing, paused, ended, eof, failed, loop;
    double duration, origin, base, seek, dropUntil, lastFrame, frameTime;
    double positionFloor; // monotonic within one seek/loop interval
    uint8_t* frames[VIDEO_QUEUE];
    double pts[VIDEO_QUEUE];
    unsigned head, count, audioHead, audioCount;
    float pcm[AUDIO_FRAMES*2];
    float audioScratch[8192*2];
};
static double nowSeconds(void) {
    struct timespec t;clock_gettime(CLOCK_MONOTONIC,&t);
    return t.tv_sec+t.tv_nsec/1000000000.0;
}
static bool stopping(BSVideoDecoder* v) {return __atomic_load_n(&v->stop,__ATOMIC_RELAXED)!=0;}
static void waitLocked(BSVideoDecoder* v) {
    struct timespec t;clock_gettime(CLOCK_REALTIME,&t);t.tv_nsec+=20000000;
    if(t.tv_nsec>=1000000000){++t.tv_sec;t.tv_nsec-=1000000000;}
    pthread_cond_timedwait(&v->condition,&v->mutex,&t);
}
static double positionLocked(BSVideoDecoder* v) {
    double p=v->base;
    if(v->playing && !v->paused && !v->ended)p+=fmax(0,nowSeconds()-v->origin);
    if(p<0)p=0;
    if(v->duration>0 && p>v->duration)p=v->duration;
    if(p<v->positionFloor)p=v->positionFloor;
    else v->positionFloor=p;
    return p;
}
static int interruptRead(void* p) {return stopping(p);}
static AVCodecContext* openCodec(AVFormatContext* f,int stream) {
    if(stream<0)return NULL;
    AVCodecParameters* p=f->streams[stream]->codecpar;
    const AVCodec* codec=avcodec_find_decoder(p->codec_id);
    if(!codec)return NULL;
    AVCodecContext* c=avcodec_alloc_context3(codec);
    if(!c)return NULL;
    c->thread_count=1;c->max_pixels=4096*4096;
    if(avcodec_parameters_to_context(c,p)<0 || avcodec_open2(c,codec,NULL)<0){avcodec_free_context(&c);return NULL;}
    return c;
}
static double framePTS(BSVideoDecoder* v,AVFrame* f,int stream) {
    AVStream* s=v->format->streams[stream];
    int64_t start=s->start_time==AV_NOPTS_VALUE?0:s->start_time;
    if(f->best_effort_timestamp==AV_NOPTS_VALUE)return v->lastFrame+v->frameTime;
    return (f->best_effort_timestamp-start)*av_q2d(s->time_base);
}
static bool queueVideo(BSVideoDecoder* v) {
    double pts=framePTS(v,v->vf,v->vi);
    if(pts+0.002<v->dropUntil)return true;
    pthread_mutex_lock(&v->mutex);
    while(!stopping(v) && v->seek<0 && v->count==VIDEO_QUEUE)waitLocked(v);
    if(stopping(v) || v->seek>=0){pthread_mutex_unlock(&v->mutex);return false;}
    unsigned slot=(v->head+v->count)%VIDEO_QUEUE;
    pthread_mutex_unlock(&v->mutex);
    /* The unused tail slot belongs to this sole producer until publication. */
    v->scale=sws_getCachedContext(v->scale,v->vf->width,v->vf->height,v->vf->format,
        v->width,v->height,AV_PIX_FMT_RGBA,SWS_FAST_BILINEAR,NULL,NULL,NULL);
    if(!v->scale)return false;
    uint8_t* dst[]={v->frames[slot]};int stride[]={v->width*4};
    if(sws_scale(v->scale,(const uint8_t*const*)v->vf->data,v->vf->linesize,0,v->vf->height,dst,stride)!=v->height)return false;
    pthread_mutex_lock(&v->mutex);
    if(v->seek<0 && !stopping(v)){v->pts[slot]=pts;++v->count;v->lastFrame=pts;}
    pthread_mutex_unlock(&v->mutex);
    return true;
}
static bool queueAudio(BSVideoDecoder* v) {
    if(!v->audioEnabled)return true;
    double pts=framePTS(v,v->af,v->ai);
    uint8_t* out[]={(uint8_t*)v->audioScratch};
    int n=swr_convert(v->resample,out,8192,(const uint8_t**)v->af->extended_data,v->af->nb_samples);
    if(n<0)return false;
    int skip=pts<v->dropUntil?(int)((v->dropUntil-pts)*AUDIO_RATE):0;
    if(skip>n)skip=n;
    for(int used=skip;used<n;) {
        pthread_mutex_lock(&v->mutex);
        while(!stopping(v) && v->seek<0 && v->audioCount==AUDIO_FRAMES)waitLocked(v);
        if(stopping(v) || v->seek>=0){pthread_mutex_unlock(&v->mutex);return false;}
        unsigned at=(v->audioHead+v->audioCount)%AUDIO_FRAMES;
        unsigned take=AUDIO_FRAMES-v->audioCount;
        if(take>AUDIO_FRAMES-at)take=AUDIO_FRAMES-at;
        if(take>(unsigned)(n-used))take=(unsigned)(n-used);
        memcpy(v->pcm+at*2,v->audioScratch+used*2,take*2*sizeof(float));
        v->audioCount+=take;used+=(int)take;
        pthread_mutex_unlock(&v->mutex);
    }
    return true;
}
static bool drain(BSVideoDecoder* v,AVCodecContext* c,AVFrame* frame,bool video) {
    int result;
    while((result=avcodec_receive_frame(c,frame))>=0) {
        bool ok=video?queueVideo(v):queueAudio(v);
        av_frame_unref(frame);
        if(!ok)return false;
    }
    return result==AVERROR(EAGAIN) || result==AVERROR_EOF;
}
static bool sendPacket(BSVideoDecoder* v,AVCodecContext* c,AVFrame* frame,bool video,AVPacket* p) {
    int r=avcodec_send_packet(c,p);
    if(r==AVERROR(EAGAIN)) {
        if(!drain(v,c,frame,video))return false;
        r=avcodec_send_packet(c,p);
    }
    if(r<0 && r!=AVERROR_EOF)return false;
    return drain(v,c,frame,video);
}
static void* decodeThread(void* context) {
    BSVideoDecoder* v=context;
    while(!stopping(v)) {
        pthread_mutex_lock(&v->mutex);
        double seek=v->seek;
        if(seek>=0){v->seek=-1;v->head=v->count=v->audioHead=v->audioCount=0;v->eof=false;v->dropUntil=seek;}
        bool eof=v->eof;
        pthread_mutex_unlock(&v->mutex);
        if(seek>=0) {
            int64_t start=v->format->start_time==AV_NOPTS_VALUE?0:v->format->start_time;
            if(av_seek_frame(v->format,-1,(int64_t)(seek*AV_TIME_BASE)+start,AVSEEK_FLAG_BACKWARD)<0)break;
            avcodec_flush_buffers(v->video);
            if(v->audio)avcodec_flush_buffers(v->audio);
            if(v->resample){swr_close(v->resample);if(swr_init(v->resample)<0)break;}
            continue;
        }
        if(eof){pthread_mutex_lock(&v->mutex);if(v->seek<0 && !stopping(v))waitLocked(v);pthread_mutex_unlock(&v->mutex);continue;}
        int r=av_read_frame(v->format,v->packet);
        if(r<0) {
            if(r!=AVERROR_EOF)break;
            bool ok=sendPacket(v,v->video,v->vf,true,NULL);
            if(ok && v->audioEnabled)ok=sendPacket(v,v->audio,v->af,false,NULL);
            pthread_mutex_lock(&v->mutex);
            if(v->seek<0){v->eof=true;if(!ok)v->failed=true;}
            pthread_mutex_unlock(&v->mutex);
            continue;
        }
        bool ok=true;
        if(v->packet->stream_index==v->vi)ok=sendPacket(v,v->video,v->vf,true,v->packet);
        else if(v->packet->stream_index==v->ai && v->audioEnabled)ok=sendPacket(v,v->audio,v->af,false,v->packet);
        av_packet_unref(v->packet);
        if(!ok){pthread_mutex_lock(&v->mutex);bool control=v->seek>=0;pthread_mutex_unlock(&v->mutex);if(!control && !stopping(v))break;}
    }
    if(!stopping(v)){pthread_mutex_lock(&v->mutex);v->failed=true;v->eof=true;pthread_mutex_unlock(&v->mutex);}
    return NULL;
}
BSVideoDecoder* BSVideoDecoder_open(const char* path,int* width,int* height) {
    if(!path || !*path)return NULL;
    BSVideoDecoder* v=calloc(1,sizeof(*v));if(!v)return NULL;
    pthread_mutex_init(&v->mutex,NULL);pthread_cond_init(&v->condition,NULL);
    v->vi=v->ai=-1;v->seek=-1;v->lastFrame=-1;
    v->format=avformat_alloc_context();if(!v->format)goto fail;
    v->format->interrupt_callback=(AVIOInterruptCB){interruptRead,v};
    AVDictionary* opts=NULL;av_dict_set(&opts,"protocol_whitelist","file",0);
    int result=avformat_open_input(&v->format,path,NULL,&opts);av_dict_free(&opts);
    if(result<0 || avformat_find_stream_info(v->format,NULL)<0)goto fail;
    v->vi=av_find_best_stream(v->format,AVMEDIA_TYPE_VIDEO,-1,-1,NULL,0);
    v->ai=av_find_best_stream(v->format,AVMEDIA_TYPE_AUDIO,-1,-1,NULL,0);
    v->video=openCodec(v->format,v->vi);if(!v->video)goto fail;
    if(v->video->width<=0 || v->video->height<=0 || v->video->width>4096 || v->video->height>4096)goto fail;
    v->audio=openCodec(v->format,v->ai);
    v->vf=av_frame_alloc();v->af=av_frame_alloc();v->packet=av_packet_alloc();
    if(!v->vf || !v->af || !v->packet)goto fail;
    v->duration=v->format->duration>0?v->format->duration/(double)AV_TIME_BASE:0;
    if(!v->duration){AVStream* s=v->format->streams[v->vi];if(s->duration>0)v->duration=s->duration*av_q2d(s->time_base);}
    AVRational fps=av_guess_frame_rate(v->format,v->format->streams[v->vi],NULL);
    v->frameTime=fps.num>0 && fps.den>0?av_q2d(av_inv_q(fps)):1.0/30;
    *width=v->video->width;*height=v->video->height;return v;
fail:BSVideoDecoder_close(v);return NULL;
}
bool BSVideoDecoder_start(BSVideoDecoder* v,int width,int height,bool audio) {
    if(!v || v->threadLive || width<=0 || height<=0 || (uint64_t)width*height>1048576)return false;
    v->width=width;v->height=height;
    for(unsigned i=0;i<VIDEO_QUEUE;++i){v->frames[i]=malloc((size_t)width*height*4);if(!v->frames[i])return false;}
    if(audio && v->audio) {
        int64_t layout=v->audio->channel_layout?(int64_t)v->audio->channel_layout:av_get_default_channel_layout(v->audio->channels);
        v->resample=swr_alloc_set_opts(NULL,AV_CH_LAYOUT_STEREO,AV_SAMPLE_FMT_FLT,AUDIO_RATE,layout,v->audio->sample_fmt,v->audio->sample_rate,0,NULL);
        if(v->resample && swr_init(v->resample)>=0)v->audioEnabled=true;
    }
    if(pthread_create(&v->thread,NULL,decodeThread,v)!=0)return false;
    v->threadLive=true;return true;
}
void BSVideoDecoder_close(BSVideoDecoder* v) {
    if(!v)return;
    __atomic_store_n(&v->stop,1,__ATOMIC_RELAXED);
    pthread_mutex_lock(&v->mutex);pthread_cond_broadcast(&v->condition);pthread_mutex_unlock(&v->mutex);
    if(v->threadLive)pthread_join(v->thread,NULL);
    for(unsigned i=0;i<VIDEO_QUEUE;++i)free(v->frames[i]);
    sws_freeContext(v->scale);swr_free(&v->resample);
    av_packet_free(&v->packet);av_frame_free(&v->vf);av_frame_free(&v->af);
    avcodec_free_context(&v->video);avcodec_free_context(&v->audio);avformat_close_input(&v->format);
    pthread_cond_destroy(&v->condition);pthread_mutex_destroy(&v->mutex);free(v);
}
bool BSVideoDecoder_pump(BSVideoDecoder* v,uint8_t* rgba,bool* started,bool* ended) {
    *started=*ended=false;bool fresh=false;
    pthread_mutex_lock(&v->mutex);
    double position=positionLocked(v);
    while(v->seek<0 && v->count && !v->paused && (!v->playing || v->pts[v->head]<=position+0.001)) {
        memcpy(rgba,v->frames[v->head],(size_t)v->width*v->height*4);
        v->head=(v->head+1)%VIDEO_QUEUE;--v->count;fresh=true;
        if(!v->playing){v->playing=true;v->origin=nowSeconds();*started=true;position=v->base;}
    }
    double end=v->duration>0?v->duration:v->lastFrame+v->frameTime;
    if(v->eof && !v->count && !v->ended && !v->paused && (v->failed || position>=end)) {
        if(v->loop && !v->failed){v->seek=0;v->base=0;v->positionFloor=0;v->origin=nowSeconds();v->audioHead=v->audioCount=0;}
        else {v->base=end;v->ended=true;*ended=true;}
    }
    pthread_cond_broadcast(&v->condition);pthread_mutex_unlock(&v->mutex);return fresh;
}
int BSVideoDecoder_status(BSVideoDecoder* v) {
    if(!v)return BS_VIDEO_CLOSED;
    pthread_mutex_lock(&v->mutex);
    int s=v->ended?BS_VIDEO_CLOSED:v->paused?BS_VIDEO_PAUSED:v->playing?BS_VIDEO_PLAYING:BS_VIDEO_PREPARING;
    pthread_mutex_unlock(&v->mutex);return s;
}
double BSVideoDecoder_position(BSVideoDecoder* v) {if(!v)return 0;pthread_mutex_lock(&v->mutex);double p=positionLocked(v)*1000;pthread_mutex_unlock(&v->mutex);return p;}
double BSVideoDecoder_duration(BSVideoDecoder* v) {return v?v->duration*1000:0;}
void BSVideoDecoder_pause(BSVideoDecoder* v,bool pause) {if(!v)return;pthread_mutex_lock(&v->mutex);v->base=positionLocked(v);v->origin=nowSeconds();v->paused=pause;pthread_cond_broadcast(&v->condition);pthread_mutex_unlock(&v->mutex);}
void BSVideoDecoder_seek(BSVideoDecoder* v,double ms) {
    if(!v || !isfinite(ms))return;
    double seconds=fmax(0,ms/1000);if(v->duration>0)seconds=fmin(seconds,v->duration);
    pthread_mutex_lock(&v->mutex);v->seek=seconds;v->base=seconds;v->positionFloor=seconds;v->origin=nowSeconds();v->ended=false;v->eof=false;
    v->head=v->count=v->audioHead=v->audioCount=0;pthread_cond_broadcast(&v->condition);pthread_mutex_unlock(&v->mutex);
}
void BSVideoDecoder_loop(BSVideoDecoder* v,bool loop) {if(!v)return;pthread_mutex_lock(&v->mutex);v->loop=loop;pthread_mutex_unlock(&v->mutex);}
bool BSVideoDecoder_isLooping(BSVideoDecoder* v) {if(!v)return false;pthread_mutex_lock(&v->mutex);bool loop=v->loop;pthread_mutex_unlock(&v->mutex);return loop;}
void BSVideoDecoder_readAudio(BSVideoDecoder* v,float* stereo,unsigned frames) {
    memset(stereo,0,(size_t)frames*2*sizeof(float));if(!v)return;
    pthread_mutex_lock(&v->mutex);
    unsigned used=0;
    while(!v->paused && used<frames && v->audioCount) {
        unsigned take=v->audioCount;if(take>frames-used)take=frames-used;
        if(take>AUDIO_FRAMES-v->audioHead)take=AUDIO_FRAMES-v->audioHead;
        memcpy(stereo+used*2,v->pcm+v->audioHead*2,take*2*sizeof(float));
        v->audioHead=(v->audioHead+take)%AUDIO_FRAMES;v->audioCount-=take;used+=take;
    }
    /* Silence inserted for a late decoder is not media progress. Keep the
     * video/caption clock behind by the same amount, without rewinding it.
     * At EOF the finite tail must finish. A full future-video queue must
     * also keep progressing so this shared demux thread can reach later
     * audio packets rather than deadlocking on unusual interleaving. */
    if(used<frames && v->audioEnabled && v->playing && !v->paused && !v->ended &&
       !v->eof && v->count<VIDEO_QUEUE)v->origin+=(frames-used)/(double)AUDIO_RATE;
    pthread_cond_broadcast(&v->condition);pthread_mutex_unlock(&v->mutex);
}
#endif
