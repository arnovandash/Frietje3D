// Frietje3D hardware benchmark: shared helpers.
//
// Every test adds lines "id value unit" to one result list. The list is shown
// on the touch screen, written to the SD card and sent to the debug port.
#ifndef BENCH_H
#define BENCH_H

#include <stdbool.h>
#include <stdint.h>

#include <nds.h>

#include "f3d_backend.h"

#define BUS_HZ 33513982u // timer clock, half the ARM9 clock

// Free-running bus clock counter (timers 0 and 1). Wraps after 128 s.
void timer_start(void);
static inline __attribute__((always_inline)) uint32_t now(void)
{
    uint32_t hi, lo;
    do {
        hi = TIMER_DATA(1);
        lo = TIMER_DATA(0);
    } while (hi != TIMER_DATA(1));
    return (hi << 16) | lo;
}

// --- results (ids: at most 19 characters, never renamed once released) ---
void put_text(const char *id, const char *text);
void put_int(const char *id, int32_t value, const char *unit);
void put_us(const char *id, uint32_t ticks, uint32_t calls); // mean per call
void put_rate(const char *id, uint32_t bytes, uint32_t ticks); // MB/s
void put_pct(const char *id, uint32_t part, uint32_t whole);
uint32_t ticks_to_us(uint32_t ticks);

// Short plain answers for the first results page.
void summary(const char *format, ...) __attribute__((format(printf, 1, 2)));

// --- frames ---
extern volatile uint32_t vblanks;
void wait_vblanks(int count);

// Sticky error bits of the last frames, cleared by reading.
#define GX_UNDERFLOW (1u << 12) // a line was not finished in time
#define GX_OVERFLOW (1u << 13)  // polygons or vertices were dropped
uint32_t gx_errors(void);

// --- scratch memory, cache-line aligned, not cleared between tests ---
#define SCRATCH_BYTES (256 * 1024)
extern uint8_t scratch[SCRATCH_BYTES];
extern uint8_t scratch2[SCRATCH_BYTES / 2];

// --- tests ---
void test_cpu(void);
void test_memory(void);
void test_feed(void);
void test_scenes(void);
void test_boxtest(void);
void test_limits(void);
void test_fill(void);
void test_colour(void);
void test_textures(void);
void test_loading(void);
void test_slot2(void);
void test_card(void);

extern bool card_ok;

// Kernels shared by the CPU and the DMA overlap tests.
typedef void (*bench_fn)(void);
extern const bench_fn work_tcm, work_cached, work_miss, work_engine, work_ram_code;
void work_init(void);

#endif // BENCH_H
