#pragma once

#include <d3d9.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    float eye[3], axis[3][3], tanX, tanY;
    int x, y, width, height, time;
} smokeView_t;

// Main thread. Only the server's configstrings select a style.
int Smoke_Configure(const char *policy, int divisor, int reset);
int Smoke_Spawn(const float *origin, int time);
void Smoke_Status(char *text, unsigned size);

// Render thread. All engine data is borrowed for this call only.
void Smoke_Draw(IDirect3DDevice9 *device, IDirect3DSurface9 *scene,
                IDirect3DBaseTexture9 *depth, const smokeView_t *view);
void Smoke_DeviceLost(void);

#ifdef __cplusplus
}
#endif
