// Headless integration test of Horizons on synthetic chunk meshes laid out like Hytale's: recording
// from vertex buffers, the worker, coarser levels, files, native chunks, drawing and GL state.
#include <assert.h>
#include <stdarg.h>
#include <EGL/egl.h>
#include <unistd.h>
#include "../../hook/horizons.c"

enum { W = 161, H = 97, TILES = 40, MESHES = 4 };
static PFNGLCLEARTEXIMAGEPROC clear;
static PFNGLGETERRORPROC error;
static PFNGLGETTEXTUREIMAGEPROC readTexture;
static PFNGLDELETEVERTEXARRAYSPROC deleteArrays;
static PFNGLVERTEXATTRIBIPOINTERPROC attribute;
static GLuint atlas, depth, fixture, array[MESHES], vertices[MESHES], elements[MESHES];
static int indexCount[MESHES], frame = 1;
static float scene[208], pixels[H][W][4];

static void report(const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vfprintf(stderr, format, args);
    fputc('\n', stderr);
    va_end(args);
}

static char *load(const char *name, size_t *size)
{
    (void)size;
    if (!strcmp(name, "fixture.vert"))
        return strdup("#version 410 core\nin ivec4 vertPositionAndDoubleSidedAndBlockId;in uvec4 vertTexCoords;"
                      "in uvec4 vertDataPacked;void main(){gl_Position=vec4(vertPositionAndDoubleSidedAndBlockId)"
                      "+vec4(vertTexCoords+vertDataPacked);}");
    FILE *f = fopen(name, "rb");
    assert(f);
    char *source = calloc(1, 1 << 16);
    assert(fread(source, 1, (1 << 16) - 1, f) > 0);
    fclose(f);
    return source;
}

// A chunk whose ground is `rows` rows of blocks deep, at height y.
static void ground(int mesh, int y, int rows)
{
    int count = rows * 32;
    HvVertex *v = calloc((size_t)count * 4, sizeof *v);
    uint32_t *index = calloc((size_t)count * 6, 4);
    for (int i = 0; i < count; i++) {
        static const int corner[4][2] = {{0, 0}, {0, 1}, {1, 1}, {1, 0}}, order[6] = {0, 1, 2, 0, 2, 3};
        for (int k = 0; k < 4; k++)
            v[i * 4 + k] = (HvVertex){.position = {(int16_t)((i % 32 + corner[k][0]) * 512), (int16_t)(y * 512),
                                                   (int16_t)((i / 32 + corner[k][1]) * 512)},
                                      .uv = {(uint16_t)(corner[k][0] * 32), (uint16_t)(corner[k][1] * 32)},
                                      .normal = 0x80ff80, .tint = 0x0000ff /* red */, .light = 0xff000000u};
        for (int k = 0; k < 6; k++)
            index[i * 6 + k] = (uint32_t)(i * 4 + order[k]);
    }
    if (array[mesh]) {
        deleteArrays(1, &array[mesh]);
        glDeleteBuffers(1, &vertices[mesh]);
        glDeleteBuffers(1, &elements[mesh]);
    }
    glCreateVertexArrays(1, &array[mesh]);
    glCreateBuffers(1, &vertices[mesh]);
    glCreateBuffers(1, &elements[mesh]);
    glNamedBufferStorage(vertices[mesh], count * 4 * (int)sizeof *v, v, 0);
    glNamedBufferStorage(elements[mesh], count * 6 * 4, index, 0);
    glBindVertexArray(array[mesh]);
    glBindBuffer(GL_ARRAY_BUFFER, vertices[mesh]);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, elements[mesh]);
    static const char *names[3] = {"vertPositionAndDoubleSidedAndBlockId", "vertTexCoords", "vertDataPacked"};
    static const GLenum types[3] = {GL_SHORT, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT};
    for (int i = 0; i < 3; i++) {
        GLint at = glGetAttribLocation(fixture, names[i]);
        glEnableVertexArrayAttrib(array[mesh], (GLuint)at);
        attribute((GLuint)at, 4, types[i], sizeof *v, (void *)(size_t)(i * 8));
    }
    indexCount[mesh] = count * 6;
    free(v);
    free(index);
}

// A chunk of steps along x and z, different for each `kind`.
static void hills(int kind)
{
    ground(3, 0, 32);
    HvVertex *v = calloc(1024 * 4, sizeof *v);
    PFNGLGETNAMEDBUFFERSUBDATAPROC get = (void *)eglGetProcAddress("glGetNamedBufferSubData");
    get(vertices[3], 0, 1024 * 4 * (int)sizeof *v, v);
    for (int i = 0; i < 1024; i++)
        for (int k = 0; k < 4; k++)
            v[i * 4 + k].position[1] = (int16_t)((4 + (i % 32 * kind + i / 32 * (kind + 2)) % 23) * 512);
    PFNGLNAMEDBUFFERDATAPROC data = (void *)eglGetProcAddress("glNamedBufferData");
    GLuint fresh;
    glCreateBuffers(1, &fresh);
    data(fresh, 1024 * 4 * (int)sizeof *v, v, GL_STATIC_DRAW);
    glBindVertexArray(array[3]);
    glBindBuffer(GL_ARRAY_BUFFER, fresh);
    static const GLenum types[3] = {GL_SHORT, GL_UNSIGNED_SHORT, GL_UNSIGNED_INT};
    static const char *names[3] = {"vertPositionAndDoubleSidedAndBlockId", "vertTexCoords", "vertDataPacked"};
    for (int i = 0; i < 3; i++)
        attribute((GLuint)glGetAttribLocation(fixture, names[i]), 4, types[i], sizeof *v, (void *)(size_t)(i * 8));
    glDeleteBuffers(1, &vertices[3]);
    vertices[3] = fresh;
    free(v);
}

// The draw of one chunk by the game, without the first `skip` indices.
static void chunk(int mesh, int x, int y, int z, int skip)
{
    float model[16] = {[0] = 1, [5] = 1, [10] = 1, [15] = 1};
    model[12] = (float)x * 32 - scene[132];
    model[13] = (float)y * 32 - scene[133];
    model[14] = (float)z * 32 - scene[134];
    glUseProgram(fixture);
    glBindVertexArray(array[mesh]);
    hz_mesh(frame, HV_MESH_BLOCKS, scene, model, atlas, indexCount[mesh] - skip, (size_t)skip * 4);
}

static GLuint render(void)
{
    glUseProgram(0);
    return hz_render(frame++, scene, 2, 96, 4096);
}

// Lets the worker read what the camera needs and the GPU receive it.
static void settle(void)
{
    for (int i = 0; i < 3; i++) {
        render();
        usleep(300000); // the worker looks at the camera four times a second
        assert(hw_flush(60));
    }
    for (int i = 0; i < 20; i++)
        assert(render());
}

static int count_pixels(void)
{
    readTexture(hz.color, 0, GL_RGBA, GL_FLOAT, sizeof pixels, pixels);
    int hits = 0;
    for (int i = 0; i < H; i++)
        for (int j = 0; j < W; j++)
            hits += pixels[i][j][3] > 0;
    return hits;
}

int main(int argc, char **argv)
{
    setvbuf(stdout, NULL, _IONBF, 0);
    assert(argc == 2);
    EGLDisplay display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if (!eglInitialize(display, NULL, NULL) || !eglBindAPI(EGL_OPENGL_API))
        return 77;
    EGLint wanted[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_BIT, EGL_NONE};
    EGLConfig config;
    EGLint count;
    if (!eglChooseConfig(display, wanted, &config, 1, &count) || !count)
        return 77;
    EGLint args[] = {EGL_CONTEXT_MAJOR_VERSION, 4, EGL_CONTEXT_MINOR_VERSION, 1, EGL_NONE};
    EGLContext context = eglCreateContext(display, config, EGL_NO_CONTEXT, args);
    if (!context || !eglMakeCurrent(display, EGL_NO_SURFACE, EGL_NO_SURFACE, context))
        return 77;
    error = (void *)eglGetProcAddress("glGetError");
    readTexture = (void *)eglGetProcAddress("glGetTextureImage");
    clear = (void *)eglGetProcAddress("glClearTexImage");
    deleteArrays = (void *)eglGetProcAddress("glDeleteVertexArrays");
    attribute = (void *)eglGetProcAddress("glVertexAttribIPointer");
    hz_setup(eglGetProcAddress, load, report, argv[1]);
    assert(hz.available == 1);
    HpPlace here = {.known = 1, .ready = 1, .visit = 1, .name = "solo-one"};
    hz_place(&here);
    hz_select(2);

    fixture = glCreateProgram();
    GLuint vertex = compile(GL_VERTEX_SHADER, "fixture.vert");
    assert(vertex);
    glAttachShader(fixture, vertex);
    glLinkProgram(fixture);
    PFNGLTEXTURESTORAGE3DPROC storage = (void *)eglGetProcAddress("glTextureStorage3D");
    glCreateTextures(GL_TEXTURE_2D_ARRAY, 1, &atlas);
    storage(atlas, 1, GL_RGBA8, 32, 32, 1);
    const unsigned white = 0xffffffff;
    clear(atlas, 0, GL_RGBA, GL_UNSIGNED_BYTE, &white);
    ground(0, 8, 32);
    ground(1, 4, 16); // the same chunk after an edit
    ground(2, 8, 31);

    // High above the ground, looking down at 45 degrees along -z.
    const float c = 0.70710678f;
    scene[132] = 16;
    scene[133] = 40 + 260;
    scene[134] = 16;
    scene[64] = 1;
    scene[69] = c;
    scene[73] = -c; // up = (0, c, -c), forward = (0, -c, -c)
    scene[70] = c * 0.9999f;
    scene[74] = c * 0.9999f;
    scene[71] = -c;
    scene[75] = -c;
    scene[78] = -0.2f;
    scene[137] = -c;
    scene[138] = -c;
    glCreateTextures(GL_TEXTURE_2D, 1, &depth);
    glTextureStorage2D(depth, 1, GL_R32F, W, H);
    glBindTextureUnit(2, depth);
    float one = 1, zero = 0;
    clear(depth, 0, GL_RED, GL_FLOAT, &one);
    glViewport(0, 0, W, H);

    // Many chunks in one frame: each mesh is recorded once, also when it comes without its start.
    for (int i = 0; i < 1500; i++) {
        for (int z = -TILES / 2; z < TILES / 2; z++)
            for (int x = -TILES / 2; x < TILES / 2; x++)
                chunk(0, x, 1, z, x & 1 && i > 200 ? 600 : 0);
        render();
        if (hz.recorded >= TILES * TILES)
            i = i < 1480 ? 1480 : i;
        usleep(1000);
    }
    printf("%d meshes recorded for %d chunks, error %x\n", hz.recorded, TILES * TILES, error());
    assert(hz.recorded == TILES * TILES && !error());
    assert(hw_flush(60));

    // Everything shown by the game is left to it, what it leaves out in a frame is drawn.
    settle();
    int all = count_pixels();
    assert(all > W * H / 4);
    for (int i = 0; i < H; i++)
        for (int j = 0; j < W; j++)
            if (pixels[i][j][3] > 0) {
                unsigned color = (unsigned)pixels[i][j][0], info = (unsigned)pixels[i][j][1];
                assert(color == 255 && (info >> 17 & 15) == 15 && !(info & 0x210000)); // red, open sky, a plain face
            }
    for (int z = -TILES / 2; z < TILES / 2; z++)
        for (int x = -TILES / 2; x < TILES / 2; x++)
            chunk(0, x, 1, z, 0);
    render();
    int shown = count_pixels();
    printf("%d pixels alone, %d with every chunk drawn by the game\n", all, shown);
    assert(shown == 0);
    // Seen from high up the game draws a small disc. Every pixel outside of it is still covered.
    int inside = 0;
    for (int z = -TILES / 2; z < TILES / 2; z++)
        for (int x = -TILES / 2; x < TILES / 2; x++)
            if (abs(x) < 6 && z < -4 && z > -14)
                chunk(0, x, 1, z, 0), inside++;
    render();
    static float full[H][W][4];
    count_pixels();
    memcpy(full, pixels, sizeof full);
    render();
    assert(count_pixels() == all);
    int gaps = 0, native = 0;
    for (int i = 0; i < H; i++)
        for (int j = 0; j < W; j++) {
            if (!(pixels[i][j][3] > 0))
                continue;
            float d = pixels[i][j][3], nx = ((float)j + 0.5f) / W * 2 - 1, ny = ((float)i + 0.5f) / H * 2 - 1;
            float x = (scene[132] + d * nx) / 32, z = (scene[134] + d * (-c - ny * c)) / 32;
            int border = fabsf(x - roundf(x)) < 0.1f || fabsf(z - roundf(z)) < 0.1f;
            int game = fabsf(floorf(x)) < 6 && floorf(z) < -4 && floorf(z) > -14;
            native += !border && game && !(full[i][j][3] > 0);
            gaps += !border && !game && !(full[i][j][3] > 0);
        }
    printf("from above: %d chunks by the game cover %d pixels, %d gaps around them\n", inside, native, gaps);
    assert(native > 100 && gaps == 0);

    // The game's state survives.
    glEnable(GL_CULL_FACE);
    glEnablei(GL_SCISSOR_TEST, 0);
    glEnablei(GL_BLEND, 0);
    glDepthMask(GL_FALSE);
    glColorMaski(0, 1, 0, 1, 0);
    assert(render() && !error());
    GLboolean mask[4], writes;
    glGetBooleani_v(GL_COLOR_WRITEMASK, 0, mask);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &writes);
    assert(mask[0] && !mask[1] && mask[2] && !mask[3] && !writes && !glIsEnabled(GL_DEPTH_TEST));
    assert(glIsEnabled(GL_CULL_FACE) && glIsEnabledi(GL_SCISSOR_TEST, 0) && glIsEnabledi(GL_BLEND, 0));

    // Nothing in front of the scene.
    clear(depth, 0, GL_RED, GL_FLOAT, &zero);
    assert(render() && count_pixels() == 0);
    clear(depth, 0, GL_RED, GL_FLOAT, &one);

    // The fog may move out to the end of the known terrain, about 600 blocks away.
    for (int i = 0; i < 200; i++)
        render();
    for (int i = 0; i < HZ_SECTORS; i++)
        assert(hz_reach()[i] > 480 && hz_reach()[i] < 1000);

    // Files: another slot is empty, this one comes back, also after a long journey.
    here.ready = 0;
    hz_place(&here);
    chunk(0, 0, 1, 0, 0);
    assert(!render()); // between two worlds
    here = (HpPlace){.known = 1, .ready = 1, .visit = 2, .name = "solo-two"};
    hz_place(&here);
    settle();
    assert(count_pixels() == 0);
    here = (HpPlace){.known = 1, .ready = 1, .visit = 3, .name = "solo-one"};
    hz_place(&here);
    settle();
    int back = count_pixels();
    printf("%d pixels after loading\n", back);
    assert(back == all);
    scene[132] += 40000;
    settle();
    assert(count_pixels() == 0);
    scene[132] -= 40000;
    settle();
    assert(count_pixels() == all);

    // An edit replaces the ground: half of the chunk is gone, the rest lies lower.
    int before = hz.recorded;
    for (int i = 0; i < 3; i++) {
        chunk(1, 0, 1, -9, 0);
        render();
    }
    assert(hz.recorded == before + 1);
    settle();
    hw_lock();
    HwNode *edited = NULL;
    for (HwNode *n = hw_nodes(0); n; n = n->next)
        if (n->x == 0 && n->y == 1 && n->z == -9)
            edited = n;
    printf("edited chunk: %d surfels, height %d\n", edited ? edited->data.total : -1, edited && edited->data.total ? hv_y(edited->data.surfels) : -1);
    assert(edited && edited->data.total == 16 * 32 && hv_y(edited->data.surfels) == 3);
    hw_unlock();

    // The Ctrl+F9 view: the frame on the left, the cache alone on the right although nearer
    // terrain hides it in the scene, the map below, and the game's state as it was.
    enum { CW = 640, CH = 360 };
    static unsigned char view_[CH][CW][4];
    GLuint window, windowTexture;
    GLint bound = 0, after = 0, port[4];
    glCreateFramebuffers(1, &window);
    glCreateTextures(GL_TEXTURE_2D, 1, &windowTexture);
    glTextureStorage2D(windowTexture, 1, GL_RGBA8, CW, CH);
    glNamedFramebufferTexture(window, GL_COLOR_ATTACHMENT0, windowTexture, 0);
    const unsigned blue = 0xffff0000;
    clear(windowTexture, 0, GL_RGBA, GL_UNSIGNED_BYTE, &blue);
    glGetIntegeri_v(GL_TEXTURE_BINDING_2D, 1, &bound);
    clear(depth, 0, GL_RED, GL_FLOAT, &zero);
    for (int i = 0; i < 3; i++) {
        render();
        clear(windowTexture, 0, GL_RGBA, GL_UNSIGNED_BYTE, &blue);
        assert(hz_compare(window, frame - 1, scene, CW, CH, 96, 4096) && !error());
    }
    glGetIntegeri_v(GL_TEXTURE_BINDING_2D, 1, &after);
    glGetIntegerv(GL_VIEWPORT, port);
    assert(after == bound && port[2] == W && port[3] == H);
    assert(glIsEnabled(GL_CULL_FACE) && glIsEnabledi(GL_SCISSOR_TEST, 0) && glIsEnabledi(GL_BLEND, 0));
    readTexture(windowTexture, 0, GL_RGBA, GL_UNSIGNED_BYTE, sizeof view_, view_);
    int game = 0, cache = 0, map = 0;
    for (int i = 0; i < CH; i++)
        for (int j = 0; j < CW; j++) {
            unsigned char *p = view_[i][j];
            int red = p[0] > 60 && p[1] < 30 && p[2] < 30;
            game += i > CH / 2 && j < CW / 2 && p[2] == 255 && !p[0];
            cache += i > CH / 2 && j > CW / 2 && red;
            map += i < CH / 2 && red;
        }
    if (getenv("HZ_VIEW")) {
        FILE *f = fopen(getenv("HZ_VIEW"), "wb");
        fprintf(f, "P6 %d %d 255\n", CW, CH);
        for (int i = CH - 1; i >= 0; i--)
            for (int j = 0; j < CW; j++)
                fwrite(view_[i][j], 1, 3, f);
        fclose(f);
    }
    printf("compare view: %d game, %d cache, %d map pixels\n", game, cache, map);
    assert(game > 30000 && cache > 5000 && map > 1000);

    // The session slot starts empty every time.
    clear(depth, 0, GL_RED, GL_FLOAT, &one);
    hz_select(1);
    for (int i = 0; i < 60; i++) {
        chunk(0, 0, 1, -9, 0);
        render();
        usleep(1000);
    }
    settle();
    assert(count_pixels() > 0);
    hz_select(0);
    assert(!hz_render(frame++, scene, 2, 96, 4096));
    hz_select(1);
    settle();
    assert(count_pixels() == 0 && !error());
    // Dimensions without a name: a known one is recognised by its terrain, another is not.
    hz_select(2);
    static const struct { int hills, folder; } visits[] = {{3, 1}, {4, 2}, {3, 1}, {4, 2}, {5, 3}};
    for (int v = 0; v < 5; v++) {
        here = (HpPlace){.known = 1, .ready = 1, .vague = 1, .visit = 10 + (unsigned)v, .name = "server-test"};
        hills(visits[v].hills);
        hz_place(&here);
        for (int i = 0; i < 400; i++) {
            for (int x = 0; x < 8; x++)
                chunk(3, x, 1, -9, 0);
            render();
            usleep(2000);
        }
        settle();
        assert(count_pixels() > 0);
        char path[4300];
        int folders = 0;
        for (int i = 1; i < 9; i++) {
            snprintf(path, sizeof path, "%s/../horizons/server-test.%d", argv[1], i);
            folders += !access(path, F_OK);
        }
        const char *used = strrchr(hw_path(), '.');
        printf("visit %d of dimension %d: folder %s of %d\n", v + 1, visits[v].folder, used + 1, folders);
        assert(atoi(used + 1) == visits[v].folder && folders == (v < 1 ? 1 : v < 4 ? 2 : 3));
    }

    hz_select(0);
    puts("PASS: recording, native chunks, view from above, GL state, occlusion, reach, files, edits, compare view, worlds");
}
