// hws10101u: offscreen Mesa/etnaviv smoke test.
//
// Loads libGLES_mesa.so directly (bypassing Android's EGL loader so the
// SwiftShader vendor EGL stays untouched), creates a surfaceless EGL context,
// renders one clear into an FBO and reads the pixel back. Prints a single
// "SMOKE:" line per step so the relay (kmsg) shows where it failed.
//
// Expected when etnaviv is healthy:
//   SMOKE: renderer=Vivante GC4000 (etnaviv) version=OpenGL ES 3.0 ...
//   SMOKE: clear pixel = 64,128,191,255
//   SMOKE: PASS

#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>

#include <drm/drm.h>
#include <drm/etnaviv_drm.h>

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef void *EGLSurface;
typedef int32_t EGLint;
typedef uint32_t EGLBoolean;
typedef uint32_t EGLenum;

#define EGL_NO_SURFACE ((EGLSurface)0)
#define EGL_NO_CONTEXT ((EGLContext)0)
#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_ES2_BIT 0x0004
#define EGL_SURFACE_TYPE 0x3033
#define EGL_NONE 0x3038
#define EGL_CONTEXT_CLIENT_VERSION 0x3098
#define EGL_OPENGL_ES_API 0x30A0

typedef EGLDisplay (*PFN_getPlatformDisplayEXT)(EGLenum, void *, const EGLint *);
typedef EGLBoolean (*PFN_eglInitialize)(EGLDisplay, EGLint *, EGLint *);
typedef EGLBoolean (*PFN_eglChooseConfig)(EGLDisplay, const EGLint *, EGLConfig *,
					  EGLint, EGLint *);
typedef EGLContext (*PFN_eglCreateContext)(EGLDisplay, EGLConfig, EGLContext,
					   const EGLint *);
typedef EGLBoolean (*PFN_eglMakeCurrent)(EGLDisplay, EGLSurface, EGLSurface,
					 EGLContext);
typedef EGLBoolean (*PFN_eglBindAPI)(EGLenum);
typedef EGLint (*PFN_eglGetError)(void);
typedef void *(*PFN_getProcAddress)(const char *);

typedef uint32_t GLuint;
typedef int32_t GLint;
typedef uint32_t GLenum;

#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_RGBA8 0x8058
#define GL_RGBA 0x1908
#define GL_UNSIGNED_BYTE 0x1401
#define GL_COLOR_BUFFER_BIT 0x00004000
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_RENDERER 0x1F01
#define GL_VENDOR 0x1F00
#define GL_VERSION 0x1F02

/*
 * The test binary and the Mesa stack live on the system partition, so plain
 * dlopen() from the "default" linker namespace works. (A vendor EGL driver
 * would need android_dlopen_ext() + the vendor namespace, because the default
 * namespace cannot see /vendor/lib once linkerconfig isolates it.)
 */
int main(void)
{
	/*
	 * dma-buf round trip, straight from this binary: allocate an etnaviv
	 * GEM object, export it and import it again on a fresh render-node fd
	 * (the same thing SF's EGL does with the gralloc buffers). This tells
	 * kernel-side import failures apart from gralloc-side ones.
	 */
	{
		int fd1 = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
		struct drm_etnaviv_gem_new gn;
		struct drm_prime_handle ph;
		struct drm_gem_close gc;
		struct drm_prime_handle imp, imp2;
		int r1, r2, r3, r4, fd2;

		memset(&gn, 0, sizeof(gn));
		gn.size = 1920u * 1200u * 4u;
		gn.flags = ETNA_BO_UNCACHED;
		errno = 0;
		r1 = ioctl(fd1, DRM_IOCTL_ETNAVIV_GEM_NEW, &gn);
		printf("SMOKE: gem_new=%d errno=%d handle=%u\n", r1, r1 ? errno : 0,
		       gn.handle);

		memset(&ph, 0, sizeof(ph));
		ph.handle = gn.handle;
		ph.flags = DRM_CLOEXEC | DRM_RDWR;
		errno = 0;
		r2 = ioctl(fd1, DRM_IOCTL_PRIME_HANDLE_TO_FD, &ph);
		printf("SMOKE: handle_to_fd=%d errno=%d fd=%d\n", r2, r2 ? errno : 0,
		       ph.fd);

		memset(&gc, 0, sizeof(gc));
		gc.handle = gn.handle;
		ioctl(fd1, DRM_IOCTL_GEM_CLOSE, &gc);

		fd2 = open("/dev/dri/renderD128", O_RDWR | O_CLOEXEC);
		memset(&imp, 0, sizeof(imp));
		imp.fd = ph.fd;
		imp.flags = DRM_CLOEXEC;
		errno = 0;
		r3 = ioctl(fd2, DRM_IOCTL_PRIME_FD_TO_HANDLE, &imp);
		printf("SMOKE: fd_to_handle(other fd)=%d errno=%d handle=%u\n", r3,
		       r3 ? errno : 0, imp.handle);

		memset(&imp2, 0, sizeof(imp2));
		imp2.fd = ph.fd;
		imp2.flags = DRM_CLOEXEC;
		errno = 0;
		r4 = ioctl(fd1, DRM_IOCTL_PRIME_FD_TO_HANDLE, &imp2);
		printf("SMOKE: fd_to_handle(same fd)=%d errno=%d handle=%u\n", r4,
		       r4 ? errno : 0, imp2.handle);

		if (fd2 >= 0)
			close(fd2);
		if (fd1 >= 0)
			close(fd1);
	}

	const char *path = "/system/lib/egl/libGLES_mesa.so";
	void *h = dlopen(path, RTLD_NOW);
	if (!h) {
		printf("SMOKE: dlopen %s failed: %s\n", path, dlerror());
		return 1;
	}

	PFN_getProcAddress getProc =
		(PFN_getProcAddress)dlsym(h, "eglGetProcAddress");
	PFN_eglInitialize eglInitialize =
		(PFN_eglInitialize)dlsym(h, "eglInitialize");
	PFN_eglChooseConfig eglChooseConfig =
		(PFN_eglChooseConfig)dlsym(h, "eglChooseConfig");
	PFN_eglCreateContext eglCreateContext =
		(PFN_eglCreateContext)dlsym(h, "eglCreateContext");
	PFN_eglMakeCurrent eglMakeCurrent =
		(PFN_eglMakeCurrent)dlsym(h, "eglMakeCurrent");
	PFN_eglBindAPI eglBindAPI = (PFN_eglBindAPI)dlsym(h, "eglBindAPI");
	PFN_eglGetError eglGetError = (PFN_eglGetError)dlsym(h, "eglGetError");
	PFN_getPlatformDisplayEXT getPlatformDisplay =
		(PFN_getPlatformDisplayEXT)getProc("eglGetPlatformDisplayEXT");

	if (!getProc || !eglInitialize || !eglChooseConfig ||
	    !eglCreateContext || !eglMakeCurrent || !eglBindAPI ||
	    !eglGetError || !getPlatformDisplay) {
		printf("SMOKE: missing EGL entry points\n");
		return 1;
	}

	EGLDisplay dpy = getPlatformDisplay(EGL_PLATFORM_SURFACELESS_MESA,
					    (void *)0, NULL);
	if (!dpy) {
		printf("SMOKE: eglGetPlatformDisplay failed %#x\n", eglGetError());
		return 1;
	}

	EGLint major, minor;
	if (!eglInitialize(dpy, &major, &minor)) {
		printf("SMOKE: eglInitialize failed %#x\n", eglGetError());
		return 1;
	}
	printf("SMOKE: EGL %d.%d, surfaceless display ok\n", major, minor);

	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		printf("SMOKE: eglBindAPI failed %#x\n", eglGetError());
		return 1;
	}

	const EGLint cfg_attr[] = {
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_SURFACE_TYPE, 0,
		EGL_NONE
	};
	EGLConfig cfg = NULL;
	EGLint ncfg = 0;
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &ncfg) || ncfg < 1) {
		printf("SMOKE: eglChooseConfig failed %#x (n=%d)\n",
		       eglGetError(), ncfg);
		return 1;
	}

	const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (!ctx) {
		printf("SMOKE: eglCreateContext failed %#x\n", eglGetError());
		return 1;
	}
	if (!eglMakeCurrent(dpy, EGL_NO_SURFACE, EGL_NO_SURFACE, ctx)) {
		printf("SMOKE: eglMakeCurrent(surfaceless) failed %#x\n",
		       eglGetError());
		return 1;
	}

	/* GL entry points: Mesa exports them through eglGetProcAddress. */
	auto glGetString =
		reinterpret_cast<const char *(*)(GLenum)>(getProc("glGetString"));
	auto glClearColor =
		reinterpret_cast<void (*)(float, float, float, float)>(
			getProc("glClearColor"));
	auto glClear = reinterpret_cast<void (*)(GLenum)>(getProc("glClear"));
	auto glViewport = reinterpret_cast<void (*)(GLint, GLint, GLint, GLint)>(
		getProc("glViewport"));
	auto glGenFramebuffers =
		reinterpret_cast<void (*)(GLint, GLuint *)>(
			getProc("glGenFramebuffers"));
	auto glBindFramebuffer =
		reinterpret_cast<void (*)(GLenum, GLuint)>(
			getProc("glBindFramebuffer"));
	auto glGenRenderbuffers =
		reinterpret_cast<void (*)(GLint, GLuint *)>(
			getProc("glGenRenderbuffers"));
	auto glBindRenderbuffer =
		reinterpret_cast<void (*)(GLenum, GLuint)>(
			getProc("glBindRenderbuffer"));
	auto glRenderbufferStorage =
		reinterpret_cast<void (*)(GLenum, GLenum, GLint, GLint)>(
			getProc("glRenderbufferStorage"));
	auto glFramebufferRenderbuffer =
		reinterpret_cast<void (*)(GLenum, GLenum, GLenum, GLuint)>(
			getProc("glFramebufferRenderbuffer"));
	auto glCheckFramebufferStatus =
		reinterpret_cast<GLenum (*)(GLenum)>(
			getProc("glCheckFramebufferStatus"));
	auto glReadPixels =
		reinterpret_cast<void (*)(GLint, GLint, GLint, GLint, GLenum,
					  GLenum, void *)>(getProc("glReadPixels"));
	auto glFinish = reinterpret_cast<void (*)(void)>(getProc("glFinish"));

	if (!glGetString || !glClearColor || !glClear || !glViewport ||
	    !glGenFramebuffers || !glBindFramebuffer || !glGenRenderbuffers ||
	    !glBindRenderbuffer || !glRenderbufferStorage ||
	    !glFramebufferRenderbuffer || !glCheckFramebufferStatus ||
	    !glReadPixels || !glFinish) {
		printf("SMOKE: missing GL entry points\n");
		return 1;
	}

	printf("SMOKE: GL_VENDOR=%s\n", glGetString(GL_VENDOR));
	printf("SMOKE: GL_RENDERER=%s\n", glGetString(GL_RENDERER));
	printf("SMOKE: GL_VERSION=%s\n", glGetString(GL_VERSION));

	GLuint fb = 0, rb = 0;
	glGenFramebuffers(1, &fb);
	glBindFramebuffer(GL_FRAMEBUFFER, fb);
	glGenRenderbuffers(1, &rb);
	glBindRenderbuffer(GL_RENDERBUFFER, rb);
	glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, 64, 64);
	glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0,
				  GL_RENDERBUFFER, rb);
	if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
		printf("SMOKE: FBO incomplete\n");
		return 1;
	}

	glViewport(0, 0, 64, 64);
	glClearColor(0.25f, 0.5f, 0.75f, 1.0f);
	glClear(GL_COLOR_BUFFER_BIT);
	glFinish();

	uint8_t px[4] = { 0, 0, 0, 0 };
	glReadPixels(0, 0, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	printf("SMOKE: clear pixel = %u,%u,%u,%u\n", px[0], px[1], px[2], px[3]);

	if (px[0] > 50 && px[0] < 80 && px[1] > 110 && px[1] < 145 &&
	    px[2] > 175 && px[2] < 210) {
		printf("SMOKE: PASS\n");
		return 0;
	}
	printf("SMOKE: FAIL (unexpected pixel)\n");
	return 1;
}
