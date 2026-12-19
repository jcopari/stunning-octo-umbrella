#include "cpu_local.h"

#include "boot_info.h"

#include <stdbool.h>
#include <stdint.h>

static bool region_covers_page(const MemoryRegion *region, uint64_t page) {
    if (region->kind != MEM_REGION_USABLE || region->phys_base > (UINT64_MAX - region->length)) {
        return false;
    }
    uint64_t end = region->phys_base + region->length;
    if (end < SMP_TRAMPOLINE_PAGE_SIZE) {
        return false;
    }
    return ((page >= region->phys_base) && (page <= (end - SMP_TRAMPOLINE_PAGE_SIZE))) != 0;
}

static bool lowest_page_in_region(const MemoryRegion *region, uint64_t *out_page) {
    if (region->kind != MEM_REGION_USABLE || region->phys_base > (UINT64_MAX - region->length)) {
        return false;
    }
    uint64_t end = region->phys_base + region->length;
    uint64_t clamped_end = (end < SMP_TRAMPOLINE_CONV_MAX) ? end : SMP_TRAMPOLINE_CONV_MAX;
    uint64_t mask = SMP_TRAMPOLINE_PAGE_SIZE - UINT64_C(1);
    if (region->phys_base > (UINT64_MAX - mask)) {
        return false;
    }
    uint64_t cand = (region->phys_base + mask) & ~mask;
    if (cand < SMP_TRAMPOLINE_PAGE_SIZE) {
        cand = SMP_TRAMPOLINE_PAGE_SIZE;
    }
    if (cand >= clamped_end || (clamped_end - cand) < SMP_TRAMPOLINE_PAGE_SIZE) {
        return false;
    }
    *out_page = cand;
    return true;
}

bool smp_select_trampoline_page(const MemoryMap *mmap, uint64_t preferred_phys,
                                uint64_t *out_phys) {
    if (mmap == NULL || out_phys == NULL || mmap->count == UINT64_C(0) || mmap->entries == NULL) {
        return false;
    }

    if (smp_trampoline_addr_valid(preferred_phys) && preferred_phys < SMP_TRAMPOLINE_CONV_MAX) {
        for (uint64_t i = UINT64_C(0); i < mmap->count; ++i) {
            if (region_covers_page(&mmap->entries[i], preferred_phys)) {
                *out_phys = preferred_phys;
                return true;
            }
        }
    }

    bool found = false;
    uint64_t best = UINT64_MAX;
    for (uint64_t i = UINT64_C(0); i < mmap->count; ++i) {
        uint64_t cand = UINT64_C(0);
        if (lowest_page_in_region(&mmap->entries[i], &cand) && (!found || cand < best)) {
            best = cand;
            found = true;
        }
    }
    if (found) {
        *out_phys = best;
    }
    return found;
}
