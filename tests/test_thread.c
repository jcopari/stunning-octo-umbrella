#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "memory_map.h"
#include "thread.h"

#define TEST_ASSERT(cond)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define POOL_CAP 8U
#define FPU_FCW_DEFAULT UINT16_C(0x037F)
#define FPU_MXCSR_DEFAULT UINT32_C(0x1F80)
#define FPU_MXCSR_OFFSET 24U
#define FPU_CUSTOM_MARK UINT8_C(0x42)

_Static_assert(_Alignof(ThreadControlBlock) >= THREAD_FPU_ALIGN,
               "ThreadControlBlock alignment must be >= 16");
_Static_assert((offsetof(ThreadControlBlock, fpu_state) % THREAD_FPU_ALIGN) == 0U,
               "fpu_state offset must be 16-byte aligned");
_Static_assert(sizeof(ThreadControlBlock) <= 1024U, "ThreadControlBlock size must be <= 1024");

typedef struct MockOpsCtx {
    alignas(16) ThreadControlBlock pool[POOL_CAP];
    bool used[POOL_CAP];
    uint32_t alloc_tcb_calls;
    uint32_t free_tcb_calls;
    uint32_t alloc_stack_calls;
    uint32_t free_stack_calls;
    uint32_t init_fpu_calls;
    uint32_t init_stack_calls;
    bool fail_tcb;
    bool fail_stack;
    ThreadControlBlock *last_freed_tcb;
    KstackInfo last_freed_stack;
} MockOpsCtx;

static AddressSpace g_as;

static void dummy_entry(void *arg) {
    (void)arg;
}

static ThreadControlBlock *mock_alloc_tcb(void *ctx) {
    MockOpsCtx *m = (MockOpsCtx *)ctx;
    m->alloc_tcb_calls++;
    if (m->fail_tcb) {
        return NULL;
    }
    for (uint32_t i = 0; i < POOL_CAP; i++) {
        if (!m->used[i]) {
            m->used[i] = true;
            memset(&m->pool[i], 0xCC, sizeof(m->pool[i]));
            return &m->pool[i];
        }
    }
    return NULL;
}

static void mock_free_tcb(void *ctx, ThreadControlBlock *tcb) {
    MockOpsCtx *m = (MockOpsCtx *)ctx;
    m->free_tcb_calls++;
    m->last_freed_tcb = tcb;
    ptrdiff_t idx = tcb - m->pool;
    TEST_ASSERT(idx >= 0 && (uint32_t)idx < POOL_CAP && m->used[idx]);
    m->used[idx] = false;
}

static bool mock_alloc_stack(void *ctx, size_t pages, KstackInfo *out) {
    MockOpsCtx *m = (MockOpsCtx *)ctx;
    m->alloc_stack_calls++;
    if (m->fail_stack) {
        return false;
    }
    out->guard_bottom = UINT64_C(0xFFFF800000010000);
    out->stack_base = out->guard_bottom + KERNEL_PAGE_SIZE;
    out->stack_top = out->stack_base + (pages * KERNEL_PAGE_SIZE);
    out->guard_top = out->stack_top;
    out->stack_pages = pages;
    out->slot_id = 7U;
    return true;
}

static void mock_free_stack(void *ctx, const KstackInfo *info) {
    MockOpsCtx *m = (MockOpsCtx *)ctx;
    m->free_stack_calls++;
    m->last_freed_stack = *info;
}

static void mock_init_fpu(void *ctx, void *fpu_state) {
    MockOpsCtx *m = (MockOpsCtx *)ctx;
    m->init_fpu_calls++;
    memset(fpu_state, FPU_CUSTOM_MARK, THREAD_FPU_STATE_SIZE);
}

static void mock_init_stack(void *ctx, ThreadControlBlock *tcb) {
    MockOpsCtx *m = (MockOpsCtx *)ctx;
    m->init_stack_calls++;
    tcb->saved_rsp = tcb->kstack_top - 64U;
}

static ThreadAllocOps make_ops(MockOpsCtx *m, bool custom_fpu) {
    memset(m, 0, sizeof(*m));
    return (ThreadAllocOps){
        .alloc_tcb = mock_alloc_tcb,
        .free_tcb = mock_free_tcb,
        .alloc_stack = mock_alloc_stack,
        .free_stack = mock_free_stack,
        .init_fpu = custom_fpu ? mock_init_fpu : NULL,
        .init_stack = mock_init_stack,
        .ctx = m,
    };
}

static void assert_default_fpu(const uint8_t *buf) {
    uint16_t fcw = (uint16_t)buf[0] | (uint16_t)((uint16_t)buf[1] << 8U);
    uint32_t mxcsr = (uint32_t)buf[FPU_MXCSR_OFFSET] |
                     ((uint32_t)buf[FPU_MXCSR_OFFSET + 1U] << 8U) |
                     ((uint32_t)buf[FPU_MXCSR_OFFSET + 2U] << 16U) |
                     ((uint32_t)buf[FPU_MXCSR_OFFSET + 3U] << 24U);
    TEST_ASSERT(fcw == FPU_FCW_DEFAULT);
    TEST_ASSERT(mxcsr == FPU_MXCSR_DEFAULT);
    for (size_t i = 0; i < THREAD_FPU_STATE_SIZE; i++) {
        if (i < 2U || (i >= FPU_MXCSR_OFFSET && i < FPU_MXCSR_OFFSET + 4U)) {
            continue;
        }
        TEST_ASSERT(buf[i] == 0U);
    }
}

static void test_layout_and_fpu_default(void) {
    TEST_ASSERT(_Alignof(ThreadControlBlock) >= 16U);
    TEST_ASSERT((offsetof(ThreadControlBlock, fpu_state) % 16U) == 0U);
    TEST_ASSERT(sizeof(ThreadControlBlock) <= 1024U);

    alignas(16) uint8_t buf[THREAD_FPU_STATE_SIZE];
    memset(buf, 0xAA, sizeof(buf));
    thread_init_fpu_default(buf);
    assert_default_fpu(buf);
}

static void test_create_errors_and_oom(void) {
    MockOpsCtx m;
    ThreadAllocOps ops = make_ops(&m, false);
    ThreadCreateConfig cfg = {dummy_entry, NULL, &g_as, 4U, 1U, 0U, 2U, false};
    ThreadControlBlock *out = NULL;
    TEST_ASSERT(thread_create(NULL, &cfg, 1U, &out) == THREAD_ERR_NULL);
    TEST_ASSERT(thread_create(&ops, NULL, 1U, &out) == THREAD_ERR_NULL);
    TEST_ASSERT(thread_create(&ops, &cfg, 1U, NULL) == THREAD_ERR_NULL);

    ThreadCreateConfig bad = cfg;
    bad.entry = NULL;
    TEST_ASSERT(thread_create(&ops, &bad, 1U, &out) == THREAD_ERR_INVALID_ARG);
    bad = cfg;
    bad.priority = SCHED_PRIO_LEVELS;
    TEST_ASSERT(thread_create(&ops, &bad, 1U, &out) == THREAD_ERR_BAD_PRIO);
    bad = cfg;
    bad.stack_pages = 0U;
    TEST_ASSERT(thread_create(&ops, &bad, 1U, &out) == THREAD_ERR_INVALID_ARG);

    m.fail_tcb = true;
    TEST_ASSERT(thread_create(&ops, &cfg, 1U, &out) == THREAD_ERR_NO_MEM);
    TEST_ASSERT(m.free_tcb_calls == 0U && m.alloc_stack_calls == 0U);

    m.fail_tcb = false;
    m.fail_stack = true;
    TEST_ASSERT(thread_create(&ops, &cfg, 1U, &out) == THREAD_ERR_NO_MEM);
    TEST_ASSERT(m.free_tcb_calls == 1U && m.free_stack_calls == 0U && m.init_stack_calls == 0U);
}

static void test_create_success_paths(void) {
    MockOpsCtx m;
    ThreadAllocOps ops = make_ops(&m, false);
    int marker = 123;
    ThreadCreateConfig cfg = {dummy_entry, &marker, &g_as, 4U, 2U, 0U, 1U, false};
    ThreadControlBlock *t = NULL;
    TEST_ASSERT(thread_create(&ops, &cfg, 42U, &t) == THREAD_OK && t != NULL);
    TEST_ASSERT(t->tid == 42U && t->cpu_id == 2U && t->priority == 1U && t->aspace == &g_as);
    TEST_ASSERT(t->entry == dummy_entry && t->arg == &marker);
    TEST_ASSERT(t->quantum_ticks == SCHED_DEFAULT_QUANTUM);
    TEST_ASSERT(t->quantum_remaining == SCHED_DEFAULT_QUANTUM);
    TEST_ASSERT(t->state == THREAD_STATE_READY && !t->in_runqueue && !t->is_idle && t->has_kstack);
    TEST_ASSERT(atomic_load(&t->detached) == 0U && m.init_stack_calls == 1U);
    TEST_ASSERT(t->kstack_virt == t->kstack_info.stack_base && t->kstack_pages == 4U);
    assert_default_fpu(t->fpu_state);

    MockOpsCtx mc;
    ThreadAllocOps custom_ops = make_ops(&mc, true);
    cfg.quantum = 9U;
    ThreadControlBlock *tc = NULL;
    TEST_ASSERT(thread_create(&custom_ops, &cfg, 43U, &tc) == THREAD_OK && tc != NULL);
    TEST_ASSERT(tc->quantum_ticks == 9U && tc->quantum_remaining == 9U);
    TEST_ASSERT(mc.init_fpu_calls == 1U && mc.init_stack_calls == 1U);
    TEST_ASSERT(tc->fpu_state[0] == FPU_CUSTOM_MARK && tc->fpu_state[511] == FPU_CUSTOM_MARK);
}

static void test_idle_and_validate(void) {
    alignas(16) ThreadControlBlock idle;
    memset(&idle, 0xEE, sizeof(idle));
    TEST_ASSERT(thread_init_idle(NULL, 1U, 0U, &g_as) == THREAD_ERR_NULL);
    TEST_ASSERT(thread_init_idle(&idle, 100U, 3U, &g_as) == THREAD_OK);
    TEST_ASSERT(idle.is_idle && !idle.has_kstack && !idle.in_runqueue);
    TEST_ASSERT(idle.state == THREAD_STATE_RUNNING && idle.priority == SCHED_PRIO_LEVELS - 1U);
    TEST_ASSERT(idle.cpu_id == 3U && idle.tid == 100U && idle.aspace == &g_as);
    TEST_ASSERT(atomic_load(&idle.detached) == 0U);
    assert_default_fpu(idle.fpu_state);

    TEST_ASSERT(thread_validate_tcb(&idle) == THREAD_OK);
    TEST_ASSERT(thread_validate_tcb(NULL) == THREAD_ERR_NULL);
    idle.priority = SCHED_PRIO_LEVELS;
    TEST_ASSERT(thread_validate_tcb(&idle) == THREAD_ERR_BAD_PRIO);
    idle.priority = 0U;
    idle.state = (ThreadState)99;
    TEST_ASSERT(thread_validate_tcb(&idle) == THREAD_ERR_BAD_STATE);

    alignas(16) uint8_t raw[sizeof(ThreadControlBlock) + 16U];
    memset(raw, 0, sizeof(raw));
    TEST_ASSERT(thread_validate_tcb((const ThreadControlBlock *)(raw + 8U)) != THREAD_OK);
}

static void test_destroy_cases(void) {
    MockOpsCtx m;
    ThreadAllocOps ops = make_ops(&m, false);
    ThreadCreateConfig cfg = {dummy_entry, NULL, &g_as, 4U, 0U, 5U, 1U, false};
    ThreadControlBlock *t = NULL;
    TEST_ASSERT(thread_create(&ops, &cfg, 1U, &t) == THREAD_OK);
    TEST_ASSERT(thread_destroy(NULL, t) == THREAD_ERR_NULL);
    TEST_ASSERT(thread_destroy(&ops, NULL) == THREAD_ERR_NULL);

    t->state = THREAD_STATE_RUNNING;
    TEST_ASSERT(thread_destroy(&ops, t) == THREAD_ERR_BAD_STATE);
    t->state = THREAD_STATE_READY;
    t->in_runqueue = true;
    TEST_ASSERT(thread_destroy(&ops, t) == THREAD_ERR_BAD_STATE);
    t->in_runqueue = false;
    t->is_idle = true;
    TEST_ASSERT(thread_destroy(&ops, t) == THREAD_ERR_BAD_STATE);
    TEST_ASSERT(m.free_stack_calls == 0U && m.free_tcb_calls == 0U);
    t->is_idle = false;
    ThreadState ok_states[3] = {THREAD_STATE_READY, THREAD_STATE_BLOCKED, THREAD_STATE_DEAD};
    for (size_t i = 0; i < 3U; i++) {
        ThreadControlBlock *d = NULL;
        TEST_ASSERT(thread_create(&ops, &cfg, (uint64_t)(i + 2U), &d) == THREAD_OK);
        d->state = ok_states[i];
        uint32_t fs = m.free_stack_calls, ft = m.free_tcb_calls;
        TEST_ASSERT(thread_destroy(&ops, d) == THREAD_OK);
        TEST_ASSERT(m.free_stack_calls == fs + 1U && m.free_tcb_calls == ft + 1U);
    }
    TEST_ASSERT(thread_destroy(&ops, t) == THREAD_OK);
}

int main(void) {
    test_layout_and_fpu_default();
    test_create_errors_and_oom();
    test_create_success_paths();
    test_idle_and_validate();
    test_destroy_cases();
    printf("PASS [AC-2D.02]: test_thread\n");
    return 0;
}
