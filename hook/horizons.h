#pragma once
// All calls run on the render thread. The world slot is explicit because the
// OpenGL interposer has no reliable server or dimension identifier.
// Image units 0 and 1 belong to the game's order-independent transparency, 3, 6 and 7 to the
// voxel grid. Unit 4 is rebound by the GI history before every use.
#define HZ_IMAGE_UNIT 4
#define HZ_SECTORS 32 // directions of hz_reach, as in AU_Horizons.glsl
typedef void (*HzProc)(void);
void hz_setup(HzProc (*get)(const char *), char *(*read)(const char *, size_t *), void (*log)(const char *, ...),
              const char *directory);
void hz_select(int slot);
void hz_capture(unsigned program, int capture, int origin, int frame, const float *scene);
unsigned hz_render(int frame, const float *scene, int depthUnit, int nearRadius, int farRadius);
int hz_compare(unsigned target, int frame, const float *scene, int w, int h, int nearRadius, int farRadius);
const float *hz_reach(void);
void hz_mask_sky(void);
