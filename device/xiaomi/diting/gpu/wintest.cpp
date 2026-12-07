/*
 * kkwintest: the stock Adreno driver renders into a KitKat window.
 * A SurfaceFlinger layer (SurfaceComposerClient) on top of everything,
 * EGL window surface from libEGL_adreno on its ANativeWindow, N frames of
 * clear + a moving triangle, eglSwapBuffers each frame. The buffers come
 * from gralloc.diting (dma-buf), the driver reads them through the
 * IQtiMapperExtensions emulation in libhidlbase (hidlstub.c).
 *
 * usage: kkwintest [frames] [size]   size: full (default) or half
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

#include <binder/ProcessState.h>
#include <gui/ISurfaceComposer.h>
#include <gui/Surface.h>
#include <gui/SurfaceComposerClient.h>
#include <gui/SurfaceControl.h>
#include <ui/DisplayInfo.h>
#include <ui/PixelFormat.h>
#include <utils/String8.h>

using namespace android;

static void *egl, *gles;
#define F(lib, name) ((__typeof__(&name))sym(lib, #name))
static void *sym(void *lib, const char *n)
{
    void *p = dlsym(lib, n);
    if (!p) { fprintf(stderr, "missing %s\n", n); exit(1); }
    return p;
}
static double now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

int main(int argc, char **argv)
{
    int n = argc > 1 ? atoi(argv[1]) : 120;
    bool half = argc > 2 && !strcmp(argv[2], "half");

    ProcessState::self()->startThreadPool();
    sp<SurfaceComposerClient> client = new SurfaceComposerClient();
    if (client->initCheck() != NO_ERROR) { fprintf(stderr, "no SurfaceFlinger\n"); return 1; }
    sp<IBinder> dtoken = SurfaceComposerClient::getBuiltInDisplay(ISurfaceComposer::eDisplayIdMain);
    DisplayInfo info;
    SurfaceComposerClient::getDisplayInfo(dtoken, &info);
    int W = half ? info.w / 2 : info.w, H = half ? info.h / 2 : info.h;
    sp<SurfaceControl> sc = client->createSurface(String8("kkwintest"), W, H, PIXEL_FORMAT_RGBA_8888, 0);
    if (sc == NULL || !sc->isValid()) { fprintf(stderr, "createSurface failed\n"); return 1; }
    SurfaceComposerClient::openGlobalTransaction();
    sc->setLayer(0x7fffffff);
    sc->show();
    SurfaceComposerClient::closeGlobalTransaction();
    sp<Surface> surface = sc->getSurface();
    ANativeWindow *win = surface.get();
    printf("window %dx%d (display %dx%d)\n", W, H, info.w, info.h);

    egl = dlopen("/vendor/lib/egl/libEGL_adreno.so", RTLD_NOW);
    gles = dlopen("/vendor/lib/egl/libGLESv2_adreno.so", RTLD_NOW);
    if (!egl || !gles) { fprintf(stderr, "driver: %s\n", dlerror()); return 1; }

    EGLDisplay d = F(egl, eglGetDisplay)(EGL_DEFAULT_DISPLAY);
    EGLint maj, min;
    if (!F(egl, eglInitialize)(d, &maj, &min)) {
        fprintf(stderr, "eglInitialize failed 0x%x\n", F(egl, eglGetError)());
        return 1;
    }
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_WINDOW_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig c;
    EGLint nc = 0;
    F(egl, eglChooseConfig)(d, ca, &c, 1, &nc);
    if (!nc) { fprintf(stderr, "no config\n"); return 1; }
    EGLSurface s = F(egl, eglCreateWindowSurface)(d, c, win, NULL);
    if (s == EGL_NO_SURFACE) {
        fprintf(stderr, "eglCreateWindowSurface failed 0x%x\n", F(egl, eglGetError)());
        return 1;
    }
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = F(egl, eglCreateContext)(d, c, EGL_NO_CONTEXT, xa);
    if (x == EGL_NO_CONTEXT || !F(egl, eglMakeCurrent)(d, s, s, x)) {
        fprintf(stderr, "context failed 0x%x\n", F(egl, eglGetError)());
        return 1;
    }
    EGLint sw = 0, sh = 0;
    F(egl, eglQuerySurface)(d, s, EGL_WIDTH, &sw);
    F(egl, eglQuerySurface)(d, s, EGL_HEIGHT, &sh);
    int qw = -1, qh = -1, dw = -1, dh = -1;
    win->query(win, NATIVE_WINDOW_WIDTH, &qw);
    win->query(win, NATIVE_WINDOW_HEIGHT, &qh);
    win->query(win, NATIVE_WINDOW_DEFAULT_WIDTH, &dw);
    win->query(win, NATIVE_WINDOW_DEFAULT_HEIGHT, &dh);
    printf("window surface %dx%d (window says %dx%d, default %dx%d), %s\n", sw, sh, qw, qh,
           dw, dh, F(gles, glGetString)(GL_RENDERER));

    const char *vs = "attribute vec2 p; uniform vec2 o; void main(){gl_Position=vec4(p*0.5+o,0.0,1.0);}";
    const char *fs = "precision mediump float; void main(){gl_FragColor=vec4(1.0,0.5,0.0,1.0);}";
    GLuint v = F(gles, glCreateShader)(GL_VERTEX_SHADER), f = F(gles, glCreateShader)(GL_FRAGMENT_SHADER);
    F(gles, glShaderSource)(v, 1, &vs, NULL); F(gles, glCompileShader)(v);
    F(gles, glShaderSource)(f, 1, &fs, NULL); F(gles, glCompileShader)(f);
    GLuint pr = F(gles, glCreateProgram)();
    F(gles, glAttachShader)(pr, v); F(gles, glAttachShader)(pr, f);
    F(gles, glBindAttribLocation)(pr, 0, "p");
    F(gles, glLinkProgram)(pr);
    F(gles, glUseProgram)(pr);
    GLint uo = F(gles, glGetUniformLocation)(pr, "o");
    static const float tri[] = { -1, -1, 1, -1, 0, 1 };
    F(gles, glVertexAttribPointer)(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    F(gles, glEnableVertexAttribArray)(0);
    F(gles, glViewport)(0, 0, W, H);

    double t = now();
    for (int i = 0; i < n; i++) {
        float a = i * 0.05f;
        F(gles, glClearColor)(0.2f, 0.4f, 0.6f, 1.0f);
        F(gles, glClear)(GL_COLOR_BUFFER_BIT);
        F(gles, glUniform2f)(uo, 0.5f * cosf(a), 0.5f * sinf(a));
        F(gles, glDrawArrays)(GL_TRIANGLES, 0, 3);
        if (i == 0) {
            unsigned char px[4];
            F(gles, glReadPixels)(2, 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
            printf("frame 0 corner pixel %d,%d,%d,%d (want 51,102,153,255)\n", px[0], px[1], px[2], px[3]);
        }
        if (!F(egl, eglSwapBuffers)(d, s)) {
            fprintf(stderr, "eglSwapBuffers failed 0x%x at frame %d\n", F(egl, eglGetError)(), i);
            return 1;
        }
        if (i == 0) {
            F(egl, eglQuerySurface)(d, s, EGL_WIDTH, &sw);
            F(egl, eglQuerySurface)(d, s, EGL_HEIGHT, &sh);
            printf("after the first swap: surface %dx%d\n", sw, sh);
        }
    }
    t = now() - t;
    printf("%d frames in %.3f s: %.1f fps\n", n, t, n / t);
    if (argc > 3) sleep(atoi(argv[3]));     /* keep the layer up for a screenshot */
    return 0;
}
