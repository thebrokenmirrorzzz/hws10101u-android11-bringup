// hws10101u: GPU fill-rate benchmark.
//
// The display is stuck around 5 fps with the GPU reported 100% busy, and the
// vendor's DVFS table says profile 4 (what we program, 0x0000C182) is 480 MHz
// while profile 0 (the bootloader default) is 58 MHz.  The two hypotheses
// predict very different per-frame fill:
//
//   480 MHz -> ~420-500 Mpix/s, so a 131 ms composite job would cover 60 Mpix
//              (27 full-screen passes) - implausible for a simple UI.
//    58 MHz -> ~55-65 Mpix/s, so the same job covers ~7 Mpix (3 passes).
//
// Reading G3D_CLK_PROFILE back only proves the *request* register, not the PLL.
// This benchmark measures the effective fill rate with the same Mesa/etnaviv
// path the compositor uses, so the result decides:
//   BENCH: fill=NNN Mpix/s        (expect >=200 at 480 MHz, ~50 at 58 MHz)
//
// Every line starts with "BENCH:" and is written straight to /dev/kmsg.

#include <dlfcn.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef int32_t EGLint;
typedef uint32_t EGLBoolean;
typedef uint32_t EGLenum;

#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_NO_SURFACE ((EGLSurface)0)
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_SURFACE_TYPE 0x3033
#define EGL_NONE 0x3038
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API 0x30A0

typedef uint32_t GLuint;
typedef int32_t GLint;
typedef uint32_t GLenum;
typedef int32_t GLsizei;
typedef long GLsizeiptr;
typedef float GLfloat;
typedef int32_t GLboolean;

#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_RGBA8 0x8058
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_ARRAY_BUFFER 0x8892
#define GL_STATIC_DRAW 0x88E4
#define GL_FLOAT 0x1406
#define GL_TRIANGLE_STRIP 0x0005
#define GL_VERTEX_SHADER 0x8B31
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_BLEND 0x0BE2
#define GL_SRC_ALPHA 0x0302
#define GL_ONE_MINUS_SRC_ALPHA 0x0303
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02

static int kmsg_fd = -1;

static void p(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	size_t n;

	va_start(ap, fmt);
	vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	fputs(buf, stdout);
	fflush(stdout);
	if (kmsg_fd >= 0) {
		n = strlen(buf);
		if (n && buf[n - 1] == '\n')
			buf[--n] = '\0';
		if (n)
			(void)!write(kmsg_fd, buf, n);
	}
}

static void *lib;
static void *sym(const char *name)
{
	void *r = dlsym(lib, name);

	if (!r)
		r = ((void *(*)(const char *))dlsym(lib, "eglGetProcAddress"))(name);
	return r;
}

template <typename T>
static T sym_fn(const char *name)
{
	return (T)sym(name);
}

#define GET(type, var, name) auto var = sym_fn<type>(name)

static int64_t now_us(void)
{
	struct timespec ts;

	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (int64_t)ts.tv_sec * 1000000 + ts.tv_nsec / 1000;
}

static GLuint make_program(const char *vs_src, const char *fs_src)
{
	GET(GLuint (*)(GLenum), glCreateShader, "glCreateShader");
	GET(void (*)(GLuint, GLsizei, const char *const *, const GLint *),
	    glShaderSource, "glShaderSource");
	GET(void (*)(GLuint), glCompileShader, "glCompileShader");
	GET(void (*)(GLuint, GLenum, GLint *), glGetShaderiv, "glGetShaderiv");
	GET(GLuint (*)(void), glCreateProgram, "glCreateProgram");
	GET(void (*)(GLuint, GLuint), glAttachShader, "glAttachShader");
	GET(void (*)(GLuint), glLinkProgram, "glLinkProgram");
	GET(void (*)(GLuint, GLenum, GLint *), glGetProgramiv, "glGetProgramiv");
	GLint ok = 0;

	if (!glCreateShader || !glShaderSource || !glCompileShader ||
	    !glGetShaderiv || !glCreateProgram || !glAttachShader ||
	    !glLinkProgram || !glGetProgramiv)
		return 0;

	GLuint vs = glCreateShader(GL_VERTEX_SHADER);
	glShaderSource(vs, 1, &vs_src, NULL);
	glCompileShader(vs);
	glGetShaderiv(vs, GL_COMPILE_STATUS, &ok);
	if (!ok)
		return 0;

	GLuint fs = glCreateShader(GL_FRAGMENT_SHADER);
	glShaderSource(fs, 1, &fs_src, NULL);
	glCompileShader(fs);
	glGetShaderiv(fs, GL_COMPILE_STATUS, &ok);
	if (!ok)
		return 0;

	GLuint prog = glCreateProgram();
	glAttachShader(prog, vs);
	glAttachShader(prog, fs);
	glLinkProgram(prog);
	glGetProgramiv(prog, GL_LINK_STATUS, &ok);
	return ok ? prog : 0;
}

static const GLfloat quad[] = {
	-1.0f, -1.0f,  1.0f, -1.0f,
	-1.0f,  1.0f,  1.0f,  1.0f,
};

int main(void)
{
	const int W = 1920, H = 1200;
	const int N = 20;
	double mpix;

	kmsg_fd = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
	{
		int sysctl = open("/proc/sys/kernel/printk_devkmsg",
				  O_WRONLY | O_CLOEXEC);

		if (sysctl >= 0) {
			(void)!write(sysctl, "on", 2);
			close(sysctl);
		}
	}

	lib = dlopen("/system/lib/egl/libGLES_mesa.so", RTLD_NOW);
	if (!lib) {
		p("BENCH: dlopen failed: %s", dlerror());
		return 1;
	}

	GET(EGLDisplay (*)(EGLenum, void *, const EGLint *), getPlatformDisplay,
	    "eglGetPlatformDisplayEXT");
	GET(EGLBoolean (*)(EGLDisplay, EGLint *, EGLint *), eglInitialize,
	    "eglInitialize");
	GET(EGLBoolean (*)(EGLDisplay, const EGLint *, EGLConfig *, EGLint,
			   EGLint *), eglChooseConfig, "eglChooseConfig");
	GET(EGLContext (*)(EGLDisplay, EGLConfig, EGLContext, const EGLint *),
	    eglCreateContext, "eglCreateContext");
	GET(EGLBoolean (*)(EGLDisplay, EGLSurface, EGLSurface, EGLContext),
	    eglMakeCurrent, "eglMakeCurrent");
	GET(EGLBoolean (*)(EGLenum), eglBindAPI, "eglBindAPI");
	if (!getPlatformDisplay || !eglInitialize || !eglChooseConfig ||
	    !eglCreateContext || !eglMakeCurrent || !eglBindAPI) {
		p("BENCH: missing EGL symbols");
		return 1;
	}

	EGLDisplay dpy = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA, NULL,
					    NULL);
	EGLint major = 0, minor = 0;
	if (!dpy || !eglInitialize(dpy, &major, &minor)) {
		p("BENCH: eglInitialize failed");
		return 1;
	}

	eglBindAPI(EGL_OPENGL_ES_API);
	const EGLint cfg_attr[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
				    EGL_SURFACE_TYPE, 0, EGL_NONE };
	EGLConfig cfg = NULL;
	EGLint ncfg = 0;
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
		p("BENCH: eglChooseConfig failed");
		return 1;
	}
	const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (!ctx || !eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		p("BENCH: eglMakeCurrent failed");
		return 1;
	}

	GET(const char *(*)(GLenum), glGetString, "glGetString");
	GET(void (*)(GLint, GLint, GLint, GLint), glViewport, "glViewport");
	GET(void (*)(GLfloat, GLfloat, GLfloat, GLfloat), glClearColor,
	    "glClearColor");
	GET(void (*)(GLenum), glClear, "glClear");
	GET(void (*)(void), glFinish, "glFinish");
	GET(void (*)(GLint, GLuint *), glGenFramebuffers, "glGenFramebuffers");
	GET(void (*)(GLenum, GLuint), glBindFramebuffer, "glBindFramebuffer");
	GET(void (*)(GLint, GLuint *), glGenRenderbuffers, "glGenRenderbuffers");
	GET(void (*)(GLenum, GLuint), glBindRenderbuffer, "glBindRenderbuffer");
	GET(void (*)(GLenum, GLenum, GLint, GLint), glRenderbufferStorage,
	    "glRenderbufferStorage");
	GET(void (*)(GLenum, GLenum, GLenum, GLuint),
	    glFramebufferRenderbuffer, "glFramebufferRenderbuffer");
	GET(GLenum (*)(GLenum), glCheckFramebufferStatus,
	    "glCheckFramebufferStatus");
	GET(void (*)(GLuint), glUseProgram, "glUseProgram");
	GET(GLint (*)(GLuint, const char *), glGetAttribLocation,
	    "glGetAttribLocation");
	GET(void (*)(GLsizei, GLuint *), glGenBuffers, "glGenBuffers");
	GET(void (*)(GLenum, GLuint), glBindBuffer, "glBindBuffer");
	GET(void (*)(GLenum, GLsizeiptr, const void *, GLenum), glBufferData,
	    "glBufferData");
	GET(void (*)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *),
	    glVertexAttribPointer, "glVertexAttribPointer");
	GET(void (*)(GLuint), glEnableVertexAttribArray,
	    "glEnableVertexAttribArray");
	GET(void (*)(GLenum, GLint, GLsizei), glDrawArrays, "glDrawArrays");
	GET(void (*)(GLenum), glEnable, "glEnable");
	GET(void (*)(GLenum, GLenum, GLenum, GLenum), glBlendFuncSeparate,
	    "glBlendFuncSeparate");
	GET(GLint (*)(GLuint, const char *), glGetUniformLocation,
	    "glGetUniformLocation");
	GET(void (*)(GLint, GLfloat, GLfloat, GLfloat, GLfloat), glUniform4f,
	    "glUniform4f");
	if (!glGetString || !glViewport || !glClearColor || !glClear ||
	    !glFinish || !glGenFramebuffers || !glBindFramebuffer ||
	    !glGenRenderbuffers || !glBindRenderbuffer || !glRenderbufferStorage ||
	    !glFramebufferRenderbuffer || !glCheckFramebufferStatus ||
	    !glUseProgram || !glGetAttribLocation || !glGenBuffers ||
	    !glBindBuffer || !glBufferData || !glVertexAttribPointer ||
	    !glEnableVertexAttribArray || !glDrawArrays || !glEnable ||
	    !glBlendFuncSeparate || !glGetUniformLocation || !glUniform4f) {
		p("BENCH: missing GL symbols");
		return 1;
	}

	p("BENCH: renderer=%s", glGetString(GL_RENDERER));
	p("BENCH: version=%s", glGetString(GL_VERSION));

	GLuint fbo = 0, rb = 0;
	glGenFramebuffers(1, &fbo);
	glBindFramebuffer(GL_FRAMEBUFFER, fbo);
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, W, H);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
				  GL_RENDERBUFFER, rb);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		p("BENCH: FBO incomplete");
		return 1;
	}
	glViewport(0, 0, W, H);

	const char *vs_src =
		"attribute vec4 pos;\n"
		"void main() { gl_Position = pos; }\n";
	const char *fs_src =
		"precision mediump float;\n"
		"uniform vec4 color;\n"
		"void main() { gl_FragColor = color; }\n";
	GLuint prog = make_program(vs_src, fs_src);
	if (!prog) {
		p("BENCH: shader build failed");
		return 1;
	}
	glUseProgram(prog);
	GLuint vbo = 0;
	glGenBuffers(1, &vbo);
	glBindBuffer(GL_ARRAY_BUFFER, vbo);
	glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
	GLint pos = glGetAttribLocation(prog, "pos");
	glEnableVertexAttribArray((GLuint)pos);
	glVertexAttribPointer((GLuint)pos, 2, GL_FLOAT, 0, 8, (const void *)0);
	glUniform4f(glGetUniformLocation(prog, "color"), 0.2f, 0.4f, 0.6f, 1.0f);

	/*
	 * The FBO is a driver-owned renderbuffer (tiled), so this measures the
	 * shader/rasteriser path only - no tiled->linear resolve involved.
	 */
	mpix = (double)N * W * H / 1e6;

	/* warm up: first draws pull in the shader compiler */
	for (int i = 0; i < 3; i++)
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glFinish();

	int64_t t0 = now_us();
	for (int i = 0; i < N; i++)
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glFinish();
	int64_t t1 = now_us();
	p("BENCH: fill  = %.1f Mpix/s (%lld us for %d fullscreen quads)",
	  mpix * 1e6 / (double)(t1 - t0 > 0 ? t1 - t0 : 1),
	  (long long)(t1 - t0), N);

	glEnable(GL_BLEND);
	glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_SRC_ALPHA,
			    GL_ONE_MINUS_SRC_ALPHA);
	t0 = now_us();
	for (int i = 0; i < N; i++)
		glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
	glFinish();
	t1 = now_us();
	p("BENCH: blend = %.1f Mpix/s (%lld us for %d blended quads)",
	  mpix * 1e6 / (double)(t1 - t0 > 0 ? t1 - t0 : 1),
	  (long long)(t1 - t0), N);

	t0 = now_us();
	for (int i = 0; i < N; i++)
		glClear(GL_COLOR_BUFFER_BIT);
	glFinish();
	t1 = now_us();
	p("BENCH: clear = %.1f Mpix/s (%lld us for %d clears)",
	  mpix * 1e6 / (double)(t1 - t0 > 0 ? t1 - t0 : 1),
	  (long long)(t1 - t0), N);

	p("BENCH: done");
	return 0;
}
