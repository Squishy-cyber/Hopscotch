#ifndef BS_GLES1_NATIVE_ALPHA_H
#define BS_GLES1_NATIVE_ALPHA_H
#include <stdint.h>
#include <stdbool.h>
/* Original immutable source only. 8-row strips, at most 1024 source rows. */
typedef struct {
    uint16_t left[128],right[128];
    int width,height,visibleTop,visibleBottom,opaqueTop,opaqueBottom;
} GLES1NativeAlphaRows;
const GLES1NativeAlphaRows* GLLegacyGLES1_nativeAlphaRows(unsigned logical,
    int x,int y,int width,int height,bool additive);
void GLLegacyGLES1_nativeAlphaReset(void);
#endif
