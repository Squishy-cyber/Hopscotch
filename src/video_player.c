#include "video_player.h"
#include "video_decoder.h"
#include "runner.h"
#include "gml_array.h"
#include "stb_ds.h"
#include "utils.h"
#include "log.h"
#include <stdlib.h>
#include <math.h>
#ifdef BS_FFMPEG_VIDEO
#include "ma_audio_system.h"
#include "gl_legacy/gles1_surface_geometry.h"
#include <libavutil/log.h>
typedef struct {
    ma_data_source_base base;
    BSVideoDecoder* decoder;
} VideoAudio;
typedef struct BSVideo {
    BSVideoDecoder* decoder;
    uint8_t* rgba;
    int surface,width,height;
    float volume;
    bool dirty,failed,startSent,endSent,audioReady,sourceReady;
    VideoAudio source;
    ma_sound sound;
} BSVideo;
static ma_result videoAudioRead(ma_data_source* source,void* out,ma_uint64 count,ma_uint64* read) {
    VideoAudio* a=source;
    if(count>UINT32_MAX)return MA_INVALID_ARGS;
    BSVideoDecoder_readAudio(a->decoder,out,(unsigned)count);
    if(read)*read=count;
    return MA_SUCCESS;
}
static ma_result videoAudioFormat(ma_data_source* source,ma_format* format,ma_uint32* channels,ma_uint32* rate,ma_channel* map,size_t cap) {
    (void)source;
    if(format)*format=ma_format_f32;
    if(channels)*channels=2;
    if(rate)*rate=32000;
    if(map && cap>=2){map[0]=MA_CHANNEL_FRONT_LEFT;map[1]=MA_CHANNEL_FRONT_RIGHT;}
    return MA_SUCCESS;
}
static ma_data_source_vtable audioVtable={.onRead=videoAudioRead,.onGetDataFormat=videoAudioFormat};
static void dispatchVideo(Runner* r,const char* type) {
    DsMapEntry* map=NULL;arrput(r->dsMapPool,map);int id=arrlen(r->dsMapPool)-1;
    shput(r->dsMapPool[id],safeStrdup("type"),RValue_makeOwnedString(safeStrdup(type)));
    int previous=r->asyncLoadMapId;r->asyncLoadMapId=id;
    /* GameMaker's Async Social event, including obj_ch3_couch_video_Other_70. */
    Runner_executeEventForAll(r,EVENT_OTHER,70);
    map=r->dsMapPool[id];
    if(map){for(int i=0;i<shlen(map);++i){free(map[i].key);RValue_free(&map[i].value);}shfree(map);r->dsMapPool[id]=NULL;}
    r->asyncLoadMapId=previous;
}
void BSVideo_close(Runner* r) {
    BSVideo* v=r->video;if(!v)return;r->video=NULL;
    /* Unhook from the live mixer before the decoder/PCM storage is released. */
    if(v->audioReady)ma_sound_uninit(&v->sound);
    if(v->sourceReady)ma_data_source_uninit(&v->source.base);
    BSVideoDecoder_close(v->decoder);
    if(v->surface>=0 && r->renderer->vtable->surfaceExists(r->renderer,v->surface)) {
        r->renderer->vtable->flush(r->renderer);
        r->renderer->vtable->surfaceFree(r->renderer,v->surface);
    }
    free(v->rgba);free(v);
}
void BSVideo_update(Runner* r) {
    BSVideo* v=r->video;if(!v)return;
    bool start=false,end=false;
    if(v->failed)end=!v->endSent;
    else if(BSVideoDecoder_pump(v->decoder,v->rgba,&start,&end))v->dirty=true;
    if(start && !v->startSent) {
        v->startSent=true;
        if(v->audioReady)ma_sound_start(&v->sound);
        logInfo("VIDEO: start\n");dispatchVideo(r,"video_start");
        if(r->video!=v)return; // callback may close or replace the video
    }
    if(end && !v->endSent){v->endSent=true;logInfo("VIDEO: end\n");dispatchVideo(r,"video_end");}
}
static RValue videoOpen(VMContext* ctx,RValue* args,int32_t count) {
    Runner* r=ctx->runner;BSVideo_close(r);
    BSVideo* v=calloc(1,sizeof(*v));if(!v)return RValue_makeUndefined();
    v->surface=-1;v->volume=1;r->video=v;
    char* relative=count>0?RValue_toString(args[0]):NULL;
    char* path=relative?r->fileSystem->vtable->resolvePath(r->fileSystem,relative):NULL;
    av_log_set_level(logIsQuiet()?AV_LOG_QUIET:AV_LOG_ERROR);
    int width=0,height=0;
    if(!path || !r->renderer->vtable->surfaceUploadSize || !r->renderer->vtable->surfaceUploadRGBA)goto fail;
    v->decoder=BSVideoDecoder_open(path,&width,&height);if(!v->decoder)goto fail;
    int logicalW=width,logicalH=height;
    DataWin* dw=ctx->dataWin;
    int nativeW=(int)dw->gen8.defaultWindowWidth,nativeH=(int)dw->gen8.defaultWindowHeight;
    bool deltarune=gles1SurfaceDeltaruneTitle(dw->gen8.fileName) || gles1SurfaceDeltaruneTitle(dw->gen8.name) || gles1SurfaceDeltaruneTitle(dw->gen8.displayName);
    /* Chapter 3 draws its fullscreen intro at 0,0 without stretching. A
     * preprocessed 320x240 asset must still occupy its original 640x480 GML
     * canvas. Changing movie resolution must not shrink that canvas. */
    if(deltarune && r->fixedRenderWidth>0 && r->fixedRenderHeight>0 && nativeW>=width && nativeH>=height &&
       (int64_t)nativeW*height==(int64_t)nativeH*width) {logicalW=nativeW;logicalH=nativeH;}
    if(r->renderer->vtable->createVideoSurface)
        v->surface=r->renderer->vtable->createVideoSurface(r->renderer,logicalW,logicalH,r->fixedRenderWidth,r->fixedRenderHeight);
    else v->surface=r->renderer->vtable->createSurface(r->renderer,logicalW,logicalH);
    if(v->surface<0 || !r->renderer->vtable->surfaceUploadSize(r->renderer,v->surface,&v->width,&v->height))goto fail;
    v->rgba=calloc((size_t)v->width*v->height,4);if(!v->rgba)goto fail;
    v->source.decoder=v->decoder;
    ma_data_source_config config=ma_data_source_config_init();config.vtable=&audioVtable;
    if(r->audioSystem && ma_engine_get_sample_rate(&((MaAudioSystem*)r->audioSystem)->engine)>0 &&
       ma_data_source_init(&config,&v->source.base)==MA_SUCCESS) {
        v->sourceReady=true;
        v->audioReady=ma_sound_init_from_data_source(&((MaAudioSystem*)r->audioSystem)->engine,&v->source,
            MA_SOUND_FLAG_NO_PITCH|MA_SOUND_FLAG_NO_SPATIALIZATION,NULL,&v->sound)==MA_SUCCESS;
    }
    if(!BSVideoDecoder_start(v->decoder,v->width,v->height,v->audioReady))goto fail;
    logInfo("VIDEO: open %s logical=%dx%d pixels=%dx%d duration_ms=%.0f audio=%u\n",relative,logicalW,logicalH,v->width,v->height,BSVideoDecoder_duration(v->decoder),v->audioReady);
    free(path);free(relative);return RValue_makeUndefined();
fail:
    logWarn("VIDEO: cannot open %s; completing the video event\n",relative?relative:"(no path)");
    free(path);free(relative);BSVideo_close(r);
    v=calloc(1,sizeof(*v));if(v){v->surface=-1;v->failed=true;v->volume=1;r->video=v;}
    return RValue_makeUndefined();
}
static RValue videoClose(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo_close(c->runner);return RValue_makeUndefined();}
static RValue videoDraw(VMContext* c,RValue* a,int32_t n) {
    (void)a;(void)n;BSVideo* v=c->runner->video;int status=-1,surface=-1;
    if(v && !v->failed && v->startSent) {
        status=v->endSent?-2:0;
        if(v->dirty && c->runner->renderer->vtable->surfaceUploadRGBA(c->runner->renderer,v->surface,v->rgba,v->width,v->height))v->dirty=false;
        if(!v->dirty)surface=v->surface;else status=-1;
    }
    GMLArray* out=GMLArray_create(c->dataWin->gen8.wadVersion,2);
    *GMLArray_slot(out,0)=RValue_makeReal(status);*GMLArray_slot(out,1)=RValue_makeReal(surface);
    return RValue_makeArray(out);
}
static RValue videoStatus(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo* v=c->runner->video;return RValue_makeReal(v?BSVideoDecoder_status(v->decoder):0);}
static RValue videoFormat(VMContext* c,RValue* a,int32_t n){(void)c;(void)a;(void)n;return RValue_makeReal(0);}
static RValue videoDuration(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo* v=c->runner->video;return RValue_makeReal(v?BSVideoDecoder_duration(v->decoder):0);}
static RValue videoPosition(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo* v=c->runner->video;return RValue_makeReal(v?BSVideoDecoder_position(v->decoder):0);}
static RValue videoPause(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo* v=c->runner->video;if(v){BSVideoDecoder_pause(v->decoder,true);if(v->audioReady)ma_sound_stop(&v->sound);}return RValue_makeUndefined();}
static RValue videoResume(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo* v=c->runner->video;if(v){BSVideoDecoder_pause(v->decoder,false);if(v->audioReady && v->startSent)ma_sound_start(&v->sound);}return RValue_makeUndefined();}
static RValue videoSeek(VMContext* c,RValue* a,int32_t n){BSVideo* v=c->runner->video;if(v && n>0){v->endSent=false;BSVideoDecoder_seek(v->decoder,RValue_toReal(a[0]));}return RValue_makeUndefined();}
static RValue videoLoop(VMContext* c,RValue* a,int32_t n){BSVideo* v=c->runner->video;if(v && n>0)BSVideoDecoder_loop(v->decoder,RValue_toReal(a[0])!=0);return RValue_makeUndefined();}
static RValue videoIsLooping(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo* v=c->runner->video;return RValue_makeBool(v && BSVideoDecoder_isLooping(v->decoder));}
static RValue videoVolume(VMContext* c,RValue* a,int32_t n){BSVideo* v=c->runner->video;if(v && n>0){double gain=RValue_toReal(a[0]);if(isfinite(gain)){v->volume=fmax(0,fmin(1,gain));if(v->audioReady)ma_sound_set_volume(&v->sound,v->volume);}}return RValue_makeUndefined();}
static RValue videoGetVolume(VMContext* c,RValue* a,int32_t n){(void)a;(void)n;BSVideo* v=c->runner->video;return RValue_makeReal(v?v->volume:0);}
void BSVideo_registerBuiltins(VMContext* c) {
    VM_registerBuiltin(c,"video_open",videoOpen);VM_registerBuiltin(c,"video_close",videoClose);
    VM_registerBuiltin(c,"video_draw",videoDraw);VM_registerBuiltin(c,"video_get_format",videoFormat);
    VM_registerBuiltin(c,"video_get_status",videoStatus);VM_registerBuiltin(c,"video_get_duration",videoDuration);
    VM_registerBuiltin(c,"video_get_position",videoPosition);VM_registerBuiltin(c,"video_pause",videoPause);
    VM_registerBuiltin(c,"video_resume",videoResume);VM_registerBuiltin(c,"video_seek_to",videoSeek);
    VM_registerBuiltin(c,"video_enable_loop",videoLoop);VM_registerBuiltin(c,"video_is_looping",videoIsLooping);
    VM_registerBuiltin(c,"video_set_volume",videoVolume);VM_registerBuiltin(c,"video_get_volume",videoGetVolume);
}
#else
void BSVideo_registerBuiltins(VMContext* c){(void)c;}
void BSVideo_update(Runner* r){(void)r;}
void BSVideo_close(Runner* r){(void)r;}
#endif
