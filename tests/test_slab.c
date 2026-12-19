#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "slab.h"

#define PAGE_SIZE UINT64_C(4096)
#define MAX_TRACKED_PAGES 512U

#define TEST_ASSERT(cond)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

typedef struct TrackedBlock {
    void *ptr;
    uint32_t order;
    bool active;
} TrackedBlock;

typedef struct MockSlabPages {
    TrackedBlock blocks[MAX_TRACKED_PAGES];
    size_t count;
    uint64_t active_allocs;
    uint64_t pages_in_use;
    uint64_t alloc_calls;
    bool oom;
    bool quarantine;
} MockSlabPages;

static void *mock_alloc_pages(void *ctx, uint32_t order) {
    MockSlabPages *m = (MockSlabPages *)ctx;
    if (m->oom) {
        return NULL;
    }
    TEST_ASSERT(order <= 10U);
    TEST_ASSERT(m->count < MAX_TRACKED_PAGES);
    size_t bytes = (size_t)(PAGE_SIZE << order);
    void *p = aligned_alloc(PAGE_SIZE, bytes);
    TEST_ASSERT(p != NULL);
    memset(p, 0xA5, bytes);
    m->blocks[m->count++] = (TrackedBlock){.ptr = p, .order = order, .active = true};
    m->active_allocs++;
    m->pages_in_use += (UINT64_C(1) << order);
    m->alloc_calls++;
    return p;
}

static void mock_free_pages(void *ctx, void *ptr, uint32_t order) {
    MockSlabPages *m = (MockSlabPages *)ctx;
    TEST_ASSERT(ptr != NULL);
    for (size_t i = 0; i < m->count; i++) {
        if (m->blocks[i].ptr == ptr) {
            TEST_ASSERT(m->blocks[i].active);
            TEST_ASSERT(m->blocks[i].order == order);
            m->blocks[i].active = false;
            m->active_allocs--;
            m->pages_in_use -= (UINT64_C(1) << order);
            if (!m->quarantine) {
                free(ptr);
                m->blocks[i].ptr = NULL;
            }
            return;
        }
    }
    TEST_ASSERT(false && "free_pages called with unknown pointer");
}

static void mock_init(MockSlabPages *m, SlabPageOps *ops) {
    memset(m, 0, sizeof(*m));
    *ops = (SlabPageOps){
        .alloc_pages = mock_alloc_pages,
        .free_pages = mock_free_pages,
        .ctx = m,
    };
}

static void mock_destroy(MockSlabPages *m) {
    TEST_ASSERT(m->active_allocs == 0U);
    TEST_ASSERT(m->pages_in_use == 0U);
    for (size_t i = 0; i < m->count; i++) {
        if (m->blocks[i].ptr != NULL) {
            free(m->blocks[i].ptr);
            m->blocks[i].ptr = NULL;
        }
    }
}

static void assert_all_empty(SlabAllocator *alloc, const MockSlabPages *m) {
    SlabStats st = {0};
    slab_get_stats(alloc, &st);
    TEST_ASSERT(st.active_slabs == 0U);
    TEST_ASSERT(st.active_objects == 0U);
    TEST_ASSERT(st.large_allocs == 0U);
    TEST_ASSERT(st.pages_allocated > 0U);
    TEST_ASSERT(st.pages_freed == st.pages_allocated);
    TEST_ASSERT(m->active_allocs == 0U);
    TEST_ASSERT(m->pages_in_use == 0U);
}

static void fill_pattern(void *ptr, size_t size, uint8_t tag) {
    uint8_t *b = (uint8_t *)ptr;
    for (size_t i = 0; i < size; i++) {
        b[i] = (uint8_t)(tag ^ (uint8_t)(i * 31U));
    }
}

static void check_pattern(const void *ptr, size_t size, uint8_t tag) {
    const uint8_t *b = (const uint8_t *)ptr;
    for (size_t i = 0; i < size; i++) {
        TEST_ASSERT(b[i] == (uint8_t)(tag ^ (uint8_t)(i * 31U)));
    }
}

static void test_init_and_null_guards(void) {
    MockSlabPages m;
    SlabPageOps ops;
    SlabAllocator alloc;
    mock_init(&m, &ops);
    SlabPageOps bad = ops;
    bad.alloc_pages = NULL;
    TEST_ASSERT(slab_init(NULL, &ops) == SLAB_ERR_NULL);
    TEST_ASSERT(slab_init(&alloc, NULL) == SLAB_ERR_NULL);
    TEST_ASSERT(slab_init(&alloc, &bad) == SLAB_ERR_NULL);
    TEST_ASSERT(slab_init(&alloc, &ops) == SLAB_OK);
    TEST_ASSERT(slab_alloc(NULL, 16U) == NULL);
    TEST_ASSERT(slab_alloc(&alloc, 0U) == NULL);
    TEST_ASSERT(slab_alloc(&alloc, SIZE_MAX) == NULL);
    TEST_ASSERT(slab_free(NULL, &alloc) == SLAB_ERR_NULL);
    TEST_ASSERT(slab_free(&alloc, NULL) == SLAB_ERR_NULL);
    slab_get_stats(&alloc, NULL);
    mock_destroy(&m);
}

static void setup_slab(MockSlabPages *m, SlabPageOps *ops, SlabAllocator *alloc) {
    mock_init(m, ops);
    TEST_ASSERT(slab_init(alloc, ops) == SLAB_OK);
}

static void test_all_classes_and_large(void) {
    static const size_t sizes[] = {
        16U, 32U, 64U, 128U, 256U, 512U, 1024U, 2048U, 1U, 17U, 65U, 2000U, 2049U, 4096U, 12000U,
    };
    void *ptrs[sizeof(sizes) / sizeof(sizes[0])];
    MockSlabPages m;
    SlabPageOps ops;
    SlabAllocator alloc;
    setup_slab(&m, &ops, &alloc);
    for (size_t i = 0; i < (sizeof(sizes) / sizeof(sizes[0])); i++) {
        ptrs[i] = slab_alloc(&alloc, sizes[i]);
        TEST_ASSERT(ptrs[i] != NULL && ((uintptr_t)ptrs[i] & 0xFU) == 0U);
        fill_pattern(ptrs[i], sizes[i], (uint8_t)(i + 11U));
    }
    for (size_t i = 0; i < (sizeof(sizes) / sizeof(sizes[0])); i++) {
        check_pattern(ptrs[i], sizes[i], (uint8_t)(i + 11U));
    }
    SlabStats st = {0};
    slab_get_stats(&alloc, &st);
    TEST_ASSERT(st.large_allocs == 3U && st.active_objects == 12U);
    for (size_t i = 0; i < (sizeof(sizes) / sizeof(sizes[0])); i++) {
        TEST_ASSERT(slab_free(&alloc, ptrs[i]) == SLAB_OK);
    }
    assert_all_empty(&alloc, &m);
    mock_destroy(&m);
}

static void test_multislab_and_reuse(void) {
    MockSlabPages m;
    SlabPageOps ops;
    SlabAllocator alloc;
    mock_init(&m, &ops);
    TEST_ASSERT(slab_init(&alloc, &ops) == SLAB_OK);

    void *small16[260];
    for (size_t i = 0; i < 260U; i++) {
        small16[i] = slab_alloc(&alloc, 16U);
        TEST_ASSERT(small16[i] != NULL);
        TEST_ASSERT(((uintptr_t)small16[i] & 0xFU) == 0U);
        fill_pattern(small16[i], 16U, (uint8_t)i);
    }
    for (size_t i = 0; i < 260U; i++) {
        check_pattern(small16[i], 16U, (uint8_t)i);
    }
    uint64_t calls = m.alloc_calls;
    void *target = small16[100];
    TEST_ASSERT(slab_free(&alloc, target) == SLAB_OK);
    void *reused = slab_alloc(&alloc, 16U);
    TEST_ASSERT(reused == target);
    TEST_ASSERT(m.alloc_calls == calls);
    small16[100] = reused;
    for (size_t i = 0; i < 260U; i++) {
        TEST_ASSERT(slab_free(&alloc, small16[i]) == SLAB_OK);
    }
    assert_all_empty(&alloc, &m);
    mock_destroy(&m);
}

static void test_double_free_and_invalid_ptrs(void) {
    MockSlabPages m;
    SlabPageOps ops;
    SlabAllocator alloc;
    mock_init(&m, &ops);
    m.quarantine = true;
    TEST_ASSERT(slab_init(&alloc, &ops) == SLAB_OK);

    void *a = slab_alloc(&alloc, 64U);
    void *b = slab_alloc(&alloc, 64U);
    TEST_ASSERT(a != NULL && b != NULL);
    void *hdr = (void *)((uintptr_t)a & ~(PAGE_SIZE - 1U));
    TEST_ASSERT(slab_free(&alloc, hdr) == SLAB_ERR_INVALID_PTR);
    TEST_ASSERT(slab_free(&alloc, (uint8_t *)a + 8U) == SLAB_ERR_INVALID_PTR);
    TEST_ASSERT(slab_free(&alloc, (uint8_t *)hdr + sizeof(SlabPageHeader) + 16U) ==
                SLAB_ERR_INVALID_PTR);
    TEST_ASSERT(slab_free(&alloc, a) == SLAB_OK);
    TEST_ASSERT(slab_free(&alloc, a) == SLAB_ERR_DOUBLE_FREE);
    TEST_ASSERT(slab_free(&alloc, b) == SLAB_OK);

    void *big = slab_alloc(&alloc, 4096U);
    TEST_ASSERT(big != NULL);
    TEST_ASSERT(((uintptr_t)big & 0xFU) == 0U);
    void *big_hdr = (void *)((uintptr_t)big & ~(PAGE_SIZE - 1U));
    TEST_ASSERT(slab_free(&alloc, big_hdr) == SLAB_ERR_INVALID_PTR);
    TEST_ASSERT(slab_free(&alloc, big) == SLAB_OK);
    TEST_ASSERT(slab_free(&alloc, big) == SLAB_ERR_DOUBLE_FREE);
    assert_all_empty(&alloc, &m);
    mock_destroy(&m);
}

static void test_oom_and_global_kmalloc(void) {
    MockSlabPages m;
    SlabPageOps ops;
    SlabAllocator alloc;
    setup_slab(&m, &ops, &alloc);
    m.oom = true;
    TEST_ASSERT(slab_alloc(&alloc, 64U) == NULL && slab_alloc(&alloc, 4096U) == NULL);
    m.oom = false;
    slab_set_global(NULL);
    TEST_ASSERT(kmalloc(64U) == NULL);
    slab_set_global(&alloc);
    TEST_ASSERT(kmalloc(0U) == NULL);
    void *s = kmalloc(128U);
    void *l = kmalloc(8192U);
    TEST_ASSERT(s != NULL && l != NULL);
    TEST_ASSERT(((uintptr_t)s & 0xFU) == 0U && ((uintptr_t)l & 0xFU) == 0U);
    fill_pattern(s, 128U, 0x33U);
    fill_pattern(l, 8192U, 0x77U);
    check_pattern(s, 128U, 0x33U);
    check_pattern(l, 8192U, 0x77U);
    kfree(NULL);
    kfree(s);
    kfree(l);
    slab_set_global(NULL);
    assert_all_empty(&alloc, &m);
    mock_destroy(&m);
}

int main(void) {
    test_init_and_null_guards();
    test_all_classes_and_large();
    test_multislab_and_reuse();
    test_double_free_and_invalid_ptrs();
    test_oom_and_global_kmalloc();
    printf("PASS [AC-2C.04]: test_slab\n");
    return 0;
}
