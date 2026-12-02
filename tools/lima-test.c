/*
 * lima GPU 真实渲染验证（无显示环境）
 *
 * 用 EGL surfaceless 平台建上下文，跑一个 GLES2 渲染并读回像素：
 * 只要 glReadPixels 拿到预期颜色，就证明 GPU 确实执行了命令流，
 * 而不只是驱动 probe 成功。
 *
 * 构建: gcc -O2 -o lima-test lima-test.c -lEGL -lGLESv2
 * 运行: ./lima-test
 */
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <stdio.h>
#include <string.h>

static const char *vs_src =
	"attribute vec2 pos;\n"
	"void main() { gl_Position = vec4(pos, 0.0, 1.0); }\n";

static const char *fs_src =
	"precision mediump float;\n"
	"void main() { gl_FragColor = vec4(0.25, 0.75, 0.5, 1.0); }\n";

static GLuint compile(GLenum type, const char *src)
{
	GLuint s = glCreateShader(type);
	GLint ok = 0;
	glShaderSource(s, 1, &src, NULL);
	glCompileShader(s);
	glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
	if (!ok) {
		char log[512];
		glGetShaderInfoLog(s, sizeof(log), NULL, log);
		fprintf(stderr, "shader 编译失败: %s\n", log);
		return 0;
	}
	return s;
}

int main(void)
{
	PFNEGLGETPLATFORMDISPLAYEXTPROC get_platform_display;
	EGLDisplay dpy;
	EGLConfig cfg;
	EGLContext ctx;
	EGLSurface surf;
	EGLint n = 0;
	const EGLint cfg_attr[] = {
		EGL_SURFACE_TYPE, EGL_PBUFFER_BIT,
		EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT,
		EGL_RED_SIZE, 8, EGL_GREEN_SIZE, 8, EGL_BLUE_SIZE, 8,
		EGL_NONE
	};
	const EGLint pb_attr[] = { EGL_WIDTH, 64, EGL_HEIGHT, 64, EGL_NONE };
	const EGLint ctx_attr[] = { EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE };
	GLuint vs, fs, prog;
	GLint pos_loc;
	unsigned char px[4] = { 0, 0, 0, 0 };
	const GLfloat tri[] = { -1.f, -1.f, 3.f, -1.f, -1.f, 3.f };

	get_platform_display = (PFNEGLGETPLATFORMDISPLAYEXTPROC)
		eglGetProcAddress("eglGetPlatformDisplayEXT");
	if (!get_platform_display) {
		fprintf(stderr, "无 eglGetPlatformDisplayEXT\n");
		return 1;
	}

	/* surfaceless：不需要任何显示设备或 KMS */
	dpy = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA,
				   EGL_DEFAULT_DISPLAY, NULL);
	if (dpy == EGL_NO_DISPLAY) {
		fprintf(stderr, "eglGetPlatformDisplay 失败: %#x\n", eglGetError());
		return 1;
	}
	if (!eglInitialize(dpy, &n, &n)) {
		fprintf(stderr, "eglInitialize 失败: %#x\n", eglGetError());
		return 1;
	}
	printf("EGL: %s / %s\n", eglQueryString(dpy, EGL_VENDOR),
	       eglQueryString(dpy, EGL_VERSION));

	if (!eglBindAPI(EGL_OPENGL_ES_API)) {
		fprintf(stderr, "eglBindAPI 失败\n");
		return 1;
	}
	if (!eglChooseConfig(dpy, cfg_attr, &cfg, 1, &n) || n < 1) {
		fprintf(stderr, "eglChooseConfig 失败\n");
		return 1;
	}
	ctx = eglCreateContext(dpy, cfg, EGL_NO_CONTEXT, ctx_attr);
	if (ctx == EGL_NO_CONTEXT) {
		fprintf(stderr, "eglCreateContext 失败: %#x\n", eglGetError());
		return 1;
	}
	surf = eglCreatePbufferSurface(dpy, cfg, pb_attr);
	if (surf == EGL_NO_SURFACE) {
		fprintf(stderr, "eglCreatePbufferSurface 失败: %#x\n", eglGetError());
		return 1;
	}
	if (!eglMakeCurrent(dpy, surf, surf, ctx)) {
		fprintf(stderr, "eglMakeCurrent 失败: %#x\n", eglGetError());
		return 1;
	}

	printf("GL_RENDERER: %s\n", (const char *)glGetString(GL_RENDERER));
	printf("GL_VERSION : %s\n", (const char *)glGetString(GL_VERSION));

	vs = compile(GL_VERTEX_SHADER, vs_src);
	fs = compile(GL_FRAGMENT_SHADER, fs_src);
	if (!vs || !fs) {
		return 1;
	}
	prog = glCreateProgram();
	glAttachShader(prog, vs);
	glAttachShader(prog, fs);
	glLinkProgram(prog);
	glUseProgram(prog);

	pos_loc = glGetAttribLocation(prog, "pos");
	glVertexAttribPointer(pos_loc, 2, GL_FLOAT, GL_FALSE, 0, tri);
	glEnableVertexAttribArray(pos_loc);

	glViewport(0, 0, 64, 64);
	glClearColor(0.f, 0.f, 0.f, 1.f);
	glClear(GL_COLOR_BUFFER_BIT);
	glDrawArrays(GL_TRIANGLES, 0, 3);
	glFinish();

	/* 读中心像素：三角形覆盖了中心，应为 (0.25,0.75,0.5) 量化后约 63/191/127 */
	glReadPixels(32, 32, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
	printf("中心像素 RGBA = %u %u %u %u\n", px[0], px[1], px[2], px[3]);

	if (px[0] > 40 && px[0] < 90 && px[1] > 160 && px[1] < 215 &&
	    px[2] > 100 && px[2] < 150) {
		printf("结果: GPU 渲染验证通过\n");
		return 0;
	}
	fprintf(stderr, "结果: 像素不符（GPU 可能未真正执行）\n");
	return 2;
}