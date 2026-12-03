/*
 * GPU → fb0 通路验证（EC6109-U / lima Mali-450）
 *
 * 流程：EGL surfaceless 上下文 → GPU 渲染 → glReadPixels 读回 →
 *       写入 /dev/fb0 → HDMI 显示。
 *
 * 这验证的是完整图形链路：GPU 算出来的像素能真正上屏。
 * 不碰任何显示驱动寄存器，也不依赖 KMS。
 *
 * 构建: gcc -O2 -o gpu2fb gpu2fb.c -lEGL -lGLESv2
 * 运行: ./gpu2fb [模式]     模式 = gradient|rings|text|moving
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>
#include <linux/fb.h>

#define FB_PATH "/dev/fb0"

static const char *vs_src =
	"attribute vec2 pos;\n"
	"varying vec2 vp;\n"
	"uniform float t;\n"
	"void main() {\n"
	"  vp = pos;\n"
	"  gl_Position = vec4(pos, 0.0, 1.0);\n"
	"}\n";

/* 渐变 + 旋转色环 + 时间动画，能一眼看出 GPU 真的在算 */
static const char *fs_src =
	"precision mediump float;\n"
	"varying vec2 vp;\n"
	"uniform float t;\n"
	"uniform int mode;\n"
	"void main() {\n"
	"  float r = length(vp);\n"
	"  float a = atan(vp.y, vp.x);\n"
	"  vec3 col;\n"
	"  if (mode == 0) {\n"
	"    /* 横向渐变 + 纵向明暗 */\n"
	"    col = vec3(vp.x * 0.5 + 0.5, vp.y * 0.5 + 0.5, 0.6);\n"
	"  } else if (mode == 1) {\n"
	"    /* 同心环，随时间旋转 */\n"
	"    float ring = sin(r * 40.0 - t * 3.0) * 0.5 + 0.5;\n"
	"    float hue = fract(a / 6.28318 + t * 0.1);\n"
	"    col = vec3(ring * (0.5 + 0.5 * cos(6.28318 * hue)),\n"
	"               ring * (0.5 + 0.5 * cos(6.28318 * (hue + 0.33))),\n"
	"               ring * (0.5 + 0.5 * cos(6.28318 * (hue + 0.66))));\n"
	"  } else {\n"
	"    /* 色块棋盘，检查像素对齐 */\n"
	"    vec2 g = floor((vp * 0.5 + 0.5) * 16.0);\n"
	"    float c = mod(g.x + g.y, 2.0);\n"
	"    col = mix(vec3(0.1, 0.1, 0.15), vec3(0.9, 0.6, 0.1), c);\n"
	"  }\n"
	"  gl_FragColor = vec4(col, 1.0);\n"
	"}\n";

static GLuint compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	GLint ok = 0;
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[1024];
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		fprintf(stderr, "shader compile failed: %s\n", log);
		return 0;
	}
	return s;
}

int main(int argc, char **argv)
{
	const char *mode_s = argc > 1 ? argv[1] : "rings";
	int mode = strcmp(mode_s, "gradient") == 0 ? 0 :
		   strcmp(mode_s, "checker") == 0 ? 2 : 1;

	/* --- framebuffer --- */
	int fb = open(FB_PATH, O_RDWR);
	struct fb_var_screeninfo vi;
	struct fb_fix_screeninfo fi;
	if (fb < 0) { perror("open " FB_PATH); return 1; }
	if (ioctl(fb, FBIOGET_VSCREENINFO, &vi) < 0) { perror("FBIOGET_VSCREENINFO"); return 1; }
	if (ioctl(fb, FBIOGET_FSCREENINFO, &fi) < 0) { perror("FBIOGET_FSCREENINFO"); return 1; }
	printf("fb: %ux%u, %ubpp, stride=%u, line_length=%u\n",
	       vi.xres, vi.yres, vi.bits_per_pixel, vi.xres_virtual * vi.bits_per_pixel / 8,
	       fi.line_length);

	size_t fbsize = fi.line_length * vi.yres;
	unsigned char *fbp = mmap(NULL, fbsize, PROT_READ | PROT_WRITE,
				  MAP_SHARED, fb, 0);
	if (fbp == MAP_FAILED) { perror("mmap fb"); return 1; }

	/* --- EGL surfaceless --- */
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display =
		(PFNEGLGETPLATFORMDISPLAYEXTPROC)eglGetProcAddress("eglGetPlatformDisplayEXT");
	if (!get_platform_display) { fprintf(stderr, "no eglGetPlatformDisplayEXT\n"); return 1; }

	EGLDisplay dpy = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA,
					      EGL_DEFAULT_DISPLAY, NULL);
	EGLint n;
	if (dpy == EGL_NO_DISPLAY || !eglInitialize(dpy, &n, &n)) {
		fprintf(stderr, "EGL init failed: %#x\n", eglGetError());
		return 1;
	}
	eglBindAPI(EGL_OPENGL_ES_API);

	EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8, EGL_ALPHA_SIZE, 8,
		EGL_NONE
	};
	EGLConfig cfg;
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
		fprintf(stderr, "eglChooseConfig failed\n");
		return 1;
	}

	/* 用与 fb 相同的尺寸渲染 */
	unsigned int W = vi.xres, H = vi.yres;
	EGLint pb_attr[] = { EGL_WIDTH, (EGLint)W, EGL_HEIGHT, (EGLint)H, EGL_NONE };
	EGLSurface surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
	EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	EGLContext ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (surf == EGL_NO_SURFACE || ctx == EGL_NO_CONTEXT) {
		fprintf(stderr, "surface/context failed: %#x\n", eglGetError());
		return 1;
	}
	if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
		fprintf(stderr, "eglMakeCurrent failed: %#x\n", eglGetError());
		return 1;
	}
	printf("GL_RENDERER: %s\n", (const char *)glGetString(GL_RENDERER));

	/* --- 着色器 --- */
	GLuint vs = compile(GL_VERTEX_SHADER, vs_src);
	GLuint fs = compile(GL_FRAGMENT_SHADER, fs_src);
	if (!vs || !fs) return 1;
	GLuint prog = glCreateProgram();
	glAttachShader(prog, vs); glAttachShader(prog, fs);
	glLinkProgram(prog);
	glUseProgram(prog);

	/* 全屏两个三角形 */
	static const GLfloat quad[] = {
		-1.f, -1.f,  1.f, -1.f,  -1.f, 1.f,
		-1.f,  1.f,  1.f, -1.f,   1.f, 1.f,
	};
	GLint pos_loc = glGetAttribLocation(prog, "pos");
	glVertexAttribPointer(pos_loc, 2, GL_FLOAT, GL_FALSE, 0, quad);
	glEnableVertexAttribArray(pos_loc);

	GLint t_loc = glGetUniformLocation(prog, "t");
	GLint mode_loc = glGetUniformLocation(prog, "mode");
	glUniform1i(mode_loc, mode);
	glViewport(0, 0, W, H);

	/* --- 渲染并上屏 --- */
	printf("rendering %ux%u to fb...\n", W, H);
	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);
	glUniform1f(t_loc, 1.0f);
	glDrawArrays(GL_TRIANGLES, 0, 6);
	glFinish();

	/* 读回：GL 是 RGB(A)，fb 是 ARGB8888 小端 = B G R A */
	unsigned char *pix = malloc((size_t)W * H * 4);
	if (!pix) { fprintf(stderr, "OOM\n"); return 1; }
	glReadPixels(0, 0, W, H, GL_RGBA, GL_UNSIGNED_BYTE, pix);
	GLenum e = glGetError();
	if (e != GL_NO_ERROR) { fprintf(stderr, "glReadPixels error %#x\n", e); return 1; }

	/* GL 原点在左下，fb 在左上 -> 逐行翻转；同时 RGBA -> BGRA */
	for (unsigned int y = 0; y < H; y++) {
		const unsigned char *src = pix + (size_t)(H - 1 - y) * W * 4;
		unsigned char *dst = fbp + (size_t)y * fi.line_length;
		for (unsigned int x = 0; x < W; x++) {
			dst[x * 4 + 0] = src[x * 4 + 2]; /* B */
			dst[x * 4 + 1] = src[x * 4 + 1]; /* G */
			dst[x * 4 + 2] = src[x * 4 + 0]; /* R */
			dst[x * 4 + 3] = 0xff;           /* A */
		}
	}
	msync(fbp, fbsize, MS_SYNC);

	/* 抽样报告几个像素，便于确认没写错 */
	printf("sample pixels (fb space, top-left corner first):\n");
	for (int i = 0; i < 3; i++) {
		unsigned int y = H / 4 * (i + 1);
		unsigned char *p = fbp + (size_t)y * fi.line_length + (W / 2) * 4;
		printf("  (x=%u,y=%u) = B%02x G%02x R%02x A%02x\n",
		       W / 2, y, p[0], p[1], p[2], p[3]);
	}
	printf("done. check the HDMI display.\n");

	munmap(fbp, fbsize);
	close(fb);
	free(pix);
	return 0;
}
