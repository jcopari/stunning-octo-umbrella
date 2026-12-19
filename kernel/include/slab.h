#ifndef FT_KERNEL_SLAB_H
#define FT_KERNEL_SLAB_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "spinlock.h"

#define SLAB_NUM_CLASSES 8U
#define SLAB_MIN_ALIGN 16U
#define SLAB_MAX_SMALL_SIZE 2048U
#define SLAB_PAGE_MAGIC UINT32_C(0x534C4142)  /* "SLAB" */
#define SLAB_LARGE_MAGIC UINT32_C(0x4C524745) /* "LRGE" */

typedef enum SlabError {
    SLAB_OK = 0,
    SLAB_ERR_NULL = 1,
    SLAB_ERR_INVALID_PTR = 2,
    SLAB_ERR_DOUBLE_FREE = 3,
    SLAB_ERR_NO_MEM = 4,
} SlabError;

typedef struct SlabPageOps {
    void *(*alloc_pages)(void *ctx, uint32_t order);
    void (*free_pages)(void *ctx, void *ptr, uint32_t order);
    void *ctx;
} SlabPageOps;

typedef struct SlabPageHeader {
    uint32_t magic;
    uint16_t class_idx;
    uint16_t in_use;
    uint16_t capacity;
    uint16_t order;
    uint32_t reserved;
    struct SlabPageHeader *next;
    struct SlabPageHeader *prev;
    void *free_head;
    uint64_t alloc_bitmap[4];
    uint64_t pad_align;
} SlabPageHeader;

_Static_assert(sizeof(SlabPageHeader) == 80U, "SlabPageHeader must be 80 bytes");
_Static_assert((sizeof(SlabPageHeader) % 16U) == 0U, "SlabPageHeader must be 16-byte aligned");

typedef struct __attribute__((aligned(64))) SlabClass {
    TicketSpinlock lock;
    SlabPageHeader *partial;
    SlabPageHeader *full;
    uint32_t obj_size;
    uint32_t active_slabs;
    uint64_t active_objects;
} SlabClass;

typedef struct SlabStats {
    uint64_t active_slabs;
    uint64_t active_objects;
    uint64_t large_allocs;
    uint64_t pages_allocated;
    uint64_t pages_freed;
} SlabStats;

typedef struct SlabAllocator {
    SlabClass classes[SLAB_NUM_CLASSES];
    TicketSpinlock large_lock;
    uint64_t large_allocs;
    uint64_t pages_allocated;
    uint64_t pages_freed;
    const SlabPageOps *ops;
    bool initialized;
} SlabAllocator;

SlabError slab_init(SlabAllocator *alloc, const SlabPageOps *ops);
void *slab_alloc(SlabAllocator *alloc, size_t size);
SlabError slab_free(SlabAllocator *alloc, void *ptr);
void slab_get_stats(SlabAllocator *alloc, SlabStats *out);
void slab_set_global(SlabAllocator *alloc);
void *kmalloc(size_t size);
void kfree(void *ptr);

#endif /* FT_KERNEL_SLAB_H */
