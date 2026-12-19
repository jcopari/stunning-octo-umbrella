#define _GNU_SOURCE

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "elf_loader.h"
#include "memory_map.h"
#include "mmap_norm.h"
#include "paging_builder.h"

#define BENCH_RUNS 7
#define PAGE_SIZE 4096U
#define TWO_MIB (2ULL * 1024ULL * 1024ULL)
#define ELF_SEG_SIZE (16U * 1024U)
#define ELF_BUF_CAP (80U * 1024U)
#define ELF_POOL_PAGES 64U
#define PT_POOL_PAGES 256U
#define DESC_STRIDE 48U
#define MMAP_OUT_CAP 512U

typedef struct {
    const char *name;
    size_t iters;
    void (*fn)(size_t iters);
} BootBenchCase;

typedef struct {
    uint8_t *pool;
    size_t cap_pages;
    size_t used_pages;
} BumpAlloc;

static _Alignas(64) uint8_t g_elf_buf[ELF_BUF_CAP];
static size_t g_elf_size;
static _Alignas(4096) uint8_t g_elf_pool[ELF_POOL_PAGES * PAGE_SIZE];
static _Alignas(4096) uint8_t g_pt_pool[PT_POOL_PAGES * PAGE_SIZE];
static _Alignas(64) uint8_t g_mmap_sorted[64U * DESC_STRIDE];
static _Alignas(64) uint8_t g_mmap_shuffled[128U * DESC_STRIDE];
static _Alignas(64) uint8_t g_mmap_frag[256U * DESC_STRIDE];
static _Alignas(64) MemoryRegion g_mmap_out[MMAP_OUT_CAP];
static LoadedKernel g_loaded_kernel;
static volatile uint64_t g_sink;

static void write_u16(uint8_t *p, uint16_t v) {
    memcpy(p, &v, sizeof(v));
}

static void write_u32(uint8_t *p, uint32_t v) {
    memcpy(p, &v, sizeof(v));
}

static void write_u64(uint8_t *p, uint64_t v) {
    memcpy(p, &v, sizeof(v));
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

static int bump_alloc_pages(void *ctx, size_t pages, uint64_t *out_phys) {
    BumpAlloc *a = (BumpAlloc *)ctx;
    if (a->used_pages + pages > a->cap_pages) {
        return -1;
    }
    *out_phys = (uint64_t)(a->used_pages * PAGE_SIZE);
    a->used_pages += pages;
    return 0;
}

static int bump_alloc_zeroed(void *ctx, uint64_t *out_phys) {
    BumpAlloc *a = (BumpAlloc *)ctx;
    if (a->used_pages >= a->cap_pages) {
        return -1;
    }
    size_t off = a->used_pages * PAGE_SIZE;
    memset(a->pool + off, 0, PAGE_SIZE);
    *out_phys = (uint64_t)off;
    a->used_pages += 1U;
    return 0;
}

static void *bump_phys_to_ptr(void *ctx, uint64_t phys) {
    BumpAlloc *a = (BumpAlloc *)ctx;
    return a->pool + phys;
}

static void init_elf_header(void) {
    memset(g_elf_buf, 0, sizeof(g_elf_buf));
    g_elf_buf[0] = 0x7FU;
    g_elf_buf[1] = 'E';
    g_elf_buf[2] = 'L';
    g_elf_buf[3] = 'F';
    g_elf_buf[4] = 2U;               /* ELFCLASS64 */
    g_elf_buf[5] = 1U;               /* ELFDATA2LSB */
    g_elf_buf[6] = 1U;               /* EV_CURRENT */
    write_u16(g_elf_buf + 16U, 2U);  /* ET_EXEC */
    write_u16(g_elf_buf + 18U, 62U); /* EM_X86_64 */
    write_u32(g_elf_buf + 20U, 1U);
    write_u64(g_elf_buf + 24U, KERNEL_IMAGE_BASE);
    write_u64(g_elf_buf + 32U, 64U);
    write_u16(g_elf_buf + 52U, 64U); /* e_ehsize */
    write_u16(g_elf_buf + 54U, 56U); /* e_phentsize */
    write_u16(g_elf_buf + 56U, 3U);  /* e_phnum */
}

static void init_elf_buf(void) {
    init_elf_header();
    const uint32_t flags[3] = {ELF_PF_R | ELF_PF_X, ELF_PF_R, ELF_PF_R | ELF_PF_W};
    const uint64_t memsz[3] = {ELF_SEG_SIZE, ELF_SEG_SIZE, ELF_SEG_SIZE * 2U};
    for (size_t i = 0; i < 3U; ++i) {
        uint8_t *ph = g_elf_buf + 64U + (i * 56U);
        uint64_t off = (uint64_t)PAGE_SIZE + (i * ELF_SEG_SIZE);
        uint64_t vaddr = KERNEL_IMAGE_BASE + (i * ELF_SEG_SIZE * 2U);
        write_u32(ph + 0U, 1U); /* PT_LOAD */
        write_u32(ph + 4U, flags[i]);
        write_u64(ph + 8U, off);
        write_u64(ph + 16U, vaddr);
        write_u64(ph + 24U, vaddr);
        write_u64(ph + 32U, ELF_SEG_SIZE);
        write_u64(ph + 40U, memsz[i]);
        write_u64(ph + 48U, PAGE_SIZE);
        memset(g_elf_buf + off, (int)(0x10U + i), ELF_SEG_SIZE);
    }
    g_elf_size = (size_t)PAGE_SIZE + (3U * ELF_SEG_SIZE);
}

static void write_desc(uint8_t *dst, uint32_t type, uint64_t phys, uint64_t pages) {
    memset(dst, 0, DESC_STRIDE);
    write_u32(dst + 0U, type);
    write_u64(dst + 8U, phys);
    write_u64(dst + 24U, pages);
}

static void init_mmap_bufs(void) {
    uint64_t phys = 0x100000ULL;
    for (size_t i = 0; i < 64U; ++i) {
        uint32_t type = (i % 4U == 3U) ? 4U : 7U;
        write_desc(g_mmap_sorted + (i * DESC_STRIDE), type, phys, 8U);
        phys += 8ULL * PAGE_SIZE;
    }
    for (size_t i = 0; i < 128U; ++i) {
        size_t idx = (i * 37U + 19U) % 128U;
        uint32_t type = (idx % 3U == 0U) ? 7U : ((idx % 3U == 1U) ? 4U : 2U);
        write_desc(g_mmap_shuffled + (i * DESC_STRIDE), type,
                   0x100000ULL + (idx * 16ULL * PAGE_SIZE), 16U);
    }
    for (size_t i = 0; i < 256U; ++i) {
        size_t idx = (i * 73U + 5U) % 256U;
        uint32_t type = (idx & 1U) ? 7U : 4U;
        write_desc(g_mmap_frag + (i * DESC_STRIDE), type, 0x100000ULL + (idx * 4ULL * PAGE_SIZE),
                   4U);
    }
}

static void bench_elf_load(size_t iters) {
    ElfBuffer buf = {.data = g_elf_buf, .size = g_elf_size};
    for (size_t i = 0; i < iters; ++i) {
        BumpAlloc a = {.pool = g_elf_pool, .cap_pages = ELF_POOL_PAGES, .used_pages = 0U};
        ElfAllocOps ops = {
            .ctx = &a, .alloc_pages = bump_alloc_pages, .phys_to_ptr = bump_phys_to_ptr};
        LoadedKernel lk;
        ElfLoadError err = elf_load_kernel(&buf, &ops, &lk);
        if (err != ELF_LOAD_OK) {
            fprintf(stderr, "bench_elf_load failed: %d\n", (int)err);
            exit(1);
        }
        g_sink = lk.total_pages;
    }
}

static void run_mmap_case(const uint8_t *buf, size_t count, size_t iters) {
    MmapRawInput in = {.buf = buf, .buf_size = count * DESC_STRIDE, .desc_size = DESC_STRIDE};
    for (size_t i = 0; i < iters; ++i) {
        MmapOutBuffer out = {
            .entries = g_mmap_out, .capacity = MMAP_OUT_CAP, .count = 0U, .max_ram_end = 0U};
        MmapNormError err = mmap_normalize(&in, &out);
        if (err != MMAP_NORM_OK) {
            fprintf(stderr, "bench_mmap failed: %d\n", (int)err);
            exit(1);
        }
        g_sink = out.count;
    }
}

static void bench_mmap_64_sorted(size_t iters) {
    run_mmap_case(g_mmap_sorted, 64U, iters);
}

static void bench_mmap_128_shuffled(size_t iters) {
    run_mmap_case(g_mmap_shuffled, 128U, iters);
}

static void bench_mmap_256_frag(size_t iters) {
    run_mmap_case(g_mmap_frag, 256U, iters);
}

static void run_paging_case(uint64_t hhdm_size, size_t iters) {
    static const PhysRange id_ranges[2] = {
        {0x200000ULL, 0x4000ULL, false, true},
        {0x210000ULL, 0x8000ULL, true, false},
    };
    PagingRequest req = {
        .kernel = &g_loaded_kernel,
        .hhdm_size = hhdm_size,
        .identity_ranges = id_ranges,
        .identity_count = 2U,
    };
    for (size_t i = 0; i < iters; ++i) {
        BumpAlloc a = {.pool = g_pt_pool, .cap_pages = PT_POOL_PAGES, .used_pages = 0U};
        PageAllocOps ops = {
            .ctx = &a, .alloc_zeroed_page = bump_alloc_zeroed, .phys_to_ptr = bump_phys_to_ptr};
        uint64_t pml4 = 0U;
        PagingError err = paging_build_pml4(&req, &ops, &pml4);
        if (err != PAGING_OK) {
            fprintf(stderr, "bench_paging failed: %d\n", (int)err);
            exit(1);
        }
        g_sink = a.used_pages;
    }
}

static void bench_paging_64m(size_t iters) {
    run_paging_case(32ULL * TWO_MIB, iters);
}

static void bench_paging_512m(size_t iters) {
    run_paging_case(256ULL * TWO_MIB, iters);
}

static void run_case(const BootBenchCase *bc, int quick) {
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
    init_elf_buf();
    init_mmap_bufs();
    BumpAlloc init_a = {.pool = g_elf_pool, .cap_pages = ELF_POOL_PAGES, .used_pages = 0U};
    ElfAllocOps init_ops = {
        .ctx = &init_a, .alloc_pages = bump_alloc_pages, .phys_to_ptr = bump_phys_to_ptr};
    ElfBuffer eb = {.data = g_elf_buf, .size = g_elf_size};
    if (elf_load_kernel(&eb, &init_ops, &g_loaded_kernel) != ELF_LOAD_OK) {
        return 1;
    }

    static const BootBenchCase cases[] = {
        {"elf_load_3seg_64k", 2000U, bench_elf_load},
        {"mmap_norm_64_sorted", 20000U, bench_mmap_64_sorted},
        {"mmap_norm_128_shuffled", 5000U, bench_mmap_128_shuffled},
        {"mmap_norm_256_fragmented", 1500U, bench_mmap_256_frag},
        {"paging_build_64m_3seg", 2000U, bench_paging_64m},
        {"paging_build_512m_3seg", 2000U, bench_paging_512m},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        run_case(&cases[i], quick);
    }
    return 0;
}
