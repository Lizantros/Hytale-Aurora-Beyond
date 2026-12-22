#pragma once
#include <stddef.h>
// All calls run on the render thread. The world slot is explicit because the
// OpenGL interposer has no reliable server or dimension identifier.
#define HZ_SECTORS 32 // directions of hz_reach, as in AU_Horizons.glsl
typedef void (*HzProc)(void);
void hz_setup(HzProc (*get)(const char *), char *(*read)(const char *, size_t *), void (*log)(const char *, ...),
              const char *directory);
void hz_select(int slot);
// A draw of a terrain mesh (HV_MESH_* of horizon_voxels.h) with its vertex array and program bound.
void hz_mesh(int frame, int kind, const float *scene, const float *model, unsigned atlas, int count, size_t offset);
unsigned hz_render(int frame, const float *scene, int depthUnit, int nearRadius, int farRadius);
int hz_compare(unsigned target, int frame, const float *scene, int w, int h, int nearRadius, int farRadius);
const float *hz_reach(void);
