// SD card speed, as a texture or level streamer would see it.
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <fat.h>

#include "bench.h"

#define CARD_FILE "fat:/f3d_bench/speed.tmp"
#define FILE_BYTES (1024 * 1024)
#define READS 100

static int compare_u32(const void *a, const void *b)
{
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

static void random_reads(int fd, const char *name, uint32_t bytes)
{
    static uint32_t took[READS];
    uint32_t total = 0, seed = 12345;
    char id[24];
    for (int i = 0; i < READS; i++) {
        seed = seed * 1103515245u + 12345u;
        uint32_t at = (seed >> 8) % (FILE_BYTES / bytes) * bytes;
        uint32_t t = now();
        if (lseek(fd, (off_t)at, SEEK_SET) < 0 || read(fd, scratch, bytes) != (ssize_t)bytes ||
            *(uint32_t *)scratch != at) {
            sprintf(id, "%s.mean", name);
            put_text(id, "READ ERROR");
            return;
        }
        took[i] = now() - t;
        total += took[i];
    }
    qsort(took, READS, sizeof(took[0]), compare_u32);
    sprintf(id, "%s.mean", name);
    put_us(id, total, READS);
    sprintf(id, "%s.p95", name);
    put_us(id, took[READS * 95 / 100], 1);
    sprintf(id, "%s.max", name);
    put_us(id, took[READS - 1], 1);
}

void test_card(void)
{
    if (!card_ok) {
        put_text("sd", "no card");
        summary("SD card: not found");
        return;
    }
    int fd = open(CARD_FILE, O_RDWR | O_CREAT | O_TRUNC, 0666);
    if (fd < 0) {
        put_text("sd", "cannot write");
        return;
    }
    // Every 512 byte sector starts with its own offset, so reads can be checked.
    uint32_t t = now();
    bool ok = true;
    for (uint32_t at = 0; at < FILE_BYTES && ok; at += 32768) {
        for (uint32_t s = 0; s < 32768; s += 512)
            *(uint32_t *)(scratch + s) = at + s;
        ok = write(fd, scratch, 32768) == 32768;
    }
    ok = close(fd) == 0 && ok;
    t = now() - t;
    put_text("sd", ok ? "ok" : "WRITE ERROR");
    if (ok) {
        put_rate("sd.write", FILE_BYTES, t);
        fd = open(CARD_FILE, O_RDONLY);
        static const struct {
            const char *id;
            uint32_t bytes;
        } seq[] = { { "sd.seq.4k", 4096 }, { "sd.seq.32k", 32768 }, { "sd.seq.256k", 262144 } };
        for (int i = 0; i < 3 && fd >= 0; i++) {
            lseek(fd, 0, SEEK_SET);
            t = now();
            uint32_t got = 0;
            ssize_t n;
            while (got < FILE_BYTES && (n = read(fd, scratch, seq[i].bytes)) > 0)
                got += (uint32_t)n;
            t = now() - t;
            if (got == FILE_BYTES)
                put_rate(seq[i].id, got, t);
            else
                put_text(seq[i].id, "READ ERROR");
            if (i == 1)
                summary("SD card reads %lu KB/s",
                        (unsigned long)((uint64_t)got * BUS_HZ / 1024 / (t ? t : 1)));
        }
        if (fd >= 0) {
            random_reads(fd, "sd.rnd.4k", 4096);
            random_reads(fd, "sd.rnd.16k", 16384);
            put_text("sd.lookup", fatInitLookupCache(fd, 2048) == 0 ? "on" : "failed");
            random_reads(fd, "sd.fast.4k", 4096);
            close(fd);
        }
    }
    unlink(CARD_FILE);
}
