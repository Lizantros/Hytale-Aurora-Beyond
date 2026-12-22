#include "horizon_voxels.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    float r, g, b, sky, weight;
} Sum;

typedef struct {
    HvSurfel *list;
    int count, capacity, failed;
} List;

static void push(List *l, int x, int y, int z, int kind, float sky, int normal, const float rgb[3], int detail)
{
    if (l->count == l->capacity) {
        int capacity = l->capacity ? l->capacity * 2 : 4096;
        HvSurfel *grown = realloc(l->list, (size_t)capacity * sizeof *grown);
        if (!grown) {
            l->failed = 1;
            return;
        }
        l->list = grown;
        l->capacity = capacity;
    }
    uint32_t c[3];
    for (int i = 0; i < 3; i++)
        c[i] = (uint32_t)(fminf(fmaxf(rgb[i], 0), 1) * 255 + 0.5f);
    uint32_t light = (uint32_t)(fminf(fmaxf(sky, 0), 1) * 15 + 0.5f);
    l->list[l->count++] = (HvSurfel){(uint32_t)(x | y << 5 | z << 10 | kind << 15) | light << 18 | (uint32_t)normal << 22,
                                     c[0] | c[1] << 8 | c[2] << 16 | (uint32_t)detail << 24};
}

// Sorts by kind, keeping the order within one.
static int finish(HvNode *out, List *l)
{
    memset(out, 0, sizeof *out);
    if (l->failed || !l->count) {
        free(l->list);
        return !l->failed;
    }
    out->surfels = malloc((size_t)l->count * sizeof *out->surfels);
    if (!out->surfels) {
        free(l->list);
        return 0;
    }
    for (int i = 0; i < l->count; i++)
        out->count[hv_kind(&l->list[i])]++;
    int at[HV_KINDS], sum = 0;
    for (int k = 0; k < HV_KINDS; k++) {
        at[k] = sum;
        sum += out->count[k];
    }
    for (int i = 0; i < l->count; i++)
        out->surfels[at[hv_kind(&l->list[i])]++] = l->list[i];
    out->total = l->count;
    free(l->list);
    return 1;
}

void hv_free(HvNode *node)
{
    free(node->surfels);
    memset(node, 0, sizeof *node);
}

int hv_atlas(HvAtlas *atlas, const uint8_t *rgba, int width, int height, int pages)
{
    int w = width / 4, h = height / 4;
    uint8_t *out = malloc((size_t)w * h * pages * 4);
    if (!out)
        return 0;
    for (int p = 0; p < pages; p++)
        for (int y = 0; y < h; y++)
            for (int x = 0; x < w; x++) {
                int sum[3] = {0}, n = 0;
                for (int i = 0; i < 16; i++) {
                    const uint8_t *t = rgba + (((size_t)p * height + y * 4 + i / 4) * width + x * 4 + i % 4) * 4;
                    if (!t[3])
                        continue;
                    n++;
                    for (int c = 0; c < 3; c++)
                        sum[c] += t[c];
                }
                uint8_t *t = out + (((size_t)p * h + y) * w + x) * 4;
                for (int c = 0; c < 3; c++)
                    t[c] = (uint8_t)(n ? sum[c] / n : 0);
                t[3] = (uint8_t)(n * 255 / 16);
            }
    *atlas = (HvAtlas){out, w, h, pages};
    return 1;
}

// Mean color of a part of the atlas, given in its full-size pixels; returns the visible share.
static float sample(const HvAtlas *a, int page, float u0, float v0, float u1, float v1, float rgb[3])
{
    rgb[0] = rgb[1] = rgb[2] = 0;
    if (page >= a->pages)
        return 0;
    int x0 = (int)(fminf(u0, u1) / 4 + 0.25f), x1 = (int)ceilf(fmaxf(u0, u1) / 4 - 0.25f);
    int y0 = (int)(fminf(v0, v1) / 4 + 0.25f), y1 = (int)ceilf(fmaxf(v0, v1) / 4 - 0.25f);
    if (x1 <= x0)
        x1 = x0 + 1;
    if (y1 <= y0)
        y1 = y0 + 1;
    float weight = 0;
    int n = (x1 - x0) * (y1 - y0);
    if (x0 < 0 || y0 < 0 || x1 > a->width || y1 > a->height)
        return 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++) {
            const uint8_t *t = a->texels + (((size_t)page * a->height + y) * a->width + x) * 4;
            for (int c = 0; c < 3; c++)
                rgb[c] += t[c] * t[3];
            weight += t[3];
        }
    if (weight <= 0)
        return 0;
    for (int c = 0; c < 3; c++)
        rgb[c] /= weight * 255;
    return weight / (255.0f * (float)n);
}

static float luminance(const float c[3]) { return c[0] * 0.3f + c[1] * 0.59f + c[2] * 0.11f; }

// Brightness of the four quarters of a face around its mean: 0 darker, 1 even, 2 lighter, 3 lightest.
static int detail(const float quarter[4])
{
    float mean = (quarter[0] + quarter[1] + quarter[2] + quarter[3]) / 4;
    int bits = 0;
    for (int i = 0; i < 4; i++) {
        float v = mean > 0.004f ? (quarter[i] / mean - 1) / 0.15f : 0;
        bits |= (v < -0.5f ? 0 : v < 0.5f ? 1 : v < 1.5f ? 2 : 3) << (i * 2);
    }
    return bits;
}

static int octahedral(float x, float y, float z)
{
    float n = fabsf(x) + fabsf(y) + fabsf(z);
    if (n < 1e-4f) {
        y = n = 1;
        x = z = 0;
    }
    x /= n;
    z /= n;
    if (y < 0) {
        float ox = x;
        x = (1 - fabsf(z)) * (x < 0 ? -1.f : 1.f);
        z = (1 - fabsf(ox)) * (z < 0 ? -1.f : 1.f);
    }
    return (int)((x * 0.5f + 0.5f) * 31 + 0.5f) | (int)((z * 0.5f + 0.5f) * 31 + 0.5f) << 5;
}

typedef struct {
    float min[3], max[3], cross[3], area;
    float uv[4], mask[4]; // extent on the atlas, and of the side mask
    float tint[3], sky;
    int page, maskPage;
} Quad;

static int read_quad(Quad *q, const HvMesh *m, int first)
{
    for (int c = 0; c < 3; c++) {
        q->min[c] = 1e9f;
        q->max[c] = -1e9f;
        q->tint[c] = 0;
    }
    q->uv[0] = q->uv[1] = q->mask[0] = q->mask[1] = 1e9f;
    q->uv[2] = q->uv[3] = q->mask[2] = q->mask[3] = -1e9f;
    q->sky = 0;
    const HvVertex *v[6];
    for (int i = 0; i < 6; i++) {
        uint32_t index = m->indices[first + i];
        if (index >= (uint32_t)m->vertexCount)
            return 0;
        v[i] = m->vertices + index;
        for (int c = 0; c < 3; c++) {
            float p = v[i]->position[c] / 512.0f;
            q->min[c] = fminf(q->min[c], p);
            q->max[c] = fmaxf(q->max[c], p);
            q->tint[c] += (float)(v[i]->tint >> (c * 8) & 255) / (255 * 6);
        }
        q->sky += (float)(v[i]->light >> 24) / (255 * 6);
        for (int c = 0; c < 2; c++) {
            q->uv[c] = fminf(q->uv[c], v[i]->uv[c] & 32767);
            q->uv[c + 2] = fmaxf(q->uv[c + 2], v[i]->uv[c] & 32767);
            q->mask[c] = fminf(q->mask[c], v[i]->uv[c + 2] & 32767);
            q->mask[c + 2] = fmaxf(q->mask[c + 2], v[i]->uv[c + 2] & 32767);
        }
    }
    float a[3], b[3];
    for (int c = 0; c < 3; c++) {
        a[c] = (v[1]->position[c] - v[0]->position[c]) / 512.0f;
        b[c] = (v[2]->position[c] - v[0]->position[c]) / 512.0f;
    }
    for (int c = 0; c < 3; c++)
        q->cross[c] = a[(c + 1) % 3] * b[(c + 2) % 3] - a[(c + 2) % 3] * b[(c + 1) % 3];
    q->area = sqrtf(q->cross[0] * q->cross[0] + q->cross[1] * q->cross[1] + q->cross[2] * q->cross[2]);
    q->page = (int)(v[0]->flags >> 2 & 15);
    q->maskPage = (int)(v[0]->flags >> 6 & 15);
    return q->area > 1e-4f;
}

static void normal_of(uint32_t packed, float n[3])
{
    for (int c = 0; c < 3; c++)
        n[c] = (float)(packed >> (c * 8) & 255) / 127.5f - 1;
}

static int main_direction(const float n[3])
{
    int axis = fabsf(n[1]) >= fabsf(n[0]) && fabsf(n[1]) >= fabsf(n[2]) ? 1 : fabsf(n[0]) > fabsf(n[2]) ? 0 : 2;
    return axis * 2 + (n[axis] > 0);
}

// Hytale colors the texture of a block, or lays a colored mask over it (the grass on dirt).
static float surface(const HvAtlas *atlas, const Quad *q, float u0, float v0, float u1, float v1, float rgb[3])
{
    float du = q->uv[2] - q->uv[0], dv = q->uv[3] - q->uv[1];
    float share = sample(atlas, q->page, q->uv[0] + du * u0, q->uv[1] + dv * v0, q->uv[0] + du * u1, q->uv[1] + dv * v1, rgb);
    if (q->mask[2] <= 0) {
        for (int c = 0; c < 3; c++)
            rgb[c] *= q->tint[c];
        return share;
    }
    float mask[3];
    du = q->mask[2] - q->mask[0];
    dv = q->mask[3] - q->mask[1];
    float over = sample(atlas, q->maskPage, q->mask[0] + du * u0, q->mask[1] + dv * v0, q->mask[0] + du * u1,
                        q->mask[1] + dv * v1, mask);
    for (int c = 0; c < 3; c++)
        rgb[c] = rgb[c] * (1 - over) + mask[c] * q->tint[c] * over;
    return share;
}

enum { CELLS = HV_SIDE * HV_SIDE * HV_SIDE };
static int cell(int x, int y, int z) { return x | y << 5 | z << 10; }

// Leaves deep inside a crown are never seen; the others point away from their mass.
static void add_leaves(List *out, const Sum *leaf, const uint8_t *solid)
{
    for (int i = 0; i < CELLS; i++) {
        if (leaf[i].weight <= 0)
            continue;
        int p[3] = {i & 31, i >> 5 & 31, i >> 10}, open = 0;
        for (int k = 0; k < 6 && !open; k++) {
            int n[3] = {p[0], p[1], p[2]};
            n[k / 2] += k & 1 ? 1 : -1;
            int outside = n[k / 2] < 0 || n[k / 2] > 31, j = outside ? 0 : cell(n[0], n[1], n[2]);
            open = outside || (leaf[j].weight <= 0 && !solid[j]);
        }
        if (!open)
            continue;
        float d[3] = {0};
        for (int z = -2; z <= 2; z++)
            for (int y = -2; y <= 2; y++)
                for (int x = -2; x <= 2; x++) {
                    int a = p[0] + x, b = p[1] + y, c = p[2] + z;
                    if ((a | b | c) & ~31 || leaf[cell(a, b, c)].weight <= 0)
                        continue;
                    d[0] -= (float)x;
                    d[1] -= (float)y;
                    d[2] -= (float)z;
                }
        const Sum *s = &leaf[i];
        float rgb[3] = {s->r / s->weight, s->g / s->weight, s->b / s->weight};
        push(out, p[0], p[1], p[2], HV_LEAF, s->sky / s->weight, octahedral(d[0], d[1] + 2, d[2]), rgb,
             (int)(fminf(s->weight, 1) * 255));
    }
}

static void accumulate(Sum *s, const float rgb[3], float sky, float weight)
{
    s->r += rgb[0] * weight;
    s->g += rgb[1] * weight;
    s->b += rgb[2] * weight;
    s->sky += sky * weight;
    s->weight += weight;
}

int hv_chunk(HvNode *out, const HvMesh mesh[HV_MESHES], const HvAtlas *atlas)
{
    List list = {0};
    uint8_t *solid = calloc(CELLS, 1);
    Sum *leaf = calloc(CELLS, sizeof *leaf), *model = calloc((size_t)CELLS * 6, sizeof *model);
    Sum *plant = calloc(CELLS, sizeof *plant);
    if (!solid || !leaf || !model || !plant) {
        free(plant);
        free(solid);
        free(leaf);
        free(model);
        return 0;
    }
    for (int kind = 0; kind < HV_MESHES; kind++) {
        const HvMesh *m = &mesh[kind];
        for (int i = 0; m->indices && i + 6 <= m->indexCount; i += 6) {
            Quad q;
            float n[3], rgb[3];
            if (!read_quad(&q, m, i))
                continue;
            const HvVertex *v = &m->vertices[m->indices[i]];
            normal_of(v->normal, n);
            int face = main_direction(n), axis = face / 2, effect = (int)(v->tint >> 24 & 31);
            if (kind == HV_MESH_BLOCKS || (kind == HV_MESH_FLUIDS && effect >= 18)) {
                // A whole face of a block; the block is behind it.
                int p[3];
                for (int c = 0; c < 3; c++)
                    p[c] = (int)floorf((q.min[c] + q.max[c]) / 2 + (c == axis ? (face & 1 ? -0.5f : 0.5f) : 0));
                if ((p[0] | p[1] | p[2]) & ~31)
                    continue;
                if (kind == HV_MESH_FLUIDS) {
                    if (face != HV_YP)
                        continue;
                    if (surface(atlas, &q, 0, 0, 1, 1, rgb) > 0)
                        push(&list, p[0], p[1], p[2], HV_WATER, q.sky, effect, rgb, 255);
                    continue;
                }
                float quarter[4], sum[3] = {0};
                for (int k = 0; k < 4; k++) {
                    surface(atlas, &q, (k & 1) * 0.5f, (k >> 1) * 0.5f, (k & 1) * 0.5f + 0.5f, (k >> 1) * 0.5f + 0.5f, rgb);
                    quarter[k] = luminance(rgb);
                    for (int c = 0; c < 3; c++)
                        sum[c] += rgb[c] / 4;
                }
                solid[cell(p[0], p[1], p[2])] = 1;
                push(&list, p[0], p[1], p[2], face, q.sky, 0, sum, detail(quarter));
                continue;
            }
            // Models tell their block.
            int c = v->block & 0x7fff;
            float share = surface(atlas, &q, 0, 0, 1, 1, rgb);
            if (share <= 0)
                continue;
            if (kind == HV_MESH_MODELS && effect <= 15) // bending in the wind: plants, as one, or leaves
                accumulate(v->flags & 2 ? &plant[c] : &leaf[c], rgb, q.sky, share * fminf(q.area, 1));
            else if (kind == HV_MESH_MODELS)
                accumulate(&model[c * 6 + face], rgb, q.sky, share * q.area);
        }
    }
    // Other models become a cube with the faces that carry enough of their surface.
    for (int i = 0; mesh[HV_MESH_MODELS].indices && i < CELLS; i++)
        for (int k = 0; k < 6; k++) {
            const Sum *s = &model[i * 6 + k];
            if (s->weight < 0.4f)
                continue;
            float rgb[3] = {s->r / s->weight, s->g / s->weight, s->b / s->weight};
            push(&list, i & 31, i >> 5 & 31, i >> 10, k, s->sky / s->weight, 1, rgb, 0x55);
        }
    // Plants are small tufts, that fade away with the distance.
    for (int i = 0; mesh[HV_MESH_MODELS].indices && i < CELLS; i++) {
        Sum *s = &plant[i];
        if (s->weight < 0.25f || leaf[i].weight > 0 || solid[i])
            continue;
        float size = fminf(s->weight * 0.3f, 0.3f) / s->weight;
        leaf[i] = (Sum){s->r * size, s->g * size, s->b * size, s->sky * size, s->weight * size};
    }
    free(plant);
    if (mesh[HV_MESH_MODELS].indices)
        add_leaves(&list, leaf, solid);
    free(solid);
    free(leaf);
    free(model);
    return finish(out, &list);
}

int hv_merge(HvNode *out, const HvNode *old, const HvNode *fresh, int mesh)
{
    List list = {0};
    list.capacity = old->total + fresh->total + 1;
    list.list = malloc((size_t)list.capacity * sizeof *list.list);
    if (!list.list)
        return 0;
    for (int i = 0; i < old->total; i++) {
        const HvSurfel *s = &old->surfels[i];
        int kind = hv_kind(s);
        int from = kind == HV_WATER ? HV_MESH_FLUIDS : kind == HV_LEAF || s->place >> 22 ? HV_MESH_MODELS : HV_MESH_BLOCKS;
        if (from != mesh)
            list.list[list.count++] = *s;
    }
    memcpy(list.list + list.count, fresh->surfels, (size_t)fresh->total * sizeof *list.list);
    list.count += fresh->total;
    return finish(out, &list);
}

// Which blocks of the 64^3 area are filled: known at every face, and the same on both sides of
// any boundary without a face. Never across parts: one that was not seen yet has unknown faces.
enum { WIDE = 64, WIDE_CELLS = WIDE * WIDE * WIDE, UNKNOWN = 0, AIR = 1, SOLID = 2 };

static void fill(uint8_t *state, const uint8_t *faces, int *queue)
{
    int head = 0, tail = 0;
    static const int step[6] = {-1, 1, -WIDE, WIDE, -WIDE * WIDE, WIDE * WIDE};
    for (int i = 0; i < WIDE_CELLS; i++)
        if (state[i])
            queue[tail++] = i;
    while (head < tail) {
        int i = queue[head++];
        int p[3] = {i & 63, i >> 6 & 63, i >> 12};
        for (int k = 0; k < 6; k++) {
            if ((p[k / 2] & 31) == (k & 1 ? 31 : 0))
                continue;
            int n = i + step[k];
            if (state[n] || faces[i] >> k & 1 || faces[n] >> (k ^ 1) & 1)
                continue;
            state[n] = state[i];
            queue[tail++] = n;
        }
    }
}

int hv_parent(HvNode *out, const HvNode *const part[8])
{
    List list = {0};
    uint8_t *state = calloc(WIDE_CELLS, 1), *faces = calloc(WIDE_CELLS, 1);
    int *queue = malloc(WIDE_CELLS * sizeof *queue);
    // Per coarse voxel: six faces with four quarters each, leaves, water.
    Sum(*sum)[6][4] = calloc(CELLS, sizeof *sum);
    Sum *leaf = calloc(CELLS, sizeof *leaf), *water = calloc(CELLS, sizeof *water);
    uint8_t *solid = calloc(CELLS, 1), *border = calloc(CELLS, 1);
    int *waterEffect = calloc(CELLS, sizeof *waterEffect), ok = 0;
    if (!state || !faces || !queue || !sum || !leaf || !water || !solid || !border || !waterEffect)
        goto done;
    static const int step[6] = {-1, 1, -WIDE, WIDE, -WIDE * WIDE, WIDE * WIDE};
    for (int k = 0; k < 8; k++) {
        const HvNode *n = part[k];
        for (int i = 0; n && i < n->total; i++) {
            const HvSurfel *s = &n->surfels[i];
            int p[3] = {hv_x(s) + (k & 1) * 32, hv_y(s) + (k >> 1 & 1) * 32, hv_z(s) + (k >> 2) * 32}, kind = hv_kind(s);
            int at = p[0] | p[1] << 6 | p[2] << 12, coarse = cell(p[0] / 2, p[1] / 2, p[2] / 2);
            float rgb[3] = {(s->color & 255) / 255.f, (s->color >> 8 & 255) / 255.f, (s->color >> 16 & 255) / 255.f};
            float sky = (s->place >> 18 & 15) / 15.f;
            if (kind == HV_LEAF) {
                accumulate(&leaf[coarse], rgb, sky, (s->color >> 24) / 255.f);
                continue;
            }
            if (kind == HV_WATER) {
                accumulate(&water[coarse], rgb, sky, 1);
                waterEffect[coarse] = (int)(s->place >> 22);
                continue;
            }
            state[at] = SOLID;
            faces[at] |= (uint8_t)(1 << kind);
            int axis = kind / 2, u = axis == 0 ? 2 : 0, v = axis == 1 ? 2 : 1;
            accumulate(&sum[coarse][kind][(p[u] & 1) | (p[v] & 1) << 1], rgb, sky, 1);
            border[coarse] |= (uint8_t)(1 << kind);
        }
    }
    // In front of a face there is air, unless something else is known there.
    for (int i = 0; i < WIDE_CELLS; i++)
        for (int k = 0; faces[i] && k < 6; k++) {
            int p[3] = {i & 63, i >> 6 & 63, i >> 12};
            if (faces[i] >> k & 1 && p[k / 2] != (k & 1 ? 63 : 0) && state[i + step[k]] == UNKNOWN)
                state[i + step[k]] = AIR;
        }
    fill(state, faces, queue);
    for (int i = 0; i < CELLS; i++) {
        int x = (i & 31) * 2, y = (i >> 5 & 31) * 2, z = (i >> 10) * 2, n = 0, rests = 0;
        for (int k = 0; k < 8; k++) {
            int at = (x + (k & 1)) | (y + (k >> 1 & 1)) << 6 | (z + (k >> 2)) << 12;
            n += state[at] == SOLID;
            rests |= state[at] == SOLID && !(k & 2) && !(faces[at] >> HV_YN & 1);
        }
        // Ground that starts at the bottom of this node cannot be left to the one below, which
        // may have no surface of its own.
        solid[i] = n >= 4 || (rests && (y == 0 || (y == 32 && !part[(x >> 5) | (z >> 5) << 2])));
    }
    for (int i = 0; i < CELLS; i++) {
        int p[3] = {i & 31, i >> 5 & 31, i >> 10};
        for (int k = 0; solid[i] && k < 6; k++) {
            int side = p[k / 2] + (k & 1 ? 1 : -1), child = p[0] >> 4 | p[1] >> 4 << 1 | p[2] >> 4 << 2;
            // Next to a part that is not known, only directions that were really seen.
            int outside = side < 0 || side > 31 || (side >> 4 != p[k / 2] >> 4 && !part[child ^ 1 << (k / 2)]);
            int next = i + (k & 1 ? 1 : -1) * (1 << (k / 2 * 5));
            if (outside ? !(border[i] >> k & 1) : solid[next])
                continue;
            Sum total = {0}, any = {0};
            float quarter[4];
            for (int q = 0; q < 4; q++) {
                Sum s = sum[i][k][q];
                if (!outside) {
                    const Sum *o = &sum[next][k][q];
                    s.r += o->r, s.g += o->g, s.b += o->b, s.sky += o->sky, s.weight += o->weight;
                }
                quarter[q] = -1;
                if (s.weight > 0) {
                    float rgb[3] = {s.r / s.weight, s.g / s.weight, s.b / s.weight};
                    quarter[q] = luminance(rgb);
                }
                total.r += s.r, total.g += s.g, total.b += s.b, total.sky += s.sky, total.weight += s.weight;
            }
            for (int d = 0; total.weight <= 0 && d < 24; d++)
                for (int o = 0; o < (outside ? 1 : 2); o++) {
                    const Sum *s = &sum[o ? next : i][d / 4][d % 4];
                    any.r += s->r, any.g += s->g, any.b += s->b, any.sky += s->sky, any.weight += s->weight;
                }
            if (total.weight <= 0)
                total = any;
            if (total.weight <= 0)
                continue;
            float rgb[3] = {total.r / total.weight, total.g / total.weight, total.b / total.weight};
            for (int q = 0; q < 4; q++)
                if (quarter[q] < 0)
                    quarter[q] = luminance(rgb);
            push(&list, p[0], p[1], p[2], k, total.sky / total.weight, 0, rgb, detail(quarter));
        }
        if (water[i].weight >= 2) {
            const Sum *s = &water[i];
            float rgb[3] = {s->r / s->weight, s->g / s->weight, s->b / s->weight};
            push(&list, p[0], p[1], p[2], HV_WATER, s->sky / s->weight, waterEffect[i], rgb, 255);
        }
        // Coverage from here on is the share of the voxel's surface: four of its blocks fill it.
        if (leaf[i].weight > 0) {
            float full = fminf(leaf[i].weight / 4, 1) / leaf[i].weight;
            leaf[i].r *= full, leaf[i].g *= full, leaf[i].b *= full, leaf[i].sky *= full, leaf[i].weight *= full;
            if (leaf[i].weight < 0.2f)
                leaf[i].weight = 0;
        }
    }
    add_leaves(&list, leaf, solid);
    ok = finish(out, &list);
    list.list = NULL;
done:
    if (!ok)
        free(list.list);
    free(state);
    free(faces);
    free(queue);
    free(sum);
    free(leaf);
    free(water);
    free(solid);
    free(border);
    free(waterEffect);
    return ok;
}
