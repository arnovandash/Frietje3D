// Fog distances for the W buffer.
//
// With the W buffer the DS stores 8 depth units per world unit (W in 20.12,
// shifted right by 9), and fog has 32 steps of 0x400 >> shift depth units
// starting at `offset`. This turns a start and an end distance in world units
// into `offset` and `shift`. The step must be a power of two, so the end is
// rounded to a power of two (within a factor 1.5 of the span asked for);
// `real_end` tells what it is.
// Pure C11, no SDK.
#ifndef F3D_FOG_H
#define F3D_FOG_H

#include <stdbool.h>
#include <stdint.h>

#include "fx32.h"

// False (outputs untouched) if start is negative, end is not past start, or
// start is 4096 units or more (offset has 15 bits). Only for the W buffer:
// with the Z buffer depth is not linear in distance.
bool f3d_fog_w_range(fx32 start, fx32 end, uint16_t *offset, uint8_t *shift, fx32 *real_end);

#endif // F3D_FOG_H
