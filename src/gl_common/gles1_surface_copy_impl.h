/* Copies use independent source storage. No framebuffer readback is needed
 * unless source and destination are the same image. All caller state survives. */
static bool gles1CopyRect(GLuint texture,int tw,int th,GLuint dst,int dw,int dh,
                          float sx,float sy,float sourceW,float sourceH,int w,int h,int dx,int dy) {
    if(!texture || tw<=0 || th<=0 || dw<=0 || dh<=0 || w<=0 || h<=0)return false;
    GLLegacyGLES1_frameResource(texture,false);GLLegacyGLES1_flush();
    GLint oldFbo=GLCommon_getFramebufferBinding(),mode,binding,viewport[4],env;
    GLfloat color[4],uv[2];GLboolean mask[4];
    glGetIntegerv(GL_MATRIX_MODE,&mode);binding=GLLegacyGLES1_immediateState(color,uv);
    glGetIntegerv(GL_VIEWPORT,viewport);glGetBooleanv(GL_COLOR_WRITEMASK,mask);
    glGetTexEnviv(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,&env);
    const GLenum flags[]={GL_BLEND,GL_SCISSOR_TEST,GL_ALPHA_TEST,GL_DEPTH_TEST,GL_STENCIL_TEST,GL_CULL_FACE,GL_LIGHTING,GL_FOG,GL_COLOR_LOGIC_OP,GL_DITHER};
    GLboolean enabled[sizeof(flags)/sizeof(flags[0])];
    for(unsigned i=0;i<sizeof(flags)/sizeof(flags[0]);++i){enabled[i]=glIsEnabled(flags[i]);glDisable(flags[i]);}
    GLboolean texturing=glIsEnabled(GL_TEXTURE_2D);glEnable(GL_TEXTURE_2D);
    glBindTexture(GL_TEXTURE_2D,texture);
    const GLenum params[]={GL_TEXTURE_MIN_FILTER,GL_TEXTURE_MAG_FILTER,GL_TEXTURE_WRAP_S,GL_TEXTURE_WRAP_T};GLint old[4];
    for(unsigned i=0;i<4;++i){glGetTexParameteriv(GL_TEXTURE_2D,params[i],&old[i]);glTexParameteri(GL_TEXTURE_2D,params[i],i<2?GL_NEAREST:GL_CLAMP_TO_EDGE);}
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER,dst);glViewport(0,0,dw,dh);glColorMask(1,1,1,1);
    glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,GL_REPLACE);glColor4f(1,1,1,1);
    glMatrixMode(GL_PROJECTION);glPushMatrix();glLoadIdentity();glOrthof(0,dw,0,dh,-1,1);
    glMatrixMode(GL_MODELVIEW);glPushMatrix();glLoadIdentity();glMatrixMode(GL_TEXTURE);glPushMatrix();glLoadIdentity();
    float u0=(float)sx/tw,v0=(float)sy/th,u1=(sx+sourceW)/tw,v1=(sy+sourceH)/th;
    glBegin(GL_QUADS);
    glTexCoord2f(u0,v0);glVertex2f(dx,dy);glTexCoord2f(u1,v0);glVertex2f(dx+w,dy);
    glTexCoord2f(u1,v1);glVertex2f(dx+w,dy+h);glTexCoord2f(u0,v1);glVertex2f(dx,dy+h);glEnd();
    GLLegacyGLES1_flush();
    glMatrixMode(GL_TEXTURE);glPopMatrix();glMatrixMode(GL_MODELVIEW);glPopMatrix();glMatrixMode(GL_PROJECTION);glPopMatrix();
    for(unsigned i=0;i<4;++i)glTexParameteri(GL_TEXTURE_2D,params[i],old[i]);
    glBindTexture(GL_TEXTURE_2D,binding);glTexEnvi(GL_TEXTURE_ENV,GL_TEXTURE_ENV_MODE,env);
    glColor4f(color[0],color[1],color[2],color[3]);glTexCoord2f(uv[0],uv[1]);glColorMask(mask[0],mask[1],mask[2],mask[3]);
    for(unsigned i=0;i<sizeof(flags)/sizeof(flags[0]);++i)if(enabled[i])glEnable(flags[i]);
    if(!texturing)glDisable(GL_TEXTURE_2D);
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER,oldFbo);glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);glMatrixMode(mode);
    return true;
}
bool GLCommon_gles1CopyTextureScaled(GLuint texture,int tw,int th,GLuint dst,int dw,int dh,float sx,float sy,float sw,float sh,int w,int h,int dx,int dy) {
    return gles1CopyRect(texture,tw,th,dst,dw,dh,sx,sy,sw,sh,w,h,dx,dy);
}
bool GLCommon_gles1CopyTexture(GLuint texture,int tw,int th,GLuint dst,int dw,int dh,int sx,int sy,int w,int h,int dx,int dy) {
    return gles1CopyRect(texture,tw,th,dst,dw,dh,sx,sy,w,h,w,h,dx,dy);
}
/* Caller must validate logical crop bounds. Temporary FBOs never become game
 * surfaces. Do not publish incomplete texture storage as a usable sprite. */
GLuint GLCommon_gles1CaptureScaled(GLuint source,int sw,int sh,float x,float y,float sourceW,float sourceH,int w,int h,int* outW,int* outH) {
    GLint previous=GLCommon_getFramebufferBinding(),binding=GLLegacyGLES1_immediateState(NULL,NULL);
    // LF2000 framebuffer binding can replace the viewport with the padded
    // attachment extent. Save it before creating/binding any temporary FBO.
    GLint previousViewport[4];glGetIntegerv(GL_VIEWPORT,previousViewport);
    int tw=gles1NextPowerOfTwo(w),th=gles1NextPowerOfTwo(h);GLuint texture=0,fbo=0;
    GLLegacyGLES1_frameResource(source,false);GLLegacyGLES1_flush();
    for(unsigned i=0;i<16 && glGetError()!=GL_NO_ERROR;++i){}
    bool retried=false;const char* stage="storage";GLenum error=GL_NO_ERROR,status=0;
retry:
    glGenTextures(1,&texture);glBindTexture(GL_TEXTURE_2D,texture);
    glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA,tw,th,0,GL_RGBA,GL_UNSIGNED_SHORT_4_4_4_4,NULL);
    error=glGetError();if(!texture || error!=GL_NO_ERROR)goto fail;
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    stage="framebuffer name";glGenFramebuffers(1,&fbo);
    error=glGetError();if(!fbo || error!=GL_NO_ERROR)goto fail;
    stage="bind";if(!GLCommon_bindFramebufferChecked(GL_FRAMEBUFFER,fbo,&error))goto fail;
    stage="attachment";glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,texture,0);
    error=glGetError();if(!fbo || error!=GL_NO_ERROR)goto fail;
    stage="completeness";status=glCheckFramebufferStatus(GL_FRAMEBUFFER);if(status!=GL_FRAMEBUFFER_COMPLETE)goto fail;
    stage="copy";if(!gles1CopyRect(source,sw,sh,fbo,w,h,x,y,sourceW,sourceH,w,h,0,0))goto fail;
    error=glGetError();if(error!=GL_NO_ERROR)goto fail;
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER,previous);glDeleteFramebuffers(1,&fbo);glBindTexture(GL_TEXTURE_2D,binding);
    glViewport(previousViewport[0],previousViewport[1],previousViewport[2],previousViewport[3]);
    GLLegacyGLES1_trackTextureStorage(texture,(uint64_t)(unsigned)tw*(unsigned)th*2);
    *outW=tw;*outH=th;return texture;
fail:
    GLCommon_bindFramebuffer(GL_FRAMEBUFFER,previous);if(fbo)glDeleteFramebuffers(1,&fbo);if(texture)glDeleteTextures(1,&texture);
    glBindTexture(GL_TEXTURE_2D,binding);texture=fbo=0;
    glViewport(previousViewport[0],previousViewport[1],previousViewport[2],previousViewport[3]);
    if(error==GL_OUT_OF_MEMORY && !retried) {
        retried=true;
        if(GLLegacyGLES1_reclaimTextureStorage((uint64_t)(unsigned)tw*(unsigned)th*2)) {
            stage="storage retry";error=GL_NO_ERROR;status=0;goto retry;
        }
    }
    static unsigned reports;
    if(bsProfileEnabled && reports++<16)fprintf(stderr,"SURFACE capture failed stage=%s crop=%.2f,%.2f %.2fx%.2f output=%dx%d storage=%dx%d error=0x%04x status=0x%04x retry=%u\n",
        stage,x,y,sourceW,sourceH,w,h,tw,th,error,status,retried);
    return 0;
}

GLuint GLCommon_gles1Capture(GLuint source,int sw,int sh,int x,int y,int w,int h,int* outW,int* outH) {
    return GLCommon_gles1CaptureScaled(source,sw,sh,x,y,w,h,w,h,outW,outH);
}
