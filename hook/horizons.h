#pragma once
// All calls run on the render thread. The world slot is explicit because the
// OpenGL interposer has no reliable server or dimension identifier.
typedef void (*HzProc)(void);
void hz_setup(HzProc (*get)(const char *), char *(*read)(const char *, size_t *), void (*log)(const char *, ...),
              const char *directory);
void hz_select(int slot);
void hz_capture(unsigned program, int capture, int origin, int frame, const float *scene);
unsigned hz_render(int frame, const float *scene, int depthUnit, int nearRadius, int farRadius);
