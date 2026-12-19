#include "pmm.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "compiler.h"
#include "memory_map.h"
#include "spinlock.h"

#define PMM_STATE_RESERVED 0U
#define PMM_STATE_FREE 1U
#define PMM_STATE_ALLOCATED 2U
#define PMM_ORDER_TAIL UINT8_C(0xFF)
#define PMM_PAGE_SHIFT 12U
#define PMM_LOW_MEM_PAGES (UINT64_C(0x100000) >> PMM_PAGE_SHIFT)

static uint64_t region_end_sat(uint64_t base, uint64_t length) {
    return (length > (UINT64_MAX - base)) ? UINT64_MAX : (base + length);
}

static bool is_page_reserved(uint64_t pfn, const PmmReserveRange *res, size_t count) {
    if (pfn < PMM_LOW_MEM_PAGES) {
        return true;
    }
    for (size_t i = 0U; i < count; ++i) {
        if (res[i].length == 0U) {
            continue;
        }
        uint64_t start_pfn = res[i].phys_base >> PMM_PAGE_SHIFT;
        uint64_t last_pfn =
            (region_end_sat(res[i].phys_base, res[i].length) - 1U) >> PMM_PAGE_SHIFT;
        if (pfn >= start_pfn && pfn <= last_pfn) {
            return true;
        }
    }
    return false;
}

static void freelist_push(PmmAllocator *pmm, uint32_t pfn, uint32_t order) {
    uint32_t head = pmm->free_heads[order];
    pmm->frames[pfn] = (PmmFrameMeta){head, PMM_PFN_NONE, PMM_STATE_FREE, (uint8_t)order, 0U};
    if (head != PMM_PFN_NONE) {
        pmm->frames[head].prev = pfn;
    }
    pmm->free_heads[order] = pfn;
    pmm->free_counts[order] += 1U;
    pmm->free_order_mask |= (UINT32_C(1) << order);
}

static inline void freelist_remove(PmmAllocator *pmm, uint32_t pfn, uint32_t order) {
    PmmFrameMeta *m = &pmm->frames[pfn];
    uint32_t *prev_link =
        (m->prev != PMM_PFN_NONE) ? &pmm->frames[m->prev].next : &pmm->free_heads[order];
    *prev_link = m->next;
    if (m->next != PMM_PFN_NONE) {
        pmm->frames[m->next].prev = m->prev;
    }
    m->prev = PMM_PFN_NONE;
    m->next = PMM_PFN_NONE;
    pmm->free_counts[order] -= 1U;
    if (pmm->free_heads[order] == PMM_PFN_NONE) {
        pmm->free_order_mask &= ~(UINT32_C(1) << order);
    }
}

static void buddy_insert_coalesce(PmmAllocator *pmm, uint32_t pfn, uint32_t order) {
    while (order < PMM_MAX_ORDER) {
        uint32_t span = UINT32_C(1) << order;
        uint32_t buddy = pfn ^ span;
        if (((uint64_t)buddy + span) > pmm->total_pages ||
            pmm->frames[buddy].state != PMM_STATE_FREE || pmm->frames[buddy].order != order) {
            break;
        }
        freelist_remove(pmm, buddy, order);
        uint32_t absorbed = (buddy < pfn) ? pfn : buddy;
        pmm->frames[absorbed].state = PMM_STATE_FREE;
        pmm->frames[absorbed].order = PMM_ORDER_TAIL;
        pfn = (buddy < pfn) ? buddy : pfn;
        order += 1U;
    }
    freelist_push(pmm, pfn, order);
}

static uint64_t take_and_split(PmmAllocator *pmm, uint32_t pfn, uint32_t found, uint32_t target) {
    freelist_remove(pmm, pfn, found);
    while (found > target) {
        found -= 1U;
        freelist_push(pmm, pfn + (UINT32_C(1) << found), found);
    }
    uint64_t pages = UINT64_C(1) << target;
    pmm->frames[pfn].state = PMM_STATE_ALLOCATED;
    pmm->frames[pfn].order = (uint8_t)target;
    pmm->free_pages -= pages;
    pmm->allocated_pages += pages;
    return (uint64_t)pfn << PMM_PAGE_SHIFT;
}

static size_t add_region_pages(PmmAllocator *pmm, const MemoryRegion *reg,
                               const PmmReserveRange *res, size_t res_count) {
    if (reg->length == 0U) {
        return 0U;
    }
    uint64_t mask = KERNEL_PAGE_SIZE - 1U;
    uint64_t start_pfn = (reg->phys_base > (UINT64_MAX - mask))
                             ? (UINT64_MAX >> PMM_PAGE_SHIFT)
                             : ((reg->phys_base + mask) >> PMM_PAGE_SHIFT);
    uint64_t end_pfn = region_end_sat(reg->phys_base, reg->length) >> PMM_PAGE_SHIFT;
    end_pfn = (end_pfn > pmm->total_pages) ? pmm->total_pages : end_pfn;
    size_t added = 0U;
    for (uint64_t pfn = start_pfn; pfn < end_pfn; ++pfn) {
        if (pmm->frames[pfn].state == PMM_STATE_RESERVED &&
            !is_page_reserved(pfn, res, res_count)) {
            buddy_insert_coalesce(pmm, (uint32_t)pfn, 0U);
            pmm->free_pages += 1U;
            pmm->reserved_pages -= 1U;
            added += 1U;
        }
    }
    return added;
}

static void reset_meta(PmmAllocator *pmm, uint64_t total, void *meta_buf) {
    *pmm = (PmmAllocator){.frames = meta_buf, .total_pages = total, .reserved_pages = total};
    spinlock_init(&pmm->lock);
    for (uint32_t o = 0U; o < PMM_NUM_ORDERS; ++o) {
        pmm->free_heads[o] = PMM_PFN_NONE;
    }
    for (uint64_t i = 0U; i < total; ++i) {
        pmm->frames[i] = (PmmFrameMeta){PMM_PFN_NONE, PMM_PFN_NONE, PMM_STATE_RESERVED, 0U, 0U};
    }
}

static PmmError validate_init_cfg(const PmmInitConfig *cfg, uint64_t *out_total) {
    if (cfg->meta_buf == NULL) {
        return PMM_ERR_NO_META;
    }
    if (cfg->mmap == NULL || cfg->mmap->entries == NULL || cfg->mmap->count == 0U ||
        (cfg->reserved_count > 0U && cfg->reserved == NULL)) {
        return PMM_ERR_INVALID_ARG;
    }
    uint64_t total = pmm_calc_total_pages(cfg->mmap);
    if (total == 0U || total >= (uint64_t)PMM_PFN_NONE) {
        return PMM_ERR_INVALID_ARG;
    }
    size_t need = pmm_meta_bytes_for_pages(total);
    if (need == SIZE_MAX || cfg->meta_bytes < need) {
        return PMM_ERR_NO_META;
    }
    *out_total = total;
    return PMM_OK;
}

static uint32_t find_dma_block(const PmmAllocator *pmm, uint32_t order, uint64_t max_start,
                               uint32_t *out_found) {
    for (uint32_t k = order; k <= PMM_MAX_ORDER; ++k) {
        for (uint32_t pfn = pmm->free_heads[k]; pfn != PMM_PFN_NONE; pfn = pmm->frames[pfn].next) {
            if (((uint64_t)pfn << PMM_PAGE_SHIFT) <= max_start) {
                *out_found = k;
                return pfn;
            }
        }
    }
    return PMM_PFN_NONE;
}

uint64_t pmm_calc_total_pages(const MemoryMap *mmap) {
    if (mmap == NULL || mmap->entries == NULL || mmap->count == 0U) {
        return 0U;
    }
    uint64_t max_page = 0U;
    for (uint64_t i = 0U; i < mmap->count; ++i) {
        const MemoryRegion *r = &mmap->entries[i];
        if ((r->kind != MEM_REGION_USABLE && r->kind != MEM_REGION_RECLAIMABLE) ||
            r->length == 0U) {
            continue;
        }
        uint64_t end_page = region_end_sat(r->phys_base, r->length) >> PMM_PAGE_SHIFT;
        max_page = (end_page > max_page) ? end_page : max_page;
    }
    return max_page;
}

size_t pmm_meta_bytes_for_pages(uint64_t total_pages) {
    if (total_pages == 0U) {
        return 0U;
    }
    uint64_t max_pages = (uint64_t)(SIZE_MAX / sizeof(PmmFrameMeta));
    return (total_pages > max_pages) ? SIZE_MAX : ((size_t)total_pages * sizeof(PmmFrameMeta));
}

PmmError pmm_init(PmmAllocator *pmm, const PmmInitConfig *cfg) {
    if (pmm == NULL || cfg == NULL) {
        return PMM_ERR_NULL;
    }
    uint64_t total = 0U;
    PmmError err = validate_init_cfg(cfg, &total);
    if (err != PMM_OK) {
        return err;
    }
    reset_meta(pmm, total, cfg->meta_buf);
    for (uint64_t i = 0U; i < cfg->mmap->count; ++i) {
        if (cfg->mmap->entries[i].kind == MEM_REGION_USABLE) {
            (void)add_region_pages(pmm, &cfg->mmap->entries[i], cfg->reserved, cfg->reserved_count);
        }
    }
    pmm->initialized = true;
    return PMM_OK;
}

size_t pmm_reclaim_regions(PmmAllocator *pmm, const MemoryMap *mmap,
                           const PmmReserveRange *reserved, size_t reserved_count) {
    if (pmm == NULL || !pmm->initialized || mmap == NULL || mmap->entries == NULL ||
        (reserved_count > 0U && reserved == NULL)) {
        return 0U;
    }
    uint64_t flags = spinlock_lock_irqsave(&pmm->lock);
    size_t reclaimed = 0U;
    for (uint64_t i = 0U; i < mmap->count; ++i) {
        if (mmap->entries[i].kind == MEM_REGION_RECLAIMABLE) {
            reclaimed += add_region_pages(pmm, &mmap->entries[i], reserved, reserved_count);
        }
    }
    spinlock_unlock_irqrestore(&pmm->lock, flags);
    return reclaimed;
}

uint64_t pmm_alloc_pages(PmmAllocator *pmm, uint32_t order) {
    if (FT_UNLIKELY(pmm == NULL || !pmm->initialized || order > PMM_MAX_ORDER)) {
        return 0U;
    }
    uint64_t flags = spinlock_lock_irqsave(&pmm->lock);
    uint32_t avail = pmm->free_order_mask >> order;
    uint64_t phys = 0U;
    if (FT_LIKELY(avail != 0U)) {
        uint32_t found = order + (uint32_t)__builtin_ctz(avail);
        phys = take_and_split(pmm, pmm->free_heads[found], found, order);
    }
    spinlock_unlock_irqrestore(&pmm->lock, flags);
    return phys;
}

uint64_t pmm_alloc_pages_dma(PmmAllocator *pmm, uint32_t order, uint64_t max_phys) {
    if (pmm == NULL || !pmm->initialized || order > PMM_MAX_ORDER ||
        max_phys < (KERNEL_PAGE_SIZE << order)) {
        return 0U;
    }
    uint64_t flags = spinlock_lock_irqsave(&pmm->lock);
    uint32_t found = 0U;
    uint32_t pfn = find_dma_block(pmm, order, max_phys - (KERNEL_PAGE_SIZE << order), &found);
    uint64_t phys = (pfn != PMM_PFN_NONE) ? take_and_split(pmm, pfn, found, order) : 0U;
    spinlock_unlock_irqrestore(&pmm->lock, flags);
    return phys;
}

PmmError pmm_free_pages(PmmAllocator *pmm, uint64_t phys, uint32_t order) {
    if (FT_UNLIKELY(pmm == NULL)) {
        return PMM_ERR_NULL;
    }
    if (FT_UNLIKELY(!pmm->initialized || order > PMM_MAX_ORDER)) {
        return PMM_ERR_INVALID_ARG;
    }
    if (FT_UNLIKELY((phys & ((KERNEL_PAGE_SIZE << order) - 1U)) != 0U)) {
        return PMM_ERR_ALIGNMENT;
    }
    uint64_t pfn64 = phys >> PMM_PAGE_SHIFT;
    uint64_t pages = UINT64_C(1) << order;
    uint64_t flags = spinlock_lock_irqsave(&pmm->lock);
    PmmError err = PMM_OK;
    if (FT_UNLIKELY(pfn64 >= pmm->total_pages || pages > (pmm->total_pages - pfn64))) {
        err = PMM_ERR_OUT_OF_RANGE;
    } else if (FT_UNLIKELY(pmm->frames[pfn64].state != PMM_STATE_ALLOCATED ||
                           pmm->frames[pfn64].order != order)) {
        err = PMM_ERR_DOUBLE_FREE;
    } else {
        pmm->allocated_pages -= pages;
        pmm->free_pages += pages;
        buddy_insert_coalesce(pmm, (uint32_t)pfn64, order);
    }
    spinlock_unlock_irqrestore(&pmm->lock, flags);
    return err;
}

void pmm_get_stats(PmmAllocator *pmm, PmmStats *out) {
    if (pmm == NULL || out == NULL || !pmm->initialized) {
        return;
    }
    uint64_t flags = spinlock_lock_irqsave(&pmm->lock);
    out->total_pages = pmm->total_pages;
    out->free_pages = pmm->free_pages;
    out->reserved_pages = pmm->reserved_pages;
    out->allocated_pages = pmm->allocated_pages;
    for (uint32_t o = 0U; o < PMM_NUM_ORDERS; ++o) {
        out->free_blocks[o] = pmm->free_counts[o];
    }
    spinlock_unlock_irqrestore(&pmm->lock, flags);
}
