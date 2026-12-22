#pragma once
#include <stddef.h>
#include "horizon_place.h"
// All calls run on the render thread.
#define HZ_SECTORS 32 // directions of hz_reach, as in AU_Horizons.glsl
typedef void (*HzProc)(void);
void hz_setup(HzProc (*get)(const char *), char *(*read)(const char *, size_t *), void (*log)(const char *, ...),
              const char *directory);
void hz_select(int mode);              // 0 off, 1 kept for this visit only, 2 a folder for each world
void hz_place(const HpPlace *place);   // where the player is; before anything of a frame is drawn
// A draw of a terrain mesh (HV_MESH_* of horizon_voxels.h) with its vertex array and program bound.
void hz_mesh(int frame, int kind, const float *scene, const float *model, unsigned atlas, int count, size_t offset);
unsigned hz_render(int frame, const float *scene, int depthUnit, int nearRadius, int farRadius);
int hz_compare(unsigned target, int frame, const float *scene, int w, int h, int nearRadius, int farRadius);
const float *hz_reach(void);
