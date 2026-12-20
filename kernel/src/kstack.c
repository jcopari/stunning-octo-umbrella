#include "kstack.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "memory_map.h"
#include "spinlock.h"
#include "vmm.h"

#define KSTACK_GUARD_PAGES UINT64_C(2)

static KstackError reserve_slot(KstackAllocator *ks, size_t stack_pages, uint32_t *out_slot,
                                bool *out_is_new) {
    for (size_t i = 0U; i < ks->slot_count; ++i) {
        if (!ks->slots[i].in_use && ks->slots[i].pages == stack_pages) {
            ks->slots[i].in_use = true;
            *out_slot = (uint32_t)i;
            *out_is_new = false;
            return KSTACK_OK;
        }
    }
    if (ks->slot_count >= KSTACK_MAX_SLOTS) {
        return KSTACK_ERR_NO_VA;
    }
    uint64_t total_pages = (uint64_t)stack_pages + KSTACK_GUARD_PAGES;
    if (total_pages > ((ks->va_end - ks->va_cursor) / KERNEL_PAGE_SIZE)) {
        return KSTACK_ERR_NO_VA;
    }
    uint32_t idx = (uint32_t)ks->slot_count;
    ks->slots[idx].base = ks->va_cursor;
    ks->slots[idx].pages = stack_pages;
    ks->slots[idx].in_use = true;
    ks->va_cursor += total_pages * KERNEL_PAGE_SIZE;
    ks->slot_count += 1U;
    *out_slot = idx;
    *out_is_new = true;
    return KSTACK_OK;
}

static void unmap_stack_pages(const KstackAllocator *ks, uint64_t stack_base, size_t count) {
    for (size_t i = 0U; i < count; ++i) {
        uint64_t va = stack_base + ((uint64_t)i * KERNEL_PAGE_SIZE);
        uint64_t phys = 0U;
        if (vmm_unmap(ks->aspace, va, false, &phys) == VMM_OK && phys != 0U) {
            ks->frames->free_page(ks->frames->ctx, phys);
        }
    }
}

static void rollback_slot(KstackAllocator *ks, uint32_t slot_id, bool is_new) {
    uint64_t flags = spinlock_lock_irqsave(&ks->lock);
    ks->slots[slot_id].in_use = false;
    if (is_new && ((size_t)slot_id + 1U) == ks->slot_count) {
        uint64_t total_pages = ks->slots[slot_id].pages + KSTACK_GUARD_PAGES;
        ks->va_cursor -= total_pages * KERNEL_PAGE_SIZE;
        ks->slots[slot_id].base = 0U;
        ks->slots[slot_id].pages = 0U;
        ks->slot_count -= 1U;
    }
    spinlock_unlock_irqrestore(&ks->lock, flags);
}

static KstackError map_stack_pages(const KstackAllocator *ks, uint64_t stack_base,
                                   size_t stack_pages) {
    for (size_t i = 0U; i < stack_pages; ++i) {
        uint64_t phys = ks->frames->alloc_page(ks->frames->ctx);
        if (phys == 0U) {
            unmap_stack_pages(ks, stack_base, i);
            return KSTACK_ERR_NO_MEM;
        }
        VmmMapReq req = {
            .virt = stack_base + ((uint64_t)i * KERNEL_PAGE_SIZE),
            .phys = phys,
            .flags = VMM_FLAG_WRITE,
            .cache = VMM_CACHE_WB,
        };
        if (vmm_map(ks->aspace, &req) != VMM_OK) {
            ks->frames->free_page(ks->frames->ctx, phys);
            unmap_stack_pages(ks, stack_base, i);
            return KSTACK_ERR_MAP;
        }
    }
    return KSTACK_OK;
}

KstackError kstack_init(KstackAllocator *ks, const KstackConfig *cfg) {
    if (ks == NULL || cfg == NULL || cfg->aspace == NULL || cfg->frames == NULL) {
        return KSTACK_ERR_NULL;
    }
    if (cfg->frames->alloc_page == NULL || cfg->frames->free_page == NULL) {
        return KSTACK_ERR_NULL;
    }
    if (cfg->va_base >= cfg->va_end || !is_canonical_addr(cfg->va_base) ||
        !is_canonical_addr(cfg->va_end)) {
        return KSTACK_ERR_INVALID_ARG;
    }
    if ((cfg->va_base & (KERNEL_PAGE_SIZE - 1U)) != 0U ||
        (cfg->va_end & (KERNEL_PAGE_SIZE - 1U)) != 0U) {
        return KSTACK_ERR_INVALID_ARG;
    }
    *ks = (KstackAllocator){
        .aspace = cfg->aspace,
        .frames = cfg->frames,
        .va_base = cfg->va_base,
        .va_end = cfg->va_end,
        .va_cursor = cfg->va_base,
        .initialized = true,
    };
    spinlock_init(&ks->lock);
    return KSTACK_OK;
}

KstackError kstack_alloc(KstackAllocator *ks, size_t stack_pages, KstackInfo *out) {
    if (ks == NULL || out == NULL || !ks->initialized) {
        return KSTACK_ERR_NULL;
    }
    if (stack_pages < 1U || stack_pages > KSTACK_MAX_PAGES) {
        return KSTACK_ERR_INVALID_ARG;
    }
    uint32_t slot_id = 0U;
    bool is_new = false;
    uint64_t flags = spinlock_lock_irqsave(&ks->lock);
    KstackError err = reserve_slot(ks, stack_pages, &slot_id, &is_new);
    uint64_t guard_bottom = (err == KSTACK_OK) ? ks->slots[slot_id].base : 0U;
    spinlock_unlock_irqrestore(&ks->lock, flags);
    if (err != KSTACK_OK) {
        return err;
    }
    uint64_t stack_base = guard_bottom + KERNEL_PAGE_SIZE;
    err = map_stack_pages(ks, stack_base, stack_pages);
    if (err != KSTACK_OK) {
        rollback_slot(ks, slot_id, is_new);
        return err;
    }
    uint64_t stack_top = stack_base + ((uint64_t)stack_pages * KERNEL_PAGE_SIZE);
    *out = (KstackInfo){guard_bottom, stack_base, stack_top, stack_top, stack_pages, slot_id};
    return KSTACK_OK;
}

KstackError kstack_free(KstackAllocator *ks, const KstackInfo *info) {
    if (ks == NULL || info == NULL || !ks->initialized) {
        return KSTACK_ERR_NULL;
    }
    uint64_t flags = spinlock_lock_irqsave(&ks->lock);
    if (info->slot_id >= ks->slot_count) {
        spinlock_unlock_irqrestore(&ks->lock, flags);
        return KSTACK_ERR_INVALID_ARG;
    }
    KstackSlot *slot = &ks->slots[info->slot_id];
    uint64_t stack_base = slot->base + KERNEL_PAGE_SIZE;
    if (!slot->in_use || slot->base != info->guard_bottom || info->stack_base != stack_base ||
        slot->pages != info->stack_pages) {
        spinlock_unlock_irqrestore(&ks->lock, flags);
        return KSTACK_ERR_INVALID_ARG;
    }
    slot->pages = 0U;
    spinlock_unlock_irqrestore(&ks->lock, flags);
    unmap_stack_pages(ks, stack_base, info->stack_pages);
    flags = spinlock_lock_irqsave(&ks->lock);
    slot->pages = info->stack_pages;
    slot->in_use = false;
    spinlock_unlock_irqrestore(&ks->lock, flags);
    return KSTACK_OK;
}
