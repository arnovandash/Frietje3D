// Frietje3D hardware benchmark.
//
// Runs every test once, then shows the results. They are also appended to
// /f3d_bench/bench_NN.txt on the SD card after each test, so a hang loses
// only the test it hangs in. The touch screen names the test that is running.
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <fat.h>
#include <nds/arm9/dldi.h>

#include "bench.h"

#include "checker_f3dt.h"
#include "spheres_f3dm.h"

#ifndef BENCH_ID
#define BENCH_ID "unknown"
#endif

// bench_07 wrote 161 lines. Two slots are kept for the closing lines, so a
// full array can never lose "done"; dropped or cut ids are counted instead.
#define MAX_RESULTS 512
#define RESERVED_RESULTS 2
#define MAX_SUMMARY 18
#define ROWS 19

typedef struct {
    char id[32], value[24];
} result;

static result results[MAX_RESULTS];
static int result_count, saved_count, dropped_count, cut_count;
static char notes[MAX_SUMMARY][32];
static int note_count;

uint8_t scratch[SCRATCH_BYTES] F3D_ALIGNED(32);
uint8_t scratch2[SCRATCH_BYTES / 2] F3D_ALIGNED(32);
static uint8_t perm_memory[4096] F3D_ALIGNED(32);

volatile uint32_t vblanks;
bool card_ok;
static char report_path[40];

static void on_vblank(void)
{
    vblanks++;
}

void wait_vblanks(int count)
{
    uint32_t until = vblanks + (uint32_t)count;
    while ((int32_t)(vblanks - until) < 0)
        swiWaitForVBlank();
}

uint32_t gx_errors(void)
{
    uint16_t v = GFX_CONTROL;
    GFX_CONTROL = v; // writing the error bits back clears them
    return v & (GX_UNDERFLOW | GX_OVERFLOW);
}

void timer_start(void)
{
    TIMER_CR(0) = TIMER_CR(1) = 0;
    TIMER_DATA(0) = TIMER_DATA(1) = 0;
    TIMER_CR(1) = TIMER_ENABLE | TIMER_CASCADE;
    TIMER_CR(0) = TIMER_ENABLE | TIMER_DIV_1;
}

uint32_t ticks_to_us(uint32_t ticks)
{
    return (uint32_t)((uint64_t)ticks * 1000000u / BUS_HZ);
}

// Debug character port of no$gba and melonDS, unmapped on a console.
static void log_line(const char *text)
{
    volatile uint8_t *port = (volatile uint8_t *)0x04FFFA1C;
    while (*text)
        *port = (uint8_t)*text++;
    *port = '\n';
}

// ---------------------------------------------------------------- results

static void store(const char *id, const char *text, int limit)
{
    if (result_count >= limit) {
        dropped_count++;
        return;
    }
    result *r = &results[result_count++];
    if (strlcpy(r->id, id, sizeof(r->id)) >= sizeof(r->id))
        cut_count++;
    strlcpy(r->value, text, sizeof(r->value));
}

void put_text(const char *id, const char *text)
{
    char line[80];
    store(id, text, MAX_RESULTS - RESERVED_RESULTS);
    snprintf(line, sizeof(line), "BENCH|%s|%s", id, text);
    log_line(line);
}

void put_int(const char *id, int32_t value, const char *unit)
{
    char text[24];
    snprintf(text, sizeof(text), *unit ? "%ld %s" : "%ld", (long)value, unit);
    put_text(id, text);
}

static void put_hundredths(const char *id, uint64_t v, const char *unit)
{
    char text[24];
    snprintf(text, sizeof(text), "%lu.%02lu %s", (unsigned long)(v / 100),
              (unsigned long)(v % 100), unit);
    put_text(id, text);
}

void put_us(const char *id, uint32_t ticks, uint32_t calls)
{
    put_hundredths(id, (uint64_t)ticks * 100000000u / ((uint64_t)BUS_HZ * calls), "us");
}

void put_rate(const char *id, uint32_t bytes, uint32_t ticks)
{
    put_hundredths(id, (uint64_t)bytes * BUS_HZ / (ticks ? ticks : 1) * 100 / 1000000, "MB/s");
}

void put_pct(const char *id, uint32_t part, uint32_t whole)
{
    put_int(id, whole ? (int32_t)((uint64_t)part * 100 / whole) : 0, "%");
}

void summary(const char *format, ...)
{
    if (note_count >= MAX_SUMMARY)
        return;
    va_list args;
    va_start(args, format);
    vsnprintf(notes[note_count++], sizeof(notes[0]), format, args);
    va_end(args);
}

// ------------------------------------------------------------------- card

static void report_open(void)
{
    card_ok = fatInitDefault();
    if (!card_ok)
        return;
    mkdir("fat:/f3d_bench", 0777);
    for (int i = 1; i < 100; i++) {
        sprintf(report_path, "fat:/f3d_bench/bench_%02d.txt", i);
        if (access(report_path, F_OK) != 0)
            break;
    }
}

static void report_append(const char *heading)
{
    if (!card_ok)
        return;
    FILE *f = fopen(report_path, "a");
    if (f == NULL) {
        card_ok = false;
        return;
    }
    if (heading != NULL)
        fprintf(f, "# %s\n", heading);
    for (; saved_count < result_count; saved_count++)
        fprintf(f, "%-20s %s\n", results[saved_count].id, results[saved_count].value);
    if (fclose(f) != 0)
        card_ok = false;
}

// ----------------------------------------------------------------- screen

static void show_page(int page, int pages)
{
    consoleClear();
    printf("\x1b[0;0HF3D bench %-15s%d/%d", BENCH_ID, page + 1, pages);
    if (page == 0) {
        for (int i = 0; i < note_count; i++)
            printf("\x1b[%d;0H%s", 2 + i, notes[i]);
    } else {
        for (int i = 0; i < ROWS; i++) {
            int n = (page - 1) * ROWS + i;
            if (n < result_count)
                printf("\x1b[%d;0H%-19s%.13s", 2 + i, results[n].id, results[n].value);
        }
    }
    if (card_ok)
        printf("\x1b[22;0HSaved %s", report_path + 5);
    else
        printf("\x1b[22;0HNOT SAVED: photograph all pages");
    printf("\x1b[23;0HLeft/Right: pages");
}

static const struct {
    const char *name;
    void (*run)(void);
} tests[] = {
    { "maths and caches", test_cpu },
    { "memory", test_memory },
    { "feeding the 3D hardware", test_feed },
    { "engine scenes", test_scenes },
    { "box test", test_boxtest },
    { "polygon limits", test_limits },
    { "fill rate", test_fill },
    { "clipped colours", test_colour },
    { "textures", test_textures },
    { "loading and scene change", test_loading },
    { "SD card", test_card },
    { "Slot-2 memory", test_slot2 },
};
#define TESTS ((int)(sizeof(tests) / sizeof(tests[0])))

int main(void)
{
    static f3d_arena perm;
    f3d_arena_init(&perm, perm_memory, sizeof(perm_memory));
    f3d_backend_init();
    videoSetModeSub(MODE_0_2D);
    vramSetBankH(VRAM_H_SUB_BG);
    consoleInit(NULL, 0, BgType_Text4bpp, BgSize_T_256x256, 15, 0, false, true);
    irqSet(IRQ_VBLANK, on_vblank);
    irqEnable(IRQ_VBLANK);
    timer_start();

    static const f3d_render_config config = { .clear_color = 0, .clear_transparent = true,
                                              .w_buffer = true };
    f3d_backend_configure(&config);
    f3d_backend_set_light((f3d_vec3){ FX(-0.5), FX(-0.5), FX(-0.7) }, RGB15(31, 31, 31));
    bool assets = f3d_backend_load_texture(checker_f3dt, checker_f3dt_size) == 0 &&
                  f3d_backend_load_meshes(spheres_f3dm, spheres_f3dm_size, &perm, NULL) == 0;

    printf("\x1b[0;0HF3D bench " BENCH_ID "\n\nLooking for the SD card...\n");
    report_open();
    put_text("build", BENCH_ID);
    put_text("console", isDSiMode() ? "DSi mode" : "DS mode");
    put_text("card", card_ok ? io_dldi_data->friendlyName : "none");
    if (!assets) {
        put_text("assets", "FAILED");
        printf("Assets failed to load.\n");
        for (;;)
            swiWaitForVBlank();
    }
    report_append("Frietje3D hardware benchmark");

    for (int i = 0; i < TESTS; i++) {
        printf("%2d/%d %s\n", i + 1, TESTS, tests[i].name);
        wait_vblanks(2);
        tests[i].run();
        report_append(tests[i].name);
    }
    if (dropped_count || cut_count) {
        char text[24];
        snprintf(text, sizeof(text), "%d dropped %d cut", dropped_count, cut_count);
        store("results.lost", text, MAX_RESULTS);
        summary("LOST RESULTS: %s", text);
    }
    store("done", "yes", MAX_RESULTS);
    log_line("BENCH|done|yes");
    report_append(NULL);

    int pages = 1 + (result_count + ROWS - 1) / ROWS, page = 0;
    show_page(page, pages);
    for (;;) {
        swiWaitForVBlank();
        scanKeys();
        uint32_t down = keysDown();
        if (down & (KEY_RIGHT | KEY_R | KEY_A))
            show_page(page = (page + 1) % pages, pages);
        else if (down & (KEY_LEFT | KEY_L | KEY_B))
            show_page(page = (page + pages - 1) % pages, pages);
    }
}
