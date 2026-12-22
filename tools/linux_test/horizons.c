// Headless integration test, including real compute, indirect draw and cache I/O.
#include <assert.h>
#include <stdarg.h>
#include <EGL/egl.h>
#include "../../hook/horizons.c"

static void report(const char *fmt, ...)
{
    va_list args;
    va_start(args, fmt);
    vfprintf(stderr, fmt, args);
    fputc('\n', stderr);
    va_end(args);
}
static char *load(const char *name, size_t *size)
{
    if (!strcmp(name, "fixture.vert")) {
        char *capture = load("include/AU_TerrainCapture.glsl", NULL);
        char *source = calloc(strlen(capture) + 1024, 1);
        sprintf(source,
                "#version 410 core\n#extension GL_ARB_shader_image_load_store : require\n"
                "uniform sampler2DArray uTexture;\n%s\n"
                "void main(){gl_Position=vec4(0,0,0,1); if(uHookCapture==0)return;"
                "int y=gl_VertexID==0 ? 65 : 37;"
                "AU_RecordColumn(ivec3(-128,y,-192),vec2(0.1),0.0,vec3(1,0,0));}",
                capture);
        free(capture);
        return source;
    }
    FILE *f = fopen(name, "rb");
    assert(f);
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    rewind(f);
    char *source = calloc(n + 1, 1);
    assert(fread(source, 1, n, f) == (size_t)n);
    fclose(f);
    return source;
}

int main(int argc, char **argv)
{
    assert(argc == 2);
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API))
        return 77;
    EGLint configArgs[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
    EGLConfig config;
    EGLint count;
    if (!eglChooseConfig(display, configArgs, &config, 1, &count) || !count)
        return 77;
    EGLint args[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, args);
    if (!context || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
        return 77;
    PFNGLGETERRORPROC error = (void *)eglGetProcAddress("glGetError");
    PFNGLGETTEXTUREIMAGEPROC readTexture = (void *)eglGetProcAddress("glGetTextureImage");
    PFNGLGETNAMEDBUFFERSUBDATAPROC readBuffer = (void *)eglGetProcAddress("glGetNamedBufferSubData");
    PFNGLCLEARTEXIMAGEPROC clear = (void *)eglGetProcAddress("glClearTexImage");
    PFNGLBINDTEXTUREUNITPROC bind = (void *)eglGetProcAddress("glBindTextureUnit");
    PFNGLVIEWPORTPROC viewport = (void *)eglGetProcAddress("glViewport");
    PFNGLFINISHPROC finish = (void *)eglGetProcAddress("glFinish");
    hz_setup(eglGetProcAddress, load, report, argv[1]);
    assert(hz.available == 1);
    enum { W = 161, H = 97 };
    float scene[152] = {0}, pixels[H][W][4];
    scene[64] = scene[69] = 1.0f;
    scene[75] = -1.0f;
    scene[132] = -128;
    scene[134] = 64;
    hz_select(2);
    // Use the same shader include as the real MapChunk vertex path.
    PFNGLTEXTURESTORAGE3DPROC storage = (void *)eglGetProcAddress("glTextureStorage3D");
    PFNGLDRAWARRAYSPROC draw = (void *)eglGetProcAddress("glDrawArrays");
    GLuint atlas, capture = glCreateProgram(), vertex = compile(GL_VERTEX_SHADER, "fixture.vert");
    assert(vertex);
    glAttachShader(capture, vertex);
    glLinkProgram(capture);
    glUseProgram(capture);
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &atlas);
    storage(atlas, 6, GL_RGBA8, 32, 32, 1);
    const unsigned white = 0xffffffff;
    clear(atlas, 5, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    bind(0, atlas);
    glUniform1i(glGetUniformLocation(capture, "auTerrainCapture"), HZ_IMAGE_UNIT);
    hz_capture(capture, glGetUniformLocation(capture, "uHookCapture"),
               glGetUniformLocation(capture, "uHookCacheOrigin"), 1, scene);
    glBindVertexArray(hz.vao);
    assert(resize(W, H));
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, hz.fbo);
    viewport(0, 0, W, H);
    glEnable(GL_RASTERIZER_DISCARD);
    draw(GL_POINTS, 0, 2);
    glDisable(GL_RASTERIZER_DISCARD);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glUseProgram(0);
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    GLuint captured = 0;
    readBuffer(hz.buf[OBS], (960 * 2048 + 1024) * 4, 4, &captured);
    assert(!error());
    assert(captured == ((1090u << 16) | 0x7c00u));
    unsigned input[BASE / 2048] = {0};
    for (int i = 990; i < 1050; i++)
        input[i] = (1090u << 16) | 0x7c00u;
    // Rows at 256, 768, 1536 and 3072 blocks, in four distinct LOD bands.
    int rows[] = {960, 832, 640, 256};
    for (int i = 0; i < 4; i++)
        glNamedBufferSubData(hz.buf[OBS], rows[i] * sizeof input, sizeof input, input);
    GLuint depth;
    glCreateTextures(GL_TEXTURE_2D, 1, &depth);
    glTextureStorage2D(depth, 1, GL_R32F, W, H);
    bind(2, depth);
    float one = 1, zero = 0;
    clear(depth, 0, GL_RED, GL_FLOAT, &one);
    viewport(0, 0, W, H);
    glEnable(GL_CULL_FACE);
    glEnablei(GL_SCISSOR_TEST, 0);
    glEnablei(GL_BLEND, 0);
    glDepthMask(GL_FALSE);
    glColorMaski(0, 1, 0, 1, 0);
    assert(!error());
    GLuint texture = hz_render(1, scene, 2, 128, 4096);
    assert(texture && !error());
    GLuint cmd[4][4];
    readBuffer(hz.buf[COMMANDS], 0, sizeof cmd, cmd);
    for (int i = 0; i < 4; i++) {
        printf("LOD %d: %u merged boxes\n", i, cmd[i][1]);
        assert(cmd[i][1] > 0 && cmd[i][1] < 60);
    }
    readTexture(texture, 0, GL_RGBA, GL_FLOAT, sizeof pixels, pixels);
    int hits = 0;
    for (int i = 0; i < H; i++)
        for (int j = 0; j < W; j++)
            if (pixels[i][j][3] > 0) {
                assert(pixels[i][j][0] > 0.5 && pixels[i][j][1] == 0);
                hits++;
            }
    assert(hits > 0 && hits < W * H);
    assert(glIsEnabled(GL_CULL_FACE) && glIsEnabledi(GL_SCISSOR_TEST, 0) && glIsEnabledi(GL_BLEND, 0));
    GLboolean mask[4];
    glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
    assert(mask[0] && !mask[1] && mask[2] && !mask[3]);
    assert(!glIsEnabled(GL_DEPTH_TEST));
    clear(depth, 0, GL_RED, GL_FLOAT, &zero);
    finish();
    assert(hz_render(2, scene, 2, 128, 4096) == texture);
    readBuffer(hz.buf[COMMANDS], 0, sizeof cmd, cmd);
    for (int i = 0; i < 4; i++)
        assert(!cmd[i][1]);
    assert(!error());
    hz_select(0);
    assert(hz_render(3, scene, 2, 128, 4096) == 0);
    hz_select(2);
    load_world(scene + 132);
    GLuint sample = 0;
    readBuffer(hz.buf[ATLAS], (960 * 2048 + 1024) * 4, 4, &sample);
    assert(sample == input[1024]);
    GLuint lower = (1050u << 16) | 31u;
    glNamedBufferSubData(hz.buf[OBS], (960 * 2048 + 1024) * 4, 4, &lower);
    assert(hz_render(4, scene, 2, 128, 4096));
    readBuffer(hz.buf[ATLAS], (960 * 2048 + 1024) * 4, 4, &sample);
    assert(sample == lower);
    hz_select(1);
    load_world(scene + 132);
    readBuffer(hz.buf[ATLAS], (960 * 2048 + 1024) * 4, 4, &sample);
    assert(!sample && !error());
    puts("PASS: coverage, indirect rendering, GL state, persistence, terrain edits and isolated slots");
}
