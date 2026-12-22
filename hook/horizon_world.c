#include "horizon_world.h"
#include <dirent.h>
#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

enum { BUCKETS = 1 << 14, REGION = 8, MAGIC = 0x56485541, VERSION = 1, SAVE_SECONDS = 20 };

enum { GUESS_BLOCKS = 32 };

// A block of another folder, read to compare it.
typedef struct {
    int used, candidate, x, z, count;
    struct {
        int x, y, z;
        HvNode data;
    } *node;
} Guess;

// A file: 8x8 columns of nodes of one level.
typedef struct {
    int level, x, z, unsaved;
    double changed;
} Block;

static struct {
    pthread_mutex_t lock; // the nodes, for whoever does not own them; the queue; the focus
    pthread_cond_t wake;
    pthread_t thread;
    int running, quit, discard, busy;
    char path[4200];
    void (*log)(const char *, ...);
    HwNode *bucket[BUCKETS], *list[HW_LEVELS];
    HwJob *jobs;
    int jobCount, jobCapacity;
    HwRange *released;
    int releasedCount, releasedCapacity;
    HvAtlas atlas, nextAtlas;
    float x, z;
    int nativeRadius, farRadius, base, focused;
    // Folders of worlds that this one may be.
    char candidate[HW_CANDIDATES][4200];
    int candidates, match;
    // Worker only.
    Guess guess[GUESS_BLOCKS];
    int guessAt, compared, same[HW_CANDIDATES], different[HW_CANDIDATES];
    Block *blocks;
    int blockCount, blockCapacity;
    HwNode **rebuild[HW_LEVELS];
    int rebuildCount[HW_LEVELS], rebuildCapacity[HW_LEVELS];
} hw = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER};

static double seconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}

static int grow(void *array, int count, int *capacity, size_t size)
{
    if (count < *capacity)
        return 1;
    int next = *capacity ? *capacity * 2 : 64;
    void *grown = realloc(*(void **)array, (size_t)next * size);
    if (!grown)
        return 0;
    *(void **)array = grown;
    *capacity = next;
    return 1;
}

static unsigned hash(int level, int x, int y, int z)
{
    return ((unsigned)x * 73856093u ^ (unsigned)y * 19349663u ^ (unsigned)z * 83492791u ^ (unsigned)level * 2654435761u) % BUCKETS;
}

static HwNode *find(int level, int x, int y, int z)
{
    for (HwNode *n = hw.bucket[hash(level, x, y, z)]; n; n = n->hashNext)
        if (n->level == level && n->x == x && n->y == y && n->z == z)
            return n;
    return NULL;
}

static int child_index(const HwNode *n) { return (n->x & 1) | (n->y & 1) << 1 | (n->z & 1) << 2; }

// Call with the lock.
static HwNode *insert(int level, int x, int y, int z)
{
    HwNode *n = calloc(1, sizeof *n);
    if (!n)
        return NULL;
    n->level = level;
    n->x = x;
    n->y = y;
    n->z = z;
    HwNode **bucket = &hw.bucket[hash(level, x, y, z)];
    n->hashNext = *bucket;
    *bucket = n;
    n->next = hw.list[level];
    if (n->next)
        n->next->previous = n;
    hw.list[level] = n;
    if (level < HW_TOP && (n->parent = find(level + 1, x >> 1, y >> 1, z >> 1)))
        n->parent->child[child_index(n)] = n;
    for (int i = 0; level && i < 8; i++)
        if ((n->child[i] = find(level - 1, x * 2 + (i & 1), y * 2 + (i >> 1 & 1), z * 2 + (i >> 2))))
            n->child[i]->parent = n;
    return n;
}

static void release(HwNode *n)
{
    if (n->gpuSize && grow(&hw.released, hw.releasedCount, &hw.releasedCapacity, sizeof *hw.released))
        hw.released[hw.releasedCount++] = (HwRange){n->gpuAt, n->gpuSize};
    n->gpuSize = 0;
}

// Call with the lock.
static void drop(HwNode *n)
{
    HwNode **at = &hw.bucket[hash(n->level, n->x, n->y, n->z)];
    while (*at != n)
        at = &(*at)->hashNext;
    *at = n->hashNext;
    if (n->previous)
        n->previous->next = n->next;
    else
        hw.list[n->level] = n->next;
    if (n->next)
        n->next->previous = n->previous;
    if (n->parent)
        n->parent->child[child_index(n)] = NULL;
    for (int i = 0; i < 8; i++)
        if (n->child[i])
            n->child[i]->parent = NULL;
    release(n);
    hv_free(&n->data);
    free(n);
}

// ---- Files

typedef struct {
    int x, y, z, childMask, count[HV_KINDS];
    uint32_t columns[HV_SIDE];
} Record;

static void block_path(char *out, size_t size, int level, int x, int z)
{
    snprintf(out, size, "%s/v%d.%d.%d.bin", hw.path, level, x, z);
}

static int in_block(const HwNode *n, const Block *b)
{
    return n->level == b->level && n->x >> 3 == b->x && n->z >> 3 == b->z;
}

static void save_block(Block *b)
{
    char path[4300], temp[4320];
    block_path(path, sizeof path, b->level, b->x, b->z);
    snprintf(temp, sizeof temp, "%s.XXXXXX", path);
    int fd = mkstemp(temp);
    FILE *f = fd < 0 ? NULL : fdopen(fd, "wb");
    if (!f) {
        if (fd >= 0) {
            close(fd);
            unlink(temp);
        }
        b->changed = seconds(); // try again later
        return;
    }
    int count = 0;
    for (HwNode *n = hw.list[b->level]; n; n = n->next)
        count += in_block(n, b) && n->data.total;
    uint32_t head[4] = {MAGIC, VERSION, sizeof(Record), (uint32_t)count};
    int ok = fwrite(head, sizeof head, 1, f) == 1;
    for (HwNode *n = hw.list[b->level]; ok && n; n = n->next) {
        if (!in_block(n, b) || !n->data.total)
            continue;
        Record r = {.x = n->x, .y = n->y, .z = n->z, .childMask = n->childMask};
        memcpy(r.count, n->data.count, sizeof r.count);
        memcpy(r.columns, n->columns, sizeof r.columns);
        ok = fwrite(&r, sizeof r, 1, f) == 1 &&
             fwrite(n->data.surfels, sizeof *n->data.surfels, (size_t)n->data.total, f) == (size_t)n->data.total;
    }
    ok = fclose(f) == 0 && ok;
    if (ok && rename(temp, path) == 0)
        b->unsaved = 0;
    else {
        unlink(temp);
        b->changed = seconds();
    }
}

// Opens a file and returns how many nodes it holds.
static FILE *open_block(const char *path, uint32_t *count)
{
    FILE *f = fopen(path, "rb");
    uint32_t head[4];
    if (f && fread(head, sizeof head, 1, f) == 1 && head[0] == MAGIC && head[1] == VERSION && head[2] == sizeof(Record)) {
        *count = head[3];
        return f;
    }
    if (f)
        fclose(f);
    return NULL;
}

static int read_node(FILE *f, int blockX, int blockZ, Record *r, HvNode *data)
{
    memset(data, 0, sizeof *data);
    if (fread(r, sizeof *r, 1, f) != 1 || r->x >> 3 != blockX || r->z >> 3 != blockZ)
        return 0;
    for (int k = 0; k < HV_KINDS; k++) {
        if (r->count[k] < 0 || r->count[k] > HV_SIDE * HV_SIDE * HV_SIDE * 2)
            return 0;
        data->total += data->count[k] = r->count[k];
    }
    data->surfels = malloc((size_t)data->total * sizeof *data->surfels + 1);
    if (data->surfels && fread(data->surfels, sizeof *data->surfels, (size_t)data->total, f) == (size_t)data->total)
        return 1;
    hv_free(data);
    return 0;
}

static void read_block(const Block *b)
{
    char path[4300];
    block_path(path, sizeof path, b->level, b->x, b->z);
    uint32_t count = 0;
    FILE *f = open_block(path, &count);
    Record r;
    HvNode data;
    for (uint32_t i = 0; f && i < count && read_node(f, b->x, b->z, &r, &data); i++) {
        pthread_mutex_lock(&hw.lock);
        HwNode *n = find(b->level, r.x, r.y, r.z) ? NULL : insert(b->level, r.x, r.y, r.z);
        if (n) {
            n->data = data;
            n->childMask = (uint8_t)r.childMask;
            memcpy(n->columns, r.columns, sizeof n->columns);
        }
        pthread_mutex_unlock(&hw.lock);
        if (!n)
            hv_free(&data);
    }
    if (f)
        fclose(f);
}

// The block that holds a column of nodes, read from its file the first time.
static Block *block_of(int level, int nodeX, int nodeZ)
{
    int x = nodeX >> 3, z = nodeZ >> 3;
    for (int i = 0; i < hw.blockCount; i++)
        if (hw.blocks[i].level == level && hw.blocks[i].x == x && hw.blocks[i].z == z)
            return &hw.blocks[i];
    if (!grow(&hw.blocks, hw.blockCount, &hw.blockCapacity, sizeof *hw.blocks))
        return NULL;
    Block *b = &hw.blocks[hw.blockCount++];
    *b = (Block){.level = level, .x = x, .z = z};
    read_block(b);
    return b;
}

// ---- Recognising a world

// Servers do not name their worlds to the player. The terrain tells which of the known ones this
// is: the shape of its chunks is compared with those kept at the same place.
static int is_block_face(const HvSurfel *s) { return hv_kind(s) < HV_LEAF && !(s->place >> 22 & 1); }

static void forget_guesses(void)
{
    for (int i = 0; i < GUESS_BLOCKS; i++) {
        for (int k = 0; k < hw.guess[i].count; k++)
            hv_free(&hw.guess[i].node[k].data);
        free(hw.guess[i].node);
    }
    memset(hw.guess, 0, sizeof hw.guess);
    hw.guessAt = 0;
}

static const HvNode *guess_node(int candidate, int x, int y, int z)
{
    Guess *g = NULL;
    for (int i = 0; i < GUESS_BLOCKS && !g; i++)
        if (hw.guess[i].used && hw.guess[i].candidate == candidate && hw.guess[i].x == x >> 3 && hw.guess[i].z == z >> 3)
            g = &hw.guess[i];
    if (!g) {
        g = &hw.guess[hw.guessAt++ % GUESS_BLOCKS];
        for (int k = 0; k < g->count; k++)
            hv_free(&g->node[k].data);
        free(g->node);
        *g = (Guess){.used = 1, .candidate = candidate, .x = x >> 3, .z = z >> 3};
        char path[4300];
        snprintf(path, sizeof path, "%s/v0.%d.%d.bin", hw.candidate[candidate], g->x, g->z);
        uint32_t count = 0;
        FILE *f = open_block(path, &count);
        Record r;
        HvNode data;
        int capacity = 0;
        for (uint32_t i = 0; f && i < count && read_node(f, g->x, g->z, &r, &data); i++) {
            if (!grow(&g->node, g->count, &capacity, sizeof *g->node)) {
                hv_free(&data);
                break;
            }
            g->node[g->count].x = r.x;
            g->node[g->count].y = r.y;
            g->node[g->count].z = r.z;
            g->node[g->count++].data = data;
        }
        if (f)
            fclose(f);
    }
    for (int k = 0; k < g->count; k++)
        if (g->node[k].x == x && g->node[k].y == y && g->node[k].z == z)
            return &g->node[k].data;
    return NULL;
}

static void compare(const HwJob *job, const HvNode *fresh)
{
    static uint8_t set[HV_LEAF << 12];
    memset(set, 0, sizeof set);
    int faces = 0, heights = 0;
    uint32_t rows = 0;
    for (int i = 0; i < fresh->total; i++) {
        const HvSurfel *s = &fresh->surfels[i];
        if (!is_block_face(s))
            continue;
        unsigned at = s->place & 0x3ffff;
        set[at >> 3] |= (uint8_t)(1 << (at & 7));
        rows |= 1u << hv_y(s);
        faces++;
    }
    for (; rows; rows &= rows - 1)
        heights++;
    if (!faces)
        return;
    // Flat ground looks the same in many worlds and says little.
    int weight = faces >= 300 && heights >= 6 ? 16 : 1;
    for (int c = 0; c < hw.candidates; c++) {
        const HvNode *old = guess_node(c, job->x, job->y, job->z);
        int others = 0, common = 0;
        for (int i = 0; old && i < old->total; i++) {
            const HvSurfel *s = &old->surfels[i];
            if (!is_block_face(s))
                continue;
            unsigned at = s->place & 0x3ffff;
            others++;
            common += set[at >> 3] >> (at & 7) & 1;
        }
        if (!others)
            continue;
        float alike = (float)common / (float)(faces + others - common);
        if (alike > 0.8f)
            hw.same[c] += weight;
        else if (alike < 0.4f)
            hw.different[c] += weight;
        if (hw.same[c] >= 48 && hw.same[c] >= 3 * hw.different[c]) {
            __atomic_store_n(&hw.match, c, __ATOMIC_RELEASE);
            hw.candidates = 0;
            break;
        }
    }
    if (++hw.compared > 2000)
        hw.candidates = 0; // a new one
    if (!hw.candidates)
        forget_guesses();
}

// ---- Nodes

static void queue_rebuild(HwNode *n)
{
    int l = n->level;
    if (n->queued || !grow(&hw.rebuild[l], hw.rebuildCount[l], &hw.rebuildCapacity[l], sizeof **hw.rebuild))
        return;
    n->queued = 1;
    hw.rebuild[l][hw.rebuildCount[l]++] = n;
}

static void mark(HwNode *n)
{
    Block *b = block_of(n->level, n->x, n->z);
    if (b && !b->unsaved) {
        b->unsaved = 1;
        b->changed = seconds();
    }
    if (n->level == HW_TOP)
        return;
    int x = n->x >> 1, y = n->y >> 1, z = n->z >> 1;
    block_of(n->level + 1, x, z);
    HwNode *parent = find(n->level + 1, x, y, z);
    if (!parent) {
        pthread_mutex_lock(&hw.lock);
        parent = insert(n->level + 1, x, y, z);
        pthread_mutex_unlock(&hw.lock);
    }
    if (parent)
        queue_rebuild(parent);
}

static void replace(HwNode *n, HvNode data, const uint32_t columns[HV_SIDE], uint8_t childMask)
{
    pthread_mutex_lock(&hw.lock);
    HvNode old = n->data;
    n->data = data;
    n->childMask = childMask;
    memcpy(n->columns, columns, sizeof n->columns);
    n->gpuStale = 1;
    if (!data.total)
        release(n);
    pthread_mutex_unlock(&hw.lock);
    hv_free(&old);
}

static void take(HwJob *job)
{
    block_of(0, job->x, job->z);
    HwNode *n = find(0, job->x, job->y, job->z);
    HvNode fresh, merged;
    HvMesh mesh[HV_MESHES] = {{0}};
    mesh[job->kind] = job->mesh;
    int ok = hv_chunk(&fresh, mesh, &hw.atlas);
    __atomic_fetch_sub(job->pending, 1, __ATOMIC_ACQ_REL);
    if (!ok)
        return;
    if (hw.candidates && job->kind == HV_MESH_BLOCKS && !n)
        compare(job, &fresh);
    // Of several transparent meshes only one is the water.
    if (job->kind == HV_MESH_FLUIDS && !fresh.total)
        return;
    if (!n) {
        if (!fresh.total)
            return;
        pthread_mutex_lock(&hw.lock);
        n = insert(0, job->x, job->y, job->z);
        pthread_mutex_unlock(&hw.lock);
    }
    ok = n && hv_merge(&merged, &n->data, &fresh, job->kind);
    hv_free(&fresh);
    if (!ok)
        return;
    if (merged.total == n->data.total &&
        (!merged.total || !memcmp(merged.surfels, n->data.surfels, (size_t)merged.total * sizeof *merged.surfels))) {
        hv_free(&merged);
        return;
    }
    uint32_t columns[HV_SIDE] = {0};
    for (int i = 0; i < merged.total; i++) {
        const HvSurfel *s = &merged.surfels[i];
        int kind = hv_kind(s);
        if (kind == HV_YP || kind >= HV_LEAF)
            columns[hv_z(s)] |= 1u << hv_x(s);
    }
    replace(n, merged, columns, 0);
    mark(n);
}

static void rebuild(HwNode *n)
{
    // The children lie in one block of theirs.
    block_of(n->level - 1, n->x * 2, n->z * 2);
    const HvNode *part[8];
    uint8_t mask = 0;
    uint32_t columns[HV_SIDE] = {0};
    for (int i = 0; i < 8; i++) {
        HwNode *c = n->child[i];
        part[i] = c && c->data.total ? &c->data : NULL;
        if (!part[i])
            continue;
        mask |= (uint8_t)(1 << i);
        for (int z = 0; z < HV_SIDE; z++) {
            uint32_t row = c->columns[z] | c->columns[z] >> 1, half = 0;
            for (int x = 0; x < HV_SIDE / 2; x++)
                half |= (row >> (x * 2) & 1) << x;
            columns[z / 2 + (i >> 2) * 16] |= half << (i & 1) * 16;
        }
    }
    HvNode data;
    if (!hv_parent(&data, part))
        return;
    replace(n, data, columns, mask);
    mark(n);
}

// ---- Worker

static int load_radius(int level)
{
    int shown = hw.base << level, needed = hw.nativeRadius + 32;
    if (shown > hw.farRadius)
        shown = hw.farRadius;
    return (shown > needed ? shown : needed) + (48 << level) + 32;
}

static float block_distance(int level, int x, int z)
{
    float side = (float)(REGION * HV_SIDE << level);
    float dx = fmaxf(fmaxf((float)x * side - hw.x, hw.x - (float)(x + 1) * side), 0);
    float dz = fmaxf(fmaxf((float)z * side - hw.z, hw.z - (float)(z + 1) * side), 0);
    return sqrtf(dx * dx + dz * dz);
}

// Reads the nearest missing block, coarse levels first. Returns whether there was one.
static int load_one(void)
{
    for (int level = HW_TOP; level >= 0; level--) {
        int radius = load_radius(level), side = REGION * HV_SIDE << level, bestX = 0, bestZ = 0;
        float best = 1e9f;
        for (int z = (int)floorf((hw.z - (float)radius) / (float)side); z <= (int)floorf((hw.z + (float)radius) / (float)side); z++)
            for (int x = (int)floorf((hw.x - (float)radius) / (float)side); x <= (int)floorf((hw.x + (float)radius) / (float)side); x++) {
                float d = block_distance(level, x, z);
                int known = d > (float)radius || d >= best;
                for (int i = 0; !known && i < hw.blockCount; i++)
                    known = hw.blocks[i].level == level && hw.blocks[i].x == x && hw.blocks[i].z == z;
                if (known)
                    continue;
                best = d;
                bestX = x;
                bestZ = z;
            }
        if (best < 1e9f) {
            block_of(level, bestX * REGION, bestZ * REGION);
            return 1;
        }
    }
    return 0;
}

static void unload_far(void)
{
    for (int i = 0; i < hw.blockCount; i++) {
        Block *b = &hw.blocks[i];
        if (block_distance(b->level, b->x, b->z) < (float)(load_radius(b->level) + (128 << b->level)))
            continue;
        if (b->unsaved)
            save_block(b);
        if (b->unsaved)
            continue;
        pthread_mutex_lock(&hw.lock);
        for (HwNode *n = hw.list[b->level], *next; n; n = next) {
            next = n->next;
            if (in_block(n, b))
                drop(n);
        }
        pthread_mutex_unlock(&hw.lock);
        *b = hw.blocks[--hw.blockCount];
        i--;
    }
}

static int rebuild_some(int limit)
{
    for (int level = 1; level < HW_LEVELS; level++)
        while (hw.rebuildCount[level]) {
            if (!limit--)
                return 1;
            HwNode *n = hw.rebuild[level][--hw.rebuildCount[level]];
            n->queued = 0;
            rebuild(n);
        }
    return 0;
}

static int rebuilds(void)
{
    int n = 0;
    for (int level = 1; level < HW_LEVELS; level++)
        n += hw.rebuildCount[level];
    return n;
}

static void *work(void *unused)
{
    (void)unused;
    setpriority(PRIO_PROCESS, (id_t)syscall(SYS_gettid), 10); // the game comes first
    double lastRebuild = seconds();
    int more = 0;
    for (;;) {
        HwJob batch[8];
        int count = 0;
        pthread_mutex_lock(&hw.lock);
        if (!hw.quit && !hw.jobCount && !more) {
            hw.busy = 0;
            struct timespec until;
            clock_gettime(CLOCK_REALTIME, &until);
            until.tv_nsec += 250000000;
            until.tv_sec += until.tv_nsec / 1000000000;
            until.tv_nsec %= 1000000000;
            pthread_cond_timedwait(&hw.wake, &hw.lock, &until);
        }
        hw.busy = 1;
        int quit = hw.quit, focused = hw.focused;
        if (quit && hw.discard) {
            pthread_mutex_unlock(&hw.lock);
            break;
        }
        if (hw.nextAtlas.texels) {
            free(hw.atlas.texels);
            hw.atlas = hw.nextAtlas;
            hw.nextAtlas = (HvAtlas){0};
        }
        while (hw.atlas.texels && hw.jobCount && count < 8 && !quit)
            batch[count++] = hw.jobs[--hw.jobCount];
        int waiting = hw.jobCount;
        pthread_mutex_unlock(&hw.lock);
        for (int i = 0; i < count; i++)
            take(&batch[i]);
        double now = seconds();
        more = quit ? 0 : focused && load_one();
        // Meshes come in bursts, several for one parent: wait for the end of the burst.
        if (quit)
            rebuild_some(1 << 30);
        else if (!waiting || now - lastRebuild > 2) {
            more |= rebuild_some(8);
            if (!rebuilds())
                lastRebuild = now;
        }
        if (focused && !rebuilds()) // the lists of nodes to rebuild point into the blocks
            unload_far();
        for (int i = 0; i < hw.blockCount; i++)
            if (hw.blocks[i].unsaved && (quit || (!rebuilds() && now - hw.blocks[i].changed > SAVE_SECONDS)))
                save_block(&hw.blocks[i]);
        if (quit)
            break;
    }
    return NULL;
}

// ---- Interface

void hw_lock(void) { pthread_mutex_lock(&hw.lock); }
int hw_try_lock(void) { return pthread_mutex_trylock(&hw.lock) == 0; }
void hw_unlock(void) { pthread_mutex_unlock(&hw.lock); }
HwNode *hw_nodes(int level) { return hw.list[level]; }

int hw_released(HwRange *out, int capacity)
{
    int n = hw.releasedCount < capacity ? hw.releasedCount : capacity;
    hw.releasedCount -= n;
    if (n)
        memcpy(out, hw.released + hw.releasedCount, (size_t)n * sizeof *out);
    return n;
}

static void clear_folder(void)
{
    DIR *d = opendir(hw.path);
    for (struct dirent *e; d && (e = readdir(d));) {
        int level, x, z, end = 0;
        char path[4600];
        if ((sscanf(e->d_name, "v%d.%d.%d.bin%n", &level, &x, &z, &end) != 3 || !end || e->d_name[end]) &&
            ((end = 0), sscanf(e->d_name, "r.%d.%d.bin%n", &x, &z, &end) != 2 || !end || e->d_name[end]))
            continue;
        snprintf(path, sizeof path, "%s/%s", hw.path, e->d_name);
        unlink(path);
    }
    if (d)
        closedir(d);
}

void hw_start(const char *directory, int fresh, char (*candidate)[4200], int candidates, void (*log)(const char *, ...))
{
    hw_stop(0);
    snprintf(hw.path, sizeof hw.path, "%s", directory);
    hw.log = log;
    mkdir(hw.path, 0755);
    if (fresh)
        clear_folder();
    hw.quit = hw.focused = hw.discard = hw.compared = 0;
    memset(hw.same, 0, sizeof hw.same);
    memset(hw.different, 0, sizeof hw.different);
    hw.match = -1;
    hw.candidates = candidates < HW_CANDIDATES ? candidates : HW_CANDIDATES;
    for (int i = 0; i < hw.candidates; i++)
        snprintf(hw.candidate[i], sizeof hw.candidate[i], "%s", candidate[i]);
    hw.busy = 1;
    hw.running = pthread_create(&hw.thread, NULL, work, NULL) == 0;
    if (!hw.running)
        log("horizons: cannot start the worker thread");
}

const char *hw_path(void) { return hw.path; }
int hw_match(void) { return __atomic_load_n(&hw.match, __ATOMIC_ACQUIRE); }

void hw_stop(int discard)
{
    if (!hw.running)
        return;
    pthread_mutex_lock(&hw.lock);
    hw.quit = 1;
    hw.discard = discard;
    pthread_cond_signal(&hw.wake);
    pthread_mutex_unlock(&hw.lock);
    pthread_join(hw.thread, NULL);
    hw.running = 0;
    for (int i = 0; i < hw.jobCount; i++)
        __atomic_fetch_sub(hw.jobs[i].pending, 1, __ATOMIC_ACQ_REL);
    for (int l = 0; l < HW_LEVELS; l++) {
        while (hw.list[l])
            drop(hw.list[l]);
        hw.rebuildCount[l] = 0;
    }
    hw.jobCount = hw.blockCount = hw.candidates = 0;
    forget_guesses();
    if (discard)
        clear_folder();
    rmdir(hw.path); // only if it is empty
}

void hw_focus(float x, float z, int nativeRadius, int farRadius, int base)
{
    // The worker reads these without the lock; a torn update only picks another block.
    if (pthread_mutex_trylock(&hw.lock))
        return;
    hw.x = x;
    hw.z = z;
    hw.nativeRadius = nativeRadius;
    hw.farRadius = farRadius;
    hw.base = base;
    hw.focused = 1;
    pthread_mutex_unlock(&hw.lock);
}

void hw_submit(const HwJob *job)
{
    pthread_mutex_lock(&hw.lock);
    if (hw.running && grow(&hw.jobs, hw.jobCount, &hw.jobCapacity, sizeof *hw.jobs)) {
        hw.jobs[hw.jobCount++] = *job;
        pthread_cond_signal(&hw.wake);
    } else
        __atomic_fetch_sub(job->pending, 1, __ATOMIC_ACQ_REL);
    pthread_mutex_unlock(&hw.lock);
}

void hw_atlas(HvAtlas atlas)
{
    pthread_mutex_lock(&hw.lock);
    free(hw.nextAtlas.texels);
    hw.nextAtlas = atlas;
    pthread_mutex_unlock(&hw.lock);
}

int hw_busy(void)
{
    pthread_mutex_lock(&hw.lock);
    int busy = hw.running && (hw.busy || hw.jobCount);
    pthread_mutex_unlock(&hw.lock);
    return busy;
}

int hw_flush(double limit)
{
    double end = seconds() + limit;
    while (hw_busy()) {
        if (seconds() > end)
            return 0;
        usleep(2000);
    }
    return 1;
}
