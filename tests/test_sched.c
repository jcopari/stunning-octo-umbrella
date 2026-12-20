#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "ksched.h"

#define TEST_ASSERT(cond)                                                                          \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                        \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define TEST_CPUS 4U

_Static_assert(_Alignof(CpuRunqueue) == 64U, "CpuRunqueue must be 64-byte aligned");

typedef struct SchedEnv {
    Scheduler sched;
    SchedHalOps hal;
    alignas(64) CpuLocal cpus[TEST_CPUS];
    alignas(16) ThreadControlBlock idles[TEST_CPUS];
    uint32_t active_cpu;
    uint32_t switch_calls;
    ThreadControlBlock *last_prev;
    ThreadControlBlock *last_next;
    uint32_t prev_detached_during_switch;
} SchedEnv;

static CpuLocal *mock_cpu_local_get(void *ctx) {
    SchedEnv *e = (SchedEnv *)ctx;
    TEST_ASSERT(e->active_cpu < TEST_CPUS);
    return &e->cpus[e->active_cpu];
}

static void mock_context_switch(void *ctx, ThreadControlBlock *prev, ThreadControlBlock *next) {
    SchedEnv *e = (SchedEnv *)ctx;
    e->switch_calls++;
    e->last_prev = prev;
    e->last_next = next;
    e->prev_detached_during_switch = (prev != NULL) ? atomic_load(&prev->detached) : 0U;
    e->sched.runqueues[e->active_cpu].current = next;
    e->cpus[e->active_cpu].current_thread = next;
}

static uint32_t mock_online_cpu_count(void *ctx) {
    (void)ctx;
    return TEST_CPUS;
}

static void init_tcb(ThreadControlBlock *t, uint64_t tid, uint32_t cpu, uint8_t prio, uint32_t q) {
    memset(t, 0, sizeof(*t));
    thread_init_fpu_default(t->fpu_state);
    t->tid = tid;
    t->cpu_id = cpu;
    t->priority = prio;
    t->quantum_ticks = q;
    t->quantum_remaining = q;
    t->state = THREAD_STATE_READY;
    atomic_init(&t->detached, 0U);
}

static void env_init(SchedEnv *e) {
    memset(e, 0, sizeof(*e));
    e->hal = (SchedHalOps){
        .cpu_local_get = mock_cpu_local_get,
        .context_switch = mock_context_switch,
        .online_cpu_count = mock_online_cpu_count,
        .ctx = e,
    };
    TEST_ASSERT(sched_init(&e->sched, TEST_CPUS, &e->hal) == SCHED_OK);
    for (uint32_t c = 0; c < TEST_CPUS; c++) {
        e->cpus[c].self = &e->cpus[c];
        e->cpus[c].cpu_id = c;
        e->cpus[c].online = 1U;
        TEST_ASSERT(thread_init_idle(&e->idles[c], 1000U + c, c, NULL) == THREAD_OK);
        e->cpus[c].idle_thread = &e->idles[c];
        e->cpus[c].current_thread = &e->idles[c];
        TEST_ASSERT(sched_init_cpu(&e->sched, c, &e->idles[c]) == SCHED_OK);
    }
}

static void set_current(SchedEnv *e, uint32_t cpu, ThreadControlBlock *t) {
    e->active_cpu = cpu;
    t->state = THREAD_STATE_RUNNING;
    e->sched.runqueues[cpu].current = t;
    e->cpus[cpu].current_thread = t;
}

static void test_init_and_rr(void) {
    SchedEnv e;
    memset(&e, 0, sizeof(e));
    SchedHalOps good = {mock_cpu_local_get, mock_context_switch, mock_online_cpu_count, &e};
    TEST_ASSERT(sched_init(NULL, TEST_CPUS, &good) == SCHED_ERR_NULL);
    TEST_ASSERT(sched_init(&e.sched, 0U, &good) == SCHED_ERR_INVALID_CPU);
    TEST_ASSERT(sched_init(&e.sched, KERNEL_MAX_CPUS + 1U, &good) == SCHED_ERR_INVALID_CPU);
    TEST_ASSERT(sched_init(&e.sched, TEST_CPUS, NULL) == SCHED_ERR_NULL);

    SchedHalOps bad = good;
    bad.cpu_local_get = NULL;
    TEST_ASSERT(sched_init(&e.sched, TEST_CPUS, &bad) == SCHED_ERR_NULL);
    bad = good;
    bad.context_switch = NULL;
    TEST_ASSERT(sched_init(&e.sched, TEST_CPUS, &bad) == SCHED_ERR_NULL);
    bad = good;
    bad.online_cpu_count = NULL;
    TEST_ASSERT(sched_init(&e.sched, TEST_CPUS, &bad) == SCHED_ERR_NULL);

    env_init(&e);
    TEST_ASSERT(sched_alloc_tid(&e.sched) >= 1U);
    TEST_ASSERT(sched_init_cpu(&e.sched, TEST_CPUS, &e.idles[0]) == SCHED_ERR_INVALID_CPU);
    TEST_ASSERT(sched_init_cpu(&e.sched, 0U, NULL) == SCHED_ERR_NULL);
    TEST_ASSERT(e.sched.runqueues[0].idle == &e.idles[0]);
    TEST_ASSERT(e.sched.runqueues[0].current == &e.idles[0]);

    for (uint32_t i = 0; i < 8U; i++) {
        TEST_ASSERT(sched_assign_cpu_rr(&e.sched) == (i % TEST_CPUS));
    }
}

static void assert_enqueue_errors(SchedEnv *e) {
    alignas(16) ThreadControlBlock bad;
    init_tcb(&bad, 99U, 0U, SCHED_PRIO_LEVELS, 5U);
    TEST_ASSERT(sched_enqueue(&e->sched, &bad) == SCHED_ERR_BAD_PRIO);
    init_tcb(&bad, 99U, TEST_CPUS, 1U, 5U);
    TEST_ASSERT(sched_enqueue(&e->sched, &bad) == SCHED_ERR_INVALID_CPU);
    init_tcb(&bad, 99U, 0U, 1U, 5U);
    bad.state = THREAD_STATE_DEAD;
    TEST_ASSERT(sched_enqueue(&e->sched, &bad) == SCHED_ERR_BAD_STATE);
    bad.state = THREAD_STATE_READY;
    bad.is_idle = true;
    TEST_ASSERT(sched_enqueue(&e->sched, &bad) == SCHED_ERR_BAD_STATE);
}

static void test_enqueue_pick_and_errors(void) {
    SchedEnv e;
    env_init(&e);
    CpuRunqueue *rq = &e.sched.runqueues[0];
    TEST_ASSERT(sched_pick_next(rq) == &e.idles[0]);

    alignas(16) ThreadControlBlock t[4];
    uint8_t prios[4] = {3U, 1U, 0U, 2U};
    for (uint32_t i = 0; i < 4U; i++) {
        init_tcb(&t[i], i + 1U, 0U, prios[i], 5U);
        TEST_ASSERT(sched_enqueue(&e.sched, &t[i]) == SCHED_OK);
    }
    TEST_ASSERT(sched_enqueue(&e.sched, &t[0]) == SCHED_ERR_BAD_STATE);
    TEST_ASSERT(rq->total_ready == 4U);
    TEST_ASSERT(sched_pick_next(rq) == &t[2] && sched_pick_next(rq) == &t[1]);
    TEST_ASSERT(sched_pick_next(rq) == &t[3] && sched_pick_next(rq) == &t[0]);
    TEST_ASSERT(rq->ready_mask == 0U && rq->total_ready == 0U);
    TEST_ASSERT(sched_pick_next(rq) == &e.idles[0]);
    assert_enqueue_errors(&e);
}

static void test_fifo_and_tick(void) {
    SchedEnv e;
    env_init(&e);
    CpuRunqueue *rq = &e.sched.runqueues[0];
    alignas(16) ThreadControlBlock t1, t2, t3;
    init_tcb(&t1, 1U, 0U, 1U, 3U);
    init_tcb(&t2, 2U, 0U, 1U, 3U);
    init_tcb(&t3, 3U, 0U, 1U, 3U);
    TEST_ASSERT(sched_enqueue(&e.sched, &t1) == SCHED_OK);
    TEST_ASSERT(sched_enqueue(&e.sched, &t2) == SCHED_OK);
    TEST_ASSERT(sched_enqueue(&e.sched, &t3) == SCHED_OK);
    TEST_ASSERT(sched_pick_next(rq) == &t1 && sched_pick_next(rq) == &t2);
    TEST_ASSERT(sched_pick_next(rq) == &t3);

    e.active_cpu = 0U;
    TEST_ASSERT(!sched_tick(&e.sched, 0U));
    TEST_ASSERT(sched_enqueue(&e.sched, &t2) == SCHED_OK);
    TEST_ASSERT(sched_tick(&e.sched, 0U));
    e.cpus[0].preempt_count = 1U;
    TEST_ASSERT(!sched_tick(&e.sched, 0U));
    e.cpus[0].preempt_count = 0U;

    set_current(&e, 0U, &t1);
    TEST_ASSERT(!sched_tick(&e.sched, 0U) && t1.quantum_remaining == 2U);
    TEST_ASSERT(!sched_tick(&e.sched, 0U) && t1.quantum_remaining == 1U);
    TEST_ASSERT(sched_tick(&e.sched, 0U) && t1.quantum_remaining == 0U);
    e.cpus[0].preempt_count = 1U;
    t1.quantum_remaining = 1U;
    rq->need_resched = false;
    TEST_ASSERT(!sched_tick(&e.sched, 0U) && rq->need_resched);
    TEST_ASSERT(!sched_tick(NULL, 0U) && !sched_tick(&e.sched, TEST_CPUS));
}

static void test_yield_rr_preempt_and_idle(void) {
    SchedEnv e;
    env_init(&e);
    alignas(16) ThreadControlBlock t1, t2, th;
    init_tcb(&t1, 1U, 0U, 1U, 4U);
    init_tcb(&t2, 2U, 0U, 1U, 4U);
    init_tcb(&th, 3U, 0U, 0U, 4U);
    t1.quantum_remaining = 1U;
    set_current(&e, 0U, &t1);
    TEST_ASSERT(sched_enqueue(&e.sched, &t2) == SCHED_OK);

    ksched_yield(&e.sched);
    TEST_ASSERT(e.switch_calls == 1U && e.last_prev == &t1 && e.last_next == &t2);
    TEST_ASSERT(e.sched.runqueues[0].current == &t2);
    TEST_ASSERT(t1.in_runqueue && t1.state == THREAD_STATE_READY);
    TEST_ASSERT(t1.quantum_remaining == t1.quantum_ticks);

    TEST_ASSERT(sched_enqueue(&e.sched, &th) == SCHED_OK);
    ksched_yield(&e.sched);
    TEST_ASSERT(e.switch_calls == 2U && e.last_prev == &t2 && e.last_next == &th);

    th.state = THREAD_STATE_BLOCKED;
    TEST_ASSERT(sched_pick_next(&e.sched.runqueues[0]) == &t1);
    TEST_ASSERT(sched_pick_next(&e.sched.runqueues[0]) == &t2);
    ksched_yield(&e.sched);
    TEST_ASSERT(e.last_prev == &th && e.last_next == &e.idles[0]);
}

static void test_unblock_and_init_errors(void) {
    Scheduler uninit = {0};
    alignas(16) ThreadControlBlock t;
    init_tcb(&t, 99U, 0U, 1U, 3U);
    TEST_ASSERT(sched_enqueue(&uninit, &t) == SCHED_ERR_NOT_INIT);
    SchedEnv e;
    env_init(&e);
    TEST_ASSERT(sched_block_current(&e.sched) == SCHED_ERR_BAD_STATE);
    TEST_ASSERT(sched_unblock(NULL, &t) == SCHED_ERR_NULL);
    TEST_ASSERT(sched_unblock(&e.sched, NULL) == SCHED_ERR_NULL);
    t = (ThreadControlBlock){.cpu_id = TEST_CPUS, .priority = 1U};
    TEST_ASSERT(sched_unblock(&e.sched, &t) == SCHED_ERR_INVALID_CPU);
    t = (ThreadControlBlock){.cpu_id = 0U, .priority = SCHED_PRIO_LEVELS};
    TEST_ASSERT(sched_unblock(&e.sched, &t) == SCHED_ERR_BAD_PRIO);
    t = (ThreadControlBlock){.cpu_id = 0U, .priority = 1U, .state = THREAD_STATE_READY};
    TEST_ASSERT(sched_unblock(&e.sched, &t) == SCHED_ERR_BAD_STATE);
    t.state = THREAD_STATE_RUNNING;
    TEST_ASSERT(sched_unblock(&e.sched, &t) == SCHED_ERR_BAD_STATE);
    t.state = THREAD_STATE_DEAD;
    TEST_ASSERT(sched_unblock(&e.sched, &t) == SCHED_ERR_BAD_STATE);
}

static void test_block_unblock_and_exit(void) {
    SchedEnv e;
    env_init(&e);
    alignas(16) ThreadControlBlock t1, t2, t4;
    init_tcb(&t1, 1U, 0U, 1U, 5U);
    init_tcb(&t2, 2U, 0U, 1U, 5U);
    init_tcb(&t4, 4U, 0U, 1U, 5U);
    set_current(&e, 0U, &t1);
    TEST_ASSERT(sched_enqueue(&e.sched, &t2) == SCHED_OK);
    TEST_ASSERT(sched_block_current(&e.sched) == SCHED_OK);
    TEST_ASSERT(t1.state == THREAD_STATE_BLOCKED && !t1.in_runqueue);
    TEST_ASSERT(sched_unblock(&e.sched, &t1) == SCHED_OK);
    TEST_ASSERT(t1.state == THREAD_STATE_READY && t1.in_runqueue);
    sched_exit_current(&e.sched);
    TEST_ASSERT(t2.state == THREAD_STATE_DEAD && e.last_prev == &t2 && e.last_next == &t1);
    TEST_ASSERT(e.prev_detached_during_switch == 0U && atomic_load(&t2.detached) == 1U);
    sched_exit_current(&e.sched);
    TEST_ASSERT(t1.state == THREAD_STATE_DEAD && e.last_next == &e.idles[0]);
    TEST_ASSERT(atomic_load(&t1.detached) == 1U);
    atomic_store(&t4.detached, 0U);
    spinlock_lock(&e.sched.runqueues[0].lock);
    e.sched.runqueues[0].reap_prev = &t4;
    sched_on_thread_start(&e.sched);
    TEST_ASSERT(atomic_load(&t4.detached) == 1U && spinlock_trylock(&e.sched.runqueues[0].lock));
    spinlock_unlock(&e.sched.runqueues[0].lock);
}

static void test_runqueue_isolation(void) {
    SchedEnv e;
    env_init(&e);
    alignas(16) ThreadControlBlock per_cpu[TEST_CPUS];
    for (uint32_t c = 0; c < TEST_CPUS; c++) {
        init_tcb(&per_cpu[c], 10U + c, c, (uint8_t)c, 5U);
        TEST_ASSERT(sched_enqueue(&e.sched, &per_cpu[c]) == SCHED_OK);
    }
    for (uint32_t c = 0; c < TEST_CPUS; c++) {
        TEST_ASSERT(e.sched.runqueues[c].total_ready == 1U);
        TEST_ASSERT(e.sched.runqueues[c].ready_mask == (1U << c));
    }
    for (uint32_t c = 0; c < TEST_CPUS; c++) {
        TEST_ASSERT(sched_pick_next(&e.sched.runqueues[c]) == &per_cpu[c]);
        TEST_ASSERT(e.sched.runqueues[c].total_ready == 0U);
    }
}

int main(void) {
    test_init_and_rr();
    test_enqueue_pick_and_errors();
    test_fifo_and_tick();
    test_yield_rr_preempt_and_idle();
    test_block_unblock_and_exit();
    test_unblock_and_init_errors();
    test_runqueue_isolation();
    printf("PASS [AC-2D.01]: test_sched\n");
    return 0;
}
