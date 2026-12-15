#include "arena.h"

void f3d_arena_init(f3d_arena *arena, void *memory, uint32_t capacity)
{
    arena->base = memory;
    arena->capacity = capacity;
    arena->used = 0;
    arena->peak = 0;
    arena->overflows = 0;
}

F3D_HOT_CODE void *f3d_arena_alloc(f3d_arena *arena, uint32_t size, uint32_t align)
{
    // Align the real address, not the offset, so the result is correct
    // whatever the alignment of the backing memory.
    uintptr_t start = (uintptr_t)arena->base + arena->used;
    uintptr_t aligned = (start + (align - 1)) & ~(uintptr_t)(align - 1);
    uint32_t offset = (uint32_t)(aligned - (uintptr_t)arena->base);

    if (offset > arena->capacity || size > arena->capacity - offset) {
        arena->overflows++;
        return NULL;
    }

    arena->used = offset + size;
    if (arena->used > arena->peak)
        arena->peak = arena->used;
    return (void *)aligned;
}
