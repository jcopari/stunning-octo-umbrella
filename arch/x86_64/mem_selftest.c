#ifdef KERNEL_TEST_EXIT
#include "arch_init.h"
#include "hal_apic.h"
#include "kstack.h"
#include "memory_map.h"
#include "pmm.h"
#include "slab.h"
#include "vmm.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MEM_TEST_TLB_VA (KERNEL_HEAP_BASE + (UINT64_C(256) << 20U))

static bool test_pmm_roundtrip(const ArchMemHandles *h) {
    uint64_t p0 = pmm_alloc_pages(h->pmm, 0U);
    uint64_t p3 = pmm_alloc_pages(h->pmm, 3U);
    if (p0 == UINT64_C(0) || p3 == UINT64_C(0) || (p3 & ((KERNEL_PAGE_SIZE << 3U) - 1U)) != 0U) {
        return false;
    }
    /* Invariante: paginas recem-alocadas do PMM estao no HHDM. */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    volatile uint64_t *m0 = (volatile uint64_t *)(uintptr_t)(h->hhdm_offset + p0);
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    volatile uint64_t *m3 = (volatile uint64_t *)(uintptr_t)(h->hhdm_offset + p3);
    *m0 = UINT64_C(0x1122334455667788);
    *m3 = UINT64_C(0x8877665544332211);
    bool data_ok =
        ((*m0 == UINT64_C(0x1122334455667788)) && (*m3 == UINT64_C(0x8877665544332211))) != 0;
    bool free_ok = ((pmm_free_pages(h->pmm, p0, 0U) == PMM_OK) &&
                    (pmm_free_pages(h->pmm, p3, 3U) == PMM_OK)) != 0;
    PmmStats st = {0};
    pmm_get_stats(h->pmm, &st);
    return (data_ok && free_ok && st.allocated_pages == UINT64_C(0)) != 0;
}

static bool test_slab_roundtrip(const ArchMemHandles *h) {
    uint8_t *a = (uint8_t *)kmalloc(64U);
    uint8_t *b = (uint8_t *)kmalloc(4096U);
    if (a == NULL || b == NULL) {
        return false;
    }
    bool aligned = ((((uintptr_t)a & 0xFU) == 0U) && (((uintptr_t)b & 0xFU) == 0U)) != 0;
    for (size_t i = 0U; i < 64U; ++i) {
        a[i] = (uint8_t)(i ^ 0x5AU);
    }
    b[0] = 0xAAU;
    b[4095] = 0x55U;
    bool data_ok = ((a[0] == 0x5AU) && (a[63] == (uint8_t)(63U ^ 0x5AU)) && (b[0] == 0xAAU) &&
                    (b[4095] == 0x55U)) != 0;
    kfree(a);
    kfree(b);
    SlabStats st = {0};
    slab_get_stats(h->slab, &st);
    return (aligned && data_ok && st.active_objects == UINT64_C(0) &&
            st.large_allocs == UINT64_C(0)) != 0;
}

static bool test_tlb_shootdown(const ArchMemHandles *h) {
    uint32_t online = hal_smp_online_count();
    atomic_store_explicit(&h->aspace->active_cpu_mask, arch_smp_online_mask(),
                          memory_order_release);
    uint64_t frame = pmm_alloc_pages(h->pmm, 0U);
    if (frame == UINT64_C(0)) {
        return false;
    }
    VmmMapReq req = {MEM_TEST_TLB_VA, frame, VMM_FLAG_WRITE, VMM_CACHE_WC};
    if (vmm_map(h->aspace, &req) != VMM_OK) {
        (void)pmm_free_pages(h->pmm, frame, 0U);
        return false;
    }
    /* Invariante: MEM_TEST_TLB_VA acabou de ser mapeado RW+WC neste AddressSpace. */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    volatile uint64_t *p = (volatile uint64_t *)(uintptr_t)MEM_TEST_TLB_VA;
    *p = UINT64_C(0xA55A1234FEDCBA98);
    bool data_ok = (*p == UINT64_C(0xA55A1234FEDCBA98));
    uint64_t out_phys = UINT64_C(0);
    bool unmap_ok = ((vmm_unmap(h->aspace, MEM_TEST_TLB_VA, true, &out_phys) == VMM_OK) &&
                     (out_phys == frame)) != 0;
    uint64_t expected_acks = (online > 0U) ? (uint64_t)(online - 1U) : UINT64_C(0);
    return (data_ok && unmap_ok && arch_tlb_shootdown_last_acks() >= expected_acks) != 0;
}

static bool test_guard_pf(const ArchMemHandles *h) {
    KstackInfo ks = {0};
    if (kstack_alloc(h->kstack, KSTACK_DEFAULT_PAGES, &ks) != KSTACK_OK) {
        return false;
    }
    bool pf_ok = arch_run_guard_pf_test(ks.guard_bottom);
    return ((kstack_free(h->kstack, &ks) == KSTACK_OK) && pf_ok) != 0;
}

bool arch_run_mem_self_tests(MemTestResults *out) {
    ArchMemHandles h = {0};
    if (out == NULL || !arch_mem_get_handles(&h)) {
        return false;
    }
    *out = (MemTestResults){
        .pat_ok = arch_smp_all_pat_ok(),
        .pmm_ok = test_pmm_roundtrip(&h),
        .slab_ok = test_slab_roundtrip(&h),
        .tlb_sd_ok = test_tlb_shootdown(&h),
        .guard_pf_ok = test_guard_pf(&h),
    };
    return (out->pat_ok && out->pmm_ok && out->slab_ok && out->tlb_sd_ok && out->guard_pf_ok) != 0;
}
#endif
