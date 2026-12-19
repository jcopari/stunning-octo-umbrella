#define _GNU_SOURCE

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "desc_tables.h"
#include "kformat.h"

#define BENCH_RUNS 7
#define FMT_BUF_SIZE 256U

typedef struct {
    const char *name;
    size_t iters;
    void (*fn)(size_t iters);
} BenchCase2A;

static volatile uint64_t g_sink;
static char g_fmt_buf[FMT_BUF_SIZE];
static GdtEntry g_gdt[6];
static TssDescriptor g_tss;
static IdtEntry g_idt[256];

static uint64_t now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static void bench_kformat_str_int(size_t iters) {
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        int n = ksnprintf(g_fmt_buf, sizeof(g_fmt_buf), "cpu=%d pid=%u err=%lld tag=%s ok=%d",
                          (int)(i & 3U), (unsigned int)(i * 13U), -(long long)(i + 7U), "sched", 1);
        if (n <= 0) {
            fprintf(stderr, "bench_kformat_str_int failed: %d\n", n);
            exit(1);
        }
        acc += (uint64_t)n;
    }
    g_sink = acc;
}

static void bench_kformat_hex_ptr(size_t iters) {
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        uint64_t addr = UINT64_C(0xFFFFFFFF80000000) + (i * UINT64_C(0x1000));
        int n =
            ksnprintf(g_fmt_buf, sizeof(g_fmt_buf), "PF cr2=0x%016lx rip=%p err=0x%08x vec=%02u",
                      (unsigned long)addr, (void *)(uintptr_t)addr, (unsigned int)(i & 0x1FU), 14U);
        if (n <= 0) {
            fprintf(stderr, "bench_kformat_hex_ptr failed: %d\n", n);
            exit(1);
        }
        acc += (uint64_t)n;
    }
    g_sink = acc;
}

static void encode_gdt_and_tss(void) {
    static const GdtEntrySpec specs[5] = {
        {0U, 0U, 0x00U, 0x0U},       {0U, 0xFFFFFU, 0x9AU, 0xAU}, {0U, 0xFFFFFU, 0x92U, 0xCU},
        {0U, 0xFFFFFU, 0xF2U, 0xCU}, {0U, 0xFFFFFU, 0xFAU, 0xAU},
    };
    for (size_t i = 0U; i < 5U; ++i) {
        if (desc_encode_gdt(&specs[i], &g_gdt[i]) != DESC_OK) {
            fprintf(stderr, "desc_encode_gdt failed at %zu\n", i);
            exit(1);
        }
    }
    if (desc_encode_tss(UINT64_C(0xFFFFFFFF80010000), (uint32_t)(sizeof(Tss64) - 1U), 0U, &g_tss) !=
        DESC_OK) {
        fprintf(stderr, "desc_encode_tss failed\n");
        exit(1);
    }
}

static void bench_desc_encode(size_t iters) {
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        encode_gdt_and_tss();
        for (size_t vec = 0U; vec < 256U; ++vec) {
            uint8_t ist = (vec == 8U) ? TSS_IST_DF : ((vec == 2U) ? TSS_IST_NMI : 0U);
            IdtEntrySpec spec = {
                .offset = UINT64_C(0xFFFFFFFF80001000) + (vec * UINT64_C(16)),
                .selector = GDT_SEL_KCODE,
                .ist = ist,
                .type = IDT_TYPE_INTERRUPT,
                .dpl = 0U,
            };
            if (desc_encode_idt(&spec, &g_idt[vec]) != DESC_OK) {
                fprintf(stderr, "desc_encode_idt failed at %zu\n", vec);
                exit(1);
            }
        }
        acc += g_idt[8].ist;
    }
    g_sink = acc;
}

static void run_case(const BenchCase2A *bc, int quick) {
    size_t iters = quick ? (bc->iters / 10U) : bc->iters;
    if (iters < 1U) {
        iters = 1U;
    }
    bc->fn(quick ? 1U : (iters / 4U + 1U));
    double samples[BENCH_RUNS];
    for (int r = 0; r < BENCH_RUNS; ++r) {
        uint64_t t0 = now_ns();
        bc->fn(iters);
        uint64_t t1 = now_ns();
        samples[r] = (double)(t1 - t0) / (double)iters;
    }
    qsort(samples, BENCH_RUNS, sizeof(double), cmp_double);
    printf("BENCH %s median_ns=%.3f gib_s=0.0000\n", bc->name, samples[BENCH_RUNS / 2]);
}

int main(int argc, char **argv) {
    int quick = (argc > 1 && strcmp(argv[1], "--quick") == 0);
    static const BenchCase2A cases[] = {
        {"kformat_str_int", 200000U, bench_kformat_str_int},
        {"kformat_hex_ptr_64", 200000U, bench_kformat_hex_ptr},
        {"desc_encode_gdt_idt", 10000U, bench_desc_encode},
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        run_case(&cases[i], quick);
    }
    return 0;
}
