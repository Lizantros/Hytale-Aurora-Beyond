// Horizons: the terrain known in one world slot, as a tree of nodes six levels deep. A worker
// thread turns captured meshes into nodes, builds the coarser ones and keeps them on disk.
#pragma once
#include "horizon_voxels.h"

enum { HW_LEVELS = 6, HW_TOP = HW_LEVELS - 1, HW_CANDIDATES = 8 }; // the coarsest node covers 1,024 blocks

typedef struct HwNode {
    int level, x, y, z; // position in nodes of this level
    HvNode data;
    uint32_t columns[HV_SIDE]; // rows of z: where something has been seen from above
    uint8_t childMask;         // children with surfels, whether they are in memory or not
    uint8_t queued;            // worker: waits to be rebuilt
    struct HwNode *parent, *child[8];
    struct HwNode *hashNext, *next, *previous; // the list of its level
    // Render thread, under the lock.
    int gpuAt, gpuSize; // surfels in the pool; size 0 when not there
    int gpuCount[HV_KINDS], gpuStale, gpuUsed;
} HwNode;

typedef struct {
    int x, y, z, kind; // chunk, HV_MESH_*
    HvMesh mesh;       // must stay valid until *pending drops
    int *pending;      // decremented when done
} HwJob;

typedef struct {
    int at, size;
} HwRange;

// `candidates` are folders of worlds this may be one of; hw_match tells which, or -1.
void hw_start(const char *directory, int fresh, char (*candidate)[4200], int candidates, void (*log)(const char *, ...));
int hw_match(void);
const char *hw_path(void);
void hw_stop(int discard); // saves everything, or deletes the folder
void hw_focus(float x, float z, int nativeRadius, int farRadius, int base);
void hw_submit(const HwJob *job);
void hw_atlas(HvAtlas atlas); // takes the texels
int hw_busy(void);
int hw_flush(double seconds); // waits for the queue; for tests

// Between the two, nodes do not change.
int hw_try_lock(void);
void hw_lock(void);
void hw_unlock(void);
HwNode *hw_nodes(int level);
int hw_released(HwRange *out, int capacity); // pool ranges of nodes that are gone
