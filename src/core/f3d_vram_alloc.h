// Fixed-capacity sorted coalescing block allocator for VRAM banks.
//
// Pure C11 with zero SDK dependencies and zero heap allocation. Tracks free
// byte spans inside a contiguous region [base, base + capacity).
#ifndef F3D_VRAM_ALLOC_H
#define F3D_VRAM_ALLOC_H

#include <stdbool.h>
#include <stdint.h>

#define F3D_VRAM_MAX_SPANS 64

typedef struct {
    uint32_t offset;
    uint32_t size;
} f3d_vram_span;

typedef struct {
    f3d_vram_span free_spans[F3D_VRAM_MAX_SPANS];
    uint32_t span_count;
    uint32_t base;
    uint32_t capacity;
    uint32_t used;
} f3d_vram_pool;

// Reset the pool to a single free span [base, base + capacity).
void f3d_vram_pool_init(f3d_vram_pool *pool, uint32_t base, uint32_t capacity);

// Allocate `size` bytes aligned to `align` (must be a non-zero power of two).
// Returns true and writes the allocated offset to `out_offset` on success.
bool f3d_vram_pool_alloc(f3d_vram_pool *pool, uint32_t size, uint32_t align, uint32_t *out_offset);

// Free a previously allocated block [offset, offset + size) and coalesce
// adjacent free spans. Returns false if the range is invalid or overlaps.
bool f3d_vram_pool_free(f3d_vram_pool *pool, uint32_t offset, uint32_t size);

uint32_t f3d_vram_pool_used(const f3d_vram_pool *pool);
uint32_t f3d_vram_pool_free_bytes(const f3d_vram_pool *pool);

// Size of the largest free span: the biggest block that can still be
// allocated (before alignment). Free bytes may lie in many small pieces.
uint32_t f3d_vram_pool_largest_free(const f3d_vram_pool *pool);

#endif // F3D_VRAM_ALLOC_H
