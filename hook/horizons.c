// Optional Linux terrain path with OpenGL 4.1 extensions. GL entry points come from the game's
// current context, never from a second device or a linked GL implementation.
#include <GL/glcorearb.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <sys/stat.h>
#include <dirent.h>
#include "horizons.h"

__attribute__((used)) static const char marker[] = "AURORA_HORIZONS_V1";

enum { BASE = 2048 * 2048, WORDS = BASE + BASE / 4 + BASE / 16 + BASE / 64, BYTES = BASE * 4 };
enum { OBS, ATLAS, COVERAGE, COMMANDS, MESH, REACH, SNAPSHOT, NBUF };
static struct {
    int legacyGLSL, slot, available, loaded, x, z, width, height, lastCapture, lastSave, lastRender;
    int moving, nextX, nextZ; // the atlas window is being moved: captures wait
    GLuint buf[NBUF], capture, vao, fbo, color, depth;
    GLuint reduce, coverage, mesh, terrain, reachProgram, mask, compare, compareVao;
    GLuint shot, shotFbo;
    int shotW, shotH;
    void *mapped;
    const float *reachMapped;
    float reach[HZ_SECTORS];
    GLsync pending;
    char directory[4096];
    void (*log)(const char *, ...);
    char *(*read)(const char *, size_t *);
} hz;

#define HZ_FUNCTIONS(X)                                                                                           \
    X(glAttachShader, PFNGLATTACHSHADERPROC)                                                                      \
    X(glBindBuffer, PFNGLBINDBUFFERPROC)                                                                          \
    X(glBindBufferBase, PFNGLBINDBUFFERBASEPROC)                                                                  \
    X(glBindBufferRange, PFNGLBINDBUFFERRANGEPROC)                                                                \
    X(glBindFramebuffer, PFNGLBINDFRAMEBUFFERPROC)                                                                \
    X(glBindImageTexture, PFNGLBINDIMAGETEXTUREPROC)                                                              \
    X(glBindVertexArray, PFNGLBINDVERTEXARRAYPROC)                                                                \
    X(glBindSampler, PFNGLBINDSAMPLERPROC)                                                                        \
    X(glBindTextureUnit, PFNGLBINDTEXTUREUNITPROC)                                                                \
    X(glBlitNamedFramebuffer, PFNGLBLITNAMEDFRAMEBUFFERPROC)                                                      \
    X(glCheckNamedFramebufferStatus, PFNGLCHECKNAMEDFRAMEBUFFERSTATUSPROC)                                        \
    X(glClearBufferfv, PFNGLCLEARBUFFERFVPROC)                                                                    \
    X(glClearNamedBufferData, PFNGLCLEARNAMEDBUFFERDATAPROC)                                                      \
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
    X(glDispatchCompute, PFNGLDISPATCHCOMPUTEPROC)                                                                \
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
    X(glProgramUniform1i, PFNGLPROGRAMUNIFORM1IPROC)                                                              \
    X(glProgramUniform2i, PFNGLPROGRAMUNIFORM2IPROC)                                                              \
    X(glShaderSource, PFNGLSHADERSOURCEPROC)                                                                      \
    X(glTextureBuffer, PFNGLTEXTUREBUFFERPROC)                                                                    \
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
    GLint major = 0, minor = 0, limit = 0;
    glGetIntegerv(GL_MAJOR_VERSION, &major);
    glGetIntegerv(GL_MINOR_VERSION, &minor);
    glGetIntegerv(GL_MAX_TEXTURE_BUFFER_SIZE, &limit);
    // Hytale requests 4.1 even when the driver exposes modern features.
    hz.legacyGLSL = major * 10 + minor < 42;
    if (major * 10 + minor < 45) {
        PFNGLGETSTRINGIPROC ext = (PFNGLGETSTRINGIPROC)get("glGetStringi");
        const char *required[] = {"GL_ARB_direct_state_access",
                                  "GL_ARB_buffer_storage",
                                  "GL_ARB_compute_shader",
                                  "GL_ARB_shader_storage_buffer_object",
                                  "GL_ARB_multi_draw_indirect",
                                  "GL_ARB_shader_image_load_store",
                                  "GL_ARB_explicit_uniform_location",
                                  "GL_ARB_shading_language_420pack",
                                  "GL_ARB_base_instance",
                                  "GL_ARB_clear_buffer_object"};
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
    if (limit < BASE) {
        log("horizons: unsupported GL version or buffer size");
        return;
    }
    hz.reduce = program("horizons/reduce.comp", NULL);
    hz.coverage = program("horizons/coverage.comp", NULL);
    hz.mesh = program("horizons/mesh.comp", NULL);
    hz.terrain = program("horizons/terrain.vert", "horizons/terrain.frag");
    hz.reachProgram = program("horizons/reach.comp", NULL);
    hz.mask = program("horizons/compare.vert", "horizons/mask.frag");
    if (!hz.reduce || !hz.coverage || !hz.mesh || !hz.terrain || !hz.reachProgram || !hz.mask)
        return;
    glCreateBuffers(NBUF, hz.buf);
    const int sizes[NBUF] = {BYTES, WORDS * 4, 128 * 128 * 4, 64, 4 * 65536 * 16, HZ_SECTORS * 4, BYTES};
    for (int i = 0; i < NBUF; i++) {
        GLbitfield flags =
            i == REACH ? GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT :
            i == SNAPSHOT ? GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT : GL_DYNAMIC_STORAGE_BIT;
        glNamedBufferStorage(hz.buf[i], sizes[i], NULL, flags);
        GLint allocated = 0;
        glGetNamedBufferParameteriv(hz.buf[i], GL_BUFFER_SIZE, &allocated);
        if (allocated != sizes[i]) {
            log("horizons: allocation failed");
            return;
        }
    }
    hz.mapped = glMapNamedBufferRange(hz.buf[SNAPSHOT], 0, BYTES,
                                      GL_MAP_READ_BIT | GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
    hz.reachMapped = glMapNamedBufferRange(hz.buf[REACH], 0, HZ_SECTORS * 4,
                                           GL_MAP_READ_BIT | GL_MAP_PERSISTENT_BIT | GL_MAP_COHERENT_BIT);
    if (!hz.mapped || !hz.reachMapped)
        return;
    glCreateTextures(GL_TEXTURE_BUFFER, 1, &hz.capture);
    glTextureBuffer(hz.capture, GL_R32UI, hz.buf[OBS]);
    glCreateVertexArrays(1, &hz.vao);
    glCreateVertexArrays(1, &hz.compareVao);
    glVertexArrayVertexBuffer(hz.vao, 0, hz.buf[MESH], 0, 16);
    glEnableVertexArrayAttrib(hz.vao, 0);
    glVertexArrayAttribIFormat(hz.vao, 0, 4, GL_INT, 0);
    glVertexArrayAttribBinding(hz.vao, 0, 0);
    glVertexArrayBindingDivisor(hz.vao, 0, 1);
    glCreateFramebuffers(1, &hz.fbo);
    hz.available = 1;
    log("horizons: GPU terrain pipeline ready");
}

// The atlas is a window of 8x8 regions over the world. Regions are the files of a slot's
// folder, so the window follows the camera. A worker does all file access: it saves the
// window in the mapped buffer, then replaces it there with the next one.
enum { SIDE = 256, WINDOW = 8, CELLS = SIDE * SIDE, REGION = SIDE * 4 };
typedef struct {
    uint32_t magic, version, cells[CELLS];
} Region;
static struct {
    int x, z, nextX, nextZ, store, load, fresh;
    char path[4200];
} job;
static pthread_t worker;
static int working, workDone;
static uint64_t savedHash[WINDOW * WINDOW];

static uint32_t *region_row(int region, int row)
{
    return (uint32_t *)hz.mapped + (region / WINDOW * SIDE + row) * 2048 + region % WINDOW * SIDE;
}

static void region_path(char *out, size_t size, int x, int z, int region)
{
    snprintf(out, size, "%s/r.%d.%d.bin", job.path, x / REGION + region % WINDOW, z / REGION + region / WINDOW);
}

static void store_region(int region, Region *r)
{
    uint64_t hash = 1469598103934665603ull;
    uint32_t any = 0;
    for (int row = 0; row < SIDE; row++) {
        memcpy(r->cells + row * SIDE, region_row(region, row), SIDE * 4);
        for (int i = row * SIDE; i < (row + 1) * SIDE; i++) {
            any |= r->cells[i];
            hash = (hash ^ r->cells[i]) * 1099511628211ull;
        }
    }
    if (!any || hash == savedHash[region])
        return;
    r->magic = 0x4155485a;
    r->version = 2;
    char path[4300], temp[4320];
    region_path(path, sizeof path, job.x, job.z, region);
    snprintf(temp, sizeof temp, "%s.XXXXXX", path);
    int fd = mkstemp(temp);
    if (fd < 0)
        return;
    FILE *f = fdopen(fd, "wb");
    int ok = f && fwrite(r, sizeof *r, 1, f) == 1;
    if (f)
        ok = fclose(f) == 0 && ok;
    else
        close(fd);
    if (ok && rename(temp, path) == 0)
        savedHash[region] = hash;
    else
        unlink(temp);
}

static void load_region(int region, Region *r)
{
    char path[4300];
    region_path(path, sizeof path, job.nextX, job.nextZ, region);
    FILE *f = fopen(path, "rb");
    int ok = f && fread(r, sizeof *r, 1, f) == 1 && fgetc(f) == EOF && r->magic == 0x4155485a && r->version == 2;
    if (f)
        fclose(f);
    for (int row = 0; row < SIDE; row++) {
        if (ok)
            memcpy(region_row(region, row), r->cells + row * SIDE, SIDE * 4);
        else
            memset(region_row(region, row), 0, SIDE * 4);
    }
}

// The session slot starts empty: drop the region files an earlier session left.
static void clear_session(void)
{
    DIR *d = opendir(job.path);
    if (!d)
        return;
    for (struct dirent *e; (e = readdir(d));) {
        int x, z, end = 0;
        char path[4600];
        if (sscanf(e->d_name, "r.%d.%d.bin%n", &x, &z, &end) != 2 || !end || e->d_name[end])
            continue;
        snprintf(path, sizeof path, "%s/%s", job.path, e->d_name);
        unlink(path);
    }
    closedir(d);
}

static void *stream(void *unused)
{
    (void)unused;
    Region *r = malloc(sizeof *r);
    mkdir(job.path, 0755);
    if (job.fresh)
        clear_session();
    if (r && job.store)
        for (int i = 0; i < WINDOW * WINDOW; i++)
            store_region(i, r);
    if (job.load) {
        memset(savedHash, 0, sizeof savedHash);
        if (r)
            for (int i = 0; i < WINDOW * WINDOW; i++)
                load_region(i, r);
        else
            memset(hz.mapped, 0, BYTES);
    }
    free(r);
    __atomic_store_n(&workDone, 1, __ATOMIC_RELEASE);
    return NULL;
}

static void start_worker(int store, int load, int fresh)
{
    job.x = hz.x;
    job.z = hz.z;
    job.nextX = hz.nextX;
    job.nextZ = hz.nextZ;
    job.store = store;
    job.load = load;
    job.fresh = fresh;
    snprintf(job.path, sizeof job.path, "%s/../horizons-%d", hz.directory, hz.slot);
    workDone = 0;
    working = 1;
    if (pthread_create(&worker, NULL, stream, NULL)) {
        working = 0;
        hz.moving = 0;
        hz.log("horizons: cannot start the streaming thread");
    }
}

// Copies the atlas for the worker. Nothing may write the mapped buffer until it is done.
static void snapshot(int frame)
{
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    glCopyNamedBufferSubData(hz.buf[ATLAS], hz.buf[SNAPSHOT], 0, 0, BYTES);
    hz.pending = glFenceSync(GL_SYNC_GPU_COMMANDS_COMPLETE, 0);
    hz.lastSave = frame;
}

static void poll_stream(GLuint64 wait)
{
    if (hz.pending) {
        GLenum state = glClientWaitSync(hz.pending, wait ? GL_SYNC_FLUSH_COMMANDS_BIT : 0, wait);
        if (state == GL_TIMEOUT_EXPIRED)
            return;
        glDeleteSync(hz.pending);
        hz.pending = NULL;
        if (state == GL_WAIT_FAILED) {
            hz.moving = 0;
            return;
        }
        start_worker(1, hz.moving, 0);
    }
    if (!working || (!wait && !__atomic_load_n(&workDone, __ATOMIC_ACQUIRE)))
        return;
    pthread_join(worker, NULL);
    working = 0;
    if (!hz.moving)
        return;
    hz.moving = 0;
    hz.x = hz.nextX;
    hz.z = hz.nextZ;
    glCopyNamedBufferSubData(hz.buf[SNAPSHOT], hz.buf[ATLAS], 0, 0, BYTES);
    hz.lastCapture = -1; // rebuild the coarser levels now
    hz.log("horizons: slot %d origin %d,%d", hz.slot, hz.x, hz.z);
}

void hz_select(int slot)
{
    if (slot == hz.slot)
        return;
    if (hz.loaded) {
        poll_stream(1000000000);
        if (hz.slot >= 2 && !hz.pending && !working) {
            snapshot(0);
            poll_stream(1000000000);
        }
        if (hz.pending)
            glDeleteSync(hz.pending);
        hz.pending = NULL;
        if (working)
            pthread_join(worker, NULL);
        working = 0;
    }
    hz.slot = slot;
    hz.loaded = hz.moving = 0;
    hz.lastCapture = hz.lastSave = hz.lastRender = -1;
}

static void clear_buffer(int index)
{
    const GLuint zero = 0;
    glClearNamedBufferData(hz.buf[index], GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &zero);
}

static int window_origin(float eye)
{
    return (int)floorf((eye + REGION / 2) / REGION) * REGION - 4096;
}

static void load_world(const float *eye)
{
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    clear_buffer(OBS);
    clear_buffer(ATLAS);
    hz.x = hz.nextX = window_origin(eye[0]);
    hz.z = hz.nextZ = window_origin(eye[2]);
    hz.loaded = hz.moving = 1;
    start_worker(0, 1, hz.slot == 1);
}

// Moves the window once the camera is well past the centre, so that standing on a region
// border does not move it back and forth.
static void follow(const float *eye, int frame)
{
    if (hz.moving || hz.pending || working)
        return;
    if (fabsf(eye[0] - (hz.x + 4096)) <= 640 && fabsf(eye[2] - (hz.z + 4096)) <= 640)
        return;
    hz.nextX = window_origin(eye[0]);
    hz.nextZ = window_origin(eye[2]);
    hz.moving = 1;
    snapshot(frame);
}

void hz_capture(GLuint p, int capture, int origin, int frame, const float *scene)
{
    if (hz.available != 1)
        return;
    int active = hz.slot && scene && !hz.moving && (hz.lastCapture < 0 || frame - hz.lastCapture >= 30);
    glProgramUniform1i(p, capture, active);
    if (!active)
        return;
    if (!hz.loaded) {
        load_world(scene + 132);
        glProgramUniform1i(p, capture, 0);
        return;
    }
    glBindImageTexture(HZ_IMAGE_UNIT, hz.capture, 0, GL_FALSE, 0, GL_READ_WRITE, GL_R32UI);
    glProgramUniform2i(p, origin, hz.x, hz.z);
}

static int resize(int w, int h)
{
    if (hz.width == w && hz.height == h)
        return 1;
    hz.width = hz.height = 0;
    glDeleteTextures(1, &hz.color);
    glDeleteTextures(1, &hz.depth);
    glCreateTextures(GL_TEXTURE_2D, 1, &hz.color);
    glCreateTextures(GL_TEXTURE_2D, 1, &hz.depth);
    glTextureStorage2D(hz.color, 1, GL_RGBA16F, w, h);
    glTextureStorage2D(hz.depth, 1, GL_DEPTH_COMPONENT24, w, h);
    glNamedFramebufferTexture(hz.fbo, GL_COLOR_ATTACHMENT0, hz.color, 0);
    glNamedFramebufferTexture(hz.fbo, GL_DEPTH_ATTACHMENT, hz.depth, 0);
    if (glCheckNamedFramebufferStatus(hz.fbo, GL_DRAW_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        return 0;
    hz.width = w;
    hz.height = h;
    return 1;
}

static void update_atlas(int frame, const float *scene, int depthUnit)
{
    glUseProgram(hz.reduce);
    glUniformMatrix4fv(3, 1, GL_FALSE, scene + 64);
    glUniform3f(7, scene[132] - hz.x, scene[133], scene[134] - hz.z);
    glUniform1i(8, depthUnit);
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    int src = 0, dst = 0;
    for (int w = 2048; w >= 256; w /= 2) {
        glUniform1i(0, w);
        glUniform1i(1, src);
        glUniform1i(2, dst);
        glDispatchCompute(w / 16, w / 16, 1);
        glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT | GL_SHADER_IMAGE_ACCESS_BARRIER_BIT);
        src = dst;
        dst += w * w;
    }
    hz.lastCapture = frame;
    if (hz.slot >= 2 && !hz.pending && !working && (hz.lastSave < 0 || frame - hz.lastSave >= 600))
        snapshot(frame);
}

// The game's GL state that drawing the terrain changes.
typedef struct {
    GLint prev, vao, framebuffer, indirect, ssbo, indexed[6], func;
    GLint64 starts[6], sizes[6];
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
    for (int i = 0; i < 6; i++) {
        glGetIntegeri_v(GL_SHADER_STORAGE_BUFFER_BINDING, i, &g->indexed[i]);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_START, i, &g->starts[i]);
        glGetInteger64i_v(GL_SHADER_STORAGE_BUFFER_SIZE, i, &g->sizes[i]);
        glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, hz.buf[i]);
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
    for (int i = 0; i < 6; i++) {
        if (g->indexed[i] && g->sizes[i] > 0)
            glBindBufferRange(GL_SHADER_STORAGE_BUFFER, i, g->indexed[i], g->starts[i], g->sizes[i]);
        else
            glBindBufferBase(GL_SHADER_STORAGE_BUFFER, i, g->indexed[i]);
    }
    glBindBuffer(GL_SHADER_STORAGE_BUFFER, g->ssbo);
}

// Draws the known terrain into hz.color. A negative depthUnit draws all of it, not only what
// fills the sky of the scene.
static void draw_view(const float *scene, int w, int h, int depthUnit, int nearRadius, int farRadius)
{
    glMemoryBarrier(GL_BUFFER_UPDATE_BARRIER_BIT);
    const GLuint covered = depthUnit < 0 ? 0xffffffffu : 0;
    glClearNamedBufferData(hz.buf[COVERAGE], GL_R32UI, GL_RED_INTEGER, GL_UNSIGNED_INT, &covered);
    if (depthUnit >= 0) {
        glUseProgram(hz.coverage);
        glUniform1i(glGetUniformLocation(hz.coverage, "sceneDepth"), depthUnit);
        glDispatchCompute((w + 15) / 16, (h + 15) / 16, 1);
    }
    glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT);
    GLuint commands[4][4];
    for (unsigned i = 0; i < 4; i++) {
        commands[i][0] = 30;
        commands[i][1] = 0;
        commands[i][2] = 0;
        commands[i][3] = i * 65536;
    }
    glNamedBufferSubData(hz.buf[COMMANDS], 0, sizeof commands, commands);
    glUseProgram(hz.mesh);
    glUniformMatrix4fv(0, 1, GL_FALSE, scene + 64);
    glUniform3f(4, scene[132] - hz.x, scene[133], scene[134] - hz.z);
    glUniform2i(5, w, h);
    glUniform2i(6, nearRadius, farRadius);
    glDispatchCompute(16, 16, farRadius <= 1024 ? 2 : farRadius <= 2048 ? 3 : 4);
    glMemoryBarrier(GL_COMMAND_BARRIER_BIT | GL_VERTEX_ATTRIB_ARRAY_BARRIER_BIT);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, hz.fbo);
    glDisablei(GL_SCISSOR_TEST, 0);
    glDisablei(GL_BLEND, 0);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glColorMaski(0, 1, 1, 1, 1);
    const float zero[4] = {0}, one = 1;
    glClearBufferfv(GL_COLOR, 0, zero);
    glClearBufferfv(GL_DEPTH, 0, &one);
    glUseProgram(hz.terrain);
    glUniformMatrix4fv(0, 1, GL_FALSE, scene + 64);
    glUniform3f(4, scene[132] - hz.x, scene[133], scene[134] - hz.z);
    glBindVertexArray(hz.vao);
    glBindBuffer(GL_DRAW_INDIRECT_BUFFER, hz.buf[COMMANDS]);
    glMultiDrawArraysIndirect(GL_TRIANGLES, NULL, 4, 0);
}

// How far the terrain is known without a wide gap, for each direction around the camera. The
// result is read a few frames late and eased, so that new terrain does not pop out of the fog.
static void update_reach(const float *scene, int nearRadius, int farRadius)
{
    glUseProgram(hz.reachProgram);
    glUniform3f(0, scene[132] - hz.x, scene[133], scene[134] - hz.z);
    glUniform2i(1, nearRadius, farRadius);
    glDispatchCompute(1, 1, 1);
    glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
    for (int i = 0; i < HZ_SECTORS; i++) {
        float target = hz.reachMapped[i];
        if (!(target >= 0 && target <= 8192))
            target = 0;
        float from = hz.reach[i] > nearRadius ? hz.reach[i] : nearRadius;
        hz.reach[i] = target > nearRadius ? from + (target - from) * 0.05f : from + (nearRadius - from) * 0.05f;
    }
}

const float *hz_reach(void)
{
    static const float none[HZ_SECTORS];
    return hz.slot && hz.loaded && hz.available == 1 ? hz.reach : none;
}

// The sky, the sun and the clouds are drawn after the lighting wherever nothing is nearer than
// the far plane. Give the distant terrain a depth just in front of it, behind all native terrain.
void hz_mask_sky(void)
{
    if (hz.available != 1 || !hz.width)
        return;
    State state;
    GLint texture, sampler, viewport[4];
    save_state(&state);
    glGetIntegeri_v(GL_TEXTURE_BINDING_2D, 0, &texture);
    glGetIntegeri_v(GL_SAMPLER_BINDING, 0, &sampler);
    glGetIntegerv(GL_VIEWPORT, viewport);
    glDisablei(GL_SCISSOR_TEST, 0);
    glDisable(GL_CULL_FACE);
    glEnable(GL_DEPTH_TEST);
    glDepthFunc(GL_LESS);
    glDepthMask(GL_TRUE);
    glColorMaski(0, 0, 0, 0, 0);
    glUseProgram(hz.mask);
    glBindTextureUnit(0, hz.color);
    glBindSampler(0, 0);
    glBindVertexArray(hz.compareVao);
    glViewport(0, 0, hz.width, hz.height);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    glBindTextureUnit(0, texture);
    glBindSampler(0, sampler);
    restore_state(&state);
}

unsigned hz_render(int frame, const float *scene, int depthUnit, int nearRadius, int farRadius)
{
    if (!hz.loaded || !hz.slot || hz.available != 1 || !scene || depthUnit < 0 || depthUnit >= 32)
        return 0;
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
    poll_stream(0);
    State state;
    save_state(&state);
    if (!hz.moving) {
        if (hz.lastCapture < 0 || frame - hz.lastCapture >= 30)
            update_atlas(frame, scene, depthUnit);
        follow(scene + 132, frame);
    }
    update_reach(scene, nearRadius, farRadius);
    // Chunks are drawn whole, so the edge of the native terrain is ragged. Start inside it.
    draw_view(scene, w, h, depthUnit, nearRadius - 48, farRadius);
    restore_state(&state);
    return hz.color;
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
    int known = hz.loaded && hz.width && frame - hz.lastRender <= 1;
    glDisablei(GL_SCISSOR_TEST, 0);
    glBlitNamedFramebuffer(target, hz.shotFbo, 0, 0, w, h, 0, 0, w, h, GL_COLOR_BUFFER_BIT, GL_NEAREST);
    if (known) {
        glViewport(0, 0, hz.width, hz.height);
        draw_view(scene, hz.width, hz.height, -1, 0, farRadius);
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
    glUniform4i(1, known, nearRadius, farRadius, hz.moving);
    glUniform3f(2, scene[132] - hz.x, scene[133], scene[134] - hz.z);
    glUniform2f(3, scene[136], scene[138]);
    glBindTextureUnit(0, hz.shot);
    glBindTextureUnit(1, known ? hz.color : hz.shot);
    glBindSampler(0, 0);
    glBindSampler(1, 0);
    glBindVertexArray(hz.compareVao);
    glDrawArrays(GL_TRIANGLES, 0, 3);
    for (int i = 0; i < 2; i++) {
        glBindTextureUnit(i, textures[i]);
        glBindSampler(i, samplers[i]);
    }
    glViewport(viewport[0], viewport[1], viewport[2], viewport[3]);
    restore_state(&state);
    return 1;
}
