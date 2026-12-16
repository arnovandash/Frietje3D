// 20.12 fixed-point math. 1.0 == 4096. No floats anywhere in the runtime.
#ifndef F3D_FX32_H
#define F3D_FX32_H

#include "f3d_types.h"

typedef int32_t fx32;

#define FX_SHIFT 12
#define FX_ONE ((fx32)1 << FX_SHIFT)
#define FX_HALF (FX_ONE >> 1)

// Compile-time constant from a literal, e.g. FX(0.75). Evaluated by the
// compiler, so no float code reaches the binary.
#define FX(x) ((fx32)((x) * 4096.0 + ((x) >= 0 ? 0.5 : -0.5)))

// Binary angles: a full turn is 65536, so wrap-around is free in a u16.
typedef uint16_t f3d_angle;
#define F3D_ANGLE_FULL 65536
#define F3D_DEG(d) ((f3d_angle)((d) * 65536 / 360))

#define F3D_SIN_LUT_BITS 10
#define F3D_SIN_LUT_SIZE (1 << F3D_SIN_LUT_BITS)

static inline fx32 fx_from_int(int32_t i)
{
    return i * FX_ONE;
}

static inline int32_t fx_to_int(fx32 a)
{
    return a >> FX_SHIFT;
}

static inline fx32 fx_mul(fx32 a, fx32 b)
{
    return (fx32)(((int64_t)a * b) >> FX_SHIFT);
}

// Software 64-bit divide. Fine for setup code, keep it out of inner loops.
fx32 fx_div(fx32 a, fx32 b);

extern const int16_t f3d_sin_lut[F3D_SIN_LUT_SIZE];

// sin/cos from the DTCM lookup table. Result is 20.12 in [-4096, 4096].
static inline fx32 fx_sin(f3d_angle angle)
{
    return f3d_sin_lut[angle >> (16 - F3D_SIN_LUT_BITS)];
}

static inline fx32 fx_cos(f3d_angle angle)
{
    return f3d_sin_lut[(uint16_t)(angle + 0x4000) >> (16 - F3D_SIN_LUT_BITS)];
}

#endif // F3D_FX32_H
