#define _GNU_SOURCE

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "boot_info.h"
#include "klib.h"
#include "memory_map.h"

#define BENCH_RUNS 7
#define BENCH_BUF_256K (256U * 1024U)
#define BENCH_BUF_4K 4096U
#define BENCH_BUF_64 64U
#define BENCH_OVERLAP_OFF 16U

typedef struct {
    const char *name;
    size_t bytes;
    size_t iters;
    void (*fn)(size_t iters);
} BenchCase;

static _Alignas(64) uint8_t g_src[BENCH_BUF_256K + 64U];
static _Alignas(64) uint8_t g_dst[BENCH_BUF_256K + 64U];
static _Alignas(64) uint8_t g_cmp_a[BENCH_BUF_4K];
static _Alignas(64) uint8_t g_cmp_b[BENCH_BUF_4K];
static _Alignas(64) char g_str_64[BENCH_BUF_64 + 1U];
static _Alignas(64) char g_str_4k[BENCH_BUF_4K + 1U];
static _Alignas(64) MemoryRegion g_mmap[2];
static _Alignas(64) BootInfo g_boot_info;
static volatile uint64_t g_sink;

static inline void compiler_fence(const void *ptr) {
    __asm__ volatile("" : : "r"(ptr) : "memory");
}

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

static void init_buffers(void) {
    for (size_t i = 0; i < sizeof(g_src); ++i) {
        g_src[i] = (uint8_t)((i * 37U + 13U) & 0xFFU);
        g_dst[i] = g_src[i];
    }
    for (size_t i = 0; i < BENCH_BUF_64; ++i) {
        g_str_64[i] = (char)('a' + (char)(i % 26U));
    }
    g_str_64[BENCH_BUF_64] = '\0';
    for (size_t i = 0; i < BENCH_BUF_4K; ++i) {
        g_cmp_a[i] = g_src[i];
        g_cmp_b[i] = g_src[i];
        g_str_4k[i] = (char)('a' + (char)(i % 26U));
    }
    g_str_4k[BENCH_BUF_4K] = '\0';
    g_mmap[0] = (MemoryRegion){0x100000ULL, 0x200000ULL, MEM_REGION_USABLE, 0U};
    g_boot_info = (BootInfo){
        .magic = FT_BOOT_INFO_MAGIC,
        .version = FT_BOOT_INFO_VERSION,
        .struct_size = (uint32_t)sizeof(BootInfo),
        .hhdm_offset = KERNEL_HHDM_BASE,
        .mmap = {.entries = g_mmap, .count = 1U},
    };
}

static void bench_memcpy_64b(size_t iters) {
    for (size_t i = 0; i < iters; ++i) {
        void *r = memcpy(g_dst, g_src, BENCH_BUF_64);
        compiler_fence(r);
    }
}

static void bench_memcpy_4k(size_t iters) {
    for (size_t i = 0; i < iters; ++i) {
        void *r = memcpy(g_dst, g_src, BENCH_BUF_4K);
        compiler_fence(r);
    }
}

static void bench_memcpy_256k(size_t iters) {
    for (size_t i = 0; i < iters; ++i) {
        void *r = memcpy(g_dst, g_src, BENCH_BUF_256K);
        compiler_fence(r);
    }
}

static void bench_memcpy_unaligned_4k(size_t iters) {
    for (size_t i = 0; i < iters; ++i) {
        void *r = memcpy(g_dst + 1U, g_src + 3U, BENCH_BUF_4K);
        compiler_fence(r);
    }
}

static void bench_memset_4k(size_t iters) {
    for (size_t i = 0; i < iters; ++i) {
        void *r = memset(g_dst, (int)(i & 0x7FU), BENCH_BUF_4K);
        compiler_fence(r);
    }
}

static void bench_memmove_fwd_4k(size_t iters) {
    for (size_t i = 0; i < iters; ++i) {
        void *r = memmove(g_dst, g_dst + BENCH_OVERLAP_OFF, BENCH_BUF_4K);
        compiler_fence(r);
    }
}

static void bench_memmove_bwd_4k(size_t iters) {
    for (size_t i = 0; i < iters; ++i) {
        void *r = memmove(g_dst + BENCH_OVERLAP_OFF, g_dst, BENCH_BUF_4K);
        compiler_fence(r);
    }
}

static void bench_memcmp_4k(size_t iters) {
    uint64_t acc = 0;
    for (size_t i = 0; i < iters; ++i) {
        acc += (uint64_t)memcmp(g_cmp_a, g_cmp_b, BENCH_BUF_4K);
        compiler_fence(g_cmp_b);
    }
    g_sink = acc;
}

static void bench_strlen_64b(size_t iters) {
    uint64_t acc = 0;
    for (size_t i = 0; i < iters; ++i) {
        acc += (uint64_t)strlen(g_str_64);
        compiler_fence(g_str_64);
    }
    g_sink = acc;
}

static void bench_strlen_4k(size_t iters) {
    uint64_t acc = 0;
    for (size_t i = 0; i < iters; ++i) {
        acc += (uint64_t)strlen(g_str_4k);
        compiler_fence(g_str_4k);
    }
    g_sink = acc;
}

static void bench_boot_info_ok(size_t iters) {
    uint64_t acc = 0;
    for (size_t i = 0; i < iters; ++i) {
        acc += (uint64_t)boot_info_validate(&g_boot_info);
        compiler_fence(&g_boot_info);
    }
    g_sink = acc;
}

static void run_case(const BenchCase *bc, int quick) {
    size_t iters = quick ? (bc->iters / 20U) : bc->iters;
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
    double median_ns = samples[BENCH_RUNS / 2];
    double gib_s = 0.0;
    if (bc->bytes > 0U && median_ns > 0.0) {
        double bytes_per_s = (double)bc->bytes / (median_ns * 1e-9);
        gib_s = bytes_per_s / (1024.0 * 1024.0 * 1024.0);
    }
    printf("BENCH %s median_ns=%.3f gib_s=%.4f\n", bc->name, median_ns, gib_s);
}

int main(int argc, char **argv) {
    int quick = (argc > 1 && strcmp(argv[1], "--quick") == 0);
    init_buffers();

    static const BenchCase cases[] = {
        {"memcpy_64b", BENCH_BUF_64, 400000U, bench_memcpy_64b},
        {"memcpy_4k", BENCH_BUF_4K, 20000U, bench_memcpy_4k},
        {"memcpy_256k", BENCH_BUF_256K, 400U, bench_memcpy_256k},
        {"memcpy_unaligned_4k", BENCH_BUF_4K, 20000U, bench_memcpy_unaligned_4k},
        {"memset_4k", BENCH_BUF_4K, 20000U, bench_memset_4k},
        {"memmove_fwd_4k", BENCH_BUF_4K, 20000U, bench_memmove_fwd_4k},
        {"memmove_bwd_4k", BENCH_BUF_4K, 20000U, bench_memmove_bwd_4k},
        {"memcmp_4k", BENCH_BUF_4K, 20000U, bench_memcmp_4k},
        {"strlen_64b", BENCH_BUF_64, 400000U, bench_strlen_64b},
        {"strlen_4k", BENCH_BUF_4K, 20000U, bench_strlen_4k},
        {"boot_info_validate_ok", 0U, 2000000U, bench_boot_info_ok},
    };
    const size_t count = sizeof(cases) / sizeof(cases[0]);
    for (size_t i = 0; i < count; ++i) {
        run_case(&cases[i], quick);
    }
    return 0;
}
