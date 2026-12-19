#define _GNU_SOURCE

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "boot_info.h"
#include "memory_map.h"
#include "pmm.h"
#include "slab.h"
#include "spinlock.h"
#include "vmm.h"

#define BENCH_RUNS 7
#define PMM_RAM_SIZE (UINT64_C(16) << 20U)
#define PMM_RAM_PAGES (PMM_RAM_SIZE >> 12U)
#define VMM_POOL_PAGES 16U
#define SLAB_BATCH 16U
#define PMM_BATCH0 16U
#define PMM_BATCH3 8U
#define VMM_TEST_VA (KERNEL_HEAP_BASE + UINT64_C(0x100000))
#define VMM_TEST_PA UINT64_C(0x200000)

typedef struct {
    const char *name;
    size_t iters;
    void (*fn)(size_t iters);
} BenchCase2C;

typedef struct {
    uint8_t *pages[VMM_POOL_PAGES];
    bool used[VMM_POOL_PAGES];
} VmmPool;

static volatile uint64_t g_sink;
static TicketSpinlock g_lock;
static PmmAllocator g_pmm;
static PmmFrameMeta g_pmm_meta[PMM_RAM_PAGES];
static AddressSpace g_as;
static VmmPool g_vmm_pool;
static SlabAllocator g_slab;

static uint64_t vmm_alloc_page(void *ctx) {
    VmmPool *p = (VmmPool *)ctx;
    for (size_t i = 0U; i < VMM_POOL_PAGES; ++i) {
        if (!p->used[i]) {
            p->used[i] = true;
            (void)memset(p->pages[i], 0, 4096U);
            return UINT64_C(0x100000) + ((uint64_t)i << 12U);
        }
    }
    return 0U;
}

static void vmm_free_page(void *ctx, uint64_t phys) {
    VmmPool *p = (VmmPool *)ctx;
    size_t idx = (size_t)((phys - UINT64_C(0x100000)) >> 12U);
    if (idx < VMM_POOL_PAGES) {
        p->used[idx] = false;
    }
}

static void *vmm_phys_to_ptr(void *ctx, uint64_t phys) {
    VmmPool *p = (VmmPool *)ctx;
    size_t idx = (size_t)((phys - UINT64_C(0x100000)) >> 12U);
    return (idx < VMM_POOL_PAGES) ? p->pages[idx] : NULL;
}

static void vmm_shootdown_noop(void *ctx, uint64_t asid, uint64_t mask, uint64_t va) {
    (void)ctx;
    (void)asid;
    (void)mask;
    (void)va;
}

static void *slab_alloc_pages(void *ctx, uint32_t order) {
    (void)ctx;
    size_t bytes = (size_t)4096U << order;
    return aligned_alloc(4096U, bytes);
}

static void slab_free_pages(void *ctx, void *ptr, uint32_t order) {
    (void)ctx;
    (void)order;
    free(ptr);
}

static const VmmOps g_vmm_ops = {
    vmm_alloc_page, vmm_free_page, vmm_phys_to_ptr, vmm_shootdown_noop, &g_vmm_pool,
};
static const SlabPageOps g_slab_ops = {slab_alloc_pages, slab_free_pages, NULL};

static void setup_allocators(void) {
    spinlock_set_hal(NULL);
    spinlock_init(&g_lock);
    static const MemoryRegion reg = {0U, PMM_RAM_SIZE, MEM_REGION_USABLE, 0U};
    static const MemoryMap mmap = {&reg, 1U};
    PmmInitConfig pcfg = {&mmap, NULL, 0U, g_pmm_meta, sizeof(g_pmm_meta)};
    if (pmm_init(&g_pmm, &pcfg) != PMM_OK) {
        fprintf(stderr, "pmm_init failed\n");
        exit(1);
    }
    for (size_t i = 0U; i < VMM_POOL_PAGES; ++i) {
        g_vmm_pool.pages[i] = (uint8_t *)aligned_alloc(4096U, 4096U);
        if (g_vmm_pool.pages[i] == NULL) {
            exit(1);
        }
    }
    uint64_t pml4 = vmm_alloc_page(&g_vmm_pool);
    if (vmm_init(&g_as, pml4, 1U, &g_vmm_ops) != VMM_OK ||
        slab_init(&g_slab, &g_slab_ops) != SLAB_OK) {
        fprintf(stderr, "vmm/slab init failed\n");
        exit(1);
    }
}

static void teardown_allocators(void) {
    for (size_t i = 0U; i < VMM_POOL_PAGES; ++i) {
        free(g_vmm_pool.pages[i]);
    }
}

static void bench_spinlock(size_t iters) {
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        spinlock_lock(&g_lock);
        acc += 1U;
        spinlock_unlock(&g_lock);
    }
    g_sink = acc;
}

static void bench_pmm_order(size_t iters, uint32_t order, size_t batch) {
    uint64_t addrs[PMM_BATCH0];
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        for (size_t b = 0U; b < batch; ++b) {
            addrs[b] = pmm_alloc_pages(&g_pmm, order);
            if (addrs[b] == 0U) {
                fprintf(stderr, "pmm alloc failed order=%u\n", order);
                exit(1);
            }
            acc += addrs[b];
        }
        for (size_t b = batch; b > 0U; --b) {
            if (pmm_free_pages(&g_pmm, addrs[b - 1U], order) != PMM_OK) {
                fprintf(stderr, "pmm free failed order=%u\n", order);
                exit(1);
            }
        }
    }
    g_sink = acc;
}

static void bench_pmm_0(size_t iters) {
    bench_pmm_order(iters, 0U, PMM_BATCH0);
}

static void bench_pmm_3(size_t iters) {
    bench_pmm_order(iters, 3U, PMM_BATCH3);
}

static void bench_vmm_map_unmap(size_t iters) {
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        VmmMapReq req = {VMM_TEST_VA, VMM_TEST_PA, VMM_FLAG_WRITE, VMM_CACHE_WB};
        VmmMapping map = {0};
        uint64_t out_pa = 0U;
        if (vmm_map(&g_as, &req) != VMM_OK || vmm_query(&g_as, VMM_TEST_VA, &map) != VMM_OK ||
            vmm_unmap(&g_as, VMM_TEST_VA, false, &out_pa) != VMM_OK) {
            fprintf(stderr, "vmm cycle failed\n");
            exit(1);
        }
        acc += map.phys + out_pa;
    }
    g_sink = acc;
}

static void bench_slab_size(size_t iters, size_t size) {
    void *pin = slab_alloc(&g_slab, size);
    void *ptrs[SLAB_BATCH];
    if (pin == NULL) {
        exit(1);
    }
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        for (size_t b = 0U; b < SLAB_BATCH; ++b) {
            ptrs[b] = slab_alloc(&g_slab, size);
            if (ptrs[b] == NULL) {
                fprintf(stderr, "slab alloc failed size=%zu\n", size);
                exit(1);
            }
            acc += (uint64_t)(uintptr_t)ptrs[b];
        }
        for (size_t b = SLAB_BATCH; b > 0U; --b) {
            if (slab_free(&g_slab, ptrs[b - 1U]) != SLAB_OK) {
                fprintf(stderr, "slab free failed size=%zu\n", size);
                exit(1);
            }
        }
    }
    (void)slab_free(&g_slab, pin);
    g_sink = acc;
}

static void bench_slab_32(size_t iters) {
    bench_slab_size(iters, 32U);
}

static void bench_slab_128(size_t iters) {
    bench_slab_size(iters, 128U);
}

static void bench_slab_1024(size_t iters) {
    bench_slab_size(iters, 1024U);
}

static uint64_t now_ns(void) {
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static size_t scale_for_case(const char *name) {
    if (strcmp(name, "pmm_alloc_free_order0") == 0) {
        return PMM_BATCH0;
    }
    if (strcmp(name, "pmm_alloc_free_order3") == 0) {
        return PMM_BATCH3;
    }
    if (strncmp(name, "slab_alloc_free_", 16U) == 0) {
        return SLAB_BATCH;
    }
    return 1U;
}

static void run_case(const BenchCase2C *bc, int quick) {
    size_t iters = quick ? (bc->iters / 10U) : bc->iters;
    if (iters < 1U) {
        iters = 1U;
    }
    size_t scale = scale_for_case(bc->name);
    bc->fn(quick ? 1U : (iters / 4U + 1U));
    double samples[BENCH_RUNS];
    for (int r = 0; r < BENCH_RUNS; ++r) {
        uint64_t t0 = now_ns();
        bc->fn(iters);
        uint64_t t1 = now_ns();
        samples[r] = (double)(t1 - t0) / (double)(iters * scale);
    }
    qsort(samples, BENCH_RUNS, sizeof(double), cmp_double);
    printf("BENCH %s median_ns=%.3f gib_s=0.0000\n", bc->name, samples[BENCH_RUNS / 2]);
}

int main(int argc, char **argv) {
    int quick = (argc > 1 && strcmp(argv[1], "--quick") == 0);
    setup_allocators();
    static const BenchCase2C cases[] = {
        {"ticket_spinlock_uncontended", 500000U, bench_spinlock},
        {"pmm_alloc_free_order0", 20000U, bench_pmm_0},
        {"pmm_alloc_free_order3", 20000U, bench_pmm_3},
        {"vmm_map_unmap_4k", 30000U, bench_vmm_map_unmap},
        {"slab_alloc_free_32", 30000U, bench_slab_32},
        {"slab_alloc_free_128", 30000U, bench_slab_128},
        {"slab_alloc_free_1024", 30000U, bench_slab_1024},
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        run_case(&cases[i], quick);
    }
    teardown_allocators();
    return 0;
}
