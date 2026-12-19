#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory_map.h"
#include "vmm.h"

#define POOL_MAX_PAGES 64U
#define EVENT_LOG_MAX 128U
#define PHYS_BASE UINT64_C(0x100000)
#define TEST_ASPACE_ID UINT64_C(0x42)
#define TEST_CPU_MASK UINT64_C(0x0F)
#define PTE_PRESENT (UINT64_C(1) << 0U)
#define PTE_RW (UINT64_C(1) << 1U)
#define PTE_PS (UINT64_C(1) << 7U)
#define NON_CANONICAL_LOW UINT64_C(0x0000800000000000)
#define NON_CANONICAL_HIGH UINT64_C(0xFFFF7FFFFFFFF000)
#define PHYS_OUT_OF_RANGE UINT64_C(0x0010000000000000)
#define TEST_ASSERT(c)                                                                             \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                           \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

typedef enum EventKind { EVENT_SHOOTDOWN = 1, EVENT_FREE_PAGE = 2 } EventKind;
typedef struct MockEvent {
    EventKind kind;
    uint64_t a, b, c;
} MockEvent;

typedef struct MockPool {
    void *pages[POOL_MAX_PAGES];
    bool used[POOL_MAX_PAGES];
    uint32_t live, fail_after;
    bool fail_armed;
    MockEvent events[EVENT_LOG_MAX];
    size_t event_count;
} MockPool;

typedef struct VmmCtx {
    MockPool p;
    VmmOps ops;
    AddressSpace as;
} VmmCtx;

static void push_ev(MockPool *p, MockEvent ev) {
    TEST_ASSERT(p->event_count < EVENT_LOG_MAX);
    p->events[p->event_count++] = ev;
}

static uint64_t mock_alloc(void *ctx) {
    MockPool *p = (MockPool *)ctx;
    if (p->fail_armed && p->fail_after == 0U) {
        return 0U;
    }
    if (p->fail_armed) {
        p->fail_after--;
    }
    for (uint32_t i = 0; i < POOL_MAX_PAGES; i++) {
        if (!p->used[i]) {
            p->used[i] = true;
            p->live++;
            memset(p->pages[i], 0x5A, KERNEL_PAGE_SIZE);
            return PHYS_BASE + ((uint64_t)i * KERNEL_PAGE_SIZE);
        }
    }
    return 0U;
}

static size_t phys_idx(uint64_t phys) {
    TEST_ASSERT(phys >= PHYS_BASE && (phys % KERNEL_PAGE_SIZE) == 0U);
    uint64_t idx = (phys - PHYS_BASE) / KERNEL_PAGE_SIZE;
    TEST_ASSERT(idx < POOL_MAX_PAGES);
    return (size_t)idx;
}

static void mock_free(void *ctx, uint64_t phys) {
    MockPool *p = (MockPool *)ctx;
    size_t idx = phys_idx(phys);
    TEST_ASSERT(p->used[idx]);
    p->used[idx] = false;
    p->live--;
    push_ev(p, (MockEvent){EVENT_FREE_PAGE, phys, 0U, 0U});
}

static void *mock_p2v(void *ctx, uint64_t phys) {
    MockPool *p = (MockPool *)ctx;
    size_t idx = phys_idx(phys);
    TEST_ASSERT(p->used[idx]);
    return p->pages[idx];
}

static void mock_shootdown(void *ctx, uint64_t as_id, uint64_t mask, uint64_t virt) {
    push_ev((MockPool *)ctx, (MockEvent){EVENT_SHOOTDOWN, as_id, mask, virt});
}

static void ctx_init(VmmCtx *c) {
    memset(c, 0, sizeof(*c));
    for (uint32_t i = 0; i < POOL_MAX_PAGES; i++) {
        c->p.pages[i] = aligned_alloc(KERNEL_PAGE_SIZE, KERNEL_PAGE_SIZE);
        TEST_ASSERT(c->p.pages[i] != NULL);
        memset(c->p.pages[i], 0, KERNEL_PAGE_SIZE);
    }
    c->ops = (VmmOps){mock_alloc, mock_free, mock_p2v, mock_shootdown, &c->p};
    uint64_t pml4 = mock_alloc(&c->p);
    memset(mock_p2v(&c->p, pml4), 0, KERNEL_PAGE_SIZE);
    TEST_ASSERT(vmm_init(&c->as, pml4, TEST_ASPACE_ID, &c->ops) == VMM_OK);
    atomic_store(&c->as.active_cpu_mask, TEST_CPU_MASK);
}

static void ctx_destroy(VmmCtx *c) {
    mock_free(&c->p, c->as.pml4_phys);
    TEST_ASSERT(c->p.live == 0U);
    for (uint32_t i = 0; i < POOL_MAX_PAGES; i++) {
        free(c->p.pages[i]);
    }
}

static void test_cache_and_null_guards(void) {
    TEST_ASSERT(vmm_pte_cache_bits(VMM_CACHE_WB) == UINT64_C(0));
    TEST_ASSERT(vmm_pte_cache_bits(VMM_CACHE_UC) == ((UINT64_C(1) << 3U) | (UINT64_C(1) << 4U)));
    TEST_ASSERT(vmm_pte_cache_bits(VMM_CACHE_WC) == (UINT64_C(1) << 7U));
    VmmCtx c;
    ctx_init(&c);
    VmmOps bad = c.ops;
    bad.alloc_page = NULL;
    AddressSpace tmp;
    VmmMapping m = {0};
    VmmMapReq req = {KERNEL_USER_BASE, PHYS_BASE, 0U, VMM_CACHE_WB};
    TEST_ASSERT(vmm_init(NULL, PHYS_BASE, 1U, &c.ops) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_init(&tmp, PHYS_BASE, 1U, NULL) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_init(&tmp, PHYS_BASE, 1U, &bad) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_init(&tmp, PHYS_BASE + 8U, 1U, &c.ops) == VMM_ERR_ALIGNMENT);
    TEST_ASSERT(vmm_init(&tmp, PHYS_OUT_OF_RANGE, 1U, &c.ops) == VMM_ERR_PHYS_RANGE);
    TEST_ASSERT(vmm_map(NULL, &req) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_map(&c.as, NULL) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_unmap(NULL, KERNEL_USER_BASE, false, NULL) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_protect(NULL, KERNEL_USER_BASE, 0U, VMM_CACHE_WB) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_query(NULL, KERNEL_USER_BASE, &m) == VMM_ERR_NULL);
    TEST_ASSERT(vmm_query(&c.as, KERNEL_USER_BASE, NULL) == VMM_ERR_NULL);
    ctx_destroy(&c);
}

static void assert_invalid_reqs(AddressSpace *as, uint64_t frame) {
    VmmMapReq r = {NON_CANONICAL_LOW, frame, 0U, VMM_CACHE_WB};
    TEST_ASSERT(vmm_map(as, &r) == VMM_ERR_NON_CANONICAL);
    r.virt = NON_CANONICAL_HIGH;
    TEST_ASSERT(vmm_map(as, &r) == VMM_ERR_NON_CANONICAL);
    r.virt = KERNEL_USER_BASE + 0x100U;
    TEST_ASSERT(vmm_map(as, &r) == VMM_ERR_ALIGNMENT);
    r = (VmmMapReq){KERNEL_USER_BASE, frame + 0x200U, 0U, VMM_CACHE_WB};
    TEST_ASSERT(vmm_map(as, &r) == VMM_ERR_ALIGNMENT);
    r.phys = PHYS_OUT_OF_RANGE;
    TEST_ASSERT(vmm_map(as, &r) == VMM_ERR_PHYS_RANGE);
    r = (VmmMapReq){KERNEL_HEAP_BASE, frame, VMM_FLAG_WRITE | VMM_FLAG_EXEC, VMM_CACHE_WB};
    TEST_ASSERT(vmm_map(as, &r) == VMM_ERR_WX);
    r = (VmmMapReq){KERNEL_HEAP_BASE, frame, VMM_FLAG_WRITE, (VmmCacheMode)99};
    TEST_ASSERT(vmm_map(as, &r) == VMM_ERR_INVALID_CACHE);
}

static void assert_absent_ops(AddressSpace *as, uint64_t virt) {
    VmmMapping m = {.present = true};
    VmmError err = vmm_query(as, virt, &m);
    TEST_ASSERT((err == VMM_OK || err == VMM_ERR_NOT_MAPPED) && !m.present);
    TEST_ASSERT(vmm_unmap(as, virt, false, NULL) == VMM_ERR_NOT_MAPPED);
    TEST_ASSERT(vmm_protect(as, virt, VMM_FLAG_WRITE, VMM_CACHE_WB) == VMM_ERR_NOT_MAPPED);
    TEST_ASSERT(vmm_unmap(as, NON_CANONICAL_LOW, false, NULL) == VMM_ERR_NON_CANONICAL);
    TEST_ASSERT(vmm_protect(as, KERNEL_USER_BASE + 16U, 0U, VMM_CACHE_WB) == VMM_ERR_ALIGNMENT);
    TEST_ASSERT(vmm_query(as, NON_CANONICAL_HIGH, &m) == VMM_ERR_NON_CANONICAL);
}

static void assert_mapping(AddressSpace *as, const VmmMapReq *exp) {
    VmmMapping m = {0};
    TEST_ASSERT(vmm_query(as, exp->virt, &m) == VMM_OK && m.present);
    TEST_ASSERT(m.phys == exp->phys && m.cache == exp->cache);
    TEST_ASSERT(m.flags == (exp->flags & ~VMM_FLAG_REPLACE));
}

static void assert_shootdown_before_free(const MockPool *p, uint64_t virt, uint64_t frame) {
    TEST_ASSERT(p->event_count >= 2U && p->events[0].kind == EVENT_SHOOTDOWN);
    TEST_ASSERT(p->events[0].a == TEST_ASPACE_ID && p->events[0].b == TEST_CPU_MASK);
    TEST_ASSERT(p->events[0].c == virt);
    bool freed = false;
    for (size_t i = 1; i < p->event_count; i++) {
        if (p->events[i].kind == EVENT_FREE_PAGE && p->events[i].a == frame) {
            freed = true;
        }
    }
    TEST_ASSERT(freed);
}

static void verify_replace_and_unmap(VmmCtx *c, const VmmMapReq *ru, const VmmMapReq *rk) {
    uint64_t f2 = mock_alloc(&c->p);
    VmmMapReq dup = {ru->virt, f2, VMM_FLAG_USER | VMM_FLAG_EXEC, VMM_CACHE_UC};
    TEST_ASSERT(vmm_map(&c->as, &dup) == VMM_ERR_ALREADY_MAPPED);
    assert_mapping(&c->as, ru);
    TEST_ASSERT(vmm_protect(&c->as, rk->virt, VMM_FLAG_WRITE | VMM_FLAG_EXEC, VMM_CACHE_WB) ==
                VMM_ERR_WX);
    TEST_ASSERT(vmm_protect(&c->as, rk->virt, VMM_FLAG_WRITE, (VmmCacheMode)77) ==
                VMM_ERR_INVALID_CACHE);
    assert_mapping(&c->as, rk);
    dup.flags |= VMM_FLAG_REPLACE;
    TEST_ASSERT(vmm_map(&c->as, &dup) == VMM_OK);
    assert_mapping(&c->as, &dup);
    TEST_ASSERT(vmm_protect(&c->as, rk->virt, VMM_FLAG_GLOBAL | VMM_FLAG_EXEC, VMM_CACHE_UC) ==
                VMM_OK);
    VmmMapReq rk2 = {rk->virt, rk->phys, VMM_FLAG_GLOBAL | VMM_FLAG_EXEC, VMM_CACHE_UC};
    assert_mapping(&c->as, &rk2);
    c->p.event_count = 0U;
    uint64_t out = 0U;
    TEST_ASSERT(vmm_unmap(&c->as, rk->virt, true, &out) == VMM_OK && out == rk->phys);
    assert_shootdown_before_free(&c->p, rk->virt, rk->phys);
    assert_mapping(&c->as, &dup);
    c->p.event_count = 0U;
    TEST_ASSERT(vmm_unmap(&c->as, ru->virt, false, &out) == VMM_OK && out == f2);
    TEST_ASSERT(c->p.event_count >= 1U && c->p.events[0].kind == EVENT_SHOOTDOWN);
    mock_free(&c->p, f2);
}

static void test_map_protect_replace_unmap(void) {
    VmmCtx c;
    ctx_init(&c);
    uint64_t f1 = mock_alloc(&c.p);
    uint64_t fk = mock_alloc(&c.p);
    assert_invalid_reqs(&c.as, f1);
    assert_absent_ops(&c.as, KERNEL_USER_BASE);
    VmmMapReq ru = {KERNEL_USER_BASE, f1, VMM_FLAG_USER | VMM_FLAG_WRITE, VMM_CACHE_WB};
    VmmMapReq rk = {KERNEL_HEAP_BASE, fk, VMM_FLAG_GLOBAL | VMM_FLAG_WRITE, VMM_CACHE_WC};
    TEST_ASSERT(vmm_map(&c.as, &ru) == VMM_OK && vmm_map(&c.as, &rk) == VMM_OK);
    assert_mapping(&c.as, &ru);
    assert_mapping(&c.as, &rk);
    verify_replace_and_unmap(&c, &ru, &rk);
    mock_free(&c.p, f1);
    ctx_destroy(&c);
}

static void assert_huge_rejected(AddressSpace *as, uint64_t virt, uint64_t frame) {
    VmmMapping m = {0};
    VmmMapReq req = {virt, frame, VMM_FLAG_WRITE | VMM_FLAG_REPLACE, VMM_CACHE_WB};
    TEST_ASSERT(vmm_query(as, virt, &m) == VMM_ERR_HUGE_PAGE);
    TEST_ASSERT(vmm_map(as, &req) == VMM_ERR_HUGE_PAGE);
    TEST_ASSERT(vmm_protect(as, virt, VMM_FLAG_EXEC, VMM_CACHE_WB) == VMM_ERR_HUGE_PAGE);
    TEST_ASSERT(vmm_unmap(as, virt, false, NULL) == VMM_ERR_HUGE_PAGE);
}

static void test_huge_pages(void) {
    VmmCtx c;
    ctx_init(&c);
    uint64_t virt = KERNEL_USER_BASE + UINT64_C(0x400000);
    uint64_t pdpt = mock_alloc(&c.p);
    uint64_t pd = mock_alloc(&c.p);
    uint64_t frame = mock_alloc(&c.p);
    uint64_t *pml4e = (uint64_t *)mock_p2v(&c.p, c.as.pml4_phys);
    uint64_t *pdpte = (uint64_t *)mock_p2v(&c.p, pdpt);
    uint64_t *pde = (uint64_t *)mock_p2v(&c.p, pd);
    memset(pdpte, 0, KERNEL_PAGE_SIZE);
    memset(pde, 0, KERNEL_PAGE_SIZE);
    pml4e[(virt >> 39U) & 0x1FFU] = pdpt | PTE_PRESENT | PTE_RW;
    pdpte[(virt >> 30U) & 0x1FFU] = UINT64_C(0x40000000) | PTE_PRESENT | PTE_RW | PTE_PS;
    assert_huge_rejected(&c.as, virt, frame);
    pdpte[(virt >> 30U) & 0x1FFU] = pd | PTE_PRESENT | PTE_RW;
    pde[(virt >> 21U) & 0x1FFU] = UINT64_C(0x00200000) | PTE_PRESENT | PTE_RW | PTE_PS;
    assert_huge_rejected(&c.as, virt, frame);
    mock_free(&c.p, pd);
    mock_free(&c.p, pdpt);
    mock_free(&c.p, frame);
    ctx_destroy(&c);
}

static void test_oom_rollback(void) {
    VmmCtx c;
    ctx_init(&c);
    uint64_t f = mock_alloc(&c.p);
    c.p.fail_armed = true;
    c.p.fail_after = 1U;
    VmmMapReq req = {KERNEL_HEAP_BASE + UINT64_C(0x200000), f, VMM_FLAG_WRITE, VMM_CACHE_WB};
    TEST_ASSERT(vmm_map(&c.as, &req) == VMM_ERR_NO_MEM);
    TEST_ASSERT(c.p.live == 2U);
    mock_free(&c.p, f);
    ctx_destroy(&c);
}

int main(void) {
    test_cache_and_null_guards();
    test_map_protect_replace_unmap();
    test_huge_pages();
    test_oom_rollback();
    printf("PASS [AC-2C.03]: test_vmm\n");
    return 0;
}
