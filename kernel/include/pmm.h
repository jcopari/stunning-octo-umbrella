#ifndef FT_KERNEL_PMM_H
#define FT_KERNEL_PMM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "memory_map.h"
#include "spinlock.h"

#define PMM_MAX_ORDER 10U
#define PMM_NUM_ORDERS 11U
#define PMM_PFN_NONE UINT32_MAX

typedef enum PmmError {
    PMM_OK = 0,
    PMM_ERR_NULL = 1,
    PMM_ERR_INVALID_ARG = 2,
    PMM_ERR_NO_META = 3,
    PMM_ERR_OUT_OF_RANGE = 4,
    PMM_ERR_ALIGNMENT = 5,
    PMM_ERR_DOUBLE_FREE = 6,
    PMM_ERR_OOM = 7,
} PmmError;

typedef struct PmmReserveRange {
    uint64_t phys_base;
    uint64_t length;
} PmmReserveRange;

typedef struct PmmFrameMeta {
    uint32_t next;
    uint32_t prev;
    uint8_t state;
    uint8_t order;
    uint16_t pad;
} PmmFrameMeta;

_Static_assert(sizeof(PmmFrameMeta) == 12U, "PmmFrameMeta must be 12 bytes");

typedef struct PmmInitConfig {
    const MemoryMap *mmap;
    const PmmReserveRange *reserved;
    size_t reserved_count;
    void *meta_buf;
    size_t meta_bytes;
} PmmInitConfig;

typedef struct PmmStats {
    uint64_t total_pages;
    uint64_t free_pages;
    uint64_t reserved_pages;
    uint64_t allocated_pages;
    uint64_t free_blocks[PMM_NUM_ORDERS];
} PmmStats;

typedef struct PmmAllocator {
    TicketSpinlock lock;
    PmmFrameMeta *frames;
    uint64_t total_pages;
    uint64_t free_pages;
    uint64_t reserved_pages;
    uint64_t allocated_pages;
    uint32_t free_heads[PMM_NUM_ORDERS];
    uint64_t free_counts[PMM_NUM_ORDERS];
    uint32_t free_order_mask;
    bool initialized;
} PmmAllocator;

uint64_t pmm_calc_total_pages(const MemoryMap *mmap);
size_t pmm_meta_bytes_for_pages(uint64_t total_pages);
PmmError pmm_init(PmmAllocator *pmm, const PmmInitConfig *cfg);
size_t pmm_reclaim_regions(PmmAllocator *pmm, const MemoryMap *mmap,
                           const PmmReserveRange *reserved, size_t reserved_count);
uint64_t pmm_alloc_pages(PmmAllocator *pmm, uint32_t order);
uint64_t pmm_alloc_pages_dma(PmmAllocator *pmm, uint32_t order, uint64_t max_phys);
PmmError pmm_free_pages(PmmAllocator *pmm, uint64_t phys, uint32_t order);
void pmm_get_stats(PmmAllocator *pmm, PmmStats *out);

#endif /* FT_KERNEL_PMM_H */
