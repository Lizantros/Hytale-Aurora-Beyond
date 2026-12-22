// Optional Linux terrain path with OpenGL 4.1 extensions. GL entry points come from the game's
// current context, never from a second device or a linked GL implementation.
#include <GL/glcorearb.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "horizons.h"
#include "horizon_world.h"
#include <sys/stat.h>

__attribute__((used)) static const char marker[] = "AURORA_HORIZONS_V1";

enum { POOL = 12 << 20, GRAIN = 64, MAX_DRAWS = 8192, STAGES = 6, STAGE_BYTES = 4 << 20, STAGE_MESHES = 64,
       MAP = 2048, WINDOW = 256, MASK = 64, MASK_HIGH = 32 }; // surfels; surfels; nodes; in flight; bytes; meshes;
                                                              // cells; chunks; chunks; chunks upwards
enum { SURFELS, NATIVE, NONE, NODES, COMMANDS, CELLS_MAP, NBUF };

// Meshes on their way from the game's buffers to the worker, one batch a frame.
typedef struct {
    GLuint buffer;
    char *mapped;
    int used, count, pending, submitted;
    GLsync fence;
    struct {
        int x, y, z, kind, vertices, indices, vertexAt, indexAt;
    } mesh[STAGE_MESHES];
} Stage;

// What was last recorded of each chunk mesh, to notice changes.
typedef struct {
    int x, y, z, kind, count, frame, used; // used: last drawn, 0 = free
} Seen;

static struct {
    int legacyGLSL, slot, available, width, height, lastRender, frame;
    GLuint buf[NBUF], vao, nodeVao, fbo, color, depth;
    GLuint terrain, cover, compare;
    GLuint shot, shotFbo;
    int shotW, shotH;
    float reach[HZ_SECTORS];
    Stage stage[STAGES];
    int stageAt; // being filled this frame, -1 none
    Seen seen[1 << 15];
    int recorded;
    uint32_t mask[MASK * MASK * MASK_HIGH / 32]; // chunks Hytale has drawn in this frame, repeating every 64
    int x, z; // origin of the window, in blocks
    // The block textures, copied one page every few frames.
    GLuint atlas, atlasBuffer;
    int atlasW, atlasH, atlasPages, atlasPage, atlasNext, atlasTries;
    GLsync atlasFence;
    uint8_t *atlasCopy, *atlasMapped;
    int atlasReady, atlasChanged;
    // Free ranges of the pool, sorted.
    HwRange *free;
    int freeCount, freeCapacity;
    int uploaded, full, comparing, lastMap, mapX, mapZ, started;
    float reachTarget[HZ_SECTORS];
    HpPlace place;
    int away; // between two worlds
    char candidate[HW_CANDIDATES][4200];
    char directory[4096];
    void (*log)(const char *, ...);
    char *(*read)(const char *, size_t *);
} hz;

#define HZ_FUNCTIONS(X)                                                                                           \
    X(glDepthRange, PFNGLDEPTHRANGEPROC)                                                                           \
    X(glPixelStorei, PFNGLPIXELSTOREIPROC)                                                                         \
    X(glGetAttribLocation, PFNGLGETATTRIBLOCATIONPROC)                                                             \
    X(glGetVertexAttribPointerv, PFNGLGETVERTEXATTRIBPOINTERVPROC)                                                 \
    X(glGetVertexAttribiv, PFNGLGETVERTEXATTRIBIVPROC)                                                             \
    X(glGetTextureSubImage, PFNGLGETTEXTURESUBIMAGEPROC)                                                           \
    X(glDeleteBuffers, PFNGLDELETEBUFFERSPROC)                                                                     \
    X(glAttachShader, PFNGLATTACHSHADERPROC)                                                                      \
    X(glBindBuffer, PFNGLBINDBUFFERPROC)                                                                          \
    X(glBindBufferBase, PFNGLBINDBUFFERBASEPROC)                                                                  \
    X(glBindBufferRange, PFNGLBINDBUFFERRANGEPROC)                                                                \
    X(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC)                                                                \
    X(glBindVertexArray, PFNGLBINDVERTEXARRAYPROC)                                                                \
    X(glBindSampler, PFNGLBINDSAMPLERPROC)                                                                        \
    X(glBindTextureUnit, PFNGLBINDTEXTUREUNITPROC)                                                                \
    X(glBlitNamedFramebuffer, PFNGLBLITNAMEDFRAMEBUFFERPROC)                                                      \
    X(glCheckNamedFramebufferStatus, PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC)                                        \
    X(glClearBufferfv, PFNGLCLEARBUFFERFVPROC)                                                                    \
    X(glClientWaitSync, PFNGLCLIENTWAITSYNCPROC)                                                                  \
    X(glColorMaski, PFNGLCOLORMASKIPROC)                                                                          \
    X(glCompileShader, PFNGLCOMPILESHADERPROC)                                                                    \
    X(glCopyNamedBufferSubData, PFNGLCOPYNAMEDBUFFERSUBDATAPROC)                                                  \
    X(glCreateBuffers, PFNGLCREATEBUFFERSPROC)                                                                    \
    X(glCreateFramebuffers, PFNGLCREATEFRAMEBUFFERSPROC)                                                          \
    X(glCreateProgram, PFNGLCREATEPROGRAMPROC)                                                                    \
    X(glCreateShader, PFNGLCREATESHADERPROC)                                                                      \
    X(glCreateTextures, PFNGLCREATETEXTURESPROC)                                                                  \
    X(glCreateVertexArrays, PFNGLCREATEVERTEXARRAYSPROC)                                                          \
    X(glDeleteProgram, PFNGLDELETEPROGRAMPROC)                                                                    \
    X(glDeleteShader, PFNGLDELETESHADERPROC)                                                                      \
    X(glDeleteSync, PFNGLDELETESYNCPROC)                                                                          \
    X(glDeleteTextures, PFNGLDELETETEXTURESPROC)                                                                  \
    X(glDepthFunc, PFNGLDEPTHFUNCPROC)                                                                            \
    X(glDepthMask, PFNGLDEPTHMASKPROC)                                                                            \
    X(glDisable, PFNGLDISABLEPROC)                                                                                \
    X(glDisablei, PFNGLDISABLEIPROC)                                                                              \
    X(glDrawArrays, PFNGLDRAWARRAYSPROC)                                                                          \
    X(glEnable, PFNGLENABLEPROC)                                                                                  \
    X(glEnableVertexArrayAttrib, PFNGLENABLEVERTEXARRAYATTRIBPROC)                                                \
    X(glEnablei, PFNGLENABLEIPROC)                                                                                \
    X(glFenceSync, PFNGLFENCESYNCPROC)                                                                            \
    X(glGetBooleani_v, PFNGLGETBOOLEANI_VPROC)                                                                    \
    X(glGetBooleanv, PFNGLGETBOOLEANVPROC)                                                                        \
    X(glGetInteger64i_v, PFNGLGETINTEGER64I_VPROC)                                                                \
    X(glGetIntegeri_v, PFNGLGETINTEGERI_VPROC)                                                                    \
    X(glGetIntegerv, PFNGLGETINTEGERVPROC)                                                                        \
    X(glGetNamedBufferParameteriv, PFNGLGETNAMEDBUFFERPARAMETERIVPROC)                                            \
    X(glGetProgramInfoLog, PFNGLGETPROGRAMINFOLOGPROC)                                                            \
    X(glGetProgramiv, PFNGLGETPROGRAMIVPROC)                                                                      \
    X(glGetShaderInfoLog, PFNGLGETSHADERINFOLOGPROC)                                                              \
    X(glGetShaderiv, PFNGLGETSHADERIVPROC)                                                                        \
    X(glGetTextureLevelParameteriv, PFNGLGETTEXTURELEVELPARAMETERIVPROC)                                          \
    X(glGetUniformLocation, PFNGLGETUNIFORMLOCATIONPROC)                                                          \
    X(glIsEnabled, PFNGLISENABLEDPROC)                                                                            \
    X(glIsEnabledi, PFNGLISENABLEDIPROC)                                                                          \
    X(glLinkProgram, PFNGLLINKPROGRAMPROC)                                                                        \
    X(glMapNamedBufferRange, PFNGLMAPNAMEDBUFFERRANGEPROC)                                                        \
    X(glMemoryBarrier, PFNGLMEMORYBARRIERPROC)                                                                    \
    X(glMultiDrawArraysIndirect, PFNGLMULTIDRAWARRAYSINDIRECTPROC)                                                \
    X(glNamedBufferStorage, PFNGLNAMEDBUFFERSTORAGEPROC)                                                          \
    X(glNamedBufferSubData, PFNGLNAMEDBUFFERSUBDATAPROC)                                                          \
    X(glNamedFramebufferTexture, PFNGLNAMEDFRAMEBUFFERTEXTUREPROC)                                                \
    X(glShaderSource, PFNGLSHADERSOURCEPROC)                                                                      \
    X(glTextureStorage2D, PFNGLTEXTURESTORAGE2DPROC)                                                              \
    X(glUniform1i, PFNGLUNIFORM1IPROC)                                                                            \
    X(glUniform2i, PFNGLUNIFORM2IPROC)                                                                            \
    X(glUniform2f, PFNGLUNIFORM2FPROC)                                                                            \
    X(glUniform4i, PFNGLUNIFORM4IPROC)                                                                            \
    X(glUniform3f, PFNGLUNIFORM3FPROC)                                                                            \
    X(glUniformMatrix4fv, PFNGLUNIFORMMATRIX4FVPROC)                                                              \
    X(glUseProgram, PFNGLUSEPROGRAMPROC)                                                                          \
    X(glVertexArrayAttribBinding, PFNGLVERTEXARRAYATTRIBBINDINGPROC)                                              \
    X(glVertexArrayAttribIFormat, PFNGLVERTEXARRAYATTRIBIFORMATPROC)                                              \
    X(glVertexArrayBindingDivisor, PFNGLVERTEXARRAYBINDINGDIVISORPROC)                                            \
    X(glVertexArrayVertexBuffer, PFNGLVERTEXARRAYVERTEXBUFFERPROC)                                                \
    X(glViewport, PFNGLVIEWPORTPROC)
#define DECLARE(name, type) static type name;
HZ_FUNCTIONS(DECLARE)
#undef DECLARE
static int load_gl(HzProc (*get)(const char *))
{
#define LOAD(name, type)                                                                                          \
    if (!(name = (type)get(#name)))                                                                               \
        return 0;
    HZ_FUNCTIONS(LOAD)
#undef LOAD
    return 1;
}

static GLuint compile(GLenum type, const char *file)
{
    char *text = hz.read(file, NULL);
    if (!text) {
        hz.log("horizons: missing %s", file);
        return 0;
    }
    // Standalone validators require 420 for compute. On the client’s 4.1
    // context the ARB extensions provide the same instructions.
    if (hz.legacyGLSL && !strncmp(text, "#version 420 core", 17))
        text[10] = '1';
    GLuint s = glCreateShader(type);
    const char *source = text;
    glShaderSource(s, 1, &source, NULL);
    glCompileShader(s);
    free(text);
    GLint ok;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char error[1024] = {0};
        glGetShaderInfoLog(s, sizeof error, NULL, error);
        hz.log("horizons: %s: %s", file, error);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

static GLuint program(const char *file, const char *fragment)
{
    GLuint a = compile(fragment ? GL_VERTEX_SHADER : GL_COMPUTE_SHADER, file);
    if (!a)
        return 0;
    GLuint b = fragment ? compile(GL_FRAGMENT_SHADER, fragment) : 0;
    if (fragment && !b) {
        glDeleteShader(a);
        return 0;
    }
    GLuint p = glCreateProgram();
    glAttachShader(p, a);
    glDeleteShader(a);
    if (b) {
        glAttachShader(p, b);
        glDeleteShader(b);
    }
    glLinkProgram(p);
    GLint ok;
    glGetProgramiv(p, GL_LINK_STATUS, &ok);
    if (!ok) {
        char error[1024] = {0};
        glGetProgramInfoLog(p, sizeof error, NULL, error);
        hz.log("horizons: link %s: %s", file, error);
        glDeleteProgram(p);
        return 0;
    }
    return p;
}

// ---- The pool of surfels on the GPU

static void give_back(HwRange r)
{
    int at = 0;
    while (at < hz.freeCount && hz.free[at].at < r.at)
        at++;
    if (at && hz.free[at - 1].at + hz.free[at - 1].size == r.at) {
        hz.free[at - 1].size += r.size;
        if (at < hz.freeCount && hz.free[at - 1].at + hz.free[at - 1].size == hz.free[at].at) {
            hz.free[at - 1].size += hz.free[at].size;
            memmove(hz.free + at, hz.free + at + 1, (size_t)(--hz.freeCount - at) * sizeof *hz.free);
        }
        return;
    }
    if (at < hz.freeCount && r.at + r.size == hz.free[at].at) {
        hz.free[at].at = r.at;
        hz.free[at].size += r.size;
        return;
    }
    if (hz.freeCount == hz.freeCapacity) {
        int capacity = hz.freeCapacity ? hz.freeCapacity * 2 : 256;
        HwRange *grown = realloc(hz.free, (size_t)capacity * sizeof *grown);
        if (!grown)
            return; // lost until the slot changes
        hz.free = grown;
        hz.freeCapacity = capacity;
    }
    memmove(hz.free + at + 1, hz.free + at, (size_t)(hz.freeCount++ - at) * sizeof *hz.free);
    hz.free[at] = r;
}

static int reserve(int size)
{
    for (int i = 0; i < hz.freeCount; i++) {
        if (hz.free[i].size < size)
            continue;
        int at = hz.free[i].at;
        hz.free[i].at += size;
        hz.free[i].size -= size;
        if (!hz.free[i].size)
            memmove(hz.free + i, hz.free + i + 1, (size_t)(--hz.freeCount - i) * sizeof *hz.free);
        return at;
    }
    return -1;
}

static void start_slot(void);
static void restart(const char *known);

void hz_setup(HzProc (*get)(const char *), char *(*read)(const char *, size_t *), void (*log)(const char *, ...),
              const char *directory)
{
    if (hz.available)
        return;
    hz.available = -1;
    hz.log = log;
    hz.read = read;
    if (strlen(directory) >= sizeof hz.directory)
        return;
    strcpy(hz.directory, directory);
    if (!load_gl(get)) {
        log("horizons: GL 4.5 entry points unavailable");
        return;
    }
    GLint major = 0, minor = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    // Hytale requests 4.1 even when the driver exposes modern features.
    hz.legacyGLSL = major * 10 + minor < 42;
    if (major * 10 + minor < 45) {
        PFNGLGETSTRINGIPROC ext = (PFNGLGETSTRINGIPROC)get("glGetStringi");
        const char *required[] = {"GL_ARB_direct_state_access",
                                  "GL_ARB_buffer_storage",
                                  "GL_ARB_shader_storage_buffer_object",
                                  "GL_ARB_multi_draw_indirect",
                                  "GL_ARB_get_texture_sub_image",
                                  "GL_ARB_explicit_uniform_location",
                                  "GL_ARB_shading_language_420pack",
                                  "GL_ARB_base_instance",
                                  "GL_ARB_vertex_attrib_binding"};
        GLint count = 0;
        glGetIntegerv(GL_NUM_EXTENSIONS, &count);
        for (unsigned i = 0; i < sizeof required / sizeof required[0]; i++) {
            int found = 0;
            for (int k = 0; ext && k < count; k++) {
                const char *name = (const char *)ext(GL_EXTENSIONS, k);
                if (name && !strcmp(required[i], name)) {
                    found = 1;
                    break;
                }
            }
            if (!found) {
                log("horizons: missing %s", required[i]);
                return;
            }
        }
    }
    GLint storage = 0;
    glGetIntegerv(GL_MAX_VERTEX_SHADER_STORAGE_BLOCKS, &storage);
    if (storage < 2) {
        log("horizons: this driver has no storage buffers in vertex shaders");
        return;
    }
    hz.terrain = program("horizons/voxel.vert", "horizons/voxel.frag");
    hz.cover = program("horizons/compare.vert", "horizons/cover.frag");
    if (!hz.terrain || !hz.cover)
        return;
    glCreateBuffers(NBUF, hz.buf);
    const int sizes[NBUF] = {POOL * (int)sizeof(HvSurfel), sizeof hz.mask, sizeof hz.mask, MAX_DRAWS * 16,
                             MAX_DRAWS * 4 * 16, 16};
    for (int i = 0; i < NBUF; i++) {
        static const uint32_t nothing[MASK * MASK * MASK_HIGH / 32];
        glNamedBufferStorage(hz.buf[i], sizes[i], i == NONE ? nothing : NULL, GL_DYNAMIC_STORAGE_BIT);
        GLint allocated = 0;
        glGetNamedBufferParameteriv(hz.buf[i], GL_BUFFER_SIZE, &allocated);
        if (allocated != sizes[i]) {
            log("horizons: allocation failed");
            return;
        }
    }
    for (int i = 0; i < STAGES; i++) {
        const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        glCreateBuffers(1, &hz.stage[i].buffer);
        glNamedBufferStorage(hz.stage[i].buffer, STAGE_BYTES, NULL, flags | GL_CLIENT_STORAGE_BIT);
        hz.stage[i].mapped = glMapNamedBufferRange(hz.stage[i].buffer, 0, STAGE_BYTES, flags);
        if (!hz.stage[i].mapped) {
            log("horizons: cannot map the transfer buffers");
            return;
        }
    }
    give_back((HwRange){0, POOL});
    glCreateVertexArrays(1, &hz.vao);
    glCreateVertexArrays(1, &hz.nodeVao);
    glVertexArrayVertexBuffer(hz.nodeVao, 0, hz.buf[NODES], 0, 16);
    glEnableVertexArrayAttrib(hz.nodeVao, 0);
    glVertexArrayAttribIFormat(hz.nodeVao, 0, 4, GL_INT, 0);
    glVertexArrayAttribBinding(hz.nodeVao, 0, 0);
    glVertexArrayBindingDivisor(hz.nodeVao, 0, 1);
    glCreateFramebuffers(1, &hz.fbo);
    hz.stageAt = -1;
    hz.available = 1;
    log("horizons: GPU terrain pipeline ready");
}

void hz_select(int mode)
{
    if (mode == hz.slot)
        return;
    hz.slot = mode;
    if (hz.available != 1)
        return;
    start_slot();
}

void hz_place(const HpPlace *place)
{
    // Without the game's log nothing tells the worlds apart, and nothing may be kept.
    int away = place->known && !place->ready;
    if (hz.away == away && hz.place.known == place->known && (away || hz.place.visit == place->visit))
        return;
    hz.away = away;
    hz.place = *place;
    if (hz.available == 1 && hz.slot)
        start_slot();
}

// ---- Recording the game's meshes

static int mask_bit(int x, int y, int z);

static Seen *seen(int x, int y, int z, int kind)
{
    enum { COUNT = sizeof hz.seen / sizeof *hz.seen, TRIES = 16 };
    unsigned h = (unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)z * 83492791u ^ (unsigned)kind * 2654435761u;
    // Neighbouring chunks must not end up in neighbouring places, or some areas fill up.
    h = (h ^ h >> 16) * 0x85ebca6bu;
    h = (h ^ h >> 13) * 0xc2b2ae35u;
    h ^= h >> 16;
    Seen *oldest = NULL;
    for (unsigned i = 0; i < TRIES; i++) {
        Seen *s = &hz.seen[(h + i) % COUNT];
        if (s->used && s->x == x && s->y == y && s->z == z && s->kind == kind) {
            s->used = hz.frame;
            return s;
        }
        if (!oldest || s->used < oldest->used)
            oldest = s;
    }
    // Crowded: forget what has not been drawn for longest. Two meshes of the same frame must not
    // push each other out, or both would be copied again in every frame.
    if (oldest->used == hz.frame)
        return NULL;
    *oldest = (Seen){.x = x, .y = y, .z = z, .kind = kind, .used = hz.frame};
    return oldest;
}

// The block textures, a page at a time. Hytale may still be filling them when a world opens, so
// they are read again later, and everything is recorded anew if they changed.
static void read_atlas(GLuint texture)
{
    if (texture != hz.atlas) {
        GLint w = 0, h = 0, pages = 0;
        glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_WIDTH, &w);
        glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_HEIGHT, &h);
        glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_DEPTH, &pages);
        if (w < 32 || h < 32 || w > 16384 || h > 16384 || pages < 1 || pages > 16)
            return;
        if (hz.atlasFence)
            glDeleteSync(hz.atlasFence);
        hz.atlasFence = NULL;
        glDeleteBuffers(1, &hz.atlasBuffer);
        free(hz.atlasCopy);
        hz.atlas = texture;
        hz.atlasW = w;
        hz.atlasH = h;
        hz.atlasPages = pages;
        hz.atlasPage = hz.atlasTries = 0;
        hz.atlasNext = hz.frame;
        hz.atlasReady = 0;
        const GLbitfield flags = GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT;
        glCreateBuffers(1, &hz.atlasBuffer);
        glNamedBufferStorage(hz.atlasBuffer, (GLsizeiptr)w * h * 4, NULL, flags | GL_CLIENT_STORAGE_BIT);
        hz.atlasMapped = glMapNamedBufferRange(hz.atlasBuffer, 0, (GLsizeiptr)w * h * 4, flags);
        hz.atlasCopy = calloc((size_t)(w / 4) * (h / 4) * pages, 4);
    }
    if (!hz.atlasMapped || !hz.atlasCopy || hz.atlasTries >= 4 || hz.frame < hz.atlasNext)
        return;
    if (!hz.atlasFence) {
        GLint buffer, row, rows, images, skip[3], alignment;
        glGetIntegerv(GL_PIXEL_PACK_BUFFER_BINDING, &buffer);
        glGetIntegerv(GL_PACK_ROW_LENGTH, &row);
        glGetIntegerv(GL_PACK_IMAGE_HEIGHT, &rows);
        glGetIntegerv(GL_PACK_SKIP_PIXELS, &skip[0]);
        glGetIntegerv(GL_PACK_SKIP_ROWS, &skip[1]);
        glGetIntegerv(GL_PACK_SKIP_IMAGES, &images);
        glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);
        if (row || rows || images || skip[0] || skip[1] || alignment > 4)
            return; // the game is in the middle of something
        glBindBuffer(GL_PIXEL_PACK_BUFFER, hz.atlasBuffer);
        glGetTextureSubImage(hz.atlas, 0, 0, 0, hz.atlasPage, hz.atlasW, hz.atlasH, 1, GL_RGBA, GL_UNSIGNED_BYTE,
                             hz.atlasW * hz.atlasH * 4, NULL);
        glBindBuffer(GL_PIXEL_PACK_BUFFER, buffer);
        hz.atlasFence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
        return;
    }
    GLenum state = glClientWaitSync(hz.atlasFence, 0, 0);
    if (state == GL_TIMEOUT_EXPIRED)
        return;
    glDeleteSync(hz.atlasFence);
    hz.atlasFence = NULL;
    HvAtlas page;
    if (state == GL_WAIT_FAILED || !hv_atlas(&page, hz.atlasMapped, hz.atlasW, hz.atlasH, 1))
        return;
    size_t bytes = (size_t)page.width * page.height * 4;
    uint8_t *to = hz.atlasCopy + bytes * hz.atlasPage;
    if (memcmp(to, page.texels, bytes)) {
        memcpy(to, page.texels, bytes);
        hz.atlasChanged = 1;
    }
    free(page.texels);
    if (++hz.atlasPage < hz.atlasPages)
        return;
    hz.atlasPage = 0;
    hz.atlasNext = hz.frame + (900 << hz.atlasTries++);
    if (!hz.atlasChanged)
        return;
    HvAtlas all = {malloc(bytes * hz.atlasPages), page.width, page.height, hz.atlasPages};
    if (!all.texels)
        return;
    memcpy(all.texels, hz.atlasCopy, bytes * hz.atlasPages);
    hw_atlas(all);
    hz.atlasChanged = 0;
    hz.atlasReady = 1;
    memset(hz.seen, 0, sizeof hz.seen);
    hz.log("horizons: block textures read, %dx%d, %d pages", hz.atlasW, hz.atlasH, hz.atlasPages);
}

// Hands the batches the GPU has copied to the worker, and frees those it is done with.
static void poll_stages(void)
{
    for (int i = 0; i < STAGES; i++) {
        Stage *s = &hz.stage[i];
        if (s->fence) {
            GLenum state = glClientWaitSync(s->fence, 0, 0);
            if (state == GL_TIMEOUT_EXPIRED)
                continue;
            glDeleteSync(s->fence);
            s->fence = NULL;
            __atomic_store_n(&s->pending, state == GL_WAIT_FAILED ? 0 : s->count, __ATOMIC_RELEASE);
            for (int k = 0; state != GL_WAIT_FAILED && k < s->count; k++) {
                HwJob job = {.x = s->mesh[k].x, .y = s->mesh[k].y, .z = s->mesh[k].z, .kind = s->mesh[k].kind,
                             .pending = &s->pending};
                job.mesh = (HvMesh){(const HvVertex *)(s->mapped + s->mesh[k].vertexAt),
                                    (const uint32_t *)(s->mapped + s->mesh[k].indexAt), s->mesh[k].vertices, s->mesh[k].indices};
                hw_submit(&job);
            }
            s->submitted = 1;
        }
        if (s->submitted && !__atomic_load_n(&s->pending, __ATOMIC_ACQUIRE))
            s->submitted = s->count = s->used = 0;
    }
}

static void close_stage(void)
{
    if (hz.stageAt < 0)
        return;
    Stage *s = &hz.stage[hz.stageAt];
    if (s->count)
        s->fence = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    hz.stageAt = -1;
}

// Copies the mesh of the current vertex array. Returns 0 to try again in a later frame.
static int record(int x, int y, int z, int kind, int count)
{
    if (hz.stageAt < 0)
        for (int i = 0; i < STAGES && hz.stageAt < 0; i++)
            if (!hz.stage[i].fence && !hz.stage[i].submitted)
                hz.stageAt = i;
    if (hz.stageAt < 0)
        return 0;
    Stage *s = &hz.stage[hz.stageAt];
    if (s->count == STAGE_MESHES || s->used > STAGE_BYTES / 4)
        return 0;
    static const char *names[3] = {"vertPositionAndDoubleSidedAndBlockId", "vertTexCoords", "vertDataPacked"};
    GLint current = 0, elements = 0, buffer[3], bytes = 0, indexBytes = 0;
    glGetIntegerv(GL_CURRENT_PROGRAM, &current);
    glGetIntegerv(GL_ELEMENT_ARRAY_BUFFER_BINDING, &elements);
    for (int i = 0; i < 3; i++) {
        GLint at = glGetAttribLocation(current, names[i]), stride = 0;
        void *pointer = NULL;
        if (at < 0)
            return 1;
        glGetVertexAttribiv(at, GL_VERTEX_ATTRIB_ARRAY_BUFFER_BINDING, &buffer[i]);
        glGetVertexAttribiv(at, GL_VERTEX_ATTRIB_ARRAY_STRIDE, &stride);
        glGetVertexAttribPointerv(at, GL_VERTEX_ATTRIB_ARRAY_POINTER, &pointer);
        if (!buffer[i] || buffer[i] != buffer[0] || stride != sizeof(HvVertex) || (size_t)pointer != (size_t)i * 8) {
            static int told;
            if (!told++)
                hz.log("horizons: unknown terrain vertex layout, nothing is recorded");
            return 1;
        }
    }
    glGetNamedBufferParameteriv(buffer[0], GL_BUFFER_SIZE, &bytes);
    glGetNamedBufferParameteriv(elements, GL_BUFFER_SIZE, &indexBytes);
    int wanted = count * 4;
    if (!elements || bytes <= 0 || wanted > indexBytes || bytes > STAGE_BYTES - wanted - 32)
        return 1;
    if (bytes + wanted + 32 > STAGE_BYTES - s->used)
        return 0;
    int vertexAt = s->used, indexAt = vertexAt + ((bytes + 15) & ~15);
    glCopyNamedBufferSubData(buffer[0], s->buffer, 0, vertexAt, bytes);
    glCopyNamedBufferSubData(elements, s->buffer, 0, indexAt, wanted);
    s->used = indexAt + ((wanted + 15) & ~15);
    s->mesh[s->count].x = x;
    s->mesh[s->count].y = y;
    s->mesh[s->count].z = z;
    s->mesh[s->count].kind = kind;
    s->mesh[s->count].vertices = bytes / (int)sizeof(HvVertex);
    s->mesh[s->count].indices = count;
    s->mesh[s->count].vertexAt = vertexAt;
    s->mesh[s->count].indexAt = indexAt;
    s->count++;
    hz.recorded++;
    return 1;
}

void hz_mesh(int frame, int kind, const float *scene, const float *model, unsigned atlas, int count, size_t offset)
{
    if (hz.available != 1 || !hz.slot || hz.away || count < 6)
        return;
    if (frame != hz.frame) {
        close_stage();
        hz.frame = frame;
        memset(hz.mask, 0, sizeof hz.mask);
        poll_stages();
        read_atlas(atlas);
    }
    int chunk[3];
    for (int i = 0; i < 3; i++) {
        // The camera may be the one of the frame before, some blocks away.
        float at = (model[12 + i] + scene[132 + i]) / 32;
        chunk[i] = (int)roundf(at);
        if (!(fabsf(at - (float)chunk[i]) < 0.4f) || model[i * 5] != 1)
            return;
    }
    int bit = mask_bit(chunk[0], chunk[1], chunk[2]);
    if (chunk[1] >= 0 && chunk[1] < MASK_HIGH)
        hz.mask[bit >> 5] |= 1u << (bit & 31);
    if (!hz.atlasReady)
        return;
    // Hytale leaves out the first indices of a mesh when it is far (plants): take them all.
    if (offset > (size_t)STAGE_BYTES)
        return;
    count += (int)(offset / 4);
    // A chunk can have several transparent meshes. They are told apart by their size.
    Seen *s = seen(chunk[0], chunk[1], chunk[2], kind == HV_MESH_FLUIDS ? kind + count * 4 : kind);
    // Edits nearly always change the number of indices. The rest is caught by a slow refresh.
    if (!s || (s->count == count && frame - s->frame < 1800 + (bit & 511)))
        return;
    if (record(chunk[0], chunk[1], chunk[2], kind, count)) {
        s->count = count;
        s->frame = frame;
    }
}

static void evict(int olderThan)
{
    for (int level = 0; level < HW_LEVELS; level++)
        for (HwNode *n = hw_nodes(level); n; n = n->next)
            if (n->gpuSize && hz.lastRender - n->gpuUsed > olderThan) {
                give_back((HwRange){n->gpuAt, n->gpuSize});
                n->gpuSize = 0;
            }
}

// Whether the node can be drawn; asks for it otherwise.
static int resident(HwNode *n)
{
    enum { BUDGET = 3 << 20 };
    n->gpuUsed = hz.lastRender;
    if (n->gpuSize && !n->gpuStale)
        return 1;
    if (!n->data.total)
        return 0;
    int size = (n->data.total + GRAIN - 1) / GRAIN * GRAIN;
    if (hz.uploaded && hz.uploaded + size * 8 > BUDGET)
        return n->gpuSize > 0;
    int at = reserve(size);
    if (at < 0) {
        hz.full = 1;
        return n->gpuSize > 0;
    }
    if (n->gpuSize)
        give_back((HwRange){n->gpuAt, n->gpuSize});
    n->gpuAt = at;
    n->gpuSize = size;
    n->gpuStale = 0;
    memcpy(n->gpuCount, n->data.count, sizeof n->gpuCount);
    glNamedBufferSubData(hz.buf[SURFELS], (GLintptr)at * 8, (GLsizeiptr)n->data.total * 8, n->data.surfels);
    hz.uploaded += size * 8;
    return 1;
}

// The folder of the world the player is in. Where the dimension has no name, several folders share
// one: a new one is begun, and left for the right one as soon as the terrain is recognised.
static void open_world(const char *known)
{
    static char candidate[HW_CANDIDATES][4200];
    char root[4200], path[4200];
    if (hz.slot == 1 || !hz.place.known) {
        snprintf(path, sizeof path, "%s/../horizons-1", hz.directory);
        hw_start(path, 1, NULL, 0, hz.log);
        return;
    }
    snprintf(root, sizeof root, "%.3900s/../horizons", hz.directory);
    mkdir(root, 0755);
    int count = 0;
    if (known)
        snprintf(path, sizeof path, "%s", known);
    else if (!hz.place.vague)
        snprintf(path, sizeof path, "%.3990s/%s", root, hz.place.name);
    else
        for (int i = 1;; i++) {
            snprintf(path, sizeof path, "%.3990s/%s.%d", root, hz.place.name, i);
            struct stat info;
            if (stat(path, &info))
                break;
            // The latest ones, when there are too many.
            memcpy(candidate[count % HW_CANDIDATES], path, sizeof path);
            count++;
        }
    hz.log("horizons: %s %s", known ? "recognised" : "world", strrchr(path, '/') + 1);
    hw_start(path, 0, candidate, count < HW_CANDIDATES ? count : HW_CANDIDATES, hz.log);
    if (!known)
        memcpy(hz.candidate, candidate, sizeof candidate);
}

static void start_slot(void) { restart(NULL); }

static void restart(const char *known)
{
    hw_stop(known != NULL);
    HwRange r[64];
    for (int n; (n = hw_released(r, 64));)
        for (int i = 0; i < n; i++)
            give_back(r[i]);
    memset(hz.seen, 0, sizeof hz.seen);
    memset(hz.mask, 0, sizeof hz.mask);
    memset(hz.reach, 0, sizeof hz.reach);
    memset(hz.reachTarget, 0, sizeof hz.reachTarget);
    // What is still being copied belongs to the slot before.
    for (int i = 0; i < STAGES; i++) {
        if (hz.stage[i].fence)
            glDeleteSync(hz.stage[i].fence);
        hz.stage[i].fence = NULL;
        hz.stage[i].count = hz.stage[i].used = hz.stage[i].submitted = hz.stage[i].pending = 0;
    }
    hz.stageAt = -1;
    hz.lastRender = -1;
    hz.started = 0;
    if (!hz.slot || hz.away)
        return;
    open_world(known);
    hz.started = 1;
}

// ---- Choosing what to draw

typedef struct {
    const float *vp;
    float eye[3];
    int nativeRadius, farRadius, base, all;
    int nodes, commands;
    int32_t node[MAX_DRAWS][4];
    GLuint command[MAX_DRAWS * 4][4];
} View;
static View view;

// Chunks that Hytale has drawn in this frame. Everything else is drawn, whether Hytale has not
// loaded it, leaves it out when seen from high up, or only skips it because it is hidden.
static int mask_bit(int x, int y, int z)
{
    return ((z & (MASK - 1)) * MASK + (x & (MASK - 1))) * MASK_HIGH + y;
}

static int in_mask(int x, int y, int z)
{
    int cx = (int)floorf(view.eye[0] / 32), cz = (int)floorf(view.eye[2] / 32), bit = mask_bit(x, y, z);
    return abs(x - cx) < MASK / 2 && abs(z - cz) < MASK / 2 && y >= 0 && y < MASK_HIGH && hz.mask[bit >> 5] >> (bit & 31) & 1;
}

static void update_mask(void)
{
    hz.x = (int)floorf(view.eye[0] / 32) * 32 - WINDOW * 16;
    hz.z = (int)floorf(view.eye[2] / 32) * 32 - WINDOW * 16;
    glNamedBufferSubData(hz.buf[NATIVE], 0, sizeof hz.mask, hz.mask);
}

static void emit(const HwNode *n, const float lo[3], float side)
{
    if (view.nodes == MAX_DRAWS)
        return;
    int32_t *o = view.node[view.nodes];
    o[0] = n->x * (32 << n->level) - hz.x;
    o[1] = n->y * (32 << n->level);
    o[2] = n->z * (32 << n->level) - hz.z;
    o[3] = 1 << n->level;
    int at = n->gpuAt, open = -1;
    for (int k = 0; k <= HV_KINDS; at += k < HV_KINDS ? n->gpuCount[k] : 0, k++) {
        // Faces that all turn their back to the camera are left out.
        int show = k < HV_KINDS && n->gpuCount[k] &&
                   (k >= 6 || (k & 1 ? view.eye[k / 2] > lo[k / 2] : view.eye[k / 2] < lo[k / 2] + side));
        if (show && open < 0)
            open = at;
        if (!show && open >= 0 && (k == HV_KINDS || n->gpuCount[k])) {
            GLuint *c = view.command[view.commands++];
            c[0] = (GLuint)(at - open) * 6;
            c[1] = 1;
            c[2] = (GLuint)open * 6;
            c[3] = (GLuint)view.nodes;
            open = -1;
        }
    }
    view.nodes++;
}

static int visible(const float lo[3], float side)
{
    float c[4], e[4];
    for (int i = 0; i < 4; i++) {
        const float *m = view.vp + i;
        c[i] = m[12];
        e[i] = 0;
        for (int a = 0; a < 3; a++) {
            c[i] += m[a * 4] * (lo[a] + side / 2 - view.eye[a]);
            e[i] += fabsf(m[a * 4]) * (side / 2 + 1);
        }
    }
    return c[3] + e[3] > 0 && fabsf(c[0]) - e[0] < c[3] + e[3] && fabsf(c[1]) - e[1] < c[3] + e[3];
}

static void visit(HwNode *n)
{
    float side = (float)(32 << n->level), lo[3] = {(float)n->x * side, (float)n->y * side, (float)n->z * side}, d = 0;
    for (int i = 0; i < 3; i++) {
        float gap = fmaxf(fmaxf(lo[i] - view.eye[i], view.eye[i] - lo[i] - side), 0);
        d += gap * gap;
    }
    d = sqrtf(d);
    if (d > (float)view.farRadius || !n->data.total)
        return;
    if (!n->level && !view.all && in_mask(n->x, n->y, n->z)) {
        n->gpuUsed = hz.lastRender;
        return; // Hytale's
    }
    if (n->level && n->childMask && d < (float)(view.base << (n->level - 1))) {
        int ready = 1;
        for (int i = 0; i < 8; i++)
            if (n->childMask >> i & 1)
                ready &= n->child[i] && (resident(n->child[i]) || !n->child[i]->data.total);
        if (ready || !resident(n)) {
            for (int i = 0; i < 8; i++)
                if (n->child[i])
                    visit(n->child[i]);
            return;
        }
    }
    if (resident(n) && visible(lo, side))
        emit(n, lo, side);
}

// How far the terrain is known without a wide gap, for each direction around the camera. Eased,
// so that new terrain does not pop out of the fog.
static void update_reach(void)
{
    if (hz.lastRender % 8 == 0) {
        static uint32_t known[WINDOW][WINDOW / 32];
        memset(known, 0, sizeof known);
        int x0 = hz.x / 32, z0 = hz.z / 32;
        for (HwNode *n = hw_nodes(HW_TOP); n; n = n->next)
            for (int z = 0; z < 32; z++)
                for (int x = 0; n->columns[z] && x < 32; x++) {
                    int cx = n->x * 32 + x - x0, cz = n->z * 32 + z - z0;
                    if (n->columns[z] >> x & 1 && cx >= 0 && cz >= 0 && cx < WINDOW && cz < WINDOW)
                        known[cz][cx >> 5] |= 1u << (cx & 31);
                }
        for (int i = 0; i < HZ_SECTORS; i++) {
            float angle = ((float)i + 0.5f) * 6.28318531f / HZ_SECTORS, ax = cosf(angle), az = sinf(angle);
            float start = fmaxf((float)view.nativeRadius - 32, 0), last = 0;
            for (float r = start; r < (float)view.farRadius && r - fmaxf(last, start) <= 48; r += 16) {
                int all = 1;
                for (int k = -1; k <= 1; k++) {
                    int cx = (int)floorf((view.eye[0] + ax * r - az * (float)k * r * 0.065f) / 32) - x0;
                    int cz = (int)floorf((view.eye[2] + az * r + ax * (float)k * r * 0.065f) / 32) - z0;
                    all &= cx >= 0 && cz >= 0 && cx < WINDOW && cz < WINDOW && known[cz][cx >> 5] >> (cx & 31) & 1;
                }
                if (all)
                    last = r;
            }
            hz.reachTarget[i] = last - 16; // full fog just before the ragged edge
        }
    }
    float nearest = (float)view.nativeRadius;
    for (int i = 0; i < HZ_SECTORS; i++) {
        float target = hz.reachTarget[i], from = hz.reach[i] > nearest ? hz.reach[i] : nearest;
        hz.reach[i] = from + ((target > nearest ? target : nearest) - from) * 0.05f;
    }
}

const float *hz_reach(void)
{
    static const float none[HZ_SECTORS];
    return hz.slot && hz.started && hz.available == 1 ? hz.reach : none;
}

// ---- Drawing

static int resize(int w, int h)
{
    if (hz.width == w && hz.height == h)
        return 1;
    hz.width = hz.height = 0;
    glDeleteTextures(1, &hz.color);
    glDeleteTextures(1, &hz.depth);
    glCreateTextures(GL_TEXTURE_2D, 1, &hz.color);
    glCreateTextures(GL_TEXTURE_2D, 1, &hz.depth);
    glTextureStorage2D(hz.color, 1, GL_RGBA32F, w, h);
    glTextureStorage2D(hz.depth, 1, GL_DEPTH_COMPONENT32F, w, h);
    glNamedFramebufferTexture(hz.fbo, GL_COLOR_ATTACHMENT0, hz.color, 0);
    glNamedFramebufferTexture(hz.fbo, GL_DEPTH_ATTACHMENT, hz.depth, 0);
    if (glCheckNamedFramebufferStatus(hz.fbo, GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return 0;
    hz.width = w;
    hz.height = h;
    return 1;
}

// The game's GL state that drawing the terrain changes.
typedef struct {
    GLint prev, vao, framebuffer, indirect, ssbo, indexed[2], func;
    GLint64 starts[2], sizes[2];
    GLboolean depthMask, mask[4], blend, scissor, cull, depth;
} State;

static void save_state(State *g)
{
    glGetIntegerv(GL_CURRENT_PROGRAM, &g->prev);
    glGetIntegerv(GL_VERTEX_ARRAY_BINDING, &g->vao);
    glGetIntegerv(GL_DRAW_FRAMEBUFFER_BINDING, &g->framebuffer);
    glGetIntegerv(GL_DRAW_INDIRECT_BUFFER_BINDING, &g->indirect);
    glGetIntegerv(GL_SHADER_STORAGE_BUFFER_BINDING, &g->ssbo);
    glGetIntegerv(GL_DEPTH_FUNC, &g->func);
    glGetBooleanv(GL_DEPTH_WRITEMASK, &g->depthMask);
    glGetBooleani_v(GL_COLOR_WRITEMASK, 0, g->mask);
    g->blend = glIsEnabledi(GL_BLEND, 0);
    g->scissor = glIsEnabledi(GL_SCISSOR_TEST, 0);
    g->cull = glIsEnabled(GL_CULL_FACE);
    g->depth = glIsEnabled(GL_DEPTH_TEST);
    for (int i = 0; i < 2; i++) {
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, i + 1, &g->indexed[i]);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, i + 1, &g->starts[i]);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, i + 1, &g->sizes[i]);
    }
}

static void restore_state(const State *g)
{
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, g->indirect);
    glBindVertexArray(g->vao);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, g->framebuffer);
    glUseProgram(g->prev);
    glColorMaski(0, g->mask[0], g->mask[1], g->mask[2], g->mask[3]);
    glDepthMask(g->depthMask);
    glDepthFunc(g->func);
    if (!g->depth)
        glDisable(GL_DEPTH_TEST);
    if (g->cull)
        glEnable(GL_CULL_FACE);
    if (g->blend)
        glEnablei(GL_BLEND, 0);
    if (g->scissor)
        glEnablei(GL_SCISSOR_TEST, 0);
    for (int i = 0; i < 2; i++) {
        if (g->indexed[i] && g->sizes[i] > 0)
            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, i + 1, g->indexed[i], g->starts[i], g->sizes[i]);
        else
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i + 1, g->indexed[i]);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g->ssbo);
}

// Lists the nodes for this camera. When the worker holds them, the last list serves again.
static void choose(const float *scene, int h, int nativeRadius, int farRadius, int all)
{
    if (!hw_try_lock())
        return;
    HwRange r[64];
    for (int n; (n = hw_released(r, 64));)
        for (int i = 0; i < n; i++)
            give_back(r[i]);
    view.vp = scene + 64;
    memcpy(view.eye, scene + 132, sizeof view.eye);
    view.nativeRadius = nativeRadius;
    view.farRadius = farRadius;
    // A block covers about three pixels where blocks give way to groups of eight.
    view.base = (int)fmaxf(128, fminf(320, (float)h * 0.22f));
    view.all = all;
    view.nodes = view.commands = hz.uploaded = hz.full = 0;
    update_mask();
    for (HwNode *n = hw_nodes(HW_TOP); n; n = n->next)
        visit(n);
    if (hz.full)
        evict(2);
    else if (hz.lastRender % 256 == 0)
        evict(1200);
    update_reach();
    hw_unlock();
    glNamedBufferSubData(hz.buf[NODES], 0, view.nodes * 16, view.node);
    glNamedBufferSubData(hz.buf[COMMANDS], 0, view.commands * 16, view.command);
}

// Draws the known terrain into hz.color. A negative depthUnit draws all of it, not only what
// fills the sky of the scene.
static void draw_view(const float *scene, int depthUnit)
{
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, hz.fbo);
    glDisablei(GL_SCISSOR_TEST, 0);
    glDisablei(GL_BLEND, 0);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthMask(GL_TRUE);
    glColorMaski(0, 1, 1, 1, 1);
    const float zero[4] = {0}, one = 1;
    glClearBufferfv(GL_COLOR, 0, zero);
    glClearBufferfv(GL_DEPTH, 0, &one);
    if (!view.commands)
        return;
    if (depthUnit >= 0) {
        // Nothing is drawn where the scene covers the sky.
        glDepthFunc(GL_ALWAYS);
        glColorMaski(0, 0, 0, 0, 0);
        glUseProgram(hz.cover);
        glUniform1i(0, depthUnit);
        glBindVertexArray(hz.vao);
        glDrawArrays(GL_TRIANGLES, 0, 3);
        glColorMaski(0, 1, 1, 1, 1);
    }
    glDepthFunc(GL_LESS);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, hz.buf[SURFELS]);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 2, hz.buf[depthUnit < 0 ? NONE : NATIVE]);
    glUseProgram(hz.terrain);
    glUniformMatrix4fv(0, 1, GL_FALSE, scene + 64);
    glUniform3f(4, scene[132] - (float)hz.x, scene[133], scene[134] - (float)hz.z);
    glUniform2i(5, hz.x / 32, hz.z / 32);
    glBindVertexArray(hz.nodeVao);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, hz.buf[COMMANDS]);
    glMultiDrawArraysIndirect(GL_TRIANGLES, NULL, view.commands, 0);
}

unsigned hz_render(int frame, const float *scene, int depthUnit, int nearRadius, int farRadius)
{
    if (!hz.slot || hz.away || hz.available != 1 || !scene || depthUnit < 0 || depthUnit >= 32)
        return 0;
    if (!hz.started)
        start_slot();
    int match = hw_match();
    if (match >= 0)
        restart(hz.candidate[match]);
    GLint vp[4], texture = 0, tw = 0, th = 0;
    glGetIntegerv(GL_VIEWPORT, vp);
    int w = vp[2], h = vp[3];
    if (vp[0] || vp[1] || w <= 0 || h <= 0 || w > 8192 || h > 8192)
        return 0;
    glGetIntegeri_v(GL_TEXTURE_BINDING_2D, depthUnit, &texture);
    if (!texture)
        return 0;
    glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_WIDTH, &tw);
    glGetTextureLevelParameteriv(texture, 0, GL_TEXTURE_HEIGHT, &th);
    if (tw != w || th != h || !resize(w, h))
        return 0;
    if (hz.lastRender == frame)
        return hz.color;
    hz.lastRender = frame;
    if (hz.frame != frame) { // the game has drawn no terrain at all
        close_stage();
        hz.frame = frame;
        memset(hz.mask, 0, sizeof hz.mask);
        poll_stages();
    }
    State state;
    save_state(&state);
    int comparing = hz.comparing && frame - hz.comparing <= 2;
    choose(scene, h, nearRadius, farRadius, comparing);
    hw_focus(scene[132], scene[134], nearRadius, farRadius, view.base);
    draw_view(scene, depthUnit);
    restore_state(&state);
    return hz.color;
}

// A map of the cache for the compare view: height and color of cells of 4 blocks.
static void draw_map(void)
{
    static uint32_t *cells;
    static uint8_t *fine;
    if (!cells) {
        cells = malloc(MAP * MAP * 4);
        fine = malloc(MAP * MAP);
    }
    if (!cells || !fine)
        return;
    memset(cells, 0, MAP * MAP * 4);
    memset(fine, 255, MAP * MAP);
    hw_lock();
    for (int level = HW_TOP; level >= 2; level--)
        for (HwNode *n = hw_nodes(level); n; n = n->next) {
            int size = 1 << (level - 2), at = n->data.count[0] + n->data.count[1] + n->data.count[2];
            for (int i = at; i < n->data.total; i++) {
                const HvSurfel *s = &n->data.surfels[i];
                int kind = hv_kind(s);
                if (kind != HV_YP && kind < HV_LEAF)
                    continue;
                int x = (n->x * 32 + hv_x(s)) * size - hz.x / 4, z = (n->z * 32 + hv_z(s)) * size - hz.z / 4;
                int y = ((n->y * 32 + hv_y(s) + 1) << level) + 1024;
                uint32_t v = (uint32_t)(y < 1 ? 1 : y > 4095 ? 4095 : y) << 16 | (s->color & 255) >> 3 << 10 |
                             (s->color >> 8 & 255) >> 3 << 5 | (s->color >> 16 & 255) >> 3;
                for (int b = z < 0 ? 0 : z; b < z + size && b < MAP; b++)
                    for (int a = x < 0 ? 0 : x; a < x + size && a < MAP; a++) {
                        int c = b * MAP + a;
                        if (fine[c] != level || v >> 16 > cells[c] >> 16) {
                            cells[c] = v;
                            fine[c] = (uint8_t)level;
                        }
                    }
            }
        }
    hw_unlock();
    glDeleteBuffers(1, &hz.buf[CELLS_MAP]);
    glCreateBuffers(1, &hz.buf[CELLS_MAP]);
    glNamedBufferStorage(hz.buf[CELLS_MAP], MAP * MAP * 4, cells, 0);
    hz.mapX = hz.x;
    hz.mapZ = hz.z;
}

// Covers the target, normally the window, with the game's picture, the same view drawn from the Horizons cache alone
// and a map of the cache. Called after everything else of the frame.
int hz_compare(unsigned target, int frame, const float *scene, int w, int h, int nearRadius, int farRadius)
{
    if (hz.available != 1 || !scene || w <= 0 || h <= 0)
        return 0;
    if (!hz.compare) {
        hz.compare = program("horizons/compare.vert", "horizons/compare.frag");
        if (!hz.compare) {
            hz.available = -1;
            return 0;
        }
        glCreateFramebuffers(1, &hz.shotFbo);
    }
    if (hz.shotW != w || hz.shotH != h) {
        glDeleteTextures(1, &hz.shot);
        glCreateTextures(GL_TEXTURE_2D, 1, &hz.shot);
        glTextureStorage2D(hz.shot, 1, GL_RGBA8, w, h);
        glNamedFramebufferTexture(hz.shotFbo, GL_COLOR_ATTACHMENT0, hz.shot, 0);
        hz.shotW = w;
        hz.shotH = h;
    }
    GLint viewport[4], textures[2], samplers[2];
    State state;
    save_state(&state);
    glGetIntegerv(GL_VIEWPORT, viewport);
    for (int i = 0; i < 2; i++) {
        glGetIntegeri_v(GL_TEXTURE_BINDING_2D, i, &textures[i]);
        glGetIntegeri_v(GL_SAMPLER_BINDING, i, &samplers[i]);
    }
    if (!hz.comparing || frame - hz.lastMap >= 30) {
        draw_map();
        hz.lastMap = frame;
    }
    hz.comparing = frame;
    int known = hz.started && hz.width && frame - hz.lastRender <= 1;
    glDisablei(GL_SCISSOR_TEST, 0);
    glBlitNamedFramebuffer(target, hz.shotFbo, 0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (known) {
        glViewport(0, 0, hz.width, hz.height);
        draw_view(scene, -1);
    }
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, target);
    glViewport(0, 0, w, h);
    glDisablei(GL_SCISSOR_TEST, 0);
    glDisablei(GL_BLEND, 0);
    glDisable(GL_CULL_FACE);
    glDisable(GL_DEPTH_TEST);
    glColorMaski(0, 1, 1, 1, 1);
    glUseProgram(hz.compare);
    glUniform2i(0, w, h);
    glUniform4i(1, known, nearRadius, farRadius, hw_busy());
    glUniform3f(2, scene[132] - (float)hz.mapX, scene[133], scene[134] - (float)hz.mapZ);
    glBindBufferBase(GL_SHADER_STORAGE_BUFFER, 1, hz.buf[CELLS_MAP]);
    glUniform2f(3, scene[136], scene[138]);
    glBindTextureUnit(0, hz.shot);
    glBindTextureUnit(1, known ? hz.color : hz.shot);
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    glBindVertexArray(hz.vao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    for (int i = 0; i < 2; i++) {
        glBindTextureUnit(i, textures[i]);
        glBindSampler(i, samplers[i]);
    }
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    restore_state(&state);
    return 1;
}
