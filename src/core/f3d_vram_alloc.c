#include <stddef.h>

#include "f3d_vram_alloc.h"

void f3d_vram_pool_init(f3d_vram_pool *pool, uint32_t base, uint32_t capacity)
{
    pool->base = base;
    pool->capacity = capacity;
    pool->used = 0;
    if (capacity > 0) {
        pool->free_spans[0].offset = base;
        pool->free_spans[0].size = capacity;
        pool->span_count = 1;
    } else {
        pool->span_count = 0;
    }
}

bool f3d_vram_pool_alloc(f3d_vram_pool *pool, uint32_t size, uint32_t align, uint32_t *out_offset)
{
    if (pool == NULL || out_offset == NULL || size == 0 || align == 0 || (align & (align - 1u)) != 0)
        return false;

    uint32_t mask = align - 1u;
    for (uint32_t i = 0; i < pool->span_count; i++) {
        uint32_t span_off = pool->free_spans[i].offset;
        uint32_t span_size = pool->free_spans[i].size;
        uint32_t aligned = (span_off + mask) & ~mask;
        if (aligned < span_off) // overflow
            continue;
        uint32_t pad = aligned - span_off;
        if (pad > span_size || size > span_size - pad)
            continue;

        uint32_t tail = span_size - pad - size;
        if (pad > 0 && tail > 0) {
            if (pool->span_count >= F3D_VRAM_MAX_SPANS)
                continue;
            for (uint32_t j = pool->span_count; j > i + 1; j--)
                pool->free_spans[j] = pool->free_spans[j - 1];
            pool->free_spans[i].size = pad;
            pool->free_spans[i + 1].offset = aligned + size;
            pool->free_spans[i + 1].size = tail;
            pool->span_count++;
        } else if (pad > 0) {
            pool->free_spans[i].size = pad;
        } else if (tail > 0) {
            pool->free_spans[i].offset = aligned + size;
            pool->free_spans[i].size = tail;
        } else {
            for (uint32_t j = i; j + 1 < pool->span_count; j++)
                pool->free_spans[j] = pool->free_spans[j + 1];
            pool->span_count--;
        }

        pool->used += size;
        *out_offset = aligned;
        return true;
    }
    return false;
}

bool f3d_vram_pool_free(f3d_vram_pool *pool, uint32_t offset, uint32_t size)
{
    if (pool == NULL || size == 0 || size > pool->used)
        return false;
    if (offset < pool->base || offset > pool->base + pool->capacity)
        return false;
    uint32_t end = offset + size;
    if (end < offset || end > pool->base + pool->capacity)
        return false;

    uint32_t idx = 0;
    while (idx < pool->span_count && pool->free_spans[idx].offset < offset)
        idx++;

    bool merge_left = false;
    if (idx > 0) {
        uint32_t left_end = pool->free_spans[idx - 1].offset + pool->free_spans[idx - 1].size;
        if (left_end > offset)
            return false; // overlaps an existing free span
        merge_left = (left_end == offset);
    }

    bool merge_right = false;
    if (idx < pool->span_count) {
        if (end > pool->free_spans[idx].offset)
            return false; // overlaps an existing free span
        merge_right = (end == pool->free_spans[idx].offset);
    }

    if (merge_left && merge_right) {
        pool->free_spans[idx - 1].size += size + pool->free_spans[idx].size;
        for (uint32_t j = idx; j + 1 < pool->span_count; j++)
            pool->free_spans[j] = pool->free_spans[j + 1];
        pool->span_count--;
    } else if (merge_left) {
        pool->free_spans[idx - 1].size += size;
    } else if (merge_right) {
        pool->free_spans[idx].offset = offset;
        pool->free_spans[idx].size += size;
    } else {
        if (pool->span_count >= F3D_VRAM_MAX_SPANS)
            return false;
        for (uint32_t j = pool->span_count; j > idx; j--)
            pool->free_spans[j] = pool->free_spans[j - 1];
        pool->free_spans[idx].offset = offset;
        pool->free_spans[idx].size = size;
        pool->span_count++;
    }

    pool->used -= size;
    return true;
}

uint32_t f3d_vram_pool_used(const f3d_vram_pool *pool)
{
    return pool ? pool->used : 0;
}

uint32_t f3d_vram_pool_free_bytes(const f3d_vram_pool *pool)
{
    return pool ? (pool->capacity - pool->used) : 0;
}

uint32_t f3d_vram_pool_largest_free(const f3d_vram_pool *pool)
{
    uint32_t largest = 0;
    if (pool == NULL)
        return 0;
    for (uint32_t i = 0; i < pool->span_count; i++)
        if (pool->free_spans[i].size > largest)
            largest = pool->free_spans[i].size;
    return largest;
}
