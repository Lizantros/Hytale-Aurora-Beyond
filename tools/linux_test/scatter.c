// Exercise the two actual tile builders on a short framebuffer (multiple rows per fragment).
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <EGL/egl.h>
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { W = 2049, H = 37, ROWS = 97 };
static unsigned lights[H][W], reference[H][W], result[H][W];
static GLuint shader(GLenum type, const char *source)
{
    GLuint id = glCreateShader(type);
    glShaderSource(id, 1, &source, NULL);
    glCompileShader(id);
    GLint ok;
    glGetShaderiv(id, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char error[4096];
        glGetShaderInfoLog(id, sizeof error, NULL, error);
        fprintf(stderr, "%s\n", error);
        exit(1);
    }
    return id;
}

static void draw(GLint phase, int value)
{
    glUniform1i(phase, value);
    glViewport(0, 0, 32, value == 2 ? 32 : 2048);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glMemoryBarrier(GL_SHADER_IMAGE_ACCESS_BARRIER_BIT | GL_TEXTURE_UPDATE_BARRIER_BIT);
}

int main(void)
{
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API)) return 77;
    EGLint attrs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
    EGLConfig config;
    EGLint count;
    if (!eglChooseConfig(display, attrs, &config, 1, &count) || !count) return 77;
    EGLint size[] = {EGL_WIDTH, 32, EGL_HEIGHT, ROWS, EGL_NONE};
    EGLSurface surface = eglCreatePbufferSurface(display, config, size);
    EGLint version[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 3, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
    if (!eglMakeCurrent(display, surface, surface, context) || !context) return 77;
    printf("Renderer %s\n", glGetString(GL_RENDERER));
    char source[65536] = {0};
    size_t n = fread(source, 1, sizeof source, stdin);
    assert(n && n < sizeof source);
    GLuint program = glCreateProgram(), vao, tex;
    glAttachShader(program, shader(GL_VERTEX_SHADER, "#version 430 core\nvoid main(){"
        "gl_Position=vec4(gl_VertexID==1?3:-1, gl_VertexID==2?3:-1,0,1);}"));
    glAttachShader(program, shader(GL_FRAGMENT_SHADER, source));
    glLinkProgram(program);
    GLint ok;
    glGetProgramiv(program, GL_LINK_STATUS, &ok);
    assert(ok);
    glUseProgram(program);
    glGenVertexArrays(1, &vao);
    glBindVertexArray(vao);
    glGenTextures(1, &tex);
    glBindTexture(GL_TEXTURE_2D, tex);
    glTexStorage2D(GL_TEXTURE_2D, 1, GL_R32UI, W, H);
    glBindImageTexture(0, tex, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
    GLint phase = glGetUniformLocation(program, "uHookScatter");
    assert(phase >= 0);
    for (int i = 0; i < 1024; i++) {
        lights[0][1+2*i] = (i < 2 ? i * 0x7fffffu : ((unsigned)rand() & 0x7fffffu)) | ((i % 28u) << 23);
        lights[0][2+2*i] = i % 11 != 7;
    }
    const int counts[] = {1024, 33, 1, 0};
    const float radii[] = {8.35f, 16.8f, 2.5f, 2.0f};
    for (int k = 0; k < 4; k++) {
        glUniform1f(glGetUniformLocation(program, "radiusSetting"), radii[k]);
        lights[0][0] = counts[k];
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RED_INTEGER, GL_UNSIGNED_INT, lights);
        draw(phase, 0);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, reference);
        // Poison masks to catch a missing clear, including after the last light disappears.
        memset(lights[1], 255, sizeof lights[1]);
        memset(&lights[5], 255, (H - 5) * sizeof lights[0]);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, W, H, GL_RED_INTEGER, GL_UNSIGNED_INT, lights);
        draw(phase, 1);
        draw(phase, 2);
        glGetTexImage(GL_TEXTURE_2D, 0, GL_RED_INTEGER, GL_UNSIGNED_INT, result);
        assert(glGetError() == GL_NO_ERROR);
        for (int y = 1; y < H; y++) {
            if (y != 1 && y < 5) continue;
            assert(!memcmp(reference[y], result[y], 2048 * sizeof(unsigned)));
        }
    }
    puts("PASS: active words and tile masks match the original gather");
}
