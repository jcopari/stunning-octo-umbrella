#include "slab.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler.h"
#include "spinlock.h"

#define SLAB_PAGE_SIZE UINT64_C(4096)
#define SLAB_MAX_ORDER 10U

_Static_assert(sizeof(unsigned int) == 4U, "clz assumes 32-bit unsigned int");
_Static_assert((1U << 4U) == SLAB_MIN_ALIGN, "class_idx shift assumes 16B min align");

static const uint32_t k_class_sizes[SLAB_NUM_CLASSES] = {
    16U, 32U, 64U, 128U, 256U, 512U, 1024U, 2048U,
};

static SlabAllocator *g_global_slab = NULL;

static inline uint32_t class_for_size(size_t size) {
    if (FT_UNLIKELY(size > SLAB_MAX_SMALL_SIZE)) {
        return SLAB_NUM_CLASSES;
    }
    if (size <= SLAB_MIN_ALIGN) {
        return 0U;
    }
    return 28U - (uint32_t)__builtin_clz((unsigned int)(size - 1U));
}

static void list_push_front(SlabPageHeader **head, SlabPageHeader *node) {
    node->prev = NULL;
    node->next = *head;
    if (*head != NULL) {
        (*head)->prev = node;
    }
    *head = node;
}

static void list_remove(SlabPageHeader **head, SlabPageHeader *node) {
    SlabPageHeader **prev_link = (node->prev != NULL) ? &node->prev->next : head;
    *prev_link = node->next;
    if (node->next != NULL) {
        node->next->prev = node->prev;
    }
    node->prev = NULL;
    node->next = NULL;
}

static void add_page_stats(SlabAllocator *alloc, uint64_t alloc_inc, uint64_t free_inc) {
    uint64_t flags = spinlock_lock_irqsave(&alloc->large_lock);
    alloc->pages_allocated += alloc_inc;
    alloc->pages_freed += free_inc;
    spinlock_unlock_irqrestore(&alloc->large_lock, flags);
}

static void init_slab_freelist(SlabPageHeader *hdr, uint32_t obj_size) {
    uint8_t *base = (uint8_t *)hdr + sizeof(SlabPageHeader);
    void *head = NULL;
    for (uint16_t i = hdr->capacity; i > 0U; --i) {
        uint8_t *slot = base + ((size_t)(i - 1U) * (size_t)obj_size);
        *(void **)(void *)slot = head;
        head = slot;
    }
    hdr->free_head = head;
}

static SlabPageHeader *alloc_slab_page(SlabAllocator *alloc, uint32_t class_idx) {
    void *page = alloc->ops->alloc_pages(alloc->ops->ctx, 0U);
    if (page == NULL) {
        return NULL;
    }
    uint32_t obj_size = k_class_sizes[class_idx];
    SlabPageHeader *hdr = (SlabPageHeader *)page;
    *hdr = (SlabPageHeader){
        .magic = SLAB_PAGE_MAGIC,
        .class_idx = (uint16_t)class_idx,
        .capacity = (uint16_t)((SLAB_PAGE_SIZE - sizeof(SlabPageHeader)) >> (class_idx + 4U)),
    };
    init_slab_freelist(hdr, obj_size);
    add_page_stats(alloc, 1U, 0U);
    return hdr;
}

static void *pop_slot(SlabClass *cls) {
    SlabPageHeader *hdr = cls->partial;
    void *slot = hdr->free_head;
    if (FT_UNLIKELY(slot == NULL)) {
        return NULL;
    }
    hdr->free_head = *(void **)slot;
    size_t rel = (size_t)((uint8_t *)slot - (uint8_t *)hdr) - sizeof(SlabPageHeader);
    uint16_t idx = (uint16_t)(rel >> ((uint32_t)hdr->class_idx + 4U));
    hdr->alloc_bitmap[idx >> 6U] |= (UINT64_C(1) << (idx & 63U));
    hdr->in_use += 1U;
    cls->active_objects += 1U;
    if (FT_UNLIKELY(hdr->in_use == hdr->capacity)) {
        list_remove(&cls->partial, hdr);
        list_push_front(&cls->full, hdr);
    }
    return slot;
}

static void *slab_alloc_small(SlabAllocator *alloc, uint32_t class_idx) {
    SlabClass *cls = &alloc->classes[class_idx];
    uint64_t flags = spinlock_lock_irqsave(&cls->lock);
    if (cls->partial == NULL) {
        spinlock_unlock_irqrestore(&cls->lock, flags);
        SlabPageHeader *fresh = alloc_slab_page(alloc, class_idx);
        if (fresh == NULL) {
            return NULL;
        }
        flags = spinlock_lock_irqsave(&cls->lock);
        list_push_front(&cls->partial, fresh);
        cls->active_slabs += 1U;
    }
    void *slot = pop_slot(cls);
    spinlock_unlock_irqrestore(&cls->lock, flags);
    return slot;
}

static bool order_for_bytes(size_t total, uint32_t *out_order) {
    for (uint32_t order = 0U; order <= SLAB_MAX_ORDER; ++order) {
        if ((uint64_t)total <= (SLAB_PAGE_SIZE << order)) {
            *out_order = order;
            return true;
        }
    }
    return false;
}

static void *slab_alloc_large(SlabAllocator *alloc, size_t size) {
    uint32_t order = 0U;
    if (size > (SIZE_MAX - sizeof(SlabPageHeader)) ||
        !order_for_bytes(sizeof(SlabPageHeader) + size, &order)) {
        return NULL;
    }
    void *page = alloc->ops->alloc_pages(alloc->ops->ctx, order);
    if (page == NULL) {
        return NULL;
    }
    SlabPageHeader *hdr = (SlabPageHeader *)page;
    *hdr = (SlabPageHeader){
        .magic = SLAB_LARGE_MAGIC,
        .in_use = 1U,
        .capacity = 1U,
        .order = (uint16_t)order,
    };
    uint64_t flags = spinlock_lock_irqsave(&alloc->large_lock);
    alloc->large_allocs += 1U;
    alloc->pages_allocated += (UINT64_C(1) << order);
    spinlock_unlock_irqrestore(&alloc->large_lock, flags);
    return (uint8_t *)page + sizeof(SlabPageHeader);
}

static SlabError slab_free_large(SlabAllocator *alloc, SlabPageHeader *hdr, size_t offset) {
    if (offset != sizeof(SlabPageHeader)) {
        return SLAB_ERR_INVALID_PTR;
    }
    uint64_t flags = spinlock_lock_irqsave(&alloc->large_lock);
    if (hdr->in_use == 0U) {
        spinlock_unlock_irqrestore(&alloc->large_lock, flags);
        return SLAB_ERR_DOUBLE_FREE;
    }
    uint32_t order = hdr->order;
    hdr->in_use = 0U;
    alloc->large_allocs -= 1U;
    alloc->pages_freed += (UINT64_C(1) << order);
    spinlock_unlock_irqrestore(&alloc->large_lock, flags);
    alloc->ops->free_pages(alloc->ops->ctx, hdr, order);
    return SLAB_OK;
}

static inline bool validate_small_slot(const SlabPageHeader *hdr, uint32_t obj_size, void *ptr,
                                       uint16_t *out_idx) {
    size_t offset = (size_t)((const uint8_t *)ptr - (const uint8_t *)hdr);
    if (FT_UNLIKELY((offset & (SLAB_MIN_ALIGN - 1U)) != 0U || offset < sizeof(SlabPageHeader))) {
        return false;
    }
    size_t rel = offset - sizeof(SlabPageHeader);
    size_t idx = rel >> ((uint32_t)hdr->class_idx + 4U);
    if (FT_UNLIKELY((rel & (size_t)(obj_size - 1U)) != 0U || idx >= hdr->capacity)) {
        return false;
    }
    *out_idx = (uint16_t)idx;
    return true;
}

static SlabError free_empty_slab(SlabAllocator *alloc, SlabClass *cls, SlabPageHeader *hdr,
                                 uint64_t flags) {
    list_remove((hdr->capacity == 1U) ? &cls->full : &cls->partial, hdr);
    cls->active_slabs -= 1U;
    spinlock_unlock_irqrestore(&cls->lock, flags);
    alloc->ops->free_pages(alloc->ops->ctx, hdr, 0U);
    add_page_stats(alloc, 0U, 1U);
    return SLAB_OK;
}

static SlabError slab_free_small(SlabAllocator *alloc, SlabPageHeader *hdr, void *ptr,
                                 uint16_t class_idx) {
    SlabClass *cls = &alloc->classes[class_idx];
    uint64_t flags = spinlock_lock_irqsave(&cls->lock);
    uint16_t idx = 0U;
    if (FT_UNLIKELY(hdr->magic != SLAB_PAGE_MAGIC || hdr->class_idx != class_idx ||
                    !validate_small_slot(hdr, cls->obj_size, ptr, &idx))) {
        spinlock_unlock_irqrestore(&cls->lock, flags);
        return SLAB_ERR_INVALID_PTR;
    }
    uint64_t *bm = &hdr->alloc_bitmap[idx >> 6U];
    uint64_t mask = UINT64_C(1) << (idx & 63U);
    if (FT_UNLIKELY((*bm & mask) == 0U)) {
        spinlock_unlock_irqrestore(&cls->lock, flags);
        return SLAB_ERR_DOUBLE_FREE;
    }
    *bm &= ~mask;
    *(void **)ptr = hdr->free_head;
    hdr->free_head = ptr;
    bool was_full = (hdr->in_use == hdr->capacity);
    hdr->in_use -= 1U;
    cls->active_objects -= 1U;
    if (FT_UNLIKELY(hdr->in_use == 0U)) {
        return free_empty_slab(alloc, cls, hdr, flags);
    }
    if (FT_UNLIKELY(was_full)) {
        list_remove(&cls->full, hdr);
        list_push_front(&cls->partial, hdr);
    }
    spinlock_unlock_irqrestore(&cls->lock, flags);
    return SLAB_OK;
}

SlabError slab_init(SlabAllocator *alloc, const SlabPageOps *ops) {
    if (alloc == NULL || ops == NULL || ops->alloc_pages == NULL || ops->free_pages == NULL) {
        return SLAB_ERR_NULL;
    }
    *alloc = (SlabAllocator){.ops = ops, .initialized = true};
    for (uint32_t i = 0U; i < SLAB_NUM_CLASSES; ++i) {
        alloc->classes[i].obj_size = k_class_sizes[i];
        spinlock_init(&alloc->classes[i].lock);
    }
    spinlock_init(&alloc->large_lock);
    return SLAB_OK;
}

void *slab_alloc(SlabAllocator *alloc, size_t size) {
    if (FT_UNLIKELY(alloc == NULL || !alloc->initialized || size == 0U)) {
        return NULL;
    }
    uint32_t class_idx = class_for_size(size);
    return FT_LIKELY(class_idx < SLAB_NUM_CLASSES) ? slab_alloc_small(alloc, class_idx)
                                                   : slab_alloc_large(alloc, size);
}

SlabError slab_free(SlabAllocator *alloc, void *ptr) {
    if (FT_UNLIKELY(alloc == NULL || ptr == NULL || !alloc->initialized)) {
        return SLAB_ERR_NULL;
    }
    size_t offset = (size_t)((uintptr_t)ptr & (uintptr_t)(SLAB_PAGE_SIZE - 1U));
    SlabPageHeader *hdr = (SlabPageHeader *)(void *)((uint8_t *)ptr - offset);
    if (FT_UNLIKELY(hdr->magic == SLAB_LARGE_MAGIC)) {
        return slab_free_large(alloc, hdr, offset);
    }
    uint16_t class_idx = __atomic_load_n(&hdr->class_idx, __ATOMIC_RELAXED);
    if (FT_LIKELY(hdr->magic == SLAB_PAGE_MAGIC && class_idx < SLAB_NUM_CLASSES)) {
        return slab_free_small(alloc, hdr, ptr, class_idx);
    }
    return SLAB_ERR_INVALID_PTR;
}

void slab_get_stats(SlabAllocator *alloc, SlabStats *out) {
    if (alloc == NULL || out == NULL || !alloc->initialized) {
        return;
    }
    *out = (SlabStats){0};
    for (uint32_t i = 0U; i < SLAB_NUM_CLASSES; ++i) {
        SlabClass *cls = &alloc->classes[i];
        uint64_t flags = spinlock_lock_irqsave(&cls->lock);
        out->active_slabs += cls->active_slabs;
        out->active_objects += cls->active_objects;
        spinlock_unlock_irqrestore(&cls->lock, flags);
    }
    uint64_t flags = spinlock_lock_irqsave(&alloc->large_lock);
    out->large_allocs = alloc->large_allocs;
    out->pages_allocated = alloc->pages_allocated;
    out->pages_freed = alloc->pages_freed;
    spinlock_unlock_irqrestore(&alloc->large_lock, flags);
}

void slab_set_global(SlabAllocator *alloc) {
    g_global_slab = alloc;
}

void *kmalloc(size_t size) {
    return slab_alloc(g_global_slab, size);
}

void kfree(void *ptr) {
    (void)slab_free(g_global_slab, ptr);
}
