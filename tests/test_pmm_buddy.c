#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "boot_info.h"
#include "memory_map.h"
#include "pmm.h"

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                     \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define M1 UINT64_C(0x100000)
#define M4 UINT64_C(0x400000)
#define M16 UINT64_C(0x1000000)
#define G4 UINT64_C(0x100000000)
#define PG KERNEL_PAGE_SIZE

_Static_assert(PMM_NUM_ORDERS == (PMM_MAX_ORDER + 1U), "order count");
_Static_assert(sizeof(PmmFrameMeta) == 12U, "PmmFrameMeta size");

typedef struct PmmFix {
    PmmAllocator pmm;
    void *meta;
} PmmFix;

static uint64_t g_pages[2048];
static uint8_t g_seen[2048];

static bool overlap(uint64_t a, uint64_t al, uint64_t b, uint64_t bl) {
    return a < (b + bl) && b < (a + al);
}

static bool hit_res(uint64_t p, uint64_t len, const PmmReserveRange *r, size_t n) {
    for (size_t i = 0U; i < n; ++i) {
        if (overlap(p, len, r[i].phys_base, r[i].length)) {
            return true;
        }
    }
    return false;
}

static void check_stats(PmmAllocator *pmm, uint64_t exp_alloc) {
    PmmStats s;
    pmm_get_stats(pmm, &s);
    CHECK(s.allocated_pages == exp_alloc);
    CHECK(s.free_pages <= s.total_pages && s.reserved_pages <= s.total_pages);
    CHECK((s.free_pages + s.allocated_pages + s.reserved_pages) <= s.total_pages);
}

static void init_fix(PmmFix *f, const MemoryMap *mm, const PmmReserveRange *r, size_t n) {
    uint64_t pages = pmm_calc_total_pages(mm);
    size_t bytes = pmm_meta_bytes_for_pages(pages);
    CHECK(pages > 0U && bytes >= (size_t)pages * sizeof(PmmFrameMeta));
    f->meta = calloc(1U, bytes);
    CHECK(f->meta != NULL);
    PmmInitConfig cfg = {mm, r, n, f->meta, bytes};
    CHECK(pmm_init(&f->pmm, &cfg) == PMM_OK);
}

static size_t drain0(PmmAllocator *pmm, size_t cap) {
    size_t n = 0U;
    for (;;) {
        uint64_t p = pmm_alloc_pages(pmm, 0U);
        if (p == 0U) {
            return n;
        }
        CHECK(n < cap);
        g_pages[n++] = p;
    }
}

static void check_and_free0(PmmAllocator *pmm, size_t got, const PmmReserveRange *r, size_t rn) {
    for (size_t i = 0U; i < got; ++i) {
        uint64_t p = g_pages[i];
        uint64_t pfn = p / PG;
        CHECK(p >= M1 && (p & (PG - 1U)) == 0U && !hit_res(p, PG, r, rn));
        CHECK(pfn < 2048U && g_seen[pfn] == 0U);
        g_seen[pfn] = 1U;
    }
    for (size_t i = 0U; i < got; ++i) {
        CHECK(pmm_free_pages(pmm, g_pages[i], 0U) == PMM_OK);
    }
}

static void test_calc_and_meta(void) {
    const MemoryRegion reg[] = {
        {0U, M1, MEM_REGION_RESERVED, 0U},
        {M1, UINT64_C(0xF00000), MEM_REGION_USABLE, 0U},
        {M16, UINT64_C(0x200000), MEM_REGION_RECLAIMABLE, 0U},
        {UINT64_C(0x1200000), UINT64_C(0x600000), MEM_REGION_USABLE, 0U},
        {UINT64_C(0xFEC00000), PG, MEM_REGION_MMIO, 0U},
    };
    const MemoryRegion only_r[] = {{0U, M1, MEM_REGION_RESERVED, 0U}};
    MemoryMap mm = {reg, 5U}, empty = {NULL, 0U}, bad = {NULL, 2U}, ro = {only_r, 1U};
    CHECK(pmm_calc_total_pages(NULL) == 0U);
    CHECK(pmm_calc_total_pages(&empty) == 0U && pmm_calc_total_pages(&bad) == 0U);
    CHECK(pmm_calc_total_pages(&ro) == 0U);
    CHECK(pmm_calc_total_pages(&mm) == (UINT64_C(0x1800000) / PG));
    CHECK(pmm_meta_bytes_for_pages(0U) == 0U);
    CHECK(pmm_meta_bytes_for_pages(1024U) >= (1024U * sizeof(PmmFrameMeta)));
}

static void test_init_errors(void) {
    const MemoryRegion reg[] = {{M1, M4, MEM_REGION_USABLE, 0U}};
    MemoryMap mm = {reg, 1U};
    size_t need = pmm_meta_bytes_for_pages(pmm_calc_total_pages(&mm));
    void *buf = calloc(1U, need);
    PmmAllocator pmm;
    PmmInitConfig cfg = {.mmap = &mm, .meta_buf = buf, .meta_bytes = need};
    CHECK(buf != NULL);
    CHECK(pmm_init(NULL, &cfg) == PMM_ERR_NULL && pmm_init(&pmm, NULL) == PMM_ERR_NULL);
    cfg.meta_buf = NULL;
    CHECK(pmm_init(&pmm, &cfg) == PMM_ERR_NO_META);
    cfg.meta_buf = buf;
    cfg.meta_bytes = need - 1U;
    CHECK(pmm_init(&pmm, &cfg) == PMM_ERR_NO_META);
    cfg.mmap = NULL;
    cfg.meta_bytes = need;
    CHECK(pmm_init(&pmm, &cfg) != PMM_OK);
    free(buf);
}

static void test_reserved_exclusion(void) {
    const MemoryRegion reg[] = {{0U, UINT64_C(0x800000), MEM_REGION_USABLE, 0U}};
    const PmmReserveRange res[] = {
        {UINT64_C(0x200000), UINT64_C(0x10000)},
        {UINT64_C(0x501000), UINT64_C(0x3000)},
        {UINT64_C(0x700100), UINT64_C(0x100)},
    };
    MemoryMap mm = {reg, 1U};
    PmmFix f;
    init_fix(&f, &mm, res, 3U);
    (void)memset(g_seen, 0, sizeof(g_seen));
    size_t got = drain0(&f.pmm, 2048U);
    CHECK(got == (2048U - 256U - 16U - 3U - 1U));
    check_and_free0(&f.pmm, got, res, 3U);
    check_stats(&f.pmm, 0U);
    free(f.meta);
}

static void verify_mixed(const uint64_t a[PMM_NUM_ORDERS]) {
    for (uint32_t i = 0U; i < PMM_NUM_ORDERS; ++i) {
        uint64_t sz = PG << i;
        CHECK(a[i] >= M4 && (a[i] & (sz - 1U)) == 0U);
        for (uint32_t j = i + 1U; j < PMM_NUM_ORDERS; ++j) {
            CHECK(!overlap(a[i], sz, a[j], PG << j));
        }
    }
}

static void roundtrip_orders(PmmAllocator *pmm, bool rev) {
    uint64_t a[PMM_NUM_ORDERS];
    PmmStats s;
    for (uint32_t o = 0U; o < PMM_NUM_ORDERS; ++o) {
        a[o] = pmm_alloc_pages(pmm, o);
    }
    verify_mixed(a);
    check_stats(pmm, 2047U);
    for (uint32_t i = 0U; i < PMM_NUM_ORDERS; ++i) {
        uint32_t o = rev ? (PMM_MAX_ORDER - i) : i;
        CHECK(pmm_free_pages(pmm, a[o], o) == PMM_OK);
    }
    pmm_get_stats(pmm, &s);
    CHECK(s.allocated_pages == 0U && s.free_pages == 8192U);
    CHECK(s.free_blocks[PMM_MAX_ORDER] == 8U);
}

static void test_orders_and_coalescing(void) {
    const MemoryRegion reg[] = {
        {0U, M4, MEM_REGION_RESERVED, 0U},
        {M4, UINT64_C(0x2000000), MEM_REGION_USABLE, 0U},
    };
    MemoryMap mm = {reg, 2U};
    PmmFix f;
    PmmStats s;
    init_fix(&f, &mm, NULL, 0U);
    pmm_get_stats(&f.pmm, &s);
    CHECK(s.free_pages == 8192U && s.free_blocks[PMM_MAX_ORDER] == 8U);
    roundtrip_orders(&f.pmm, false);
    roundtrip_orders(&f.pmm, true);
    free(f.meta);
}

static size_t drain_dma4(PmmAllocator *pmm, uint64_t max_phys) {
    uint64_t sz = PG << 4U;
    size_t n = 0U;
    for (;;) {
        uint64_t p = pmm_alloc_pages_dma(pmm, 4U, max_phys);
        if (p == 0U) {
            return n;
        }
        CHECK(p >= M1 && (p & (sz - 1U)) == 0U && (p + sz) <= max_phys);
        CHECK(n < 300U);
        g_pages[n++] = p;
    }
}

static void test_dma_bounds(void) {
    const MemoryRegion reg[] = {
        {0U, M1, MEM_REGION_RESERVED, 0U},
        {M1, UINT64_C(0xF00000), MEM_REGION_USABLE, 0U},
        {M16, M16, MEM_REGION_USABLE, 0U},
    };
    MemoryMap mm = {reg, 3U};
    PmmFix f;
    init_fix(&f, &mm, NULL, 0U);
    CHECK(pmm_alloc_pages_dma(&f.pmm, 0U, 0U) == 0U);
    CHECK(pmm_alloc_pages_dma(&f.pmm, 1U, M1 + PG) == 0U);
    CHECK(pmm_alloc_pages_dma(&f.pmm, PMM_MAX_ORDER + 1U, G4) == 0U);
    size_t n = drain_dma4(&f.pmm, M16);
    CHECK(n == 240U);
    uint64_t hi = pmm_alloc_pages_dma(&f.pmm, 4U, G4);
    CHECK(hi >= M16 && (hi + (PG << 4U)) <= G4);
    CHECK(pmm_free_pages(&f.pmm, hi, 4U) == PMM_OK);
    for (size_t i = 0U; i < n; ++i) {
        CHECK(pmm_free_pages(&f.pmm, g_pages[i], 4U) == PMM_OK);
    }
    check_stats(&f.pmm, 0U);
    free(f.meta);
}

static void test_reclaim_regions(void) {
    const MemoryRegion reg[] = {
        {0U, M1, MEM_REGION_RESERVED, 0U},
        {M1, M4, MEM_REGION_USABLE, 0U},
        {UINT64_C(0x500000), UINT64_C(0x200000), MEM_REGION_RECLAIMABLE, 0U},
    };
    const PmmReserveRange res[] = {{UINT64_C(0x580000), UINT64_C(0x10000)}};
    MemoryMap mm = {reg, 3U};
    PmmFix f;
    init_fix(&f, &mm, NULL, 0U);
    uint64_t pin = pmm_alloc_pages(&f.pmm, 0U);
    CHECK(pin >= M1 && pin < UINT64_C(0x500000));
    CHECK(pmm_reclaim_regions(&f.pmm, &mm, res, 1U) == (512U - 16U));
    CHECK(pmm_reclaim_regions(&f.pmm, &mm, res, 1U) == 0U);
    (void)memset(g_seen, 0, sizeof(g_seen));
    g_seen[pin / PG] = 1U;
    size_t got = drain0(&f.pmm, 2048U);
    CHECK(got == (1024U + 496U - 1U));
    check_and_free0(&f.pmm, got, res, 1U);
    CHECK(pmm_free_pages(&f.pmm, pin, 0U) == PMM_OK);
    check_stats(&f.pmm, 0U);
    free(f.meta);
}

static void test_oom_and_free_errors(void) {
    const MemoryRegion reg[] = {
        {0U, M1, MEM_REGION_RESERVED, 0U},
        {M1, M1, MEM_REGION_USABLE, 0U},
    };
    MemoryMap mm = {reg, 2U};
    PmmFix f;
    PmmAllocator raw = {0};
    init_fix(&f, &mm, NULL, 0U);
    CHECK(pmm_alloc_pages(NULL, 0U) == 0U);
    CHECK(pmm_alloc_pages(&f.pmm, PMM_MAX_ORDER + 1U) == 0U);
    CHECK(pmm_free_pages(NULL, M1, 0U) == PMM_ERR_NULL);
    CHECK(pmm_free_pages(&raw, M1, 0U) != PMM_OK);
    CHECK(pmm_free_pages(&f.pmm, M1, PMM_MAX_ORDER + 1U) == PMM_ERR_INVALID_ARG);
    CHECK(pmm_free_pages(&f.pmm, M1 + 0x100U, 0U) == PMM_ERR_ALIGNMENT);
    CHECK(pmm_free_pages(&f.pmm, M1 + PG, 1U) == PMM_ERR_ALIGNMENT);
    CHECK(pmm_free_pages(&f.pmm, UINT64_C(0x90000000), 0U) == PMM_ERR_OUT_OF_RANGE);
    CHECK(pmm_free_pages(&f.pmm, 0U, 0U) != PMM_OK);
    size_t got = drain0(&f.pmm, 512U);
    CHECK(got == 256U && pmm_alloc_pages(&f.pmm, 0U) == 0U);
    CHECK(pmm_alloc_pages(&f.pmm, 3U) == 0U);
    check_stats(&f.pmm, 256U);
    CHECK(pmm_free_pages(&f.pmm, g_pages[0], 0U) == PMM_OK);
    CHECK(pmm_free_pages(&f.pmm, g_pages[0], 0U) == PMM_ERR_DOUBLE_FREE);
    for (size_t i = 1U; i < got; ++i) {
        CHECK(pmm_free_pages(&f.pmm, g_pages[i], 0U) == PMM_OK);
    }
    check_stats(&f.pmm, 0U);
    free(f.meta);
}

int main(void) {
    test_calc_and_meta();
    test_init_errors();
    test_reserved_exclusion();
    test_orders_and_coalescing();
    test_dma_bounds();
    test_reclaim_regions();
    test_oom_and_free_errors();
    (void)printf("PASS [AC-2C.02]: test_pmm_buddy\n");
    return 0;
}
