#include <ctype.h>
#include "string_compat.h"
#include "stdio_compat.h"
#include <ctype.h>
#include <stdlib.h>

#include <SDL/SDL.h>

// --- Added for native GLES 1.1 / EGL hardware support ---
#include "egl_compat.h"
#include <glad/glad.h>
#ifdef ENABLE_GLES1
#include "gl_legacy_gles1.h"
#endif
#include <dlfcn.h>

// Some EGL implementations omit optional constants from their headers.
#ifndef EGL_SURFACE_TYPE
#define EGL_SURFACE_TYPE 0x3033
#endif
#ifndef EGL_WINDOW_BIT
#define EGL_WINDOW_BIT 0x0004
#endif
#ifndef EGL_RENDERABLE_TYPE
#define EGL_RENDERABLE_TYPE 0x3040
#endif
#ifndef EGL_OPENGL_ES1_BIT
#define EGL_OPENGL_ES1_BIT 0x0001
#endif
#ifndef EGL_RED_SIZE
#define EGL_RED_SIZE 0x3024
#endif
#ifndef EGL_GREEN_SIZE
#define EGL_GREEN_SIZE 0x3023
#endif
#ifndef EGL_BLUE_SIZE
#define EGL_BLUE_SIZE 0x3022
#endif
#ifndef EGL_ALPHA_SIZE
#define EGL_ALPHA_SIZE 0x3021
#endif
#ifndef EGL_DEPTH_SIZE
#define EGL_DEPTH_SIZE 0x3025
#endif
#ifndef EGL_RENDER_BUFFER
#define EGL_RENDER_BUFFER 0x3086
#endif
#ifndef EGL_SWAP_BEHAVIOR
#define EGL_SWAP_BEHAVIOR 0x3093
#endif

#include "common.h"
#include "log.h"
#include "input_recording.h"
#include "platformdefs.h"
#include "gettime.h"
#include "performance.h"

#ifndef SDL_BUTTON_WHEELUP
#define SDL_BUTTON_WHEELUP 4
#endif
#ifndef SDL_BUTTON_WHEELDOWN
#define SDL_BUTTON_WHEELDOWN 5
#endif
#include "runner_mouse.h"

static Runner *g_runner;
static int32_t fbWidth, fbHeight;
static SDL_Surface* scr;
static bool g_fixedEGLFramebuffer;
static unsigned g_fixedResizeReports;
static SDL_Joystick* openJoysticks[MAX_GAMEPADS];

static EGLDisplay g_eglDisplay = EGL_NO_DISPLAY;
static EGLSurface g_eglSurface = EGL_NO_SURFACE;

/* The fbcon surface and native EGL surface share the device framebuffer.
 * Re-running SDL_SetVideoMode after EGL starts can free the SDL format and
 * framebuffer storage while both APIs still reference it. Keep that physical
 * mode for the lifetime of this EGL context; game cameras/surfaces are logical.
 * Desktop SDL drivers and the software renderer keep their resize behavior. */
static void sdl1PinEGLFramebuffer(void) {
    g_fixedEGLFramebuffer=false;g_fixedResizeReports=0;
#ifdef ENABLE_GLES1
    if((gfx!=LEGACY_GL && gfx!=MODERN_GL) || !scr || !scr->format || scr->w<=0 || scr->h<=0 ||
       g_eglDisplay==EGL_NO_DISPLAY || g_eglSurface==EGL_NO_SURFACE)return;
    char driver[32]={0};
    if(SDL_VideoDriverName(driver,sizeof(driver)) && strcmp(driver,"fbcon")==0) {
        g_fixedEGLFramebuffer=true;fbWidth=scr->w;fbHeight=scr->h;
    }
#endif
}
static bool eglSwapDiagnosticsEnabled(void) {
    if (logIsQuiet()) return false;
    static int enabled = -1;
    if (enabled < 0) {
        const char* value = getenv("BUTTERSCOTCH_GL_DIAGNOSTICS");
        enabled = value && *value && *value != '0';
    }
    return enabled != 0;
}

typedef struct {
    bool valid;
    int max_button;
    int max_axis;
    int max_hat;

    int button_map[GP_BUTTON_COUNT];
    int axis_map[GP_AXIS_COUNT];
    int hat_map[GP_BUTTON_COUNT];
    int hat_mask[GP_BUTTON_COUNT];
    int axis_button_map[GP_BUTTON_COUNT];
    float axis_button_sign[GP_BUTTON_COUNT];
} GamepadMapping;

static GamepadMapping joystickMappings[MAX_GAMEPADS];

static void parseMappingField(GamepadMapping* mapping, const char* key, const char* val) {
    int gml_btn = -1;
    int gml_axis = -1;

    if (strcmp(key, "a") == 0) gml_btn = 0;
    else if (strcmp(key, "b") == 0) gml_btn = 1;
    else if (strcmp(key, "x") == 0) gml_btn = 2;
    else if (strcmp(key, "y") == 0) gml_btn = 3;
    else if (strcmp(key, "leftshoulder") == 0) gml_btn = 4;
    else if (strcmp(key, "rightshoulder") == 0) gml_btn = 5;
    else if (strcmp(key, "lefttrigger") == 0) gml_btn = 6;
    else if (strcmp(key, "righttrigger") == 0) gml_btn = 7;
    else if (strcmp(key, "back") == 0) gml_btn = 8;
    else if (strcmp(key, "start") == 0) gml_btn = 9;
    else if (strcmp(key, "leftstick") == 0) gml_btn = 10;
    else if (strcmp(key, "rightstick") == 0) gml_btn = 11;
    else if (strcmp(key, "dpup") == 0) gml_btn = 12;
    else if (strcmp(key, "dpdown") == 0) gml_btn = 13;
    else if (strcmp(key, "dpleft") == 0) gml_btn = 14;
    else if (strcmp(key, "dpright") == 0) gml_btn = 15;
    else if (strcmp(key, "guide") == 0) gml_btn = 16;
    else if (strcmp(key, "leftx") == 0) gml_axis = 0;
    else if (strcmp(key, "lefty") == 0) gml_axis = 1;
    else if (strcmp(key, "rightx") == 0) gml_axis = 2;
    else if (strcmp(key, "righty") == 0) gml_axis = 3;

    if (gml_btn == -1 && gml_axis == -1) return;

    if (val[0] == 'b') {
        int b = atoi(val + 1);
        if (gml_btn != -1) {
            mapping->button_map[gml_btn] = b;
            if (b > mapping->max_button) mapping->max_button = b;
        }
    } else if (val[0] == 'a') {
        int a = atoi(val + 1);
        if (gml_axis != -1) {
            mapping->axis_map[gml_axis] = a;
            if (a > mapping->max_axis) mapping->max_axis = a;
        } else if (gml_btn != -1) {
            mapping->axis_button_map[gml_btn] = a;
            mapping->axis_button_sign[gml_btn] = 1.0f;
            if (a > mapping->max_axis) mapping->max_axis = a;
        }
    } else if (val[0] == '+' && val[1] == 'a') {
        int a = atoi(val + 2);
        if (gml_btn != -1) {
            mapping->axis_button_map[gml_btn] = a;
            mapping->axis_button_sign[gml_btn] = 1.0f;
            if (a > mapping->max_axis) mapping->max_axis = a;
        } else if (gml_axis != -1) {
            mapping->axis_map[gml_axis] = a;
            if (a > mapping->max_axis) mapping->max_axis = a;
        }
    } else if (val[0] == '-' && val[1] == 'a') {
        int a = atoi(val + 2);
        if (gml_btn != -1) {
            mapping->axis_button_map[gml_btn] = a;
            mapping->axis_button_sign[gml_btn] = -1.0f;
            if (a > mapping->max_axis) mapping->max_axis = a;
        } else if (gml_axis != -1) {
            mapping->axis_map[gml_axis] = a;
            if (a > mapping->max_axis) mapping->max_axis = a;
        }
    } else if (val[0] == 'h') {
        int h = atoi(val + 1);
        const char* dot = strchr(val, '.');
        if (dot && gml_btn != -1) {
            int dir = atoi(dot + 1);
            mapping->hat_map[gml_btn] = h;
            mapping->hat_mask[gml_btn] = dir;
            if (h > mapping->max_hat) mapping->max_hat = h;
        }
    }
}

#if defined(_WIN32) || defined(__WIN32__) || defined(__WINDOWS__)
#define MAPPING_PLATFORM_STR "platform:Windows"
#elif defined(__APPLE__)
    #include <TargetConditionals.h>
    #if TARGET_OS_IPHONE || TARGET_IPHONE_SIMULATOR
        #define MAPPING_PLATFORM_STR "platform:iOS"
    #else
        #define MAPPING_PLATFORM_STR "platform:Mac OS X"
    #endif
#elif defined(__ANDROID__)
#define MAPPING_PLATFORM_STR "platform:Android"
#elif defined(__linux__) || defined(__gnu_linux__)
#define MAPPING_PLATFORM_STR "platform:Linux"
#else
#define MAPPING_PLATFORM_STR "platform:Unknown" //Gamepad wont work at all here
#endif

static void loadGamepadMappings(void) {
    const char* dbPath = "gamecontrollerdb.txt";
    FILE* f = fopen(dbPath, "rb");
    if (!f) {
        logWarn("Gamepad: SDL gamecontrollerdb.txt not found at %s, ignoring mappings\n", dbPath);
        return;
    }

    char line[1024];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len-1] == '\n' || line[len-1] == '\r')) {
            line[--len] = '\0';
        }
        if (len == 0 || line[0] == '#') continue;

        char* guid = line;
        char* name = strchr(guid, ',');
        if (!name) continue;
        *name++ = '\0';

        char* mapping_str = strchr(name, ',');
        if (!mapping_str) continue;
        *mapping_str++ = '\0';

        if (strstr(mapping_str, "platform:") != NULL && strstr(mapping_str, MAPPING_PLATFORM_STR) == NULL) {
            continue;
        }

        GamepadMapping temp;
        temp.valid = true;
        temp.max_button = -1;
        temp.max_axis = -1;
        temp.max_hat = -1;
        for (int i = 0; i < GP_BUTTON_COUNT; i++) {
            temp.button_map[i] = -1;
            temp.hat_map[i] = -1;
            temp.hat_mask[i] = -1;
            temp.axis_button_map[i] = -1;
            temp.axis_button_sign[i] = 1.0f;
        }
        for (int i = 0; i < GP_AXIS_COUNT; i++) {
            temp.axis_map[i] = -1;
        }

        char* token = strtok(mapping_str, ",");
        while (token) {
            char* colon = strchr(token, ':');
            if (colon) {
                *colon = '\0';
                parseMappingField(&temp, token, colon + 1);
            }
            token = strtok(NULL, ",");
        }

        for (int i = 0; i < MAX_GAMEPADS; i++) {
            SDL_Joystick* joy = openJoysticks[i];
            if (joy && !joystickMappings[i].valid) {
                const char* jname = SDL_JoystickName(i);
                if (jname && strcasecmp(jname, name) == 0) {
                    joystickMappings[i] = temp;
                    logInfo("Gamepad: Mapped '%s' (slot %d)\n", jname, i);
                }
            }
        }
    }
    fclose(f);
}
void platformSetWindowTitle(const char* title) {
    char windowTitle[256];
    snprintf(windowTitle, sizeof(windowTitle), "Butterscotch - %s", title);
    SDL_WM_SetCaption(windowTitle, NULL);
}

bool platformGetWindowSize(int32_t* outW, int32_t* outH) {
    if (!outW || !outH) return false;
    *outW = fbWidth;
    *outH = fbHeight;
    return true;
}

bool platformGetScaledWindowSize(int32_t* outW, int32_t* outH) {
    return platformGetWindowSize(outW, outH);
}

void platformSetWindowSize(int32_t width, int32_t height) {
    if (width <= 0 || height <= 0) return;
    if(g_fixedEGLFramebuffer) {
        if((width!=fbWidth || height!=fbHeight) && g_fixedResizeReports<4) {
            ++g_fixedResizeReports;
            fprintf(stderr,"DISPLAY: fbcon EGL framebuffer stays %dx%d; game requested window %dx%d\n",
                    fbWidth,fbHeight,width,height);
        }
        return;
    }
    if(scr && scr->format && scr->w==width && scr->h==height) {
        fbWidth=scr->w;fbHeight=scr->h;return;
    }
    // SDL owns mode changes on the ordinary software/desktop path. Publish
    // dimensions only after a valid result, and never retain a freed old
    // surface pointer when SDL's mode change fails.
    SDL_Surface* resized=SDL_SetVideoMode(width,height,0,SDL_RESIZABLE);
    if(!resized || !resized->format || resized->w<=0 || resized->h<=0) {
        scr=NULL;
        logWarn("SDL: window resize to %dx%d failed: %s\n",width,height,SDL_GetError());
        return;
    }
    scr=resized;fbWidth=scr->w;fbHeight=scr->h;
}

void platformGetMousePos(double *xPos, double *yPos) {
    if (!xPos || !yPos) return;
    int mx = 0, my = 0;
    SDL_GetMouseState(&mx, &my);

    *xPos = (double)mx;
    *yPos = (double)my;
}

static bool platformGetWindowFocus(void) {
    return SDL_GetAppState() & SDL_APPINPUTFOCUS;
}

bool platformInit(int32_t reqW, int32_t reqH, const char *title, bool headless) {
    g_fixedEGLFramebuffer=false;g_fixedResizeReports=0;
    if (headless && gfx != SOFTWARE) {
        logError("Headless mode on SDL 1.2 requires the software renderer!\n");
        return false;
    }

    // Load the LF2000 compatibility shim and GPU driver before EGL initialization.
    // Init SDL
    if (SDL_Init(SDL_INIT_VIDEO|SDL_INIT_TIMER|SDL_INIT_JOYSTICK)) {
        // Previously just logged "Failed to initialize SDL" with no detail
        // -- SDL_GetError() actually says why (wrong SDL_VIDEODRIVER name,
        // /dev/fb0 permissions, device already in use, etc.), which matters
        // a lot here since SDL_VIDEODRIVER/SDL_FBDEV are force-set by the
        // launch script rather than left to auto-detect.
        logError("Failed to initialize SDL: %s\n", SDL_GetError());
        return false;
    }

    SDL_JoystickEventState(SDL_IGNORE);
    int numJoysticks = SDL_NumJoysticks();
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        memset(&joystickMappings[i], 0, sizeof(GamepadMapping));
        joystickMappings[i].valid = false;

        if (i < numJoysticks) {
            openJoysticks[i] = SDL_JoystickOpen(i);
        } else {
            openJoysticks[i] = NULL;
        }
    }
    loadGamepadMappings();

    fbWidth = reqW;
    fbHeight = reqH;
    if(!headless) {
        // NOTE: this used to request SDL_OPENGL for LEGACY_GL/MODERN_GL,
        // i.e. `(gfx == SOFTWARE ? 0 : SDL_OPENGL) | SDL_RESIZABLE`. Removed.
        //
        // SDL_OPENGL tells SDL's own fbcon driver to set up *its own*
        // internal notion of a GL-capable surface, including whatever
        // VT-switch logic that entails inside libSDL-1.2.so.0 itself --
        // separate from, and redundant with, the EGL setup below, which
        // does the entire GL context/surface creation manually regardless
        // (eglGetDisplay/eglCreateContext/eglCreateWindowSurface/
        // eglMakeCurrent), matching the native GLES 1.1 testbed exactly. The known-
        // working cube_test reference never requests SDL_OPENGL either --
        // it uses plain SDL_SWSURFACE (which is literally 0 in SDL 1.2) and
        // does its own EGL setup entirely independently of SDL.
        //
        // Requesting SDL_OPENGL here was the likely cause of a
        // vt_event_wait kernel hang on real hardware: SDL's own GL/VT-mode
        // logic in fbcon appears to never complete on this hardware's
        // kernel, even though nothing else was contending for the VT.
        // Since platformSwapBuffers() below now calls eglSwapBuffers()
        // directly instead of SDL_GL_SwapBuffers(), dropping SDL_OPENGL
        // doesn't lose anything -- SDL was never the one actually driving
        // the GL context or the swap.
        scr = SDL_SetVideoMode(fbWidth, fbHeight, 0, SDL_RESIZABLE);
        if (!scr && gfx == SOFTWARE) {
            SDL_Rect** modes = SDL_ListModes(NULL, SDL_FULLSCREEN);
            if (modes && modes != (SDL_Rect**) -1 && modes[0]) {
                logWarn("%dx%d unavailable, falling back to %dx%d: %s\n",
                        reqW, reqH, modes[0]->w, modes[0]->h, SDL_GetError());
                scr = SDL_SetVideoMode(modes[0]->w, modes[0]->h, 0, 0);
                fbWidth = modes[0]->w;
                fbHeight = modes[0]->h;
            }
        }
        if (!scr) {
            logError("Fatal: Could not set any video mode: %s\n", SDL_GetError());
            return false;
        }
    }

    // --- EGL Context Setup ---
    g_eglDisplay = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (g_eglDisplay != EGL_NO_DISPLAY) {
        EGLint major, minor;
        if (eglInitialize(g_eglDisplay, &major, &minor)) {
            logInfo("[BUTTERSCOTCH] SUCCESS: EGL Initialized (Version %d.%d)\n", major, minor);
            const EGLint attribs[] = {
                EGL_SURFACE_TYPE, EGL_WINDOW_BIT,
                EGL_RENDERABLE_TYPE, EGL_OPENGL_ES1_BIT,
                EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
                EGL_DEPTH_SIZE, 16, EGL_NONE
            };
            EGLConfig config;
            EGLint numConfigs;
            if (eglChooseConfig(g_eglDisplay, attribs, &config, 1, &numConfigs) && numConfigs > 0) {
                logInfo("[BUTTERSCOTCH] SUCCESS: eglChooseConfig found valid config (Count: %d)\n", numConfigs);
                EGLContext context = eglCreateContext(g_eglDisplay, config, EGL_NO_CONTEXT, NULL);
                if (context == EGL_NO_CONTEXT) {
                    logError("[BUTTERSCOTCH] ERROR: eglCreateContext failed (Error: 0x%X)\n", eglGetError());
                } else {
                    logInfo("[BUTTERSCOTCH] SUCCESS: EGL Context created (%p)\n", context);
                }
                g_eglSurface = eglCreateWindowSurface(g_eglDisplay, config, (EGLNativeWindowType)NULL, NULL);
                if (g_eglSurface == EGL_NO_SURFACE) {
                    logError("[BUTTERSCOTCH] ERROR: eglCreateWindowSurface failed (Error: 0x%X)\n", eglGetError());
                } else {
                    logInfo("[BUTTERSCOTCH] SUCCESS: EGL Window Surface created (%p)\n", g_eglSurface);
                }
                if (context != EGL_NO_CONTEXT && g_eglSurface != EGL_NO_SURFACE) {
                    // NOTE: eglMakeCurrent's return value used to be
                    // discarded here, so this always printed SUCCESS
                    // whether or not it actually was one.
                    if (eglMakeCurrent(g_eglDisplay, g_eglSurface, g_eglSurface, context)) {
                        logInfo("[BUTTERSCOTCH] SUCCESS: EGL Context and Surface made current!\n");
                        sdl1PinEGLFramebuffer();
                        if (eglSwapInterval(g_eglDisplay, 1)) {
                            logInfo("[BUTTERSCOTCH] SUCCESS: EGL swap interval set to 1 (vsync)\n");
                        } else {
                            logWarn("[BUTTERSCOTCH] EGL swap interval 1 unavailable (Error: 0x%X)\n", eglGetError());
                        }
                        if (eglSwapDiagnosticsEnabled()) {
                            EGLint renderBuffer = -1;
                            EGLint swapBehavior = -1;
                            EGLBoolean renderBufferOk = eglQuerySurface(g_eglDisplay, g_eglSurface, EGL_RENDER_BUFFER, &renderBuffer);
                            EGLBoolean swapBehaviorOk = eglQuerySurface(g_eglDisplay, g_eglSurface, EGL_SWAP_BEHAVIOR, &swapBehavior);
                            fprintf(stderr, "[BUTTERSCOTCH] EGL surface buffer=%s0x%x swap-behavior=%s0x%x\n",
                                    renderBufferOk ? "" : "query-failed/", renderBuffer,
                                    swapBehaviorOk ? "" : "query-failed/", swapBehavior);
                        }

                    } else {
                        logError("[BUTTERSCOTCH] ERROR: eglMakeCurrent failed (Error: 0x%X)\n", eglGetError());
                    }
                } else {
                    logError("[BUTTERSCOTCH] ERROR: Skipping eglMakeCurrent -- context or surface creation failed above.\n");
                }
            } else {
                logError("[BUTTERSCOTCH] ERROR: eglChooseConfig failed or found 0 configs (Error: 0x%X)\n", eglGetError());
            }
        } else {
            logError("[BUTTERSCOTCH] ERROR: eglInitialize failed (Error: 0x%X)\n", eglGetError());
        }
    } else {
        logError("[BUTTERSCOTCH] ERROR: eglGetDisplay returned EGL_NO_DISPLAY\n");
    }
    SDL_WM_SetCaption(title, NULL);

    SDL_EnableKeyRepeat(0, 0);
    SDL_EnableUNICODE(1);

    return true;
}

void platformExit(void) {
    g_fixedEGLFramebuffer=false;g_fixedResizeReports=0;
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (openJoysticks[i]) {
            SDL_JoystickClose(openJoysticks[i]);
            openJoysticks[i] = NULL;
        }
    }
    SDL_Quit();
}

static void platformSetCursor(int32_t cursorType) {
    // SDL1.2 only supports showing/hiding
    SDL_ShowCursor(cursorType == GML_CR_NONE ? SDL_DISABLE : SDL_ENABLE);
}

void platformInitFunctions(Runner *runner) {
    g_runner = runner;
    runner->windowHasFocus = platformGetWindowFocus;
    runner->setCursor = platformSetCursor;
    runner->currentCursor = GML_CR_DEFAULT;
}

#ifdef ENABLE_SW_RENDERER

static SDL_Surface* nextFb = NULL;

void Runner_setNextFrame(uint32_t* framebuffer, int width, int height) {
    if (nextFb) {
        SDL_FreeSurface(nextFb);
        nextFb = NULL;
    }

    nextFb = SDL_CreateRGBSurfaceFrom(
        framebuffer,
        width,
        height,
        32,
        width * 4,
        0x00ff0000, // Rmask
        0x0000ff00, // Gmask
        0x000000ff, // Bmask
        0x00000000  // Amask
    );
}

#endif

void platformSwapBuffers(void) {
#ifdef ENABLE_GLES1
    GLLegacyGLES1_flush();
#endif
#ifdef ENABLE_SW_RENDERER
    if(gfx == SOFTWARE) {
        if (!scr)
            return;
        SDL_BlitSurface(nextFb, NULL, scr, NULL);
        SDL_Flip(scr);
    }
#endif
#if defined(ENABLE_LEGACY_GL) || defined(ENABLE_MODERN_GL)
    if (gfx == LEGACY_GL || gfx == MODERN_GL) {
        // NOTE: this used to call SDL_GL_SwapBuffers(), which only does
        // anything meaningful when SDL_SetVideoMode() was called with
        // SDL_OPENGL -- it no longer is (see that call site's comment), so
        // this has to go straight through EGL instead, matching the native GLES 1.1
        // testbed's own render loop exactly.
        // The renderer's application-surface blit occurs before GUI and
        // post-frame drawing. The framebuffer copy completes before this
        // final EGL swap is required to present that completed frame.
        if (g_eglDisplay != EGL_NO_DISPLAY && g_eglSurface != EGL_NO_SURFACE) {
            if (BSProfile_sampleGpu()) {
                uint64_t probeStart = BSProfile_start();
                glFinish();
                BSProfile_end(BS_PERF_GPU_WAIT, probeStart);
                ++bsProfile.gpuSamples;
            }
            bool diagnose = eglSwapDiagnosticsEnabled();
            uint64_t start = diagnose ? nowNanos() : 0;
            EGLBoolean swapped = eglSwapBuffers(g_eglDisplay, g_eglSurface);
            if (diagnose) {
                static uint32_t samples;
                static uint64_t sumNs;
                static uint64_t minNs = UINT64_MAX;
                static uint64_t maxNs;
                uint64_t elapsed = nowNanos() - start;
                samples++;
                sumNs += elapsed;
                if (elapsed < minNs) minNs = elapsed;
                if (elapsed > maxNs) maxNs = elapsed;
                if (samples >= 120) {
                    fprintf(stderr, "[BUTTERSCOTCH] EGL swap 120-frame timing: avg=%.2fms min=%.2fms max=%.2fms result=%s\n",
                            (double)sumNs / samples / 1000000.0,
                            (double)minNs / 1000000.0,
                            (double)maxNs / 1000000.0,
                            swapped ? "ok" : "failed");
                    samples = 0;
                    sumNs = 0;
                    minNs = UINT64_MAX;
                    maxNs = 0;
                }
            }
            if (!swapped) {
                static uint32_t swapFailures;
                if (swapFailures++ < 8)
                    fprintf(stderr, "[BUTTERSCOTCH] eglSwapBuffers failed (Error: 0x%X)\n", eglGetError());
            }
        }
    }
#endif
}

#include "log.h"

// Inferred signature: log.h declares logInfo/vLogInfo/logWarn/vLogWarn/
// logError/vLogError/logDebug/vLogDebug but not platformLog itself, since
// it's a per-backend implementation detail. This signature is inferred
// from log.c's calling pattern (each variant formats into a va_list and
// funnels through one primitive) plus the logType enum and ANSI colour
// codes already sitting in log.h with nothing else to consume them. If
// this doesn't link/behave correctly, log.c's actual call sites are the
// next thing to check.
void platformLog(logType type, const char* fmt, va_list args) {
    const char* colour = "";
    switch (type) {
        case LOG_TYPE_WARNING: colour = ANSI_COLOUR_CODE_BOLD_YELLOW; break;
        case LOG_TYPE_ERROR:   colour = ANSI_COLOUR_CODE_BOLD_RED;    break;
        case LOG_TYPE_DEBUG:   colour = ANSI_COLOUR_CODE_BOLD_PURPLE; break;
        case LOG_TYPE_NORMAL:
        default:
            break;
    }
    if (colour[0]) fputs(colour, stderr);
    vfprintf(stderr, fmt, args);
    if (colour[0]) fputs(ANSI_COLOUR_CODE_RESET, stderr);
    // No trailing '\n' here -- every logXxx() call site in this codebase
    // already includes one in its format string (e.g. loadGamepadMappings'
    // logWarn("...ignoring mappings\n", ...) above), so adding one here
    // would double them up.
}

#if defined(ENABLE_MODERN_GL) || defined(ENABLE_LEGACY_GL)

void *platformGetProcAddress(const char *name) {
    return (void *)eglGetProcAddress(name);
}

#endif

#include "sdl1_leapfrog_keys.h"

static bool leapfrogInputProfile(void) {
    static int enabled = -1;
    if (enabled < 0) {
        const char* profile = getenv("BUTTERSCOTCH_INPUT_PROFILE");
        enabled = profile && strcmp(profile, "leapfrog") == 0;
    }
    return enabled != 0;
}

static bool leapfrogMenuOnModifier(void) {
    static int modifier = -1;
    if (modifier < 0) {
        const char* key = getenv("BUTTERSCOTCH_MENU_KEY");
        modifier = !(key && (*key == 'h' || *key == 'H'));
    }
    return modifier != 0;
}

static int32_t SDLKeyToGml(int sdlkey) {
    if (leapfrogInputProfile()) {
        int32_t key;
        unsigned character;
        if (leapfrogSDLKey(sdlkey, leapfrogMenuOnModifier(), &key, &character)) return key;
    }
    // Letters and numbers are the same as GML
    if (sdlkey >= 'a' && sdlkey <= 'z') return toupper(sdlkey);
    if (sdlkey >= '0' && sdlkey <= '9') return sdlkey;
    // Special keys need mapping
    switch (sdlkey) {
        case SDLK_ESCAPE:    return VK_ESCAPE;
        case SDLK_RETURN:    return VK_ENTER;
        case SDLK_TAB:       return VK_TAB;
        case SDLK_BACKSPACE: return VK_BACKSPACE;
        case SDLK_SPACE:     return VK_SPACE;
        case SDLK_LSHIFT:
        case SDLK_RSHIFT:    return VK_SHIFT;
        case SDLK_LCTRL:
        case SDLK_RCTRL:     return VK_CONTROL;
        case SDLK_LALT:
        case SDLK_RALT:      return VK_ALT;
        case SDLK_UP:        return VK_UP;
        case SDLK_DOWN:      return VK_DOWN;
        case SDLK_LEFT:      return VK_LEFT;
        case SDLK_RIGHT:     return VK_RIGHT;
        case SDLK_F1:        return VK_F1;
        case SDLK_F2:        return VK_F2;
        case SDLK_F3:        return VK_F3;
        case SDLK_F4:        return VK_F4;
        case SDLK_F5:        return VK_F5;
        case SDLK_F6:        return VK_F6;
        case SDLK_F7:        return VK_F7;
        case SDLK_F8:        return VK_F8;
        case SDLK_F9:        return VK_F9;
        case SDLK_F10:       return VK_F10;
        case SDLK_F11:       return VK_F11;
        case SDLK_F12:       return VK_F12;
        case SDLK_INSERT:    return VK_INSERT;
        case SDLK_DELETE:    return VK_DELETE;
        case SDLK_HOME:      return VK_HOME;
        case SDLK_END:       return VK_END;
        case SDLK_PAGEUP:    return VK_PAGEUP;
        case SDLK_PAGEDOWN:  return VK_PAGEDOWN;
        default:             return -1; // Unknown
    }
}

static unsigned SDLKeyCharacter(int sdlKey, unsigned unicode) {
    if (leapfrogInputProfile()) {
        int32_t key;
        unsigned character;
        if (leapfrogSDLKey(sdlKey, leapfrogMenuOnModifier(), &key, &character)) return character;
    }
    return unicode;
}

static void platformResetJoysticks(void) {
    char oldNames[MAX_GAMEPADS][256] = {0};
    for (int i = 0; i < MAX_GAMEPADS; i++) {
        if (openJoysticks[i]) {
            const char* name = SDL_JoystickName(i);
            if (name) {
                strncpy(oldNames[i], name, sizeof(oldNames[i]) - 1);
            }
            SDL_JoystickClose(openJoysticks[i]);
            openJoysticks[i] = NULL;
        }
    }

    SDL_QuitSubSystem(SDL_INIT_JOYSTICK);
    SDL_InitSubSystem(SDL_INIT_JOYSTICK);
    SDL_JoystickEventState(SDL_IGNORE);

    int numJoysticks = SDL_NumJoysticks();
    bool needsRemap = false;
    for (int i = 0; i < numJoysticks && i < MAX_GAMEPADS; i++) {
        openJoysticks[i] = SDL_JoystickOpen(i);
        const char* newName = SDL_JoystickName(i);
        if (!newName) newName = "";
        if (strcmp(oldNames[i], newName) != 0) {
            joystickMappings[i].valid = false;
            needsRemap = true;
        }
    }

    for (int i = numJoysticks; i < MAX_GAMEPADS; i++) {
        joystickMappings[i].valid = false;
    }

    if (needsRemap) {
        loadGamepadMappings();
    }
}

static int32_t SDLMouseButtonToGml(int sdlButton) {
    switch (sdlButton) {
        case SDL_BUTTON_LEFT: return GML_MB_LEFT;
        case SDL_BUTTON_RIGHT: return GML_MB_RIGHT;
        case SDL_BUTTON_MIDDLE: return GML_MB_MIDDLE;
        default: return -1;
    }
}

bool platformHandleEvents(void) {
    SDL_JoystickUpdate();

    g_runner->gamepads->connectedCount = 0;
    for (int slotIdx = 0; slotIdx < MAX_GAMEPADS; slotIdx++) {
        GamepadSlot* slot = g_runner->gamepads->slots + slotIdx;
        SDL_Joystick* joy = openJoysticks[slotIdx];

        memcpy(slot->buttonDownPrev, slot->buttonDown, sizeof(slot->buttonDown));
        memset(slot->buttonDown, 0, sizeof(slot->buttonDown));
        memset(slot->buttonPressed, 0, sizeof(slot->buttonPressed));
        memset(slot->buttonReleased, 0, sizeof(slot->buttonReleased));
        memset(slot->buttonValue, 0, sizeof(slot->buttonValue));
        memset(slot->axisValue, 0, sizeof(slot->axisValue));

        if (joy != NULL) {
            slot->connected = true;
            slot->jid = slotIdx;

            const char* name = SDL_JoystickName(slotIdx);
            if (name != NULL) {
                strncpy(slot->description, name, sizeof(slot->description) - 1);
                slot->description[sizeof(slot->description) - 1] = '\0';
            } else {
                slot->description[0] = '\0';
            }

            slot->guid[0] = '\0';

            GamepadMapping* map = &joystickMappings[slotIdx];

            if (map->valid) {
                for (int btn = 0; btn < GP_BUTTON_COUNT; btn++) {
                    if (map->button_map[btn] != -1) {
                        if (SDL_JoystickGetButton(joy, map->button_map[btn])) {
                            slot->buttonDown[btn] = true;
                            slot->buttonValue[btn] = 1.0f;
                        }
                    }
                    if (map->hat_map[btn] != -1) {
                        Uint8 hat = SDL_JoystickGetHat(joy, map->hat_map[btn]);
                        if (hat & map->hat_mask[btn]) {
                            slot->buttonDown[btn] = true;
                            slot->buttonValue[btn] = 1.0f;
                        }
                    }
                    if (map->axis_button_map[btn] != -1) {
                        Sint16 val = SDL_JoystickGetAxis(joy, map->axis_button_map[btn]);
                        float norm = val / 32767.0f;
                        if (map->axis_button_sign[btn] < 0) norm = -norm;
                        if (norm < 0.0f) norm = 0.0f;

                        if (norm > slot->buttonValue[btn]) {
                            slot->buttonValue[btn] = norm;
                        }
                        if (slot->buttonValue[btn] >= slot->triggerThreshold) {
                            slot->buttonDown[btn] = true;
                        }
                    }
                }

                for (int a = 0; a < GP_AXIS_COUNT; a++) {
                    if (map->axis_map[a] != -1) {
                        Sint16 val = SDL_JoystickGetAxis(joy, map->axis_map[a]);
                        slot->axisValue[a] = val / 32767.0f;
                    }
                }
            }

            for (int btn = 0; GP_BUTTON_COUNT > btn; btn++) {
                bool wasDown = slot->buttonDownPrev[btn];
                if (slot->buttonDown[btn] && !wasDown) slot->buttonPressed[btn] = true;
                if (!slot->buttonDown[btn] && wasDown) slot->buttonReleased[btn] = true;
            }
            g_runner->gamepads->connectedCount++;
        } else {
            slot->connected = false;
        }
    }

    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch(e.type) {
            case SDL_ACTIVEEVENT:
                if ((e.active.state & SDL_APPINPUTFOCUS) && !e.active.gain &&
                    !InputRecording_isPlaybackActive(globalInputRecording))
                    RunnerKeyboard_clear(g_runner->keyboard, VK_ANYKEY);
                if ((e.active.state & SDL_APPINPUTFOCUS) && e.active.gain) {
                    platformResetJoysticks();
                }
                break;
            case SDL_KEYDOWN:
                // SDL1.2 needs to manually intercept Alt+F4 to exit properly
                if (e.key.keysym.sym == SDLK_F4 && (e.key.keysym.mod & KMOD_ALT)) {
                    return true;
                }
                // During playback, suppress real keyboard input
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;

                int32_t finalGmlKey = SDLKeyToGml(e.key.keysym.sym);
                if (finalGmlKey >= 0)
                    RunnerKeyboard_onKeyDown(g_runner->keyboard, finalGmlKey);
                unsigned character = SDLKeyCharacter(e.key.keysym.sym, e.key.keysym.unicode);
                if (character != 0)
                    RunnerKeyboard_onCharacter(g_runner->keyboard, character);
                break;
            case SDL_KEYUP:
                // During playback, suppress real keyboard input
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                RunnerKeyboard_onKeyUp(g_runner->keyboard, SDLKeyToGml(e.key.keysym.sym));
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                if (e.button.button == SDL_BUTTON_WHEELUP) {
                    RunnerMouse_onWheel(g_runner->mouse, 1.0);
                } else if (e.button.button == SDL_BUTTON_WHEELDOWN) {
                    RunnerMouse_onWheel(g_runner->mouse, -1.0);
                } else {
                    int32_t gmlBtn = SDLMouseButtonToGml(e.button.button);
                    if (gmlBtn >= 0) RunnerMouse_onButtonDown(g_runner->mouse, gmlBtn);
                }
                break;
            case SDL_MOUSEBUTTONUP:
                if (InputRecording_isPlaybackActive(globalInputRecording)) break;
                if (e.button.button != SDL_BUTTON_WHEELUP && e.button.button != SDL_BUTTON_WHEELDOWN) {
                    int32_t gmlBtn = SDLMouseButtonToGml(e.button.button);
                    if (gmlBtn >= 0) RunnerMouse_onButtonUp(g_runner->mouse, gmlBtn);
                }
                break;
            case SDL_VIDEORESIZE:
                platformSetWindowSize(e.resize.w,e.resize.h);
                break;
            case SDL_QUIT:
                return true;
        }
    }

    return false;
}

void platformSleepUntil(uint64_t time) {
    int64_t remaining = time - nowNanos();
    if (remaining > 2000000)
        SDL_Delay((remaining - 1000000) / 1000000);

    while (nowNanos() < time) {
        // Spin-wait for the remaining sub-millisecond
        YIELD();
    }
}
