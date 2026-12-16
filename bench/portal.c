#include <nds.h>

#include "f3d_frustum.h"
#include "portal.h"

#define PORTAL_NEAR FX(0.1)
#define FOCAL 166 // pixels, 60 degrees over 192 lines

F3D_HOT_CODE F3D_ARM_CODE bool portal_clip(const fx32 view[12], const f3d_vec3 corner[4],
                                          portal_rect *window)
{
    f3d_vec3 in[4], out[8];
    for (int i = 0; i < 4; i++)
        in[i] = f3d_mat43_point(view, corner[i]);

    // Cut by the near plane (the view looks along -Z).
    int n = 0;
    for (int i = 0; i < 4; i++) {
        f3d_vec3 a = in[i], b = in[(i + 1) & 3];
        fx32 da = -a.z - PORTAL_NEAR, db = -b.z - PORTAL_NEAR;
        if (da >= 0)
            out[n++] = a;
        if ((da >= 0) != (db >= 0)) {
            fx32 t = divf32(da, da - db);
            out[n++] = (f3d_vec3){ a.x + fx_mul(b.x - a.x, t), a.y + fx_mul(b.y - a.y, t),
                                   -PORTAL_NEAR };
        }
    }
    if (n == 0)
        return false;

    portal_rect r = { INT32_MAX, INT32_MAX, INT32_MIN, INT32_MIN };
    for (int i = 0; i < n; i++) {
        fx32 scale = divf32(FOCAL * FX_ONE, -out[i].z);
        int32_t x = 128 + (int32_t)(((int64_t)out[i].x * scale) >> (2 * FX_SHIFT));
        int32_t y = 96 - (int32_t)(((int64_t)out[i].y * scale) >> (2 * FX_SHIFT));
        if (x < r.x0) r.x0 = x;
        if (x > r.x1) r.x1 = x;
        if (y < r.y0) r.y0 = y;
        if (y > r.y1) r.y1 = y;
    }
    if (r.x0 > window->x0) window->x0 = r.x0;
    if (r.y0 > window->y0) window->y0 = r.y0;
    if (r.x1 + 1 < window->x1) window->x1 = r.x1 + 1;
    if (r.y1 + 1 < window->y1) window->y1 = r.y1 + 1;
    return window->x0 < window->x1 && window->y0 < window->y1;
}
