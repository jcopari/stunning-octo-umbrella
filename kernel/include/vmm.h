#ifndef FT_KERNEL_VMM_H
#define FT_KERNEL_VMM_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "memory_map.h"
#include "spinlock.h"

#define VMM_FLAG_WRITE (UINT32_C(1) << 0U)
#define VMM_FLAG_EXEC (UINT32_C(1) << 1U)
#define VMM_FLAG_USER (UINT32_C(1) << 2U)
#define VMM_FLAG_GLOBAL (UINT32_C(1) << 3U)
#define VMM_FLAG_REPLACE (UINT32_C(1) << 4U)

typedef enum VmmCacheMode {
    VMM_CACHE_WB = 0,
    VMM_CACHE_UC = 1,
    VMM_CACHE_WC = 2,
} VmmCacheMode;

typedef enum VmmError {
    VMM_OK = 0,
    VMM_ERR_NULL = 1,
    VMM_ERR_ALIGNMENT = 2,
    VMM_ERR_NON_CANONICAL = 3,
    VMM_ERR_PHYS_RANGE = 4,
    VMM_ERR_WX = 5,
    VMM_ERR_ALREADY_MAPPED = 6,
    VMM_ERR_NOT_MAPPED = 7,
    VMM_ERR_HUGE_PAGE = 8,
    VMM_ERR_NO_MEM = 9,
    VMM_ERR_INVALID_CACHE = 10,
} VmmError;

typedef struct VmmOps {
    uint64_t (*alloc_page)(void *ctx);
    void (*free_page)(void *ctx, uint64_t phys);
    void *(*phys_to_ptr)(void *ctx, uint64_t phys);
    void (*tlb_shootdown)(void *ctx, uint64_t aspace_id, uint64_t active_cpu_mask,
                          uint64_t virt_addr);
    void *ctx;
} VmmOps;

typedef struct AddressSpace {
    TicketSpinlock lock;
    uint64_t pml4_phys;
    uint64_t aspace_id;
    _Atomic uint64_t active_cpu_mask;
    const VmmOps *ops;
} AddressSpace;

typedef struct VmmMapReq {
    uint64_t virt;
    uint64_t phys;
    uint32_t flags;
    VmmCacheMode cache;
} VmmMapReq;

typedef struct VmmMapping {
    uint64_t phys;
    uint32_t flags;
    VmmCacheMode cache;
    bool present;
} VmmMapping;

VmmError vmm_init(AddressSpace *as, uint64_t pml4_phys, uint64_t aspace_id, const VmmOps *ops);
VmmError vmm_map(AddressSpace *as, const VmmMapReq *req);
VmmError vmm_unmap(AddressSpace *as, uint64_t virt, bool free_frame, uint64_t *out_phys);
VmmError vmm_protect(AddressSpace *as, uint64_t virt, uint32_t flags, VmmCacheMode cache);
VmmError vmm_query(AddressSpace *as, uint64_t virt, VmmMapping *out);
uint64_t vmm_pte_cache_bits(VmmCacheMode cache);

#endif /* FT_KERNEL_VMM_H */
