/*
 * gltest: does the stock Adreno GLES driver render on this kernel?
 * Offscreen (pbuffer) only, no window system: clear + one triangle, read
 * pixels back, then time a draw loop. 32-bit, runs in the stock tree with the
 * stock linker (kkchroot), driver loaded by path.
 *
 * Build: armv7a-linux-androideabi31-clang -O2 -o gltest gltest.c -ldl
 * (stock tree), or as kkgltest in the KitKat tree (Android.mk).
 */
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>
#include <EGL/egl.h>
#include <GLES2/gl2.h>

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
    int n = argc > 1 ? atoi(argv[1]) : 200, W = 1220, H = 2712;
    egl = dlopen("/vendor/lib/egl/libEGL_adreno.so", RTLD_NOW);
    if (!egl) { fprintf(stderr, "EGL: %s\n", dlerror()); return 1; }
    gles = dlopen("/vendor/lib/egl/libGLESv2_adreno.so", RTLD_NOW);
    if (!gles) { fprintf(stderr, "GLES: %s\n", dlerror()); return 1; }

    /* the driver's platform layer; report why it does not load, if it does not */
    void *sub = dlopen("/vendor/lib/egl/eglSubDriverAndroid.so", RTLD_NOW);
    printf("eglSubDriverAndroid: %s\n", sub ? "loads" : dlerror());

    EGLDisplay d = F(egl, eglGetDisplay)(EGL_DEFAULT_DISPLAY);
    printf("eglGetDisplay -> %p\n", d);
    EGLint maj, min;
    if (!F(egl, eglInitialize)(d, &maj, &min)) {
        fprintf(stderr, "eglInitialize failed 0x%x\n", F(egl, eglGetError)());
        return 1;
    }
    printf("EGL %d.%d %s\n", maj, min, F(egl, eglQueryString)(d, EGL_VENDOR));
    EGLint ca[] = { EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                    EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8, EGL_NONE };
    EGLConfig c;
    EGLint nc = 0;
    F(egl, eglChooseConfig)(d, ca, &c, 1, &nc);
    if (!nc) { fprintf(stderr, "no config\n"); return 1; }
    EGLint sa[] = { EGL_WIDTH, W, EGL_HEIGHT, H, EGL_NONE };
    EGLSurface s = F(egl, eglCreatePbufferSurface)(d, c, sa);
    EGLint xa[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
    EGLContext x = F(egl, eglCreateContext)(d, c, EGL_NO_CONTEXT, xa);
    if (s == EGL_NO_SURFACE || x == EGL_NO_CONTEXT ||
        !F(egl, eglMakeCurrent)(d, s, s, x)) {
        fprintf(stderr, "surface/context failed 0x%x\n", F(egl, eglGetError)());
        return 1;
    }
    printf("GL_RENDERER %s\nGL_VERSION %s\n", F(gles, glGetString)(GL_RENDERER),
           F(gles, glGetString)(GL_VERSION));

    const char *vs = "attribute vec2 p; void main(){gl_Position=vec4(p,0.0,1.0);}";
    const char *fs = "precision mediump float; void main(){gl_FragColor=vec4(1.0,0.5,0.0,1.0);}";
    GLuint v = F(gles, glCreateShader)(GL_VERTEX_SHADER), f = F(gles, glCreateShader)(GL_FRAGMENT_SHADER);
    F(gles, glShaderSource)(v, 1, &vs, NULL); F(gles, glCompileShader)(v);
    F(gles, glShaderSource)(f, 1, &fs, NULL); F(gles, glCompileShader)(f);
    GLuint pr = F(gles, glCreateProgram)();
    F(gles, glAttachShader)(pr, v); F(gles, glAttachShader)(pr, f);
    F(gles, glBindAttribLocation)(pr, 0, "p");
    F(gles, glLinkProgram)(pr);
    GLint ok = 0;
    F(gles, glGetProgramiv)(pr, GL_LINK_STATUS, &ok);
    printf("shader link %s\n", ok ? "ok" : "FAILED");
    F(gles, glUseProgram)(pr);
    static const float tri[] = { -1, -1, 1, -1, 0, 1 };
    F(gles, glVertexAttribPointer)(0, 2, GL_FLOAT, GL_FALSE, 0, tri);
    F(gles, glEnableVertexAttribArray)(0);

    F(gles, glClearColor)(0.2f, 0.4f, 0.6f, 1.0f);
    F(gles, glClear)(GL_COLOR_BUFFER_BIT);
    F(gles, glDrawArrays)(GL_TRIANGLES, 0, 3);
    unsigned char px[2][4];
    F(gles, glReadPixels)(W / 2, H / 4, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[0]);   /* in triangle */
    F(gles, glReadPixels)(2, H - 3, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px[1]);       /* corner */
    printf("pixel in triangle %d,%d,%d,%d (want 255,128,0,255)\n", px[0][0], px[0][1], px[0][2], px[0][3]);
    printf("pixel in corner   %d,%d,%d,%d (want 51,102,153,255)\n", px[1][0], px[1][1], px[1][2], px[1][3]);

    double t = now();
    for (int i = 0; i < n; i++) {           /* full-screen clear + triangle */
        F(gles, glClear)(GL_COLOR_BUFFER_BIT);
        F(gles, glDrawArrays)(GL_TRIANGLES, 0, 3);
        F(gles, glFlush)();
    }
    F(gles, glFinish)();
    t = now() - t;
    printf("%d frames %dx%d in %.3f s: %.0f fps\n", n, W, H, t, n / t);
    return 0;
}
