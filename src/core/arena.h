// Fixed-capacity bump allocator. All engine memory comes from arenas that
// are carved out once at boot, so the frame loop never calls malloc.
#ifndef F3D_ARENA_H
#define F3D_ARENA_H

#include "f3d_types.h"

typedef struct {
    uint8_t *base;
    uint32_t capacity;
    uint32_t used;
    uint32_t peak;      // high-water mark, survives resets
    uint32_t overflows; // failed allocations, should stay 0
} f3d_arena;

void f3d_arena_init(f3d_arena *arena, void *memory, uint32_t capacity);

// align must be a power of two. Returns NULL (and counts an overflow)
// when the arena is full. Memory is not cleared.
void *f3d_arena_alloc(f3d_arena *arena, uint32_t size, uint32_t align);

// Drop everything. Used once per frame on the scratch arena.
static inline void f3d_arena_reset(f3d_arena *arena)
{
    arena->used = 0;
}

// Scoped use: remember a position and roll back to it later.
static inline uint32_t f3d_arena_mark(const f3d_arena *arena)
{
    return arena->used;
}

static inline void f3d_arena_release(f3d_arena *arena, uint32_t mark)
{
    if (mark <= arena->used)
        arena->used = mark;
}

#endif // F3D_ARENA_H
