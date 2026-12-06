/* Sparse, diagnostic-only source-versus-display evidence. Run only after a
 * shown frame has materialized; never execute or cancel a hidden journal.
 * Nine distributed RGBA samples per target, once per five seconds, are not
 * a complete image or proof that an intentionally black game scene is bad. */
#ifndef BS_PROFILE_COMPILED_OUT
static void frameProbePresentation(void) {
    static int enabled=-1;static uint64_t after;
    if(!bsProfileEnabled)return;
    if(enabled<0){const char* value=getenv("BUTTERSCOTCH_PROFILE_STALLS");enabled=value && *value && strcmp(value,"0");}
    if(!enabled || !frameApplication || framePending() || !glad_glReadPixels || !glad_glCheckFramebufferStatus)return;
    uint64_t started=nowNanos();if(started<after)return;after=started+UINT64_C(5000000000);
    int widths[2]={bsProfileTargets.appW,bsProfileTargets.screenW};
    int heights[2]={bsProfileTargets.appH,bsProfileTargets.screenH};
    for(unsigned i=0;i<2;++i)if(widths[i]<=0 || heights[i]<=0 || widths[i]>4096 || heights[i]>4096)return;
    GLuint previous=frameFramebuffer,targets[2]={frameApplication,frameHost};GLint viewport[4],pack=4;
    glGetIntegerv(GL_VIEWPORT,viewport);glGetIntegerv(GL_PACK_ALIGNMENT,&pack);
    GLenum prior=GL_NO_ERROR,e,status[2],errors[2]={0,0};unsigned oldErrors=0;
    for(unsigned i=0;i<8 && (e=glGetError())!=GL_NO_ERROR;++i){if(!prior)prior=e;++oldErrors;}
    unsigned rgb[2]={0,0},alpha[2]={0,0};uint32_t hashes[2]={2166136261u,2166136261u};
    GLLegacyGLES1_flush();glPixelStorei(GL_PACK_ALIGNMENT,1);
    for(unsigned t=0;t<2;++t){
        GLLegacyGLES1_bindFramebuffer(GL_FRAMEBUFFER,targets[t]);
        status[t]=glad_glCheckFramebufferStatus(GL_FRAMEBUFFER);
        for(unsigned y=1;y<=3;++y)for(unsigned x=1;x<=3;++x){
            GLubyte pixel[4]={0,0,0,0};
            glad_glReadPixels(widths[t]*(int)x/4,heights[t]*(int)y/4,1,1,GL_RGBA,GL_UNSIGNED_BYTE,pixel);
            rgb[t]+=pixel[0] || pixel[1] || pixel[2];alpha[t]+=pixel[3]!=0;
            for(unsigned c=0;c<4;++c)hashes[t]=(hashes[t]^pixel[c])*16777619u;
        }
        for(unsigned i=0;i<8 && (e=glGetError())!=GL_NO_ERROR;++i)if(!errors[t])errors[t]=e;
    }
    glPixelStorei(GL_PACK_ALIGNMENT,pack);GLLegacyGLES1_bindFramebuffer(GL_FRAMEBUFFER,previous);
    glad_glViewport(viewport[0],viewport[1],viewport[2],viewport[3]);tileDrawState.dirty=true;gles1JournalDirty();
    fprintf(stderr,"FRAMEBUFFER probe room=%d app_fbo=%u app_texture=%u bound=%u viewport=%d,%d,%dx%d app_status=0x%04x host_status=0x%04x app_rgb=%u/9 host_rgb=%u/9 app_alpha=%u/9 host_alpha=%u/9 hashes=%08x/%08x prior_error=0x%04x prior_count=%u read_errors=0x%04x/0x%04x probe_ms=%.2f\n",
        frameRoom,frameApplication,frameAppTexture,previous,viewport[0],viewport[1],viewport[2],viewport[3],status[0],status[1],rgb[0],rgb[1],alpha[0],alpha[1],hashes[0],hashes[1],prior,oldErrors,errors[0],errors[1],(nowNanos()-started)/1e6);
}
#endif
