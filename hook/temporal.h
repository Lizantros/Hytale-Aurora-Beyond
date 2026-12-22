typedef struct {
    GLuint buffer;
    int frame;
    void *mapped;
    ptrdiff_t mappedOffset, mappedSize;
    float scene[SCENE_FLOATS];
} TemporalBuffer;

// Copies of the game's scene uniform buffers, kept up to date from its own writes. Reading one
// back from GL instead waits for the GPU to finish everything before it. Only buffers that
// temporal_prepare found at the scene block get a record, or the many other uniform buffers of
// a frame would push it out.
static TemporalBuffer g_temporalBuffers[8];
static unsigned g_temporalBufferCursor, g_sceneReadbacks;
static int g_temporalHavePrevious;
static float g_previousSceneJitter[2];
static ULONGLONG g_temporalTick;
static int g_temporalLogCount;
typedef void (APIENTRY *TemporalBufferData)(GLenum, ptrdiff_t, const void *, GLenum);
typedef void (APIENTRY *TemporalBufferSubData)(GLenum, ptrdiff_t, ptrdiff_t, const void *);
typedef TemporalBufferData PFN_glBufferData;
typedef TemporalBufferSubData PFN_glBufferSubData;
typedef void *(APIENTRY *PFN_glMapBufferRange)(GLenum, ptrdiff_t, ptrdiff_t, GLuint);
typedef GLboolean (APIENTRY *PFN_glUnmapBuffer)(GLenum);
static PFN_glMapBufferRange r_glMapBufferRange;
static PFN_glUnmapBuffer r_glUnmapBuffer;
static TemporalBufferData r_glBufferData;
static TemporalBufferSubData r_glBufferSubData;
static float g_previousGeometryJitter[2];
static float g_previousInverseProjection[16];

static int temporal_inverse(float *output, const float *input)
{
    double augmented[4][8];
    for (int row = 0; row < 4; row++)
        for (int column = 0; column < 8; column++)
            augmented[row][column] = column < 4 ? input[column * 4 + row] : (double)(column - 4 == row);
    for (int pivot = 0; pivot < 4; pivot++) {
        int best = pivot;
        for (int row = pivot + 1; row < 4; row++) if (fabs(augmented[row][pivot]) > fabs(augmented[best][pivot])) best = row;
        if (fabs(augmented[best][pivot]) < 1e-12) return 0;
        for (int column = 0; column < 8; column++) {
            double saved = augmented[pivot][column];
            augmented[pivot][column] = augmented[best][column];
            augmented[best][column] = saved;
        }
        double scale = augmented[pivot][pivot];
        for (int column = 0; column < 8; column++) augmented[pivot][column] /= scale;
        for (int row = 0; row < 4; row++) {
            if (row == pivot) continue;
            double factor = augmented[row][pivot];
            for (int column = 0; column < 8; column++) augmented[row][column] -= factor * augmented[pivot][column];
        }
    }
    for (int column = 0; column < 4; column++)
        for (int row = 0; row < 4; row++) output[column * 4 + row] = (float)augmented[row][column + 4];
    return 1;
}

static TemporalBuffer *temporal_record(GLuint buffer)
{
    for (int index = 0; index < 8; index++)
        if (buffer && g_temporalBuffers[index].buffer == buffer) return &g_temporalBuffers[index];
    return NULL;
}

static TemporalBuffer *temporal_bound_record(void)
{
    GLint buffer = 0;
    if (g_temporalBufferCursor) r_glGetIntegerv(0x8a28, &buffer);
    return temporal_record((GLuint)buffer);
}

static void temporal_store(TemporalBuffer *record, ptrdiff_t offset, ptrdiff_t size, const void *data)
{
    ptrdiff_t end = offset + size, whole = (ptrdiff_t)sizeof(record->scene);
    if (!record || !data || offset < 0 || offset >= whole || size <= 0) return;
    if (end > whole) end = whole;
    memcpy((char *)record->scene + offset, data, (size_t)(end - offset));
    record->frame = g_frame;
}

static void temporal_cache(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void *data)
{
    if (target != 0x8a11 || !data || offset >= (ptrdiff_t)sizeof(g_temporalScene)) return;
    temporal_store(temporal_bound_record(), offset, size, data);
}

static void APIENTRY hook_glBufferData(GLenum target, ptrdiff_t size, const void *data, GLenum usage)
{
    temporal_cache(target, 0, size, data);
    r_glBufferData(target, size, data, usage);
}

static void *APIENTRY hook_glMapBufferRange(GLenum target, ptrdiff_t offset, ptrdiff_t size, GLuint flags)
{
    void *mapped = r_glMapBufferRange(target, offset, size, flags);
    if (mapped && target == 0x8a11 && (flags & 2u) && offset < (ptrdiff_t)sizeof(g_temporalScene)) {
        TemporalBuffer *record = temporal_bound_record();
        if (record) {
            record->mapped = mapped;
            record->mappedOffset = offset;
            record->mappedSize = size;
        }
    }
    return mapped;
}

static GLboolean APIENTRY hook_glUnmapBuffer(GLenum target)
{
    if (target == 0x8a11) {
        TemporalBuffer *record = temporal_bound_record();
        if (record && record->mapped) {
            temporal_store(record, record->mappedOffset, record->mappedSize, record->mapped);
            record->mapped = NULL;
        }
    }
    return r_glUnmapBuffer(target);
}

static void APIENTRY hook_glBufferSubData(GLenum target, ptrdiff_t offset, ptrdiff_t size, const void *data)
{
    temporal_cache(target, offset, size, data);
    r_glBufferSubData(target, offset, size, data);
}

static int temporal_geometry(const ProgRec *program)
{
    static const char *names[] = {"MapChunkFS", "BlockyModelFS", "ParticleFS", "BeamFS", "SkyAndCloudsFS", "BasicFogFS", "TextFS"};
    for (int index = 0; index < (int)(sizeof(names) / sizeof(names[0])); index++)
        if (!strcmp(program->pname, names[index])) return 1;
    return 0;
}

static void temporal_uniforms(ProgRec *program)
{
    if (program->giCompact) {
        if (program->locGIPreviousInverse >= 0) r_glUniformMatrix4fv(program->locGIPreviousInverse, 1, 0, g_previousInverseProjection);
        if (program->locGIPreviousDepth >= 0) r_glUniform2f(program->locGIPreviousDepth, g_temporalPreviousScene[58], g_temporalPreviousScene[62]);
    }
    if (program->locCurrentProjection >= 0) r_glUniformMatrix4fv(program->locCurrentProjection, 1, 0, g_temporalScene + 48);
    if (program->locPreviousVP >= 0) r_glUniformMatrix4fv(program->locPreviousVP, 1, 0, g_temporalPreviousScene + 64);
    if (program->locPreviousCamera >= 0) r_glUniform3f(program->locPreviousCamera, g_temporalPreviousScene[132], g_temporalPreviousScene[133], g_temporalPreviousScene[134]);
    if (program->locSceneJitter >= 0) r_glUniform2f(program->locSceneJitter, g_sceneJitter[0], g_sceneJitter[1]);
    if (program->locPreviousJitter >= 0) r_glUniform2f(program->locPreviousJitter, g_previousSceneJitter[0], g_previousSceneJitter[1]);
    if (program->locGeometryJitter >= 0) r_glUniform2f(program->locGeometryJitter, g_jitterNdc[0], g_jitterNdc[1]);
    if (program->locPreviousGeometryJitter >= 0) r_glUniform2f(program->locPreviousGeometryJitter, g_previousGeometryJitter[0], g_previousGeometryJitter[1]);
    if (program->locHistoryValid >= 0) r_glUniform1i(program->locHistoryValid, g_temporalValid);
    if (program->locJitter >= 0)
        r_glUniform2f(program->locJitter, temporal_geometry(program) && !g_postPresent ? g_jitterNdc[0] : 0.0f,
                                      temporal_geometry(program) && !g_postPresent ? g_jitterNdc[1] : 0.0f);
}

static void temporal_projection(float *scene)
{
    float effective[16] = {0};
    for (int column = 0; column < 4; column++)
        for (int row = 0; row < 4; row++)
            for (int axis = 0; axis < 4; axis++)
                effective[column * 4 + row] += scene[64 + axis * 4 + row] * scene[80 + column * 4 + axis];
    memcpy(scene + 48, effective, sizeof(effective));
}

// The first draw of a frame can still have the previous frame's scene buffer bound. By the
// lighting pass the buffer is the one the terrain was drawn with: take the camera from there, or
// what Aurora draws itself trails behind the game while the camera turns.
static void temporal_refresh(void)
{
    static int checkedFrame = -1, logged;
    if (checkedFrame == g_frame || g_temporalFrame != g_frame) return;
    checkedFrame = g_frame;
    typedef void (APIENTRY *GetBlockInteger)(GLuint, GLuint, GLenum, GLint *);
    typedef void (APIENTRY *GetIndexedInteger)(GLenum, GLuint, GLint *);
    static GetBlockInteger getBlock;
    static GetIndexedInteger getIndexed;
    if (!getBlock) getBlock = (GetBlockInteger)real_wglGetProcAddress("glGetActiveUniformBlockiv");
    if (!getIndexed) getIndexed = (GetIndexedInteger)real_wglGetProcAddress("glGetIntegeri_v");
    GLuint block = r_glGetUniformBlockIndex(g_curProg, "uboSceneDataBlock");
    if (block == GL_INVALID_INDEX || !getBlock || !getIndexed) return;
    GLint binding = 0, buffer = 0;
    getBlock(g_curProg, block, 0x8a3f, &binding);
    getIndexed(0x8a28, (GLuint)binding, &buffer);
    TemporalBuffer *record = temporal_record((GLuint)buffer);
    if (!record || g_frame - record->frame > 1) return;
    if (!memcmp(record->scene + 64, g_temporalScene + 64, 80 * sizeof(float))) return;
    float scene[SCENE_FLOATS];
    memcpy(scene, record->scene, sizeof(scene));
    if (!isfinite(scene[48]) || fabsf(scene[48]) < 0.001f || scene[144] <= 0.0f) return;
    temporal_projection(scene);
    memcpy(g_temporalScene, scene, sizeof(scene));
#if AU_HAS_DLSS
    aud_set_camera(scene + 32, scene + 48);
#endif
    g_temporalUniformProgram = 0;
    if (!logged++) logf_("AA scene: the camera changed between the first draw and the lighting, using the later one");
}

static void temporal_prepare(ProgRec *program)
{
    if (!program->extrasChecked) return;
    if (g_temporalFrame != g_frame && (temporal_geometry(program) || !strcmp(program->pname, "DeferredFS"))) {
        GLuint block = r_glGetUniformBlockIndex(g_curProg, "uboSceneDataBlock");
        typedef void (APIENTRY *GetBlockInteger)(GLuint, GLuint, GLenum, GLint *);
        typedef void (APIENTRY *GetIndexedInteger)(GLenum, GLuint, GLint *);
        typedef void (APIENTRY *GetBufferBytes)(GLenum, ptrdiff_t, ptrdiff_t, void *);
        typedef void (APIENTRY *BindBuffer)(GLenum, GLuint);
        GetBlockInteger getBlock = (GetBlockInteger)real_wglGetProcAddress("glGetActiveUniformBlockiv");
        GetIndexedInteger getIndexed = (GetIndexedInteger)real_wglGetProcAddress("glGetIntegeri_v");
        GetBufferBytes getBytes = (GetBufferBytes)real_wglGetProcAddress("glGetBufferSubData");
        BindBuffer bind = (BindBuffer)real_wglGetProcAddress("glBindBuffer");
        if (block == GL_INVALID_INDEX || !getBlock || !getIndexed || !getBytes || !bind) return;
        GLint binding = 0, buffer = 0;
        getBlock(g_curProg, block, 0x8a3f, &binding);
        getIndexed(0x8a28, (GLuint)binding, &buffer);
        if (buffer <= 0) return;
        float scene[SCENE_FLOATS];
        TemporalBuffer *record = temporal_record((GLuint)buffer);
        // The game may fill the buffer just before the frame it is for.
        int cached = record && g_frame - record->frame <= 1;
        if (cached) memcpy(scene, record->scene, sizeof(scene));
        else {
            GLint previousBuffer;
            r_glGetIntegerv(0x8a28, &previousBuffer);
            bind(0x8a11, (GLuint)buffer);
            getBytes(0x8a11, 0, sizeof(scene), scene);
            bind(0x8a11, (GLuint)previousBuffer);
            g_sceneReadbacks++;
            if (!record) {
                record = &g_temporalBuffers[g_temporalBufferCursor++ % 8];
                memset(record, 0, sizeof(*record));
                record->buffer = (GLuint)buffer;
            }
            memcpy(record->scene, scene, sizeof(scene));
            record->frame = g_frame - 2; // only a write seen here makes the copy trustworthy
        }
        if (!isfinite(scene[48]) || fabsf(scene[48]) < 0.001f || scene[144] <= 0.0f) return;
        temporal_projection(scene);
        ULONGLONG tick = GetTickCount64();
        g_temporalValid = g_temporalHavePrevious && tick - g_temporalTick < 500;
        float distance2 = 0.0f, direction = 0.0f;
        for (int axis = 0; axis < 3; axis++) {
            float difference = scene[132 + axis] - g_temporalScene[132 + axis];
            distance2 += difference * difference;
            direction += scene[136 + axis] * g_temporalScene[136 + axis];
        }
        if (distance2 > 256.0f || direction < 0.5f || fabsf(scene[48] - g_temporalScene[48]) > 0.05f
            || scene[140] != g_temporalScene[140] || scene[141] != g_temporalScene[141]) g_temporalValid = 0;
        memcpy(g_temporalPreviousScene, g_temporalHavePrevious ? g_temporalScene : scene, sizeof(scene));
        if (!temporal_inverse(g_previousInverseProjection, g_temporalPreviousScene + 64)) g_temporalValid = 0;
        memcpy(g_previousSceneJitter, g_sceneJitter, sizeof(g_sceneJitter));
        memcpy(g_previousGeometryJitter, g_jitterNdc, sizeof(g_jitterNdc));
        memcpy(g_temporalScene, scene, sizeof(scene));
        jitter_next_frame();
        float engineX = -scene[56], engineY = -scene[57];
        if (fabsf(engineX) > 0.0000001f || fabsf(engineY) > 0.0000001f) {
            g_jitterNdc[0] = g_jitterNdc[1] = 0.0f;
        }
        g_sceneJitter[0] = engineX + g_jitterNdc[0];
        g_sceneJitter[1] = engineY + g_jitterNdc[1];
#if AU_HAS_DLSS
        g_jitterPx[0] = g_sceneJitter[0] * g_dlssW * 0.5f;
        g_jitterPx[1] = g_sceneJitter[1] * g_dlssH * 0.5f;
        aud_set_camera(scene + 32, scene + 48);
        if (!g_temporalValid) g_dlssReset = 2;
#endif
        g_temporalHavePrevious = 1;
        g_temporalFrame = g_frame;
        g_temporalTick = tick;
        if (g_temporalLogCount++ < 3) logf_("AA scene: %s cached=%d size=%.0fx%.0f jitter=(%.7f, %.7f) history=%d", program->pname,
                                          cached, scene[140], scene[141], g_sceneJitter[0], g_sceneJitter[1], g_temporalValid);
        g_temporalUniformProgram = 0;
    }
    if (!strcmp(program->pname, "DeferredFS")) temporal_refresh();
    // Nothing here changes between two draws of the same pass.
    if (g_temporalUniformProgram == g_curProg && g_temporalUniformPost == g_postPresent) return;
    g_temporalUniformProgram = g_curProg;
    g_temporalUniformPost = g_postPresent;
    temporal_uniforms(program);
}
