// hws10101u: GPU path test for the black-screen bring-up.
//
// SurfaceFlinger's client target is a gralloc dma-buf that Mesa imports as a
// LINEAR resource.  Etna cannot render into linear surfaces directly: it
// renders into a hidden tiled resource and resolves it back with the RS
// blitter (etnaviv_surface.c / etnaviv_clear_blit.c).  Both the resolve and
// the texture-sampling path are untested by the offscreen smoke test (which
// only clears a renderbuffer), so this program checks them one by one:
//
//   A  constant-colour quad into a plain renderbuffer  (draw pipeline)
//   B  2x2 CPU-uploaded texture sampled by a quad      (texture pipeline)
//   C  dma-buf EGLImage sampled by a quad              (SF layer import path)
//   D  clear into a dma-buf EGLImage FBO:
//        D-gpu = glReadPixels (GPU readback, proves the FBO got the clear)
//        D-cpu = CPU read of the dma-buf mmap (proves the tiled->linear
//                resolve reached the buffer the compositor copies to fb0)
//
// Expected when etnaviv is healthy: A/B/C/D-gpu/D-cpu all show the colours
// named in the "expect" field.  Every line starts with "GPUPT:" and goes to
// kmsg through the init service's stdio_to_kmsg.

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/etnaviv_drm.h>

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef void *EGLImageKHR;
typedef int32_t EGLint;
typedef uint32_t EGLBoolean;
typedef uint32_t EGLenum;

#define EGL_NO_IMAGE_KHR ((EGLImageKHR)0)
#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_NO_SURFACE ((EGLSurface)0)

#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_SURFACE_TYPE 0x3033
#define EGL_NONE 0x3038
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API 0x30A0
#define EGL_EXTENSIONS 0x3055
#define EGL_LINUX_DMA_BUF_EXT 0x3270
#define EGL_LINUX_DRM_FOURCC_EXT 0x3271
#define EGL_DMA_BUF_PLANE0_FD_EXT 0x3272
#define EGL_DMA_BUF_PLANE0_OFFSET_EXT 0x3273
#define EGL_DMA_BUF_PLANE0_PITCH_EXT 0x3274
#define EGL_WIDTH 0x3057
#define EGL_HEIGHT 0x3056

/* DRM_FORMAT_ABGR8888 == what Mesa imports Android RGBA_8888 as */
#define FOURCC_ABGR8888 0x34324241u

/* GLES2 subset */
typedef uint32_t GLuint;
typedef int32_t GLint;
typedef uint32_t GLenum;
typedef int32_t GLsizei;
typedef float GLfloat;
typedef intptr_t GLintptr;
typedef intptr_t GLsizeiptr;
typedef int32_t GLboolean;

#define GL_TEXTURE_2D 0x0DE1
#define GL_TEXTURE_MIN_FILTER 0x2801
#define GL_TEXTURE_MAG_FILTER 0x2800
#define GL_TEXTURE_WRAP_S 0x2802
#define GL_TEXTURE_WRAP_T 0x2803
#define GL_NEAREST 0x2600
#define GL_CLAMP_TO_EDGE 0x812F
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_TEXTURE0 0x84C0
#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_FLOAT 0x1406
#define GL_TRIANGLE_STRIP 0x0005
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_RGBA8 0x8058
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_NO_ERROR 0

#define W 1920
#define H 1200

static void *lib;

/*
 * The init service's stdio_to_kmsg goes through logd and never reaches the
 * serial relay's kmsg stream, so log directly to /dev/kmsg as well. Each line
 * is a single write (the kernel caps a record at 1024 bytes).
 */
static int kmsg_fd = -1;

static void p(const char *fmt, ...) {
    char buf[512];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    fputs(buf, stdout);
    fflush(stdout);
    if (kmsg_fd >= 0) {
        size_t n = strlen(buf);
        if (n && buf[n - 1] == '\n')
            buf[--n] = '\0';
        if (n)
            (void)!write(kmsg_fd, buf, n);
    }
}

static void *sym(const char *name) {
    void *p = dlsym(lib, name);
    if (!p) p = ((void *(*)(const char *))dlsym(lib, "eglGetProcAddress"))(name);
    return p;
}

/* auto var = sym_fn<T>(name): works for function-pointer types, which cannot
 * be declared as "type var" because the declarator needs the name inside. */
template <typename T>
static T sym_fn(const char *name) {
    return (T)sym(name);
}

#define GET(type, var, name) auto var = sym_fn<type>(name)
#define REQ(var) do { if (!(var)) { p("GPUPT: missing symbol %s", #var); return 1; } } while (0)

static GLuint make_program(const char *vs_src, const char *fs_src) {
    GET(GLuint (*)(GLenum), glCreateShader, "glCreateShader");
    GET(void (*)(GLuint, GLsizei, const char *const *, const GLint *), glShaderSource, "glShaderSource");
    GET(void (*)(GLuint), glCompileShader, "glCompileShader");
    GET(void (*)(GLuint, GLenum, GLint *), glGetShaderiv, "glGetShaderiv");
    GET(void (*)(GLuint, GLsizei, GLsizei *, char *), glGetShaderInfoLog, "glGetShaderInfoLog");
    GET(GLuint (*)(void), glCreateProgram, "glCreateProgram");
    GET(void (*)(GLuint, GLuint), glAttachShader, "glAttachShader");
    GET(void (*)(GLuint), glLinkProgram, "glLinkProgram");
    GET(void (*)(GLuint, GLenum, GLint *), glGetProgramiv, "glGetProgramiv");
    GET(void (*)(GLuint, GLsizei, GLsizei *, char *), glGetProgramInfoLog, "glGetProgramInfoLog");
    char log[512];
    GLuint vs = glCreateShader(GL_VERTEX_SHADER);
    glShaderSource(vs, 1, &vs_src, NULL);
    glCompileShader(vs);
    GLint ok = 0;
    glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glGetShaderInfoLog(vs, sizeof(log), NULL, log);
        p("GPUPT: vertex shader compile failed: %s\n", log);
        return 0;
    }
    GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
    glShaderSource(fs, 1, &fs_src, NULL);
    glCompileShader(fs);
    glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        glGetShaderInfoLog(fs, sizeof(log), NULL, log);
        p("GPUPT: fragment shader compile failed: %s\n", log);
        return 0;
    }
    GLuint prog = glCreateProgram();
    glAttachShader(prog, vs);
    glAttachShader(prog, fs);
    glLinkProgram(prog);
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) {
        glGetProgramInfoLog(prog, sizeof(log), NULL, log);
        p("GPUPT: link failed: %s\n", log);
        return 0;
    }
    return prog;
}

/* fullscreen quad: pos xy + tex uv interleaved */
static const GLfloat quad[] = {
    -1.0f, -1.0f, 0.0f, 1.0f,
     1.0f, -1.0f, 1.0f, 1.0f,
    -1.0f,  1.0f, 0.0f, 0.0f,
     1.0f,  1.0f, 1.0f, 0.0f,
};

static int draw_quad(GLuint prog, const char *pos_name, const char *tex_name) {
    GET(void (*)(GLuint), glUseProgram, "glUseProgram");
    GET(GLint (*)(GLuint, const char *), glGetAttribLocation, "glGetAttribLocation");
    GET(void (*)(GLint, GLuint *), glGenBuffers, "glGenBuffers");
    GET(void (*)(GLenum, GLuint), glBindBuffer, "glBindBuffer");
    GET(void (*)(GLenum, GLsizeiptr, const void *, GLenum), glBufferData, "glBufferData");
    GET(void (*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *), glVertexAttribPointer, "glVertexAttribPointer");
    GET(void (*)(GLuint), glEnableVertexAttribArray, "glEnableVertexAttribArray");
    GET(void (*)(GLenum, GLint, GLsizei), glDrawArrays, "glDrawArrays");
    if (!glUseProgram || !glGetAttribLocation || !glGenBuffers || !glBindBuffer ||
        !glBufferData || !glVertexAttribPointer || !glEnableVertexAttribArray ||
        !glDrawArrays)
        return -1;
    glUseProgram(prog);
    GLuint vbo = 0;
    glGenBuffers(1, &vbo);
    glBindBuffer(GL_ARRAY_BUFFER, vbo);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    GLint pos = glGetAttribLocation(prog, pos_name);
    GLint tex = tex_name ? glGetAttribLocation(prog, tex_name) : -1;
    if (pos >= 0) {
        glEnableVertexAttribArray((GLuint)pos);
        glVertexAttribPointer((GLuint)pos, 2, GL_FLOAT, 0, 16, (const void *)0);
    }
    if (tex >= 0) {
        glEnableVertexAttribArray((GLuint)tex);
        glVertexAttribPointer((GLuint)tex, 2, GL_FLOAT, 0, 16, (const void *)8);
    }
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    return 0;
}

int main(void) {
    /* User writes to /dev/kmsg are ratelimited unless the sysctl says "on";
     * the test prints ~30 lines in a few seconds, so lift the limit. */
    int sysctl = open("/proc/sys/kernel/printk_devkmsg", O_WRONLY | O_CLOEXEC);
    if (sysctl >= 0) {
        (void)!write(sysctl, "on", 2);
        close(sysctl);
    }

    kmsg_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    p("GPUPT: start kmsg_fd=%d\n", kmsg_fd);

    int drm = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
    if (drm < 0) {
        p("GPUPT: open renderD128 failed: %s\n", strerror(errno));
        return 1;
    }

    for (int i = 0; i < 5; i++) {
        struct drm_etnaviv_param gp;
        memset(&gp, 0, sizeof(gp));
        gp.pipe = ETNA_PIPE_3D;
        gp.param = ETNAVIV_PARAM_GPU_FEATURES_0 + i;
        if (ioctl(drm, DRM_IOCTL_ETNAVIV_GET_PARAM, &gp) == 0)
            p("GPUPT: features%d = %#llx\n", i,
                   (unsigned long long)gp.value);
        else
            p("GPUPT: features%d ioctl failed: %s\n", i, strerror(errno));
    }

    struct drm_etnaviv_gem_new gn;
    struct drm_prime_handle ph;
    struct drm_gem_close gc;
    memset(&gn, 0, sizeof(gn));
    gn.size = (uint32_t)W * H * 4;
    gn.flags = ETNA_BO_UNCACHED;
    if (ioctl(drm, DRM_IOCTL_ETNAVIV_GEM_NEW, &gn) != 0) {
        p("GPUPT: GEM_NEW failed: %s\n", strerror(errno));
        return 1;
    }
    memset(&ph, 0, sizeof(ph));
    ph.handle = gn.handle;
    ph.flags = DRM_CLOEXEC | DRM_RDWR;
    if (ioctl(drm, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph) != 0) {
        p("GPUPT: HANDLE_TO_FD failed: %s\n", strerror(errno));
        return 1;
    }
    memset(&gc, 0, sizeof(gc));
    gc.handle = gn.handle;
    ioctl(drm, DRM_IOCTL_GEM_CLOSE, &gc);
    uint32_t *cpu = (uint32_t *)mmap(NULL, (size_t)W * H * 4, PROT_READ | PROT_WRITE,
                                     MAP_SHARED, ph.fd, 0);
    if (cpu == MAP_FAILED) {
        p("GPUPT: dma-buf mmap failed: %s\n", strerror(errno));
        return 1;
    }
    p("GPUPT: gem fd=%d cpu=%p\n", ph.fd, (void *)cpu);

    lib = dlopen("/system/lib/egl/libGLES_mesa.so", RTLD_NOW);
    if (!lib) {
        p("GPUPT: dlopen Mesa failed: %s\n", dlerror());
        return 1;
    }

    GET(EGLDisplay (*)(EGLenum, void *, const EGLint *), eglGetPlatformDisplayEXT, "eglGetPlatformDisplayEXT");
    GET(EGLBoolean (*)(EGLDisplay, EGLint *, EGLint *), eglInitialize, "eglInitialize");
    GET(EGLBoolean (*)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *), eglChooseConfig, "eglChooseConfig");
    GET(EGLContext (*)(EGLDisplay, EGLConfig, EGLContext, const EGLint *), eglCreateContext, "eglCreateContext");
    GET(EGLBoolean (*)(EGLDisplay, EGLSurface, EGLSurface, EGLContext), eglMakeCurrent, "eglMakeCurrent");
    GET(EGLBoolean (*)(EGLenum), eglBindAPI, "eglBindAPI");
    GET(EGLint (*)(void), eglGetError, "eglGetError");
    GET(const char *(*)(EGLDisplay, EGLint), eglQueryString, "eglQueryString");
    GET(EGLImageKHR (*)(EGLDisplay, EGLContext, EGLenum, void *, const EGLint *),
        eglCreateImageKHR, "eglCreateImageKHR");
    REQ(eglGetPlatformDisplayEXT); REQ(eglInitialize); REQ(eglChooseConfig);
    REQ(eglCreateContext); REQ(eglMakeCurrent); REQ(eglBindAPI); REQ(eglGetError);

    EGLDisplay dpy = eglGetPlatformDisplayEXT(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL);
    EGLint major = 0, minor = 0;
    if (!dpy || !eglInitialize(dpy, &major, &minor)) {
        p("GPUPT: eglInitialize failed %#x\n", eglGetError());
        return 1;
    }
    p("GPUPT: EGL %d.%d\n", major, minor);
    if (eglQueryString)
        p("GPUPT: egl extensions: %s\n", eglQueryString(dpy, EGL_EXTENSIONS));

    if (!eglBindAPI(EGL_OPENGL_ES_API)) {
        p("GPUPT: eglBindAPI failed\n");
        return 1;
    }
    const EGLint cfg_attr[] = {EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
                               EGL_SURFACE_TYPE, 0, EGL_NONE};
    EGLConfig cfg = NULL;
    EGLint ncfg = 0;
    if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
        p("GPUPT: eglChooseConfig failed\n");
        return 1;
    }
    const EGLint ctx_attr[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
    if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
        p("GPUPT: eglMakeCurrent failed %#x\n", eglGetError());
        return 1;
    }

    GET(const char *(*)(GLenum), glGetString, "glGetString");
    GET(GLenum (*)(void), glGetError, "glGetError");
    GET(void (*)(GLint, GLint, GLint, GLint), glViewport, "glViewport");
    GET(void (*)(GLfloat, GLfloat, GLfloat, GLfloat), glClearColor, "glClearColor");
    GET(void (*)(GLenum), glClear, "glClear");
    GET(void (*)(void), glFinish, "glFinish");
    GET(void (*)(GLint, GLint, GLint, GLint, GLenum, GLenum, void *), glReadPixels, "glReadPixels");
    GET(void (*)(GLint, GLuint *), glGenFramebuffers, "glGenFramebuffers");
    GET(void (*)(GLenum, GLuint), glBindFramebuffer, "glBindFramebuffer");
    GET(void (*)(GLint, GLuint *), glGenRenderbuffers, "glGenRenderbuffers");
    GET(void (*)(GLenum, GLuint), glBindRenderbuffer, "glBindRenderbuffer");
    GET(void (*)(GLenum, GLenum, GLint, GLint), glRenderbufferStorage, "glRenderbufferStorage");
    GET(void (*)(GLenum, GLenum, GLenum, GLuint), glFramebufferRenderbuffer, "glFramebufferRenderbuffer");
    GET(GLenum (*)(GLenum), glCheckFramebufferStatus, "glCheckFramebufferStatus");
    GET(void (*)(GLint, GLuint *), glGenTextures, "glGenTextures");
    GET(void (*)(GLenum, GLuint), glBindTexture, "glBindTexture");
    GET(void (*)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *),
        glTexImage2D, "glTexImage2D");
    GET(void (*)(GLenum, GLenum, GLint), glTexParameteri, "glTexParameteri");
    GET(void (*)(GLenum), glActiveTexture, "glActiveTexture");
    GET(void (*)(GLint, GLint), glUniform1i, "glUniform1i");
    GET(void (*)(GLint, GLfloat, GLfloat, GLfloat, GLfloat), glUniform4f, "glUniform4f");
    GET(GLint (*)(GLuint, const char *), glGetUniformLocation, "glGetUniformLocation");
    GET(void (*)(GLenum, GLenum, GLenum, GLuint, GLint), glFramebufferTexture2D, "glFramebufferTexture2D");
    GET(void (*)(GLenum, void *), glEGLImageTargetTexture2DOES, "glEGLImageTargetTexture2DOES");
    GET(void (*)(GLenum), glDisable, "glDisable");
    REQ(glGetString); REQ(glGetError); REQ(glViewport); REQ(glClearColor);
    REQ(glClear); REQ(glFinish); REQ(glReadPixels); REQ(glGenFramebuffers);
    REQ(glBindFramebuffer); REQ(glGenRenderbuffers); REQ(glBindRenderbuffer);
    REQ(glRenderbufferStorage); REQ(glFramebufferRenderbuffer);
    REQ(glCheckFramebufferStatus); REQ(glGenTextures); REQ(glBindTexture);
    REQ(glTexImage2D); REQ(glTexParameteri); REQ(glActiveTexture);
    REQ(glGetUniformLocation); REQ(glFramebufferTexture2D);

    p("GPUPT: renderer=%s\n", glGetString(0x1F01));

    const char *vs_src =
        "attribute vec4 pos;\n"
        "attribute vec2 tex;\n"
        "varying vec2 vtex;\n"
        "void main() { gl_Position = pos; vtex = tex; }\n";
    const char *fs_const =
        "precision mediump float;\n"
        "uniform vec4 color;\n"
        "void main() { gl_FragColor = color; }\n";
    const char *fs_tex =
        "precision mediump float;\n"
        "uniform sampler2D s;\n"
        "varying vec2 vtex;\n"
        "void main() { gl_FragColor = texture2D(s, vtex); }\n";

    GLuint prog_const = make_program(vs_src, fs_const);
    GLuint prog_tex = make_program(vs_src, fs_tex);
    if (!prog_const || !prog_tex) return 1;
    p("GPUPT: programs ok const=%u tex=%u\n", prog_const, prog_tex);

    /* --- A: constant colour quad into a renderbuffer --- */
    GLuint fbo = 0, rb = 0;
    glGenFramebuffers(1, &fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glGenRenderbuffers(1, &rb);
    glBindRenderbuffer(GL_RENDERBUFFER, rb);
    glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 64, 64);
    glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb);
    p("GPUPT: A fbo status=%#x\n", glCheckFramebufferStatus(GL_FRAMEBUFFER));
    glViewport(0, 0, 64, 64);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    GLint color_loc = glGetUniformLocation(prog_const, "color");
    glUniform4f(color_loc, 0.25f, 0.5f, 0.75f, 1.0f);
    int dr = draw_quad(prog_const, "pos", "tex");
    glFinish();
    uint8_t pa[4] = {0, 0, 0, 0};
    glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pa);
    p("GPUPT: A draw=%d glerr=%#x pixel=%u,%u,%u,%u expect=64,128,191,255\n",
           dr, glGetError(), pa[0], pa[1], pa[2], pa[3]);

    /* --- B: 2x2 CPU texture sampled by a quad --- */
    static const uint8_t texels[2 * 2 * 4] = {
        255, 0, 0, 255,   /* red */
        0, 255, 0, 255,   /* green */
        0, 0, 255, 255,   /* blue */
        255, 255, 255, 255, /* white */
    };
    GLuint tex = 0;
    glGenTextures(1, &tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 2, 2, 0, GL_RGBA, GL_UNSIGNED_BYTE, texels);
    int uloc = glGetUniformLocation(prog_tex, "s");
    glUniform1i(uloc, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    dr = draw_quad(prog_tex, "pos", "tex");
    glFinish();
    uint8_t pb[4] = {0, 0, 0, 0};
    glReadPixels(16, 48, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pb);
    p("GPUPT: B draw=%d glerr=%#x pixel=%u,%u,%u,%u expect~=0,0,255,255\n",
           dr, glGetError(), pb[0], pb[1], pb[2], pb[3]);

    /* --- C: dma-buf EGLImage sampled by a quad --- */
    if (!eglCreateImageKHR || !glEGLImageTargetTexture2DOES) {
        p("GPUPT: C skipped (no EGLImage entry points)\n");
    } else {
        /* CPU pattern: four quadrants */
        for (int y = 0; y < H; y++) {
            for (int x = 0; x < W; x++) {
                uint32_t c;
                if (y < H / 2)
                    c = (x < W / 2) ? 0xffff0000u : 0xff00ff00u;
                else
                    c = (x < W / 2) ? 0xff0000ffu : 0xffffffffu;
                cpu[(size_t)y * W + x] = c;
            }
        }
        const EGLint img_attr[] = {
            EGL_WIDTH, W,
            EGL_HEIGHT, H,
            EGL_LINUX_DRM_FOURCC_EXT, (EGLint)FOURCC_ABGR8888,
            EGL_DMA_BUF_PLANE0_FD_EXT, ph.fd,
            EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
            EGL_DMA_BUF_PLANE0_PITCH_EXT, W * 4,
            EGL_NONE,
        };
        EGLImageKHR img = eglCreateImageKHR(dpy, EGL_NO_CONTEXT,
                                            EGL_LINUX_DMA_BUF_EXT, NULL, img_attr);
        p("GPUPT: C eglCreateImageKHR=%p err=%#x (cpu pattern 4 quadrants)\n",
               (void *)img, eglGetError());
        if (img && img != EGL_NO_IMAGE_KHR) {
            GLuint etex = 0;
            glGenTextures(1, &etex);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, etex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
            glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
            p("GPUPT: C texture bind glerr=%#x\n", glGetError());
            glUniform1i(uloc, 0);
            glClear(GL_COLOR_BUFFER_BIT);
            glViewport(0, 0, 64, 64);
            dr = draw_quad(prog_tex, "pos", "tex");
            glFinish();
            uint8_t pc[4] = {0, 0, 0, 0};
            glReadPixels(16, 48, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pc);
            p("GPUPT: C draw=%d glerr=%#x pixel=%u,%u,%u,%u expect~=0,0,255,255\n",
                   dr, glGetError(), pc[0], pc[1], pc[2], pc[3]);
        }
    }

    /* --- D: clear into the dma-buf EGLImage FBO, GPU + CPU readback --- */
    if (!eglCreateImageKHR) {
        p("GPUPT: D skipped\n");
    } else {
        const EGLint img_attr[] = {
            EGL_WIDTH, W,
            EGL_HEIGHT, H,
            EGL_LINUX_DRM_FOURCC_EXT, (EGLint)FOURCC_ABGR8888,
            EGL_DMA_BUF_PLANE0_FD_EXT, ph.fd,
            EGL_DMA_BUF_PLANE0_OFFSET_EXT, 0,
            EGL_DMA_BUF_PLANE0_PITCH_EXT, W * 4,
            EGL_NONE,
        };
        EGLImageKHR img = eglCreateImageKHR(dpy, EGL_NO_CONTEXT,
                                            EGL_LINUX_DMA_BUF_EXT, NULL, img_attr);
        p("GPUPT: D eglCreateImageKHR=%p err=%#x\n", (void *)img, eglGetError());
        if (img && img != EGL_NO_IMAGE_KHR) {
            memset(cpu, 0, (size_t)W * H * 4);
            GLuint dtex = 0, dfbo = 0;
            glGenTextures(1, &dtex);
            glActiveTexture(GL_TEXTURE0);
            glBindTexture(GL_TEXTURE_2D, dtex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
            glEGLImageTargetTexture2DOES(GL_TEXTURE_2D, img);
            glGenFramebuffers(1, &dfbo);
            glBindFramebuffer(GL_FRAMEBUFFER, dfbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
                                   GL_TEXTURE_2D, dtex, 0);
            GLenum st = glCheckFramebufferStatus(GL_FRAMEBUFFER);
            p("GPUPT: D fbo status=%#x (complete=%#x)\n", st, GL_FRAMEBUFFER_COMPLETE);
            glViewport(0, 0, W, H);
            glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
            glClear(GL_COLOR_BUFFER_BIT);
            glFinish();
            uint8_t pd[4] = {0, 0, 0, 0};
            glReadPixels(W / 2, H / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, pd);
            p("GPUPT: D-gpu clear glerr=%#x pixel=%u,%u,%u,%u expect~=64,128,191,255\n",
                   glGetError(), pd[0], pd[1], pd[2], pd[3]);
            uint32_t c0 = cpu[0];
            uint32_t cc = cpu[(size_t)(H / 2) * W + W / 2];
            p("GPUPT: D-cpu c0=%08x center=%08x expect~=ffbf8040\n", c0, cc);
        }
    }

    glFinish();
    p("GPUPT: done\n");
    return 0;
}
