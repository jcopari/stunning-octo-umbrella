#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "elf_loader.h"
#include "memory_map.h"
#include "paging_builder.h"

#define TWO_MIB UINT64_C(0x200000)
#define HHDM_MAX_SIZE ((KERNEL_HHDM_END - KERNEL_HHDM_BASE) + UINT64_C(1))
#define PAGE_MASK (KERNEL_PAGE_SIZE - UINT64_C(1))
#define PT_INDEX_MASK UINT64_C(0x1FF)

typedef struct Map4kParams {
    uint64_t virt_start;
    uint64_t phys_start;
    uint64_t length;
    uint64_t leaf_flags;
} Map4kParams;

static uint64_t *get_or_alloc_table(const PageAllocOps *alloc, uint64_t *parent, size_t idx,
                                    PagingError *err) {
    uint64_t entry = parent[idx];
    uint64_t next_phys = 0U;
    if ((entry & PTE_PRESENT) == 0U) {
        if (alloc->alloc_zeroed_page(alloc->ctx, &next_phys) != 0 ||
            (next_phys & PAGE_MASK) != 0U) {
            *err = PAGING_ERR_ALLOC;
            return NULL;
        }
        parent[idx] = (next_phys & PTE_ADDR_MASK) | PTE_PRESENT | PTE_RW;
    } else {
        if ((entry & PTE_PS) != 0U) {
            *err = PAGING_ERR_OVERFLOW;
            return NULL;
        }
        next_phys = entry & PTE_ADDR_MASK;
    }
    uint64_t *tbl = (uint64_t *)alloc->phys_to_ptr(alloc->ctx, next_phys);
    if (tbl == NULL) {
        *err = PAGING_ERR_ALLOC;
    }
    return tbl;
}

static uint64_t *resolve_pd_for_virt(const PageAllocOps *alloc, uint64_t *pml4, uint64_t virt,
                                     PagingError *err) {
    uint64_t *pdpt = get_or_alloc_table(alloc, pml4, (size_t)((virt >> 39U) & PT_INDEX_MASK), err);
    if (pdpt == NULL) {
        return NULL;
    }
    return get_or_alloc_table(alloc, pdpt, (size_t)((virt >> 30U) & PT_INDEX_MASK), err);
}

static uint64_t *resolve_pt_for_virt(const PageAllocOps *alloc, uint64_t *pml4, uint64_t virt,
                                     PagingError *err) {
    uint64_t *pd = resolve_pd_for_virt(alloc, pml4, virt, err);
    if (pd == NULL) {
        return NULL;
    }
    return get_or_alloc_table(alloc, pd, (size_t)((virt >> 21U) & PT_INDEX_MASK), err);
}

static PagingError map_4k_range(const PageAllocOps *alloc, uint64_t *pml4, const Map4kParams *p) {
    uint64_t prev_pt_key = UINT64_MAX;
    uint64_t *pt = NULL;
    for (uint64_t off = 0U; off < p->length; off += KERNEL_PAGE_SIZE) {
        uint64_t virt = p->virt_start + off;
        uint64_t pt_key = virt >> 21U;
        if (pt == NULL || pt_key != prev_pt_key) {
            PagingError err = PAGING_OK;
            pt = resolve_pt_for_virt(alloc, pml4, virt, &err);
            if (pt == NULL) {
                return err;
            }
            prev_pt_key = pt_key;
        }
        uint64_t phys = p->phys_start + off;
        pt[(size_t)((virt >> 12U) & PT_INDEX_MASK)] = (phys & PTE_ADDR_MASK) | p->leaf_flags;
    }
    return PAGING_OK;
}

static PagingError map_hhdm_2m(const PageAllocOps *alloc, uint64_t *pml4, uint64_t hhdm_size) {
    uint64_t leaf_flags = PTE_PRESENT | PTE_RW | PTE_PS | PTE_NX;
    uint64_t prev_pd_key = UINT64_MAX;
    uint64_t *pd = NULL;
    for (uint64_t off = 0U; off < hhdm_size; off += TWO_MIB) {
        uint64_t virt = KERNEL_HHDM_BASE + off;
        uint64_t pd_key = virt >> 30U;
        if (pd == NULL || pd_key != prev_pd_key) {
            PagingError err = PAGING_OK;
            pd = resolve_pd_for_virt(alloc, pml4, virt, &err);
            if (pd == NULL) {
                return err;
            }
            prev_pd_key = pd_key;
        }
        pd[(size_t)((virt >> 21U) & PT_INDEX_MASK)] = (off & PTE_ADDR_MASK) | leaf_flags;
    }
    return PAGING_OK;
}

static PagingError validate_range_4k(uint64_t start, uint64_t len) {
    if ((start & PAGE_MASK) != 0U || (len & PAGE_MASK) != 0U) {
        return PAGING_ERR_ALIGNMENT;
    }
    if (start > UINT64_MAX - len) {
        return PAGING_ERR_OVERFLOW;
    }
    if (!is_canonical_addr(start) || (len > 0U && !is_canonical_addr(start + len - UINT64_C(1)))) {
        return PAGING_ERR_NON_CANONICAL;
    }
    return PAGING_OK;
}

static PagingError validate_kernel_segments(const LoadedKernel *kernel) {
    if (kernel->segment_count > ELF_MAX_LOAD_SEGMENTS) {
        return PAGING_ERR_OVERFLOW;
    }
    for (size_t i = 0; i < kernel->segment_count; ++i) {
        const LoadedSegment *s = &kernel->segments[i];
        if ((s->flags & (ELF_PF_W | ELF_PF_X)) == (ELF_PF_W | ELF_PF_X)) {
            return PAGING_ERR_WX_VIOLATION;
        }
        if (s->page_count > UINT64_MAX / KERNEL_PAGE_SIZE) {
            return PAGING_ERR_OVERFLOW;
        }
        uint64_t len = s->page_count * KERNEL_PAGE_SIZE;
        PagingError err = validate_range_4k(s->virt_start, len);
        if (err != PAGING_OK) {
            return err;
        }
        if ((s->phys_start & PAGE_MASK) != 0U || s->phys_start > UINT64_MAX - len) {
            return PAGING_ERR_ALIGNMENT;
        }
    }
    return PAGING_OK;
}

static PagingError validate_request(const PagingRequest *req) {
    if (req->identity_count > 0U && req->identity_ranges == NULL) {
        return PAGING_ERR_NULL;
    }
    if ((req->hhdm_size % TWO_MIB) != 0U) {
        return PAGING_ERR_ALIGNMENT;
    }
    if (req->hhdm_size > HHDM_MAX_SIZE) {
        return PAGING_ERR_HHDM_LIMIT;
    }
    for (size_t i = 0; i < req->identity_count; ++i) {
        const PhysRange *r = &req->identity_ranges[i];
        if (r->writable && r->executable) {
            return PAGING_ERR_WX_VIOLATION;
        }
        PagingError err = validate_range_4k(r->phys_start, r->length);
        if (err != PAGING_OK) {
            return err;
        }
    }
    return validate_kernel_segments(req->kernel);
}

static uint64_t leaf_flags_from_rw_exec(bool writable, bool executable) {
    uint64_t flags = PTE_PRESENT;
    if (writable) {
        flags |= PTE_RW;
    }
    if (!executable) {
        flags |= PTE_NX;
    }
    return flags;
}

static PagingError map_identity_ranges(const PagingRequest *req, const PageAllocOps *alloc,
                                       uint64_t *pml4) {
    for (size_t i = 0; i < req->identity_count; ++i) {
        const PhysRange *r = &req->identity_ranges[i];
        Map4kParams p = {
            .virt_start = r->phys_start,
            .phys_start = r->phys_start,
            .length = r->length,
            .leaf_flags = leaf_flags_from_rw_exec(r->writable, r->executable),
        };
        PagingError err = map_4k_range(alloc, pml4, &p);
        if (err != PAGING_OK) {
            return err;
        }
    }
    return PAGING_OK;
}

static PagingError map_kernel_segments(const LoadedKernel *kernel, const PageAllocOps *alloc,
                                       uint64_t *pml4) {
    for (size_t i = 0; i < kernel->segment_count; ++i) {
        const LoadedSegment *s = &kernel->segments[i];
        Map4kParams p = {
            .virt_start = s->virt_start,
            .phys_start = s->phys_start,
            .length = s->page_count * KERNEL_PAGE_SIZE,
            .leaf_flags =
                leaf_flags_from_rw_exec((s->flags & ELF_PF_W) != 0U, (s->flags & ELF_PF_X) != 0U),
        };
        PagingError err = map_4k_range(alloc, pml4, &p);
        if (err != PAGING_OK) {
            return err;
        }
    }
    return PAGING_OK;
}

static PagingError map_identity_and_kernel(const PagingRequest *req, const PageAllocOps *alloc,
                                           uint64_t *pml4) {
    PagingError err = map_identity_ranges(req, alloc, pml4);
    if (err != PAGING_OK) {
        return err;
    }
    return map_kernel_segments(req->kernel, alloc, pml4);
}

PagingError paging_build_pml4(const PagingRequest *req, const PageAllocOps *alloc,
                              uint64_t *out_pml4_phys) {
    if (req == NULL || req->kernel == NULL || alloc == NULL || out_pml4_phys == NULL ||
        alloc->alloc_zeroed_page == NULL || alloc->phys_to_ptr == NULL) {
        return PAGING_ERR_NULL;
    }
    PagingError err = validate_request(req);
    if (err != PAGING_OK) {
        return err;
    }
    uint64_t pml4_phys = 0U;
    if (alloc->alloc_zeroed_page(alloc->ctx, &pml4_phys) != 0 || (pml4_phys & PAGE_MASK) != 0U) {
        return PAGING_ERR_ALLOC;
    }
    uint64_t *pml4 = (uint64_t *)alloc->phys_to_ptr(alloc->ctx, pml4_phys);
    if (pml4 == NULL) {
        return PAGING_ERR_ALLOC;
    }
    err = map_hhdm_2m(alloc, pml4, req->hhdm_size);
    if (err != PAGING_OK) {
        return err;
    }
    err = map_identity_and_kernel(req, alloc, pml4);
    if (err != PAGING_OK) {
        return err;
    }
    *out_pml4_phys = pml4_phys;
    return PAGING_OK;
}
