// Developer aid: an empty file programs/_meshdump writes everything the terrain draws of one frame
// read (meshes, block atlas, scene block) to .aurora/mesh-dump.bin, to work on Horizons without
// the game. Records: tag, size, payload.
static int g_meshDump; // 1 armed, 2 writing
static int g_meshDumpFrame;
static FILE *g_meshDumpFile;
static GLuint g_meshDumpSeen[4096];
static int g_meshDumpSeenCount;

static void mesh_dump_record(const char *tag, const void *data, size_t size)
{
    uint64_t length = size;
    fwrite(tag, 1, 4, g_meshDumpFile);
    fwrite(&length, 8, 1, g_meshDumpFile);
    fwrite(data, 1, size, g_meshDumpFile);
}

static int mesh_dump_first(GLuint id)
{
    for (int i = 0; i < g_meshDumpSeenCount; i++)
        if (g_meshDumpSeen[i] == id) return 0;
    if (g_meshDumpSeenCount < 4096) g_meshDumpSeen[g_meshDumpSeenCount++] = id;
    return 1;
}

static void mesh_dump_buffer(GLuint buffer)
{
    typedef void (APIENTRY *Parameter)(GLuint, GLenum, GLint *);
    typedef void (APIENTRY *Read)(GLuint, ptrdiff_t, ptrdiff_t, void *);
    Parameter parameter = (Parameter)real_wglGetProcAddress("glGetNamedBufferParameteriv");
    Read read = (Read)real_wglGetProcAddress("glGetNamedBufferSubData");
    if (!buffer || !parameter || !read || !mesh_dump_first(buffer)) return;
    GLint size = 0;
    parameter(buffer, 0x8764, &size);
    char *data = size > 0 ? malloc((size_t)size + 4) : NULL;
    if (!data) return;
    memcpy(data, &buffer, 4);
    read(buffer, 0, size, data + 4);
    mesh_dump_record("BUFF", data, (size_t)size + 4);
    free(data);
}

static void mesh_dump_atlas(GLuint texture)
{
    typedef void (APIENTRY *Parameter)(GLuint, GLint, GLenum, GLint *);
    typedef void (APIENTRY *Read)(GLuint, GLint, GLenum, GLenum, GLsizei, void *);
    Parameter parameter = (Parameter)real_wglGetProcAddress("glGetTextureLevelParameteriv");
    Read read = (Read)real_wglGetProcAddress("glGetTextureImage");
    if (!texture || !parameter || !read || !mesh_dump_first(texture | 0x80000000u)) return;
    for (int level = 0; level < 4; level++) {
        GLint head[4] = {level, 0, 0, 0};
        parameter(texture, level, 0x1000, &head[1]);
        parameter(texture, level, 0x1001, &head[2]);
        parameter(texture, level, 0x8071, &head[3]);
        size_t size = (size_t)head[1] * head[2] * head[3] * 4;
        if (!size || size > (size_t)800 << 20) continue;
        char *data = malloc(size + sizeof head);
        if (!data) return;
        memcpy(data, head, sizeof head);
        GLint alignment = 4, pack = 0;
        r_glGetIntegerv(0x0D05, &alignment);
        r_glGetIntegerv(0x88ED, &pack);
        if (!pack) {
            read(texture, level, 0x1908, 0x1401, (GLsizei)size, data + sizeof head);
            mesh_dump_record("ATLS", data, size + sizeof head);
        }
        free(data);
        return;
    }
}

static void mesh_dump_draw(ProgRec *p, GLsizei count, GLenum type, const void *indices, const float *scene)
{
    if (g_meshDump == 2 && g_meshDumpFrame != g_frame) {
        long size = ftell(g_meshDumpFile);
        int failed = ferror(g_meshDumpFile);
        failed |= fclose(g_meshDumpFile);
        g_meshDump = 0;
        logf_("mesh dump: %ld bytes%s", size, failed ? ", incomplete" : "");
        return;
    }
    if (strcmp(p->pname, "MapChunkFS")) return;
    if (g_meshDump == 1) {
        if (!scene) return;
        // Wait for the first terrain draw of a frame.
        if (g_meshDumpFrame == g_frame) return;
        char path[MAX_PATH * 2];
        au_to_utf8(path, sizeof path - 32, g_packDir);
        strcat(path, "/../mesh-dump.bin");
        g_meshDumpFile = fopen(path, "wb");
        if (!g_meshDumpFile) { g_meshDump = 0; return; }
        g_meshDump = 2;
        g_meshDumpFrame = g_frame;
        g_meshDumpSeenCount = 0;
    }
    typedef void (APIENTRY *GetAttrib)(GLuint, GLenum, GLint *);
    typedef void (APIENTRY *GetPointer)(GLuint, GLenum, void **);
    typedef GLint (APIENTRY *GetLocation)(GLuint, const char *);
    GetAttrib attrib = (GetAttrib)real_wglGetProcAddress("glGetVertexAttribiv");
    GetPointer pointer = (GetPointer)real_wglGetProcAddress("glGetVertexAttribPointerv");
    GetLocation location = (GetLocation)real_wglGetProcAddress("glGetAttribLocation");
    if (!attrib || !pointer || !location) return;
    if (mesh_dump_first(g_curProg | 0x40000000u))
        for (int i = 0; i < p->nsh; i++)
            if (p->sh[i].type == GL_VERTEX_SHADER && p->sh[i].orig) {
                size_t length = strlen(p->sh[i].orig);
                if (length > 6000) length = 6000;
                char text[6004];
                memcpy(text, &g_curProg, 4);
                memcpy(text + 4, p->sh[i].orig, length);
                mesh_dump_record("PROG", text, length + 4);
            }
    struct {
        GLuint program, vao, elements;
        GLint count, type;
        uint32_t offset;
        struct { GLint location, buffer, size, type, stride, integer; uint32_t offset; } attribute[3];
        float model[16];
    } draw = {0};
    draw.program = g_curProg;
    r_glGetIntegerv(0x85B5, (GLint *)&draw.vao);
    r_glGetIntegerv(0x8895, (GLint *)&draw.elements);
    draw.count = count;
    draw.type = (GLint)type;
    draw.offset = (uint32_t)(uintptr_t)indices;
    static const char *names[3] = {"vertPositionAndDoubleSidedAndBlockId", "vertTexCoords", "vertDataPacked"};
    for (int i = 0; i < 3; i++) {
        GLint l = draw.attribute[i].location = location(g_curProg, names[i]);
        if (l < 0) continue;
        void *at = NULL;
        attrib((GLuint)l, 0x889F, &draw.attribute[i].buffer);
        attrib((GLuint)l, 0x8623, &draw.attribute[i].size);
        attrib((GLuint)l, 0x8625, &draw.attribute[i].type);
        attrib((GLuint)l, 0x8624, &draw.attribute[i].stride);
        attrib((GLuint)l, 0x88FD, &draw.attribute[i].integer);
        pointer((GLuint)l, 0x8645, &at);
        draw.attribute[i].offset = (uint32_t)(uintptr_t)at;
        mesh_dump_buffer((GLuint)draw.attribute[i].buffer);
    }
    mesh_dump_buffer(draw.elements);
    int unit = 0;
    for (int i = 0; i < p->nuni; i++) {
        if (!p->uni[i].data) continue;
        if (p->uni[i].fn == U_1I && !strcmp(p->uni[i].name, "uTexture")) unit = *(GLint *)p->uni[i].data;
        if (p->uni[i].fn == U_M4 && !strcmp(p->uni[i].name, "uModelMatrix")) memcpy(draw.model, p->uni[i].data, sizeof draw.model);
    }
    mesh_dump_record("DRAW", &draw, sizeof draw);
    if (scene && mesh_dump_first(0xffffffffu)) mesh_dump_record("SCEN", scene, SCENE_FLOATS * 4);
    if (unit >= 0 && unit < MAX_UNITS) mesh_dump_atlas(g_units[unit].tex);
}
