#include "vmm.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler.h"
#include "memory_map.h"
#include "spinlock.h"

#define PTE_PRESENT (UINT64_C(1) << 0U)
#define PTE_RW (UINT64_C(1) << 1U)
#define PTE_USER (UINT64_C(1) << 2U)
#define PTE_PWT (UINT64_C(1) << 3U)
#define PTE_PCD (UINT64_C(1) << 4U)
#define PTE_PS (UINT64_C(1) << 7U)
#define PTE_PAT (UINT64_C(1) << 7U)
#define PTE_GLOBAL (UINT64_C(1) << 8U)
#define PTE_NX (UINT64_C(1) << 63U)
#define PTE_ADDR_MASK UINT64_C(0x000FFFFFFFFFF000)
#define MAX_PHYS_ADDR UINT64_C(0x000FFFFFFFFFFFFF)
#define PT_ENTRIES 512U
#define VMM_LEVELS 4U

typedef struct WalkPath {
    uint64_t table_phys[VMM_LEVELS];
    uint64_t *slots[VMM_LEVELS];
} WalkPath;

typedef struct CreatedTables {
    uint64_t *parent_slots[VMM_LEVELS - 1U];
    uint64_t table_phys[VMM_LEVELS - 1U];
    size_t count;
} CreatedTables;

static bool ops_valid(const VmmOps *ops) {
    if (ops == NULL || ops->alloc_page == NULL || ops->free_page == NULL ||
        ops->phys_to_ptr == NULL || ops->tlb_shootdown == NULL) {
        return false;
    }
    return true;
}

static VmmError validate_as_virt(const AddressSpace *as, uint64_t virt) {
    if (FT_UNLIKELY(as == NULL || !ops_valid(as->ops))) {
        return VMM_ERR_NULL;
    }
    if (FT_UNLIKELY(!is_canonical_addr(virt))) {
        return VMM_ERR_NON_CANONICAL;
    }
    return ((virt & (KERNEL_PAGE_SIZE - 1U)) != 0U) ? VMM_ERR_ALIGNMENT : VMM_OK;
}

static VmmError validate_phys(uint64_t phys) {
    if (FT_UNLIKELY((phys & (KERNEL_PAGE_SIZE - 1U)) != 0U)) {
        return VMM_ERR_ALIGNMENT;
    }
    return (phys > MAX_PHYS_ADDR) ? VMM_ERR_PHYS_RANGE : VMM_OK;
}

static VmmError validate_flags_cache(uint32_t flags, VmmCacheMode cache) {
    if ((flags & (VMM_FLAG_WRITE | VMM_FLAG_EXEC)) == (VMM_FLAG_WRITE | VMM_FLAG_EXEC)) {
        return VMM_ERR_WX;
    }
    return ((uint32_t)cache > (uint32_t)VMM_CACHE_WC) ? VMM_ERR_INVALID_CACHE : VMM_OK;
}

static uint64_t encode_pte(uint64_t phys, uint32_t flags, VmmCacheMode cache) {
    uint64_t pte = (phys & PTE_ADDR_MASK) | PTE_PRESENT | vmm_pte_cache_bits(cache);
    pte |= ((flags & VMM_FLAG_WRITE) != 0U) ? PTE_RW : 0U;
    pte |= ((flags & VMM_FLAG_EXEC) == 0U) ? PTE_NX : 0U;
    pte |= ((flags & VMM_FLAG_USER) != 0U) ? PTE_USER : 0U;
    pte |= ((flags & VMM_FLAG_GLOBAL) != 0U) ? PTE_GLOBAL : 0U;
    return pte;
}

static uint32_t decode_flags(uint64_t pte) {
    uint32_t flags = ((pte & PTE_RW) != 0U) ? VMM_FLAG_WRITE : 0U;
    flags |= ((pte & PTE_NX) == 0U) ? VMM_FLAG_EXEC : 0U;
    flags |= ((pte & PTE_USER) != 0U) ? VMM_FLAG_USER : 0U;
    flags |= ((pte & PTE_GLOBAL) != 0U) ? VMM_FLAG_GLOBAL : 0U;
    return flags;
}

static VmmCacheMode decode_cache(uint64_t pte) {
    if ((pte & PTE_PAT) != 0U) {
        return VMM_CACHE_WC;
    }
    return ((pte & (PTE_PWT | PTE_PCD)) == (PTE_PWT | PTE_PCD)) ? VMM_CACHE_UC : VMM_CACHE_WB;
}

static void propagate_user(const WalkPath *path, uint32_t flags) {
    if ((flags & VMM_FLAG_USER) != 0U) {
        for (uint32_t i = 0U; i < (VMM_LEVELS - 1U); ++i) {
            *path->slots[i] |= PTE_USER;
        }
    }
}

static void rollback_tables(const AddressSpace *as, const CreatedTables *created) {
    for (size_t i = created->count; i > 0U; --i) {
        *created->parent_slots[i - 1U] = 0U;
        as->ops->free_page(as->ops->ctx, created->table_phys[i - 1U]);
    }
}

static uint64_t alloc_child_table(const AddressSpace *as, uint64_t *slot, CreatedTables *created) {
    uint64_t next_phys = as->ops->alloc_page(as->ops->ctx);
    if (next_phys == 0U) {
        return 0U;
    }
    uint64_t *next_tbl = (uint64_t *)as->ops->phys_to_ptr(as->ops->ctx, next_phys);
    for (size_t i = 0U; i < PT_ENTRIES; i += 8U) {
        next_tbl[i] = next_tbl[i + 1U] = next_tbl[i + 2U] = next_tbl[i + 3U] = 0U;
        next_tbl[i + 4U] = next_tbl[i + 5U] = next_tbl[i + 6U] = next_tbl[i + 7U] = 0U;
    }
    *slot = (next_phys & PTE_ADDR_MASK) | PTE_PRESENT | PTE_RW;
    created->parent_slots[created->count] = slot;
    created->table_phys[created->count] = next_phys;
    created->count += 1U;
    return next_phys;
}

static VmmError walk_path(const AddressSpace *as, uint64_t virt, CreatedTables *created,
                          WalkPath *path) {
    uint64_t cur_phys = as->pml4_phys;
    for (uint32_t step = 0U; step < (VMM_LEVELS - 1U); ++step) {
        uint32_t shift = 12U + (((VMM_LEVELS - 1U) - step) * 9U);
        uint64_t *tbl = (uint64_t *)as->ops->phys_to_ptr(as->ops->ctx, cur_phys);
        uint64_t *slot = &tbl[(size_t)((virt >> shift) & 0x1FFU)];
        path->table_phys[step] = cur_phys;
        path->slots[step] = slot;
        if ((*slot & PTE_PRESENT) == 0U) {
            cur_phys = (created != NULL) ? alloc_child_table(as, slot, created) : 0U;
            if (cur_phys == 0U) {
                return (created != NULL) ? VMM_ERR_NO_MEM : VMM_ERR_NOT_MAPPED;
            }
            continue;
        }
        if ((*slot & PTE_PS) != 0U) {
            return VMM_ERR_HUGE_PAGE;
        }
        cur_phys = *slot & PTE_ADDR_MASK;
    }
    uint64_t *pt = (uint64_t *)as->ops->phys_to_ptr(as->ops->ctx, cur_phys);
    path->table_phys[VMM_LEVELS - 1U] = cur_phys;
    path->slots[VMM_LEVELS - 1U] = &pt[(size_t)((virt >> 12U) & 0x1FFU)];
    return VMM_OK;
}

static size_t prune_empty_tables(const AddressSpace *as, const WalkPath *path, uint64_t *pruned) {
    size_t count = 0U;
    for (uint32_t step = VMM_LEVELS - 1U; step > 0U; --step) {
        uint64_t *tbl = (uint64_t *)as->ops->phys_to_ptr(as->ops->ctx, path->table_phys[step]);
        uint64_t busy = 0U;
        for (size_t i = 0U; i < PT_ENTRIES && busy == 0U; i += 8U) {
            busy |= tbl[i] | tbl[i + 1U] | tbl[i + 2U] | tbl[i + 3U] | tbl[i + 4U] | tbl[i + 5U] |
                    tbl[i + 6U] | tbl[i + 7U];
        }
        if (busy != 0U) {
            break;
        }
        *path->slots[step - 1U] = 0U;
        pruned[count] = path->table_phys[step];
        count += 1U;
    }
    return count;
}

static inline void unlock_shootdown(AddressSpace *as, uint64_t va, bool sync, uint64_t flags) {
    uint64_t mask = atomic_load_explicit(&as->active_cpu_mask, memory_order_acquire);
    spinlock_unlock_irqrestore(&as->lock, flags);
    if (sync) {
        as->ops->tlb_shootdown(as->ops->ctx, as->aspace_id, mask, va);
    }
}

static inline VmmError lock_leaf(AddressSpace *as, uint64_t va, WalkPath *path,
                                 uint64_t *out_flags) {
    VmmError err = validate_as_virt(as, va);
    if (err != VMM_OK) {
        return err;
    }
    uint64_t flags = spinlock_lock_irqsave(&as->lock);
    err = walk_path(as, va, NULL, path);
    if (FT_UNLIKELY(err != VMM_OK || (*path->slots[VMM_LEVELS - 1U] & PTE_PRESENT) == 0U)) {
        spinlock_unlock_irqrestore(&as->lock, flags);
        return (err != VMM_OK) ? err : VMM_ERR_NOT_MAPPED;
    }
    *out_flags = flags;
    return VMM_OK;
}

uint64_t vmm_pte_cache_bits(VmmCacheMode cache) {
    if (cache == VMM_CACHE_UC) {
        return PTE_PWT | PTE_PCD;
    }
    return (cache == VMM_CACHE_WC) ? PTE_PAT : 0U;
}

VmmError vmm_init(AddressSpace *as, uint64_t pml4_phys, uint64_t aspace_id, const VmmOps *ops) {
    if (as == NULL || !ops_valid(ops)) {
        return VMM_ERR_NULL;
    }
    VmmError err = validate_phys(pml4_phys);
    if (err != VMM_OK) {
        return err;
    }
    *as = (AddressSpace){.pml4_phys = pml4_phys, .aspace_id = aspace_id, .ops = ops};
    atomic_init(&as->active_cpu_mask, 0U);
    spinlock_init(&as->lock);
    return VMM_OK;
}

VmmError vmm_map(AddressSpace *as, const VmmMapReq *req) {
    if (req == NULL) {
        return VMM_ERR_NULL;
    }
    VmmError err = validate_as_virt(as, req->virt);
    err = (err != VMM_OK) ? err : validate_phys(req->phys);
    err = (err != VMM_OK) ? err : validate_flags_cache(req->flags, req->cache);
    if (err != VMM_OK) {
        return err;
    }
    CreatedTables created = {0};
    WalkPath path = {0};
    uint64_t flags = spinlock_lock_irqsave(&as->lock);
    err = walk_path(as, req->virt, &created, &path);
    uint64_t old_pte = (err == VMM_OK) ? *path.slots[VMM_LEVELS - 1U] : 0U;
    bool replaced = (old_pte & PTE_PRESENT) != 0U;
    if (err != VMM_OK || (replaced && (req->flags & VMM_FLAG_REPLACE) == 0U)) {
        rollback_tables(as, &created);
        spinlock_unlock_irqrestore(&as->lock, flags);
        return (err != VMM_OK) ? err : VMM_ERR_ALREADY_MAPPED;
    }
    propagate_user(&path, req->flags);
    *path.slots[VMM_LEVELS - 1U] = encode_pte(req->phys, req->flags, req->cache);
    unlock_shootdown(as, req->virt, replaced, flags);
    return VMM_OK;
}

VmmError vmm_unmap(AddressSpace *as, uint64_t virt, bool free_frame, uint64_t *out_phys) {
    WalkPath path = {0};
    uint64_t pruned[VMM_LEVELS - 1U];
    uint64_t flags = 0U;
    VmmError err = lock_leaf(as, virt, &path, &flags);
    if (err != VMM_OK) {
        return err;
    }
    uint64_t phys = *path.slots[VMM_LEVELS - 1U] & PTE_ADDR_MASK;
    *path.slots[VMM_LEVELS - 1U] = 0U;
    size_t pruned_count = prune_empty_tables(as, &path, pruned);
    unlock_shootdown(as, virt, true, flags);
    if (free_frame) {
        as->ops->free_page(as->ops->ctx, phys);
    }
    for (size_t i = 0U; i < pruned_count; ++i) {
        as->ops->free_page(as->ops->ctx, pruned[i]);
    }
    if (out_phys != NULL) {
        *out_phys = phys;
    }
    return VMM_OK;
}

VmmError vmm_protect(AddressSpace *as, uint64_t virt, uint32_t flags, VmmCacheMode cache) {
    VmmError err = validate_flags_cache(flags, cache);
    if (err != VMM_OK) {
        return err;
    }
    WalkPath path = {0};
    uint64_t irq_flags = 0U;
    err = lock_leaf(as, virt, &path, &irq_flags);
    if (err != VMM_OK) {
        return err;
    }
    uint64_t phys = *path.slots[VMM_LEVELS - 1U] & PTE_ADDR_MASK;
    propagate_user(&path, flags);
    *path.slots[VMM_LEVELS - 1U] = encode_pte(phys, flags, cache);
    unlock_shootdown(as, virt, true, irq_flags);
    return VMM_OK;
}

VmmError vmm_query(AddressSpace *as, uint64_t virt, VmmMapping *out) {
    if (out == NULL) {
        return VMM_ERR_NULL;
    }
    out->present = false;
    WalkPath path = {0};
    uint64_t flags = 0U;
    VmmError err = lock_leaf(as, virt, &path, &flags);
    if (err != VMM_OK) {
        return err;
    }
    uint64_t pte = *path.slots[VMM_LEVELS - 1U];
    spinlock_unlock_irqrestore(&as->lock, flags);
    *out = (VmmMapping){pte & PTE_ADDR_MASK, decode_flags(pte), decode_cache(pte), true};
    return VMM_OK;
}
