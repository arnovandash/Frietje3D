// Prototype of run-time portal clipping, only to measure its cost.
#ifndef PORTAL_H
#define PORTAL_H

#include <stdbool.h>

#include "camera.h"

typedef struct {
    int32_t x0, y0, x1, y1; // pixels, half open
} portal_rect;

// Project a four-corner portal and shrink `window` to what can be seen
// through it. False when nothing is left.
bool portal_clip(const fx32 view[12], const f3d_vec3 corner[4], portal_rect *window);

#endif // PORTAL_H
