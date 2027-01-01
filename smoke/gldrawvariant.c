/* The host program bundle-wine.sh builds to check the draw variants Zink
 * compiles in the background, on Zink on KosmicKrisp, outside Wine, on a Mac
 * with a Metal 4 GPU. It makes a core context current on the
 * libEGL.1.dylib it is given, as smoke/egl.c does. Once a program has been
 * drawn in more than one batch, Zink compiles a variant of it for the draw
 * state in a background job: the fragment shader without its color outputs
 * while all color writes are off, and the vertex shader without the point
 * size the state tracker adds for glPointSize when no points are drawn.
 * KosmicKrisp has neither VK_EXT_graphics_pipeline_library nor
 * VK_EXT_shader_object, so that job must not make a pipeline library.
 *
 * Each case draws one program over many frames, a glFinish ending each
 * frame's batch:
 * - colormask: a depth-tested triangle over the target with glColorMask all
 *   false, after a depth clear each frame. The color must stay the clear
 *   color, and the last frame's depth has to hold: a triangle behind it with
 *   color writes on is rejected, one in front of it is drawn.
 * - psiz: a triangle over the target with glPointSize 4, without
 *   GL_PROGRAM_POINT_SIZE, in another color each frame. The target must hold
 *   the last frame's color.
 * - once: one draw of a program whose stages have named inputs and outputs,
 *   too few for a variant. bundle-wine.sh starts it twice on one disk cache
 *   and counts the shaders KosmicKrisp translates.
 *
 * A second argument runs one case alone; without it colormask and psiz run.
 * It prints one line per wrong value and exits with the number of them, at
 * most 100; a status above 100 names a setup step that failed.
 *
 * The EGL and GL declarations it needs are written out here, so it builds
 * without headers. */

#include <dlfcn.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

typedef void *EGLDisplay;
typedef void *EGLConfig;
typedef void *EGLContext;
typedef int32_t EGLint;
typedef unsigned int EGLBoolean;
typedef unsigned int EGLenum;

#define EGL_PLATFORM_SURFACELESS_MESA 0x31DD
#define EGL_OPENGL_API 0x30A2
#define EGL_RENDERABLE_TYPE 0x3040
#define EGL_OPENGL_BIT 0x0008
#define EGL_NONE 0x3038
#define EGL_NO_SURFACE ((void *)0)
#define EGL_NO_CONTEXT ((void *)0)
#define EGL_CONTEXT_MAJOR_VERSION 0x3098
#define EGL_CONTEXT_MINOR_VERSION 0x30FB
#define EGL_CONTEXT_OPENGL_PROFILE_MASK 0x30FD
#define EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT 0x0001

typedef unsigned int GLenum;
typedef unsigned int GLuint;
typedef unsigned int GLbitfield;
typedef int GLint;
typedef int GLsizei;
typedef unsigned char GLboolean;
typedef char GLchar;
typedef float GLfloat;

#define GL_TRIANGLES 0x0004
#define GL_DEPTH_BUFFER_BIT 0x0100
#define GL_COLOR_BUFFER_BIT 0x4000
#define GL_LESS 0x0201
#define GL_DEPTH_TEST 0x0B71
#define GL_UNSIGNED_BYTE 0x1401
#define GL_RGBA 0x1908
#define GL_RENDERER 0x1F01
#define GL_VERSION 0x1F02
#define GL_RGBA8 0x8058
#define GL_FRAGMENT_SHADER 0x8B30
#define GL_VERTEX_SHADER 0x8B31
#define GL_COMPILE_STATUS 0x8B81
#define GL_LINK_STATUS 0x8B82
#define GL_DEPTH_COMPONENT32F 0x8CAC
#define GL_FRAMEBUFFER_COMPLETE 0x8CD5
#define GL_COLOR_ATTACHMENT0 0x8CE0
#define GL_DEPTH_ATTACHMENT 0x8D00
#define GL_FRAMEBUFFER 0x8D40
#define GL_RENDERBUFFER 0x8D41

#define GL_FUNCS \
    X(void, glGenFramebuffers, (GLsizei, GLuint *)) \
    X(void, glBindFramebuffer, (GLenum, GLuint)) \
    X(void, glGenRenderbuffers, (GLsizei, GLuint *)) \
    X(void, glBindRenderbuffer, (GLenum, GLuint)) \
    X(void, glRenderbufferStorage, (GLenum, GLenum, GLsizei, GLsizei)) \
    X(void, glFramebufferRenderbuffer, (GLenum, GLenum, GLenum, GLuint)) \
    X(GLenum, glCheckFramebufferStatus, (GLenum)) \
    X(void, glViewport, (GLint, GLint, GLsizei, GLsizei)) \
    X(void, glGenVertexArrays, (GLsizei, GLuint *)) \
    X(void, glBindVertexArray, (GLuint)) \
    X(GLuint, glCreateShader, (GLenum)) \
    X(void, glShaderSource, (GLuint, GLsizei, const GLchar *const *, const GLint *)) \
    X(void, glCompileShader, (GLuint)) \
    X(void, glGetShaderiv, (GLuint, GLenum, GLint *)) \
    X(GLuint, glCreateProgram, (void)) \
    X(void, glAttachShader, (GLuint, GLuint)) \
    X(void, glLinkProgram, (GLuint)) \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint *)) \
    X(void, glUseProgram, (GLuint)) \
    X(GLint, glGetUniformLocation, (GLuint, const GLchar *)) \
    X(void, glUniform1f, (GLint, GLfloat)) \
    X(void, glUniform4f, (GLint, GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, glClearColor, (GLfloat, GLfloat, GLfloat, GLfloat)) \
    X(void, glClear, (GLbitfield)) \
    X(void, glEnable, (GLenum)) \
    X(void, glDisable, (GLenum)) \
    X(void, glDepthFunc, (GLenum)) \
    X(void, glColorMask, (GLboolean, GLboolean, GLboolean, GLboolean)) \
    X(void, glPointSize, (GLfloat)) \
    X(void, glDrawArrays, (GLenum, GLint, GLsizei)) \
    X(void, glFinish, (void)) \
    X(void, glReadPixels, (GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *)) \
    X(GLenum, glGetError, (void)) \
    X(const unsigned char *, glGetString, (GLenum))

#define X(ret, name, args) static ret (*p_##name) args;
GL_FUNCS
#undef X

enum
{
    FAIL_DLOPEN = 101,
    FAIL_INITIALIZE,
    FAIL_CONTEXT,
    FAIL_FUNCTIONS,
    FAIL_SETUP,
};

#define SIZE 64
/* Zink queues the job once a program was drawn in two batches and takes the
 * variant at a later batch; many more frames leave the job time to run. */
#define FRAMES 32

static unsigned int failures;

struct program
{
    GLuint name;
    GLint z, color;
};

static void check_error(const char *test, const char *what)
{
    GLenum error = p_glGetError();

    if (error)
    {
        printf("gldrawvariant: %s, %s: GL error %#x\n", test, what, error);
        failures++;
    }
}

/* the color at the center of the target, as 0xRRGGBBAA */
static uint32_t center(void)
{
    unsigned char px[4] = {0};

    p_glReadPixels(SIZE / 2, SIZE / 2, 1, 1, GL_RGBA, GL_UNSIGNED_BYTE, px);
    return (uint32_t)px[0] << 24 | (uint32_t)px[1] << 16 | (uint32_t)px[2] << 8 | px[3];
}

static void expect(const char *test, const char *what, uint32_t want)
{
    uint32_t got = center();

    if (got != want)
    {
        printf("gldrawvariant: %s, %s: color %#010x, expected %#010x\n", test, what, got, want);
        failures++;
    }
}

static void draw(const struct program *p, GLfloat z, GLfloat r, GLfloat g, GLfloat b)
{
    p_glUniform1f(p->z, z);
    p_glUniform4f(p->color, r, g, b, 1.0f);
    p_glDrawArrays(GL_TRIANGLES, 0, 3);
}

static void test_colormask(const struct program *p)
{
    static const char test[] = "colormask";
    unsigned int i;

    p_glUseProgram(p->name);
    p_glEnable(GL_DEPTH_TEST);
    p_glDepthFunc(GL_LESS);
    p_glColorMask(1, 1, 1, 1);
    p_glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    p_glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
    p_glColorMask(0, 0, 0, 0);
    for (i = 0; i < FRAMES; i++)
    {
        /* a depth-only clear leaves the bound program alone */
        p_glClear(GL_DEPTH_BUFFER_BIT);
        draw(p, 0.0f, 0.0f, 1.0f, 0.0f);
        p_glFinish();
    }
    check_error(test, "the frames");
    expect(test, "after the frames without color writes", 0xff0000ff);

    p_glColorMask(1, 1, 1, 1);
    draw(p, 0.5f, 0.0f, 0.0f, 1.0f);
    expect(test, "a triangle behind the last frame's depth", 0xff0000ff);
    draw(p, -0.5f, 0.0f, 0.0f, 1.0f);
    expect(test, "a triangle in front of the last frame's depth", 0x0000ffff);
    p_glDisable(GL_DEPTH_TEST);
    p_glFinish();
    check_error(test, "the checks");
    printf("gldrawvariant: %s: %u frames drawn\n", test, FRAMES);
    fflush(stdout);
}

static void test_psiz(const struct program *p)
{
    static const char test[] = "psiz";
    unsigned int i;

    p_glUseProgram(p->name);
    p_glColorMask(1, 1, 1, 1);
    /* with a point size other than 1 the state tracker adds the point size
     * to a vertex shader that does not write it */
    p_glPointSize(4.0f);
    p_glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    p_glClear(GL_COLOR_BUFFER_BIT);
    for (i = 0; i < FRAMES; i++)
    {
        if (i & 1)
            draw(p, 0.0f, 0.0f, 0.0f, 1.0f);
        else
            draw(p, 0.0f, 0.0f, 1.0f, 0.0f);
        p_glFinish();
    }
    check_error(test, "the frames");
    expect(test, "after the frames", (FRAMES - 1) & 1 ? 0x0000ffff : 0x00ff00ff);
    p_glPointSize(1.0f);
    printf("gldrawvariant: %s: %u frames drawn\n", test, FRAMES);
    fflush(stdout);
}

static void test_once(const struct program *p)
{
    static const char test[] = "once";

    p_glUseProgram(p->name);
    p_glClearColor(1.0f, 0.0f, 0.0f, 1.0f);
    p_glClear(GL_COLOR_BUFFER_BIT);
    draw(p, 0.0f, 0.0f, 1.0f, 0.0f);
    expect(test, "after the draw", 0x00ff00ff);
    check_error(test, "the draw");
}

static GLuint compile(GLenum type, const char *source)
{
    GLuint shader = p_glCreateShader(type);
    GLint ok = 0;

    p_glShaderSource(shader, 1, &source, NULL);
    p_glCompileShader(shader);
    p_glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
    return ok ? shader : 0;
}

/* a program of its own per case, so the variants of one case cannot serve
 * the other */
static int link(GLuint vs, GLuint fs, struct program *p)
{
    GLint ok = 0;

    p->name = p_glCreateProgram();
    p_glAttachShader(p->name, vs);
    p_glAttachShader(p->name, fs);
    p_glLinkProgram(p->name);
    p_glGetProgramiv(p->name, GL_LINK_STATUS, &ok);
    if (!ok)
        return 0;
    p->z = p_glGetUniformLocation(p->name, "z");
    p->color = p_glGetUniformLocation(p->name, "color");
    return p->z >= 0 && p->color >= 0;
}

static int setup(struct program *colormask, struct program *psiz, struct program *once)
{
    /* one triangle that covers the target, at depth z */
    static const char vs[] = "#version 430 core\n"
        "uniform float z;\n"
        "void main()\n"
        "{\n"
        "    gl_Position = vec4((gl_VertexID & 1) * 4 - 1, (gl_VertexID >> 1) * 4 - 1, z, 1.0);\n"
        "}\n";
    static const char fs[] = "#version 430 core\n"
        "uniform vec4 color;\n"
        "out vec4 frag;\n"
        "void main() { frag = color; }\n";
    /* no array feeds tint, so it is 0, 0, 0, 1 */
    static const char once_vs[] = "#version 430 core\n"
        "uniform float z;\n"
        "uniform vec4 color;\n"
        "in vec4 tint;\n"
        "out vec4 shade;\n"
        "void main()\n"
        "{\n"
        "    gl_Position = vec4((gl_VertexID & 1) * 4 - 1, (gl_VertexID >> 1) * 4 - 1, z, 1.0);\n"
        "    shade = color + vec4(tint.xyz, 0.0);\n"
        "}\n";
    static const char once_fs[] = "#version 430 core\n"
        "in vec4 shade;\n"
        "out vec4 frag;\n"
        "void main() { frag = shade; }\n";
    GLuint vao, fbo, rb[2], v, f;

    p_glGenFramebuffers(1, &fbo);
    p_glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    p_glGenRenderbuffers(2, rb);
    p_glBindRenderbuffer(GL_RENDERBUFFER, rb[0]);
    p_glRenderbufferStorage(GL_RENDERBUFFER, GL_RGBA8, SIZE, SIZE);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_RENDERBUFFER, rb[0]);
    p_glBindRenderbuffer(GL_RENDERBUFFER, rb[1]);
    p_glRenderbufferStorage(GL_RENDERBUFFER, GL_DEPTH_COMPONENT32F, SIZE, SIZE);
    p_glFramebufferRenderbuffer(GL_FRAMEBUFFER, GL_DEPTH_ATTACHMENT, GL_RENDERBUFFER, rb[1]);
    if (p_glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
    {
        printf("gldrawvariant: the framebuffer is not complete\n");
        return 0;
    }
    p_glViewport(0, 0, SIZE, SIZE);
    p_glGenVertexArrays(1, &vao);
    p_glBindVertexArray(vao);

    if (!(v = compile(GL_VERTEX_SHADER, vs)) || !(f = compile(GL_FRAGMENT_SHADER, fs)) ||
        !link(v, f, colormask) || !link(v, f, psiz) ||
        !(v = compile(GL_VERTEX_SHADER, once_vs)) || !(f = compile(GL_FRAGMENT_SHADER, once_fs)) ||
        !link(v, f, once))
    {
        printf("gldrawvariant: a shader did not compile or link\n");
        return 0;
    }
    if (p_glGetError())
    {
        printf("gldrawvariant: GL error during setup\n");
        return 0;
    }
    return 1;
}

int main(int argc, char **argv)
{
    static const EGLint config_attribs[] = { EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE };
    static const EGLint context_attribs[] =
    {
        EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 6,
        EGL_CONTEXT_OPENGL_PROFILE_MASK, EGL_CONTEXT_OPENGL_CORE_PROFILE_BIT, EGL_NONE,
    };
    EGLDisplay (*get_platform_display)(EGLenum, void *, const intptr_t *);
    EGLBoolean (*initialize)(EGLDisplay, EGLint *, EGLint *);
    EGLBoolean (*bind_api)(EGLenum);
    EGLBoolean (*choose_config)(EGLDisplay, const EGLint *, EGLConfig *, EGLint, EGLint *);
    EGLContext (*create_context)(EGLDisplay, EGLConfig, EGLContext, const EGLint *);
    EGLBoolean (*make_current)(EGLDisplay, void *, void *, EGLContext);
    void *(*get_proc_address)(const char *);
    EGLBoolean (*terminate)(EGLDisplay);
    EGLint major = 0, minor = 0, count = 0;
    struct program colormask, psiz, once;
    const char *only = NULL;
    EGLDisplay display;
    EGLContext context;
    EGLConfig config;
    void *egl;

    if (argc == 3 && (!strcmp(argv[2], "colormask") || !strcmp(argv[2], "psiz") || !strcmp(argv[2], "once")))
        only = argv[2];
    else if (argc != 2)
    {
        printf("usage: %s <libEGL.1.dylib> [colormask | psiz | once]\n", argv[0]);
        return FAIL_DLOPEN;
    }
    if (!(egl = dlopen(argv[1], RTLD_NOW | RTLD_LOCAL)))
    {
        printf("gldrawvariant: cannot load %s: %s\n", argv[1], dlerror());
        return FAIL_DLOPEN;
    }
    get_platform_display = dlsym(egl, "eglGetPlatformDisplay");
    initialize = dlsym(egl, "eglInitialize");
    bind_api = dlsym(egl, "eglBindAPI");
    choose_config = dlsym(egl, "eglChooseConfig");
    create_context = dlsym(egl, "eglCreateContext");
    make_current = dlsym(egl, "eglMakeCurrent");
    get_proc_address = dlsym(egl, "eglGetProcAddress");
    terminate = dlsym(egl, "eglTerminate");
    if (!get_platform_display || !initialize || !bind_api || !choose_config || !create_context ||
        !make_current || !get_proc_address || !terminate)
    {
        printf("gldrawvariant: %s lacks an EGL 1.5 entry point\n", argv[1]);
        return FAIL_DLOPEN;
    }
    display = get_platform_display(EGL_PLATFORM_SURFACELESS_MESA, NULL, NULL);
    if (!display || !initialize(display, &major, &minor))
    {
        printf("gldrawvariant: eglInitialize on the surfaceless platform failed\n");
        return FAIL_INITIALIZE;
    }
    if (!bind_api(EGL_OPENGL_API) || !choose_config(display, config_attribs, &config, 1, &count) ||
        !count || !(context = create_context(display, config, EGL_NO_CONTEXT, context_attribs)) ||
        !make_current(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
    {
        printf("gldrawvariant: cannot make an OpenGL 4.6 core context current\n");
        return FAIL_CONTEXT;
    }

#define X(ret, name, args) \
    if (!(p_##name = (ret (*) args)get_proc_address(#name))) \
    { \
        printf("gldrawvariant: no %s\n", #name); \
        return FAIL_FUNCTIONS; \
    }
    GL_FUNCS
#undef X
    printf("gldrawvariant: GL_RENDERER: %s\n", p_glGetString(GL_RENDERER));
    printf("gldrawvariant: GL_VERSION: %s\n", p_glGetString(GL_VERSION));
    fflush(stdout);
    if (!setup(&colormask, &psiz, &once))
        return FAIL_SETUP;

    if (!only || !strcmp(only, "colormask"))
        test_colormask(&colormask);
    if (!only || !strcmp(only, "psiz"))
        test_psiz(&psiz);
    if (only && !strcmp(only, "once"))
        test_once(&once);

    printf("gldrawvariant: %u wrong values\n", failures);
    make_current(display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
    terminate(display);
    return failures > 100 ? 100 : failures;
}
