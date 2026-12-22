// Horizons: turns the terrain meshes Hytale draws into small colored surfaces ("surfels"), and
// groups them for greater distances. Plain C without OpenGL, meant for a worker thread.
#ifndef HORIZON_VOXELS_H
#define HORIZON_VOXELS_H
#include <stdint.h>

enum { HV_SIDE = 32 }; // voxels along a node, at every level

// What a surfel is. The first six are cube faces, in this order.
enum { HV_XN, HV_XP, HV_YN, HV_YP, HV_ZN, HV_ZP, HV_LEAF, HV_WATER, HV_KINDS };

typedef struct {
    uint32_t place; // x 5, y 5, z 5, kind 3, sky light 4, then 10 bits: the octahedral normal of
                    // leaves, or for faces 1 when they come from a model rather than a block
    uint32_t color; // r 8, g 8, b 8, detail 8 (faces: 4 x 2 bits of brightness; leaves: coverage)
} HvSurfel;

typedef struct {
    HvSurfel *surfels; // sorted by kind
    int count[HV_KINDS], total;
} HvNode;

// The block textures at a quarter of their size: mean color of the visible texels, share of them.
typedef struct {
    uint8_t *texels;
    int width, height, pages;
} HvAtlas;

typedef struct {
    int16_t position[3], block;
    uint16_t uv[4];
    uint32_t normal, tint, light, flags;
} HvVertex; // Hytale's terrain vertex

enum { HV_MESH_BLOCKS, HV_MESH_MODELS, HV_MESH_FLUIDS, HV_MESHES };

int hv_atlas(HvAtlas *atlas, const uint8_t *rgba, int width, int height, int pages);
// One 32 block chunk out of its meshes; absent ones are NULL.
typedef struct {
    const HvVertex *vertices;
    const uint32_t *indices;
    int vertexCount, indexCount;
} HvMesh;
int hv_chunk(HvNode *out, const HvMesh mesh[HV_MESHES], const HvAtlas *atlas);
// The node with the part that comes from one kind of mesh replaced.
int hv_merge(HvNode *out, const HvNode *old, const HvNode *fresh, int mesh);
// The node twice as coarse, out of its eight parts (x + 2y + 4z), some of them NULL.
int hv_parent(HvNode *out, const HvNode *const part[8]);
void hv_free(HvNode *node);

static inline int hv_x(const HvSurfel *s) { return s->place & 31; }
static inline int hv_y(const HvSurfel *s) { return s->place >> 5 & 31; }
static inline int hv_z(const HvSurfel *s) { return s->place >> 10 & 31; }
static inline int hv_kind(const HvSurfel *s) { return s->place >> 15 & 7; }
#endif
