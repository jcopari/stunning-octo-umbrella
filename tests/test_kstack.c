#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "kstack.h"
#include "memory_map.h"
#include "vmm.h"

#define VMM_POOL_PAGES 64U
#define FRAME_POOL_PAGES 64U
#define VMM_PHYS_BASE UINT64_C(0x100000)
#define FRAME_PHYS_BASE UINT64_C(0x800000)
#define TEST_VA_SPAN UINT64_C(0x200000)

#define TEST_ASSERT(cond)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

typedef struct VmmPool {
    void *pages[VMM_POOL_PAGES];
    bool used[VMM_POOL_PAGES];
    uint32_t live;
} VmmPool;

typedef struct FramePool {
    bool used[FRAME_POOL_PAGES];
    uint32_t live;
    uint32_t alloc_calls;
    uint32_t free_calls;
    uint32_t fail_after;
    bool fail_armed;
} FramePool;

static KstackAllocator g_ks;

static size_t phys_idx(uint64_t phys, uint64_t base, uint32_t max_pages) {
    TEST_ASSERT(phys >= base && (phys % KERNEL_PAGE_SIZE) == 0U);
    uint64_t idx = (phys - base) / KERNEL_PAGE_SIZE;
    TEST_ASSERT(idx < max_pages);
    return (size_t)idx;
}

static uint64_t vmm_alloc_page(void *ctx) {
    VmmPool *p = (VmmPool *)ctx;
    for (uint32_t i = 0; i < VMM_POOL_PAGES; i++) {
        if (!p->used[i]) {
            p->used[i] = true;
            p->live++;
            memset(p->pages[i], 0x5A, KERNEL_PAGE_SIZE);
            return VMM_PHYS_BASE + ((uint64_t)i * KERNEL_PAGE_SIZE);
        }
    }
    return 0U;
}

static void vmm_free_page(void *ctx, uint64_t phys) {
    VmmPool *p = (VmmPool *)ctx;
    size_t idx = phys_idx(phys, VMM_PHYS_BASE, VMM_POOL_PAGES);
    TEST_ASSERT(p->used[idx]);
    p->used[idx] = false;
    p->live--;
}

static void *vmm_phys_to_ptr(void *ctx, uint64_t phys) {
    VmmPool *p = (VmmPool *)ctx;
    size_t idx = phys_idx(phys, VMM_PHYS_BASE, VMM_POOL_PAGES);
    TEST_ASSERT(p->used[idx]);
    return p->pages[idx];
}

static void vmm_shootdown(void *ctx, uint64_t as_id, uint64_t mask, uint64_t virt) {
    (void)ctx;
    (void)as_id;
    (void)mask;
    (void)virt;
}

static uint64_t frame_alloc_page(void *ctx) {
    FramePool *f = (FramePool *)ctx;
    if (f->fail_armed) {
        if (f->fail_after == 0U) {
            return 0U;
        }
        f->fail_after--;
    }
    for (uint32_t i = 0; i < FRAME_POOL_PAGES; i++) {
        if (!f->used[i]) {
            f->used[i] = true;
            f->live++;
            f->alloc_calls++;
            return FRAME_PHYS_BASE + ((uint64_t)i * KERNEL_PAGE_SIZE);
        }
    }
    return 0U;
}

static void frame_free_page(void *ctx, uint64_t phys) {
    FramePool *f = (FramePool *)ctx;
    size_t idx = phys_idx(phys, FRAME_PHYS_BASE, FRAME_POOL_PAGES);
    TEST_ASSERT(f->used[idx]);
    f->used[idx] = false;
    f->live--;
    f->free_calls++;
}

typedef struct TestEnv {
    VmmPool vpool;
    FramePool fpool;
    VmmOps vops;
    KstackFrameOps fops;
    AddressSpace as;
} TestEnv;

static void env_init(TestEnv *e, uint64_t va_span) {
    memset(e, 0, sizeof(*e));
    for (uint32_t i = 0; i < VMM_POOL_PAGES; i++) {
        e->vpool.pages[i] = aligned_alloc(KERNEL_PAGE_SIZE, KERNEL_PAGE_SIZE);
        TEST_ASSERT(e->vpool.pages[i] != NULL);
        memset(e->vpool.pages[i], 0, KERNEL_PAGE_SIZE);
    }
    e->vops = (VmmOps){vmm_alloc_page, vmm_free_page, vmm_phys_to_ptr, vmm_shootdown, &e->vpool};
    e->fops = (KstackFrameOps){frame_alloc_page, frame_free_page, &e->fpool};
    uint64_t pml4 = vmm_alloc_page(&e->vpool);
    memset(vmm_phys_to_ptr(&e->vpool, pml4), 0, KERNEL_PAGE_SIZE);
    TEST_ASSERT(vmm_init(&e->as, pml4, 1U, &e->vops) == VMM_OK);
    KstackConfig cfg = {
        .aspace = &e->as,
        .frames = &e->fops,
        .va_base = KERNEL_HEAP_BASE,
        .va_end = KERNEL_HEAP_BASE + va_span,
    };
    TEST_ASSERT(kstack_init(&g_ks, &cfg) == KSTACK_OK);
}

static void env_destroy(TestEnv *e) {
    TEST_ASSERT(e->fpool.live == 0U);
    TEST_ASSERT(e->fpool.alloc_calls == e->fpool.free_calls);
    vmm_free_page(&e->vpool, e->as.pml4_phys);
    TEST_ASSERT(e->vpool.live == 0U);
    for (uint32_t i = 0; i < VMM_POOL_PAGES; i++) {
        free(e->vpool.pages[i]);
    }
}

static void assert_unmapped(AddressSpace *as, uint64_t virt) {
    VmmMapping m = {.present = true};
    VmmError err = vmm_query(as, virt, &m);
    TEST_ASSERT(err == VMM_OK || err == VMM_ERR_NOT_MAPPED);
    TEST_ASSERT(!m.present);
}

static void assert_stack_layout(AddressSpace *as, const KstackInfo *s, size_t pages) {
    TEST_ASSERT(s->stack_pages == pages);
    TEST_ASSERT(s->guard_bottom >= KERNEL_HEAP_BASE);
    TEST_ASSERT(s->guard_top < KERNEL_HEAP_END);
    TEST_ASSERT((s->guard_bottom % KERNEL_PAGE_SIZE) == 0U);
    TEST_ASSERT(s->guard_bottom == s->stack_base - KERNEL_PAGE_SIZE);
    TEST_ASSERT(s->guard_top == s->stack_top);
    TEST_ASSERT(s->stack_top - s->stack_base == pages * KERNEL_PAGE_SIZE);
    assert_unmapped(as, s->guard_bottom);
    assert_unmapped(as, s->guard_top);
    for (size_t i = 0; i < pages; i++) {
        VmmMapping m = {0};
        TEST_ASSERT(vmm_query(as, s->stack_base + (i * KERNEL_PAGE_SIZE), &m) == VMM_OK);
        TEST_ASSERT(m.present);
        TEST_ASSERT((m.flags & VMM_FLAG_WRITE) != 0U);
        TEST_ASSERT((m.flags & VMM_FLAG_EXEC) == 0U);
        TEST_ASSERT((m.flags & VMM_FLAG_USER) == 0U);
        TEST_ASSERT(m.cache == VMM_CACHE_WB);
    }
}

static void assert_stack_unmapped(AddressSpace *as, const KstackInfo *s) {
    for (size_t i = 0; i < s->stack_pages; i++) {
        assert_unmapped(as, s->stack_base + (i * KERNEL_PAGE_SIZE));
    }
}

static bool stacks_disjoint(const KstackInfo *a, const KstackInfo *b) {
    return (a->guard_top + KERNEL_PAGE_SIZE <= b->guard_bottom) ||
           (b->guard_top + KERNEL_PAGE_SIZE <= a->guard_bottom);
}

static void test_null_and_invalid_args(void) {
    TestEnv e;
    env_init(&e, TEST_VA_SPAN);
    KstackConfig cfg = {&e.as, &e.fops, KERNEL_HEAP_BASE, KERNEL_HEAP_BASE + TEST_VA_SPAN};
    KstackConfig bad = cfg;
    KstackInfo info = {0};
    TEST_ASSERT(kstack_init(NULL, &cfg) == KSTACK_ERR_NULL);
    TEST_ASSERT(kstack_init(&g_ks, NULL) == KSTACK_ERR_NULL);
    bad.aspace = NULL;
    TEST_ASSERT(kstack_init(&g_ks, &bad) == KSTACK_ERR_NULL);
    bad = cfg;
    bad.frames = NULL;
    TEST_ASSERT(kstack_init(&g_ks, &bad) == KSTACK_ERR_NULL);
    bad = cfg;
    bad.va_base = bad.va_end;
    TEST_ASSERT(kstack_init(&g_ks, &bad) == KSTACK_ERR_INVALID_ARG);
    bad = cfg;
    bad.va_base += 16U;
    TEST_ASSERT(kstack_init(&g_ks, &bad) == KSTACK_ERR_INVALID_ARG);
    TEST_ASSERT(kstack_init(&g_ks, &cfg) == KSTACK_OK);
    TEST_ASSERT(kstack_alloc(NULL, KSTACK_DEFAULT_PAGES, &info) == KSTACK_ERR_NULL);
    TEST_ASSERT(kstack_alloc(&g_ks, KSTACK_DEFAULT_PAGES, NULL) == KSTACK_ERR_NULL);
    TEST_ASSERT(kstack_alloc(&g_ks, 0U, &info) == KSTACK_ERR_INVALID_ARG);
    TEST_ASSERT(kstack_alloc(&g_ks, KSTACK_MAX_PAGES + 1U, &info) == KSTACK_ERR_INVALID_ARG);
    TEST_ASSERT(kstack_free(NULL, &info) == KSTACK_ERR_NULL);
    TEST_ASSERT(kstack_free(&g_ks, NULL) == KSTACK_ERR_NULL);
    env_destroy(&e);
}

static void verify_slot_reuse(AddressSpace *as, uint64_t saved_guard, uint64_t saved_cursor) {
    for (uint32_t i = 0; i < 8U; i++) {
        KstackInfo sr = {0};
        TEST_ASSERT(kstack_alloc(&g_ks, KSTACK_DEFAULT_PAGES, &sr) == KSTACK_OK);
        TEST_ASSERT(sr.guard_bottom == saved_guard && g_ks.va_cursor == saved_cursor);
        assert_stack_layout(as, &sr, KSTACK_DEFAULT_PAGES);
        TEST_ASSERT(kstack_free(&g_ks, &sr) == KSTACK_OK);
    }
}

static void test_alloc_guard_reuse_and_free(void) {
    TestEnv e;
    env_init(&e, TEST_VA_SPAN);
    KstackInfo s1 = {0}, s4 = {0}, s8 = {0};
    TEST_ASSERT(kstack_alloc(&g_ks, 1U, &s1) == KSTACK_OK);
    TEST_ASSERT(kstack_alloc(&g_ks, KSTACK_DEFAULT_PAGES, &s4) == KSTACK_OK);
    TEST_ASSERT(kstack_alloc(&g_ks, 8U, &s8) == KSTACK_OK);
    assert_stack_layout(&e.as, &s1, 1U);
    assert_stack_layout(&e.as, &s4, KSTACK_DEFAULT_PAGES);
    assert_stack_layout(&e.as, &s8, 8U);
    TEST_ASSERT(stacks_disjoint(&s1, &s4) && stacks_disjoint(&s4, &s8));
    TEST_ASSERT(stacks_disjoint(&s1, &s8) && e.fpool.live == 13U);
    uint64_t saved_guard = s4.guard_bottom, saved_cursor = g_ks.va_cursor;
    TEST_ASSERT(kstack_free(&g_ks, &s4) == KSTACK_OK);
    TEST_ASSERT(kstack_free(&g_ks, &s4) == KSTACK_ERR_INVALID_ARG);
    assert_stack_unmapped(&e.as, &s4);
    assert_stack_layout(&e.as, &s1, 1U);
    assert_stack_layout(&e.as, &s8, 8U);
    TEST_ASSERT(e.fpool.live == 9U);
    verify_slot_reuse(&e.as, saved_guard, saved_cursor);
    TEST_ASSERT(kstack_free(&g_ks, &s1) == KSTACK_OK && kstack_free(&g_ks, &s8) == KSTACK_OK);
    assert_stack_unmapped(&e.as, &s1);
    assert_stack_unmapped(&e.as, &s8);
    env_destroy(&e);
}

static void test_va_exhaustion_and_oom_rollback(void) {
    TestEnv e;
    env_init(&e, 6U * KERNEL_PAGE_SIZE);
    KstackInfo s = {0}, extra = {0};
    TEST_ASSERT(kstack_alloc(&g_ks, 8U, &s) == KSTACK_ERR_NO_VA);
    TEST_ASSERT(e.fpool.live == 0U);
    TEST_ASSERT(kstack_alloc(&g_ks, KSTACK_DEFAULT_PAGES, &s) == KSTACK_OK);
    TEST_ASSERT(kstack_alloc(&g_ks, 1U, &extra) == KSTACK_ERR_NO_VA);
    TEST_ASSERT(kstack_free(&g_ks, &s) == KSTACK_OK);
    env_destroy(&e);

    env_init(&e, TEST_VA_SPAN);
    e.fpool.fail_armed = true;
    e.fpool.fail_after = 2U;
    TEST_ASSERT(kstack_alloc(&g_ks, KSTACK_DEFAULT_PAGES, &s) == KSTACK_ERR_NO_MEM);
    TEST_ASSERT(e.fpool.live == 0U);
    TEST_ASSERT(e.fpool.alloc_calls == e.fpool.free_calls);
    for (size_t i = 0; i < 6U; i++) {
        assert_unmapped(&e.as, KERNEL_HEAP_BASE + (i * KERNEL_PAGE_SIZE));
    }
    e.fpool.fail_armed = false;
    TEST_ASSERT(kstack_alloc(&g_ks, KSTACK_DEFAULT_PAGES, &s) == KSTACK_OK);
    assert_stack_layout(&e.as, &s, KSTACK_DEFAULT_PAGES);
    TEST_ASSERT(kstack_free(&g_ks, &s) == KSTACK_OK);
    env_destroy(&e);
}

int main(void) {
    test_null_and_invalid_args();
    test_alloc_guard_reuse_and_free();
    test_va_exhaustion_and_oom_rollback();
    printf("PASS [AC-2C.05]: test_kstack\n");
    return 0;
}
