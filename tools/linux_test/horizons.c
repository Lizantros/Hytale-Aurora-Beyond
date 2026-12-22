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

static void settle(void)
{
    while (hz.pending || working)
        poll_stream(1000000000);
    assert(!hz.moving);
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
    enum { W = 161, H = 97, CELL = 976 * 2048 + 992 };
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
    GLint on = glGetUniformLocation(capture, "uHookCapture"), origin = glGetUniformLocation(capture, "uHookCacheOrigin");
    hz_capture(capture, on, origin, 1, scene); // starts loading, records nothing
    assert(hz.loaded && hz.moving);
    settle();
    hz_capture(capture, on, origin, 1, scene);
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
    readBuffer(hz.buf[OBS], CELL * 4, 4, &captured);
    assert(!error());
    assert(captured == ((1090u << 16) | 0x7c00u));
    unsigned input[BASE / 2048] = {0};
    for (int i = 958; i < 1018; i++)
        input[i] = (1090u << 16) | 0x7c00u;
    // Rows at 256, 768, 1536 and 3072 blocks, in four distinct LOD bands.
    int rows[] = {976, 848, 656, 272};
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
    settle();
    hz_select(0);
    assert(hz_render(3, scene, 2, 128, 4096) == 0);
    hz_select(2);
    load_world(scene + 132);
    settle();
    GLuint sample = 0;
    readBuffer(hz.buf[ATLAS], CELL * 4, 4, &sample);
    assert(sample == input[992]);

    // A lower column behind something nearer: the old top may only be culled, so it stays.
    GLuint lower = (1050u << 16) | 31u;
    glNamedBufferSubData(hz.buf[OBS], CELL * 4, 4, &lower);
    assert(hz_render(4, scene, 2, 128, 4096));
    readBuffer(hz.buf[ATLAS], CELL * 4, 4, &sample);
    assert(sample == input[992]);
    // The same column once the sky shows where the old top was: it is gone.
    clear(depth, 0, GL_RED, GL_FLOAT, &one);
    glNamedBufferSubData(hz.buf[OBS], CELL * 4, 4, &lower);
    assert(hz_render(40, scene, 2, 128, 4096));
    readBuffer(hz.buf[ATLAS], CELL * 4, 4, &sample);
    assert(sample == lower);
    settle();

    // The window follows the camera and what stays inside it keeps its place in the world.
    int x = hz.x;
    scene[132] += 1024;
    assert(hz_render(80, scene, 2, 128, 4096) && hz.moving);
    settle();
    assert(hz.x == x + 1024);
    readBuffer(hz.buf[ATLAS], (CELL - 256) * 4, 4, &sample);
    assert(sample == lower);
    // Far away nothing is known. Coming back restores it from the region files.
    scene[132] += 20000;
    assert(hz_render(120, scene, 2, 128, 4096));
    settle();
    readBuffer(hz.buf[ATLAS], (CELL - 256) * 4, 4, &sample);
    assert(!sample);
    scene[132] -= 21024;
    assert(hz_render(160, scene, 2, 128, 4096));
    settle();
    assert(hz.x == x);
    readBuffer(hz.buf[ATLAS], CELL * 4, 4, &sample);
    assert(sample == lower);

    // The distant terrain takes a depth just in front of the sky and leaves native depth alone.
    {
        GLuint fbo, z;
        assert(hz_render(161, scene, 2, 128, 4096));
        static float d[H][W];
        glCreateFramebuffers(1, &fbo);
        glCreateTextures(GL_TEXTURE_2D, 1, &z);
        glTextureStorage2D(z, 1, GL_DEPTH_COMPONENT24, W, H);
        glNamedFramebufferTexture(fbo, GL_DEPTH_ATTACHMENT, z, 0);
        for (int native = 0; native < 2; native++) {
            float value = native ? 0.5f : 1;
            clear(z, 0, GL_DEPTH_COMPONENT, GL_FLOAT, &value);
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, fbo);
            hz_mask_sky();
            glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
            readTexture(z, 0, GL_DEPTH_COMPONENT, GL_FLOAT, sizeof d, d);
            readTexture(hz.color, 0, GL_RGBA, GL_FLOAT, sizeof pixels, pixels);
            int covered = 0;
            for (int i = 0; i < H; i++)
                for (int j = 0; j < W; j++) {
                    int distant = pixels[i][j][3] > 0;
                    covered += distant;
                    assert(native ? fabsf(d[i][j] - 0.5f) < 1e-6f : distant ? d[i][j] < 1 && d[i][j] > 0.999f : d[i][j] == 1);
                }
            assert(covered > 0);
        }
        assert(!error());
    }

    // Terrain known without a gap from the native radius to 600 blocks in every direction.
    {
        GLuint disc = (1050u << 16) | 31u;
        int cx = ((int)scene[132] - hz.x) / 4, cz = ((int)scene[134] - hz.z) / 4;
        static unsigned rowOf[2048];
        for (int i = -150; i <= 150; i++) {
            int half = (int)sqrtf(150.f * 150 - i * i);
            for (int j = 0; j <= 2 * half; j++)
                rowOf[j] = disc;
            glNamedBufferSubData(hz.buf[OBS], ((cz + i) * 2048 + cx - half) * 4, (2 * half + 1) * 4, rowOf);
        }
        for (int i = 0; i < 200; i++) {
            assert(hz_render(200 + i, scene, 2, 128, 4096));
            finish();
        }
        for (int i = 0; i < HZ_SECTORS; i++)
            assert(hz_reach()[i] > 540 && hz_reach()[i] < 640);
        settle();
    }

    // The Ctrl+F9 view: the frame on the left, the cache alone on the right although nearer
    // terrain hides it in the scene, the map below, and the game's state as it was.
    enum { CW = 640, CH = 360 };
    static unsigned char view[CH][CW][4];
    GLuint window, windowTexture, bound = 0;
    glCreateFramebuffers(1, &window);
    glCreateTextures(GL_TEXTURE_2D, 1, &windowTexture);
    glTextureStorage2D(windowTexture, 1, GL_RGBA8, CW, CH);
    glNamedFramebufferTexture(window, GL_COLOR_ATTACHMENT0, windowTexture, 0);
    const unsigned blue = 0xffff0000;
    clear(windowTexture, 0, GL_RGBA, GL_UNSIGNED_BYTE, &blue);
    glGetIntegeri_v(GL_TEXTURE_BINDING_2D, 1, (GLint *)&bound);
    scene[138] = -1;
    scene[133] = 60;
    assert(hz_compare(window, 400, scene, CW, CH, 128, 4096));
    assert(!error());
    GLint after = 0, port[4];
    glGetIntegeri_v(GL_TEXTURE_BINDING_2D, 1, &after);
    glGetIntegerv(GL_VIEWPORT, port);
    assert((GLuint)after == bound && port[2] == W && port[3] == H);
    assert(glIsEnabled(GL_CULL_FACE) && glIsEnabledi(GL_SCISSOR_TEST, 0) && glIsEnabledi(GL_BLEND, 0));
    readTexture(windowTexture, 0, GL_RGBA, GL_UNSIGNED_BYTE, sizeof view, view);
    int game = 0, cache = 0, map = 0;
    for (int i = 0; i < CH; i++)
        for (int j = 0; j < CW; j++) {
            unsigned char *c = view[i][j];
            int known = c[2] > 60 && !c[0] && !c[1];
            game += i > CH / 2 && j < CW / 2 && c[2] == 255 && !c[0];
            cache += i > CH / 2 && j > CW / 2 && known;
            map += i < CH / 2 && known;
        }
    printf("compare view: %d game, %d cache, %d map pixels\n", game, cache, map);
    assert(game > 40000 && cache > 5000 && map > 2000);
    if (getenv("HZ_VIEW")) {
        FILE *f = fopen(getenv("HZ_VIEW"), "wb");
        fprintf(f, "P6 %d %d 255\n", CW, CH);
        for (int i = CH - 1; i >= 0; i--)
            for (int j = 0; j < CW; j++)
                fwrite(view[i][j], 1, 3, f);
        fclose(f);
    }

    hz_select(1);
    load_world(scene + 132);
    settle();
    readBuffer(hz.buf[ATLAS], CELL * 4, 4, &sample);
    assert(!sample && !error());
    puts("PASS: coverage, indirect rendering, GL state, streaming, persistence, hidden tops, compare view, sky depth, reach, terrain edits and isolated slots");
}
