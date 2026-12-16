// Telemetry block. One instance lives in main RAM (symbol f3d_telemetry),
// where tests/verify_ipc.py reads it through the emulator IPC. Every field
// is a 32-bit little-endian word. Bump the version on any layout change.
#ifndef F3D_TELEMETRY_H
#define F3D_TELEMETRY_H

#include "f3d_types.h"

#define F3D_TELEMETRY_MAGIC 0x4C543346u // "F3TL" in memory order
#define F3D_TELEMETRY_VERSION 2u

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t frame;            // 30 Hz simulation ticks since boot
    uint32_t vblanks;          // 60 Hz VBlanks since boot
    uint32_t yaw;              // camera yaw, binary angle (65536 per turn)
    int32_t pitch;             // camera pitch, binary angle
    uint32_t cube_angle;       // cube rotation, binary angle
    uint32_t polys_submitted;  // from the baked mesh table
    uint32_t verts_submitted;
    uint32_t gx_polys;         // hardware count after clipping and culling
    uint32_t gx_verts;
    uint32_t dl_words;         // display-list words sent by DMA this frame
    uint32_t perm_used;        // arena usage in bytes
    uint32_t perm_capacity;
    uint32_t staging_used;
    uint32_t staging_capacity;
    uint32_t frame_peak;
    uint32_t frame_capacity;
    uint32_t arena_overflows;
    uint32_t keys;             // buttons held this tick (libnds KEY_* bits)
    uint32_t overruns;         // ticks that missed their 2-VBlank slot
    uint32_t polys_dropped;    // frames with full polygon or vertex memory
    uint32_t lines_late;       // frames with an unfinished line (real DS only)
} f3d_telemetry_block;

extern f3d_telemetry_block f3d_telemetry;

#endif // F3D_TELEMETRY_H
