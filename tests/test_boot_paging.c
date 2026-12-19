#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "elf_loader.h"
#include "memory_map.h"
#include "paging_builder.h"

#define TEST_PG_COUNT 64U
#define TEST_PG_BASE UINT64_C(0x00400000)
#define TEST_TWO_MIB UINT64_C(0x00200000)

typedef struct PagePool {
    _Alignas(4096) uint8_t mem[TEST_PG_COUNT * 4096U];
    size_t used;
    bool fail_alloc;
} PagePool;

typedef struct WalkResult {
    bool mapped;
    bool is_huge_2m;
    uint64_t phys;
    uint64_t entry;
} WalkResult;

static int pool_alloc_zeroed(void *ctx, uint64_t *out_phys) {
    PagePool *p = (PagePool *)ctx;
    if (p->fail_alloc || p->used >= TEST_PG_COUNT) {
        return -1;
    }
    uint8_t *slot = &p->mem[p->used * 4096U];
    memset(slot, 0, 4096U);
    *out_phys = TEST_PG_BASE + (uint64_t)(p->used * 4096U);
    p->used++;
    return 0;
}

static void *pool_phys_to_ptr(void *ctx, uint64_t phys) {
    PagePool *p = (PagePool *)ctx;
    if (phys < TEST_PG_BASE || phys - TEST_PG_BASE >= sizeof(p->mem)) {
        return NULL;
    }
    return &p->mem[phys - TEST_PG_BASE];
}

static PageAllocOps make_pool_ops(PagePool *pool, bool fail) {
    pool->used = 0;
    pool->fail_alloc = fail;
    PageAllocOps ops = {
        .ctx = pool,
        .alloc_zeroed_page = pool_alloc_zeroed,
        .phys_to_ptr = pool_phys_to_ptr,
    };
    return ops;
}

static const uint64_t *next_table(PagePool *pool, uint64_t table_phys, size_t idx) {
    const uint64_t *tbl = (const uint64_t *)pool_phys_to_ptr(pool, table_phys);
    uint64_t entry = tbl[idx];
    if ((entry & PTE_PRESENT) == 0U) {
        return NULL;
    }
    assert((entry & PTE_RW) != 0U && (entry & PTE_NX) == 0U);
    return (const uint64_t *)pool_phys_to_ptr(pool, entry & PTE_ADDR_MASK);
}

static WalkResult walk_4level(PagePool *pool, uint64_t pml4_phys, uint64_t virt) {
    WalkResult res = {0};
    const uint64_t *pdpt = next_table(pool, pml4_phys, (virt >> 39U) & 0x1FFU);
    if (pdpt == NULL) {
        return res;
    }
    uint64_t e3 = pdpt[(virt >> 30U) & 0x1FFU];
    if ((e3 & PTE_PRESENT) == 0U) {
        return res;
    }
    assert((e3 & PTE_RW) != 0U && (e3 & PTE_NX) == 0U);
    const uint64_t *pd = (const uint64_t *)pool_phys_to_ptr(pool, e3 & PTE_ADDR_MASK);
    uint64_t e2 = pd[(virt >> 21U) & 0x1FFU];
    if ((e2 & PTE_PRESENT) == 0U) {
        return res;
    }
    if ((e2 & PTE_PS) != 0U) {
        res = (WalkResult){true, true, (e2 & PTE_ADDR_MASK) + (virt & (TEST_TWO_MIB - 1U)), e2};
        return res;
    }
    assert((e2 & PTE_RW) != 0U && (e2 & PTE_NX) == 0U);
    const uint64_t *pt = (const uint64_t *)pool_phys_to_ptr(pool, e2 & PTE_ADDR_MASK);
    uint64_t e1 = pt[(virt >> 12U) & 0x1FFU];
    if ((e1 & PTE_PRESENT) == 0U) {
        return res;
    }
    res = (WalkResult){true, false, (e1 & PTE_ADDR_MASK) + (virt & 0xFFFU), e1};
    return res;
}

static LoadedKernel make_sample_kernel(void) {
    LoadedKernel k = {0};
    k.entry_virt = KERNEL_IMAGE_BASE;
    k.virt_base = KERNEL_IMAGE_BASE;
    k.phys_base = 0x200000;
    k.total_pages = 3;
    k.segment_count = 3;
    k.segments[0] = (LoadedSegment){KERNEL_IMAGE_BASE, 0x200000, 1, ELF_PF_R | ELF_PF_X, 0};
    k.segments[1] = (LoadedSegment){KERNEL_IMAGE_BASE + 0x1000, 0x201000, 1, ELF_PF_R, 0};
    k.segments[2] =
        (LoadedSegment){KERNEL_IMAGE_BASE + 0x2000, 0x202000, 1, ELF_PF_R | ELF_PF_W, 0};
    return k;
}

static void assert_kernel_perms(PagePool *pool, uint64_t pml4_phys) {
    WalkResult text = walk_4level(pool, pml4_phys, KERNEL_IMAGE_BASE);
    assert(text.mapped && !text.is_huge_2m && text.phys == 0x200000);
    assert((text.entry & (PTE_PRESENT | PTE_RW | PTE_NX)) == PTE_PRESENT);

    WalkResult rodata = walk_4level(pool, pml4_phys, KERNEL_IMAGE_BASE + 0x1000);
    assert(rodata.mapped && !rodata.is_huge_2m && rodata.phys == 0x201000);
    assert((rodata.entry & (PTE_PRESENT | PTE_RW | PTE_NX)) == (PTE_PRESENT | PTE_NX));

    WalkResult data = walk_4level(pool, pml4_phys, KERNEL_IMAGE_BASE + 0x2000);
    assert(data.mapped && !data.is_huge_2m && data.phys == 0x202000);
    assert((data.entry & (PTE_PRESENT | PTE_RW | PTE_NX)) == (PTE_PRESENT | PTE_RW | PTE_NX));
}

static void assert_id_and_hhdm(PagePool *pool, uint64_t pml4_phys) {
    assert(!walk_4level(pool, pml4_phys, 0x0).mapped);

    WalkResult id_rx = walk_4level(pool, pml4_phys, 0x100000);
    assert(id_rx.mapped && !id_rx.is_huge_2m && id_rx.phys == 0x100000);
    assert((id_rx.entry & (PTE_PRESENT | PTE_RW | PTE_NX)) == PTE_PRESENT);

    WalkResult id_rw = walk_4level(pool, pml4_phys, 0x101000);
    assert(id_rw.mapped && !id_rw.is_huge_2m && id_rw.phys == 0x101000);
    assert((id_rw.entry & (PTE_PRESENT | PTE_RW | PTE_NX)) == (PTE_PRESENT | PTE_RW | PTE_NX));

    WalkResult hhdm0 = walk_4level(pool, pml4_phys, KERNEL_HHDM_BASE);
    assert(hhdm0.mapped && hhdm0.is_huge_2m && hhdm0.phys == 0x0);
    assert((hhdm0.entry & (PTE_PRESENT | PTE_RW | PTE_PS | PTE_NX)) ==
           (PTE_PRESENT | PTE_RW | PTE_PS | PTE_NX));
}

static void test_valid_full_walk(void) {
    PagePool pool;
    PageAllocOps ops = make_pool_ops(&pool, false);
    LoadedKernel k = make_sample_kernel();
    PhysRange id_ranges[2] = {
        {.phys_start = 0x100000, .length = 0x1000, .writable = false, .executable = true},
        {.phys_start = 0x101000, .length = 0x1000, .writable = true, .executable = false},
    };
    PagingRequest req = {
        .kernel = &k,
        .hhdm_size = 4U * TEST_TWO_MIB,
        .identity_ranges = id_ranges,
        .identity_count = 2,
    };
    uint64_t pml4_phys = 0;

    assert(paging_build_pml4(&req, &ops, &pml4_phys) == PAGING_OK);
    assert(pml4_phys != 0 && (pml4_phys % KERNEL_PAGE_SIZE) == 0);
    assert_id_and_hhdm(&pool, pml4_phys);
    assert_kernel_perms(&pool, pml4_phys);
}

static void test_paging_rejections(void) {
    PagePool pool;
    PageAllocOps ops = make_pool_ops(&pool, false);
    LoadedKernel k = make_sample_kernel();
    PagingRequest req = {
        .kernel = &k, .hhdm_size = TEST_TWO_MIB, .identity_ranges = NULL, .identity_count = 0};
    uint64_t pml4 = 0;

    assert(paging_build_pml4(NULL, &ops, &pml4) == PAGING_ERR_NULL);
    assert(paging_build_pml4(&req, NULL, &pml4) == PAGING_ERR_NULL);
    assert(paging_build_pml4(&req, &ops, NULL) == PAGING_ERR_NULL);

    k.segments[0].flags = ELF_PF_R | ELF_PF_W | ELF_PF_X;
    assert(paging_build_pml4(&req, &ops, &pml4) == PAGING_ERR_WX_VIOLATION);

    k = make_sample_kernel();
    k.segments[0].virt_start = UINT64_C(0x0000800000000000);
    assert(paging_build_pml4(&req, &ops, &pml4) == PAGING_ERR_NON_CANONICAL);

    k = make_sample_kernel();
    req.hhdm_size = 0x1000; /* nao multiplo de 2 MiB */
    assert(paging_build_pml4(&req, &ops, &pml4) == PAGING_ERR_ALIGNMENT);

    req.hhdm_size = (KERNEL_HHDM_END - KERNEL_HHDM_BASE + 1U) + TEST_TWO_MIB;
    assert(paging_build_pml4(&req, &ops, &pml4) == PAGING_ERR_HHDM_LIMIT);

    req.hhdm_size = TEST_TWO_MIB;
    PageAllocOps fail_ops = make_pool_ops(&pool, true);
    assert(paging_build_pml4(&req, &fail_ops, &pml4) == PAGING_ERR_ALLOC);
}

static void test_table_boundary_crossing(void) {
    PagePool pool;
    PageAllocOps ops = make_pool_ops(&pool, false);
    LoadedKernel k = make_sample_kernel();
    /* Cruza fronteira de 2 MiB em map_4k_range (exige troca de PT cacheada). */
    PhysRange id_range = {
        .phys_start = TEST_TWO_MIB - 0x1000,
        .length = 0x2000,
        .writable = true,
        .executable = false,
    };
    /* Cruza fronteira de 1 GiB em map_hhdm_2m (exige troca de PD cacheada). */
    PagingRequest req = {
        .kernel = &k,
        .hhdm_size = UINT64_C(0x40200000), /* 1 GiB + 2 MiB (513 huge pages) */
        .identity_ranges = &id_range,
        .identity_count = 1,
    };
    uint64_t pml4 = 0;
    assert(paging_build_pml4(&req, &ops, &pml4) == PAGING_OK);

    WalkResult r_lo = walk_4level(&pool, pml4, TEST_TWO_MIB - 0x1000);
    WalkResult r_hi = walk_4level(&pool, pml4, TEST_TWO_MIB);
    assert(r_lo.mapped && !r_lo.is_huge_2m && r_lo.phys == TEST_TWO_MIB - 0x1000);
    assert(r_hi.mapped && !r_hi.is_huge_2m && r_hi.phys == TEST_TWO_MIB);

    WalkResult h_last = walk_4level(&pool, pml4, KERNEL_HHDM_BASE + UINT64_C(0x40000000));
    assert(h_last.mapped && h_last.is_huge_2m && h_last.phys == UINT64_C(0x40000000));
    assert((h_last.entry & (PTE_PRESENT | PTE_RW | PTE_PS | PTE_NX)) ==
           (PTE_PRESENT | PTE_RW | PTE_PS | PTE_NX));
}

int main(void) {
    test_valid_full_walk();
    test_paging_rejections();
    test_table_boundary_crossing();
    printf("PASS [AC-1.04]: test_boot_paging\n");
    return 0;
}
