/* Implemented after the tile mapper so replay uses the same renderer. */
static void gles1ResetFrameSkip(void);
static void gles1JournalDirty(void);
static bool gles1JournalDraw(GLenum mode,const GLES1Vertex* in,size_t count,GLuint texture);
static bool gles1JournalClear(GLbitfield bits);
static void gles1JournalSubmitBarrier(GLuint texture);
