#include "arch_halt.h"
#include "arch_init.h"
#include "boot_info.h"
#include "kprintf.h"
#include "kstack.h"
#include "memory_map.h"
#include "pmm.h"
#include "slab.h"
#include "spinlock.h"
#include "vmm.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MEM_MAX_RESERVED 64U
#define MEM_LOW_RESERVE UINT64_C(0x100000)
#define MEM_PAGE_MASK (KERNEL_PAGE_SIZE - UINT64_C(1))
#define MEM_PTE_ADDR_MASK UINT64_C(0x000FFFFFFFFFF000)
#define MEM_KSTACK_VA_SPAN (UINT64_C(256) << 20U)

extern uint8_t __kernel_start[]; // NOLINT(bugprone-reserved-identifier)
extern uint8_t __kernel_end[];   // NOLINT(bugprone-reserved-identifier)

typedef struct RangeList {
    PmmReserveRange items[MEM_MAX_RESERVED];
    size_t count;
} RangeList;

static uint64_t g_hhdm_offset = UINT64_C(0);
static PmmAllocator g_pmm;
static AddressSpace g_kernel_aspace;
static SlabAllocator g_slab;
static KstackAllocator g_kstack;

static uint64_t hal_irq_save_disable(void *ctx) {
    (void)ctx;
    uint64_t flags = arch_read_rflags();
    arch_cli();
    return flags;
}

static void hal_irq_restore(void *ctx, uint64_t flags) {
    (void)ctx;
    if ((flags & ARCH_RFLAGS_IF) != UINT64_C(0)) {
        arch_sti();
    }
}

static void hal_cpu_relax(void *ctx) {
    (void)ctx;
    arch_pause();
}

static const SpinlockHalOps g_spinlock_hal = {
    hal_irq_save_disable,
    hal_irq_restore,
    hal_cpu_relax,
    NULL,
};

static uint64_t vmm_alloc_page(void *ctx) {
    (void)ctx;
    return pmm_alloc_pages(&g_pmm, 0U);
}

static void vmm_free_page(void *ctx, uint64_t phys) {
    (void)ctx;
    (void)pmm_free_pages(&g_pmm, phys, 0U);
}

static void *vmm_phys_to_ptr(void *ctx, uint64_t phys) {
    (void)ctx;
    /* Invariante: toda RAM fisica alocada esta mapeada linearmente no HHDM. */
    return (void *)(uintptr_t)(g_hhdm_offset + phys); // NOLINT(performance-no-int-to-ptr)
}

static const VmmOps g_vmm_ops = {
    vmm_alloc_page, vmm_free_page, vmm_phys_to_ptr, arch_tlb_shootdown, NULL,
};

static void *slab_alloc_pages(void *ctx, uint32_t order) {
    (void)ctx;
    uint64_t phys = pmm_alloc_pages(&g_pmm, order);
    if (phys == UINT64_C(0)) {
        return NULL;
    }
    /* Invariante: pagina fisica retornada pelo PMM reside no HHDM. */
    return (void *)(uintptr_t)(g_hhdm_offset + phys); // NOLINT(performance-no-int-to-ptr)
}

static void slab_free_pages(void *ctx, void *ptr, uint32_t order) {
    (void)ctx;
    if (ptr == NULL) {
        return;
    }
    uint64_t va = (uint64_t)(uintptr_t)ptr;
    if (va < g_hhdm_offset) {
        return;
    }
    (void)pmm_free_pages(&g_pmm, va - g_hhdm_offset, order);
}

static const SlabPageOps g_slab_ops = {slab_alloc_pages, slab_free_pages, NULL};
static const KstackFrameOps g_kstack_frames = {vmm_alloc_page, vmm_free_page, NULL};

static uint64_t align_up_4k(uint64_t val) {
    if (val > (UINT64_MAX - MEM_PAGE_MASK)) {
        return UINT64_C(0);
    }
    return (val + MEM_PAGE_MASK) & ~MEM_PAGE_MASK;
}

static uint64_t range_end_sat(uint64_t base, uint64_t len) {
    return (len > (UINT64_MAX - base)) ? UINT64_MAX : (base + len);
}

static bool add_reserved(RangeList *list, uint64_t base, uint64_t len) {
    if (len == UINT64_C(0)) {
        return true;
    }
    if (list->count > 0U) {
        PmmReserveRange *last = &list->items[list->count - 1U];
        if (range_end_sat(last->phys_base, last->length) == base) {
            last->length = (len > (UINT64_MAX - last->length)) ? (UINT64_MAX - last->phys_base)
                                                               : last->length + len;
            return true;
        }
    }
    if (list->count >= MEM_MAX_RESERVED) {
        return false;
    }
    list->items[list->count++] = (PmmReserveRange){.phys_base = base, .length = len};
    return true;
}

static bool reserve_virt_range(RangeList *list, uint64_t virt, uint64_t len) {
    if (len == UINT64_C(0) || len > (UINT64_MAX - virt)) {
        return len == UINT64_C(0);
    }
    uint64_t start = virt & ~MEM_PAGE_MASK;
    uint64_t end = align_up_4k(virt + len);
    if (end == UINT64_C(0)) {
        return false;
    }
    for (uint64_t va = start; va < end; va += KERNEL_PAGE_SIZE) {
        uint64_t phys = UINT64_C(0);
        if (!arch_early_mmu_virt_to_phys(va, &phys) ||
            !add_reserved(list, phys & MEM_PTE_ADDR_MASK, KERNEL_PAGE_SIZE)) {
            return false;
        }
    }
    return true;
}

static bool collect_reserved_ranges(const BootInfo *info, RangeList *list) {
    uint64_t kstart = (uint64_t)(uintptr_t)__kernel_start;
    uint64_t klen = (uint64_t)((uintptr_t)__kernel_end - (uintptr_t)__kernel_start);
    bool ok = (add_reserved(list, UINT64_C(0), MEM_LOW_RESERVE) &&
               reserve_virt_range(list, kstart, klen) &&
               reserve_virt_range(list, (uint64_t)(uintptr_t)info, sizeof(BootInfo))) != 0;
    if (ok && info->mmap.entries != NULL && info->mmap.count > 0U) {
        ok = (info->mmap.count <= (UINT64_MAX / sizeof(MemoryRegion)) &&
              reserve_virt_range(list, (uint64_t)(uintptr_t)info->mmap.entries,
                                 info->mmap.count * sizeof(MemoryRegion))) != 0;
    }
    if (ok && info->initrd.size > UINT64_C(0)) {
        ok = add_reserved(list, info->initrd.phys_base, info->initrd.size);
    }
    const FramebufferInfo *fb = &info->framebuffer;
    if (ok && fb->phys_base != UINT64_C(0) && fb->height > 0U && fb->pitch > 0U) {
        ok = add_reserved(list, fb->phys_base, (uint64_t)fb->height * (uint64_t)fb->pitch);
    }
    return (ok && add_reserved(list, arch_read_cr3() & MEM_PTE_ADDR_MASK, KERNEL_PAGE_SIZE)) != 0;
}

static uint64_t first_overlap_end(uint64_t start, uint64_t end, const RangeList *list) {
    for (size_t i = 0U; i < list->count; ++i) {
        uint64_t rstart = list->items[i].phys_base;
        uint64_t rend = range_end_sat(rstart, list->items[i].length);
        if (rstart < end && rend > start) {
            return align_up_4k(rend);
        }
    }
    return UINT64_C(0);
}

static bool hhdm_covers_range(uint64_t phys, uint64_t len) {
    uint64_t mapped = UINT64_C(0);
    if (!arch_early_mmu_virt_to_phys(g_hhdm_offset + phys, &mapped) || mapped != phys) {
        return false;
    }
    uint64_t last = phys + len - KERNEL_PAGE_SIZE;
    return (arch_early_mmu_virt_to_phys(g_hhdm_offset + last, &mapped) && mapped == last) != 0;
}

static uint64_t find_meta_phys(const MemoryMap *mmap, uint64_t meta_aligned,
                               const RangeList *list) {
    for (uint64_t i = 0U; i < mmap->count; ++i) {
        if (mmap->entries[i].kind != MEM_REGION_USABLE) {
            continue;
        }
        uint64_t cur = align_up_4k(mmap->entries[i].phys_base);
        cur = (cur < MEM_LOW_RESERVE) ? MEM_LOW_RESERVE : cur;
        uint64_t end =
            range_end_sat(mmap->entries[i].phys_base, mmap->entries[i].length) & ~MEM_PAGE_MASK;
        while (cur <= end && (end - cur) >= meta_aligned) {
            uint64_t skip = first_overlap_end(cur, cur + meta_aligned, list);
            if (skip == UINT64_C(0) && hhdm_covers_range(cur, meta_aligned)) {
                return cur;
            }
            if (skip <= cur) {
                break;
            }
            cur = skip;
        }
    }
    return UINT64_C(0);
}

static bool init_subsystems(const BootInfo *info, const RangeList *res, void *meta_buf,
                            uint64_t meta_aligned) {
    PmmInitConfig pcfg = {&info->mmap, res->items, res->count, meta_buf, (size_t)meta_aligned};
    if (pmm_init(&g_pmm, &pcfg) != PMM_OK) {
        return false;
    }
    (void)pmm_reclaim_regions(&g_pmm, &info->mmap, res->items, res->count);
    KstackConfig kcfg = {
        &g_kernel_aspace,
        &g_kstack_frames,
        KERNEL_HEAP_BASE,
        KERNEL_HEAP_BASE + MEM_KSTACK_VA_SPAN,
    };
    uint64_t cr3 = arch_read_cr3() & MEM_PTE_ADDR_MASK;
    if (vmm_init(&g_kernel_aspace, cr3, UINT64_C(0), &g_vmm_ops) != VMM_OK ||
        slab_init(&g_slab, &g_slab_ops) != SLAB_OK || kstack_init(&g_kstack, &kcfg) != KSTACK_OK) {
        return false;
    }
    atomic_store_explicit(&g_kernel_aspace.active_cpu_mask, arch_smp_online_mask(),
                          memory_order_release);
    slab_set_global(&g_slab);
    return true;
}

bool arch_mem_init(const BootInfo *info) {
    if (info == NULL || info->hhdm_offset == UINT64_C(0)) {
        return false;
    }
    g_hhdm_offset = info->hhdm_offset;
    spinlock_set_hal(&g_spinlock_hal);

    RangeList res = {.count = 0U};
    size_t meta_bytes = pmm_meta_bytes_for_pages(pmm_calc_total_pages(&info->mmap));
    uint64_t meta_aligned = (meta_bytes == SIZE_MAX) ? UINT64_C(0) : align_up_4k(meta_bytes);
    if (meta_aligned == UINT64_C(0) || !collect_reserved_ranges(info, &res)) {
        return false;
    }
    uint64_t meta_phys = find_meta_phys(&info->mmap, meta_aligned, &res);
    if (meta_phys == UINT64_C(0) || !add_reserved(&res, meta_phys, meta_aligned)) {
        return false;
    }
    /* Invariante: meta_phys foi verificado dentro do HHDM e reservado no PMM. */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    void *meta_buf = (void *)(uintptr_t)(g_hhdm_offset + meta_phys);
    if (!init_subsystems(info, &res, meta_buf, meta_aligned)) {
        return false;
    }
    PmmStats st = {0};
    pmm_get_stats(&g_pmm, &st);
    kprintf("ft_kernel: PMM/VMM/Slab/Kstack ready (free_pages=%lu)\n",
            (unsigned long)st.free_pages);
    return true;
}

#ifdef KERNEL_TEST_EXIT
bool arch_mem_get_handles(ArchMemHandles *out) {
    if (out == NULL) {
        return false;
    }
    *out = (ArchMemHandles){
        .hhdm_offset = g_hhdm_offset,
        .pmm = &g_pmm,
        .aspace = &g_kernel_aspace,
        .slab = &g_slab,
        .kstack = &g_kstack,
    };
    return true;
}
#endif
