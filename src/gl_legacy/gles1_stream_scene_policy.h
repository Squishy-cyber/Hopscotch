#ifndef BS_GLES1_STREAM_SCENE_POLICY_H
#define BS_GLES1_STREAM_SCENE_POLICY_H
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

enum { GLES1_STREAM_SCENE_REQUIRED=3,GLES1_STREAM_SCENE_OBJECTS=4 };
typedef struct {bool checked;int32_t objects[GLES1_STREAM_SCENE_OBJECTS];} GLES1StreamScenePolicy;
static void gles1StreamSceneInit(GLES1StreamScenePolicy* policy) {
    policy->checked=true;
    for(unsigned i=0;i<GLES1_STREAM_SCENE_OBJECTS;++i)policy->objects[i]=-1;
}
static void gles1StreamSceneObserve(GLES1StreamScenePolicy* policy,int32_t index,const char* name) {
    static const char* const names[GLES1_STREAM_SCENE_OBJECTS]={
        "obj_hotlandsign","obj_true_lavawaver","obj_true_antiwaver","obj_hotlandparalava"};
    if(name)for(unsigned i=0;i<GLES1_STREAM_SCENE_OBJECTS;++i)
        if(!strcmp(name,names[i]))policy->objects[i]=index;
}
static bool gles1StreamSceneKnown(const GLES1StreamScenePolicy* policy) {
    if(!policy->checked)return false;
    for(unsigned i=0;i<GLES1_STREAM_SCENE_REQUIRED;++i)if(policy->objects[i]<0)return false;
    return true;
}
#endif
