#ifndef FT_KERNEL_KSCHED_H
#define FT_KERNEL_KSCHED_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "cpu_local.h"
#include "spinlock.h"
#include "thread.h"

typedef enum SchedError {
    SCHED_OK = 0,
    SCHED_ERR_NULL = 1,
    SCHED_ERR_INVALID_CPU = 2,
    SCHED_ERR_BAD_STATE = 3,
    SCHED_ERR_BAD_PRIO = 4,
    SCHED_ERR_NOT_INIT = 5,
} SchedError;

typedef struct SchedPrioQueue {
    ThreadControlBlock *head;
    ThreadControlBlock *tail;
    uint32_t count;
} SchedPrioQueue;

typedef struct __attribute__((aligned(64))) CpuRunqueue {
    TicketSpinlock lock;
    uint32_t ready_mask;
    uint32_t total_ready;
    uint32_t cpu_id;
    uint32_t pad0;
    ThreadControlBlock *current;
    ThreadControlBlock *idle;
    ThreadControlBlock *reap_prev;
    SchedPrioQueue queues[SCHED_PRIO_LEVELS];
    uint64_t switches;
    uint64_t ticks;
    bool need_resched;
    bool initialized;
} CpuRunqueue;

_Static_assert(_Alignof(CpuRunqueue) == 64U, "CpuRunqueue must be 64-byte aligned");
_Static_assert(SCHED_PRIO_LEVELS <= 32U, "ready_mask is 32-bit");

typedef struct SchedHalOps {
    CpuLocal *(*cpu_local_get)(void *ctx);
    void (*context_switch)(void *ctx, ThreadControlBlock *prev, ThreadControlBlock *next);
    uint32_t (*online_cpu_count)(void *ctx);
    void *ctx;
} SchedHalOps;

typedef struct Scheduler {
    CpuRunqueue runqueues[KERNEL_MAX_CPUS];
    _Atomic uint32_t rr_cursor;
    _Atomic uint64_t next_tid;
    uint32_t num_cpus;
    const SchedHalOps *hal;
    bool initialized;
} Scheduler;

SchedError sched_init(Scheduler *sched, uint32_t num_cpus, const SchedHalOps *hal);
SchedError sched_init_cpu(Scheduler *sched, uint32_t cpu_id, ThreadControlBlock *idle);
uint32_t sched_assign_cpu_rr(Scheduler *sched);
uint64_t sched_alloc_tid(Scheduler *sched);
SchedError sched_enqueue(Scheduler *sched, ThreadControlBlock *tcb);
ThreadControlBlock *sched_pick_next(CpuRunqueue *rq);
bool sched_tick(Scheduler *sched, uint32_t cpu_id);
void ksched_yield(Scheduler *sched);
void sched_on_thread_start(Scheduler *sched);
void sched_exit_current(Scheduler *sched);
SchedError sched_block_current(Scheduler *sched);
SchedError sched_unblock(Scheduler *sched, ThreadControlBlock *tcb);

#endif /* FT_KERNEL_KSCHED_H */