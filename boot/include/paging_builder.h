#ifndef FT_BOOT_PAGING_BUILDER_H
#define FT_BOOT_PAGING_BUILDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "elf_loader.h"
#include "memory_map.h"

#define PTE_PRESENT UINT64_C(1)
#define PTE_RW (UINT64_C(1) << 1U)
#define PTE_PS (UINT64_C(1) << 7U) /* 2 MiB huge page em PDE */
#define PTE_NX (UINT64_C(1) << 63U)
#define PTE_ADDR_MASK UINT64_C(0x000FFFFFFFFFF000)

typedef enum PagingError {
    PAGING_OK = 0,
    PAGING_ERR_NULL = 1,
    PAGING_ERR_ALLOC = 2,
    PAGING_ERR_NON_CANONICAL = 3,
    PAGING_ERR_ALIGNMENT = 4,
    PAGING_ERR_WX_VIOLATION = 5,
    PAGING_ERR_HHDM_LIMIT = 6,
    PAGING_ERR_OVERFLOW = 7,
} PagingError;

typedef struct PhysRange {
    uint64_t phys_start; /* alinhado a 4 KiB */
    uint64_t length;     /* multiplo de 4 KiB */
    bool writable;
    bool executable;
} PhysRange;

typedef struct PageAllocOps {
    void *ctx;
    int (*alloc_zeroed_page)(void *ctx, uint64_t *out_phys);
    void *(*phys_to_ptr)(void *ctx, uint64_t phys);
} PageAllocOps;

typedef struct PagingRequest {
    const LoadedKernel *kernel;
    uint64_t hhdm_size; /* alinhado a 2 MiB */
    const PhysRange *identity_ranges;
    size_t identity_count;
} PagingRequest;

PagingError paging_build_pml4(const PagingRequest *req, const PageAllocOps *alloc,
                              uint64_t *out_pml4_phys);

#endif /* FT_BOOT_PAGING_BUILDER_H */
