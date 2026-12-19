#ifndef FT_KERNEL_KSTACK_H
#define FT_KERNEL_KSTACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "memory_map.h"
#include "spinlock.h"
#include "vmm.h"

#define KSTACK_DEFAULT_PAGES 4U
#define KSTACK_MAX_PAGES 64U
#define KSTACK_MAX_SLOTS 256U

typedef enum KstackError {
    KSTACK_OK = 0,
    KSTACK_ERR_NULL = 1,
    KSTACK_ERR_INVALID_ARG = 2,
    KSTACK_ERR_NO_VA = 3,
    KSTACK_ERR_NO_MEM = 4,
    KSTACK_ERR_MAP = 5,
} KstackError;

typedef struct KstackFrameOps {
    uint64_t (*alloc_page)(void *ctx);
    void (*free_page)(void *ctx, uint64_t phys);
    void *ctx;
} KstackFrameOps;

typedef struct KstackConfig {
    AddressSpace *aspace;
    const KstackFrameOps *frames;
    uint64_t va_base;
    uint64_t va_end;
} KstackConfig;

typedef struct KstackInfo {
    uint64_t guard_bottom;
    uint64_t stack_base;
    uint64_t stack_top;
    uint64_t guard_top;
    size_t stack_pages;
    uint32_t slot_id;
} KstackInfo;

typedef struct KstackSlot {
    uint64_t base;
    uint64_t pages;
    bool in_use;
} KstackSlot;

typedef struct KstackAllocator {
    TicketSpinlock lock;
    AddressSpace *aspace;
    const KstackFrameOps *frames;
    uint64_t va_base;
    uint64_t va_end;
    uint64_t va_cursor;
    KstackSlot slots[KSTACK_MAX_SLOTS];
    size_t slot_count;
    bool initialized;
} KstackAllocator;

KstackError kstack_init(KstackAllocator *ks, const KstackConfig *cfg);
KstackError kstack_alloc(KstackAllocator *ks, size_t stack_pages, KstackInfo *out);
KstackError kstack_free(KstackAllocator *ks, const KstackInfo *info);

#endif /* FT_KERNEL_KSTACK_H */
