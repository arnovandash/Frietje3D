#include "f3d_fog.h"

bool f3d_fog_w_range(fx32 start, fx32 end, uint16_t *offset, uint8_t *shift, fx32 *real_end)
{
    if (start < 0 || end <= start || start >= FX(4096.0))
        return false;
    int32_t span = (end - start) >> 9; // depth units from first to last step
    // Nearest power of two to span / 32, in log terms: compare with 1.5 x.
    int s = 10;                         // step 1
    while (s > 0 && span * 2 > 3 * 32 * (0x400 >> s))
        s--;                            // step doubles while span/32 > 1.5 step
    *offset = (uint16_t)(start >> 9);
    *shift = (uint8_t)s;
    if (real_end != NULL)
        *real_end = ((fx32)*offset << 9) + ((fx32)(32 * (0x400 >> s)) << 9);
    return true;
}
