#include "compiler.h"
#include "cpu_local.h"
#include "ksched.h"
#include "spinlock.h"
#include "thread.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

static inline void finish_switch_locked(CpuRunqueue *rq) {
    if (FT_UNLIKELY(rq->reap_prev != NULL)) {
        atomic_store_explicit(&rq->reap_prev->detached, 1U, memory_order_release);
        rq->reap_prev = NULL;
    }
}

static inline void enqueue_locked(CpuRunqueue *rq, ThreadControlBlock *tcb) {
    SchedPrioQueue *q = &rq->queues[tcb->priority];
    tcb->rq_next = NULL;
    tcb->rq_prev = q->tail;
    *(q->tail != NULL ? &q->tail->rq_next : &q->head) = tcb;
    q->tail = tcb;
    q->count++;
    rq->ready_mask |= (1U << tcb->priority);
    rq->total_ready++;
    tcb->in_runqueue = true;
    tcb->state = THREAD_STATE_READY;
}

static inline ThreadControlBlock *pick_next_locked(CpuRunqueue *rq) {
    if (FT_UNLIKELY(rq->ready_mask == 0U)) {
        return rq->idle;
    }
    uint32_t prio = (uint32_t)__builtin_ctz(rq->ready_mask);
    SchedPrioQueue *q = &rq->queues[prio];
    ThreadControlBlock *t = q->head;
    q->head = t->rq_next;
    if (q->head != NULL) {
        q->head->rq_prev = NULL;
    } else {
        q->tail = NULL;
        rq->ready_mask &= ~(1U << prio);
    }
    q->count--;
    rq->total_ready--;
    t->rq_next = t->rq_prev = NULL;
    t->in_runqueue = false;
    return t;
}

static inline CpuRunqueue *current_rq(Scheduler *sched) {
    if (FT_UNLIKELY(sched == NULL || !sched->initialized || sched->hal == NULL ||
                    sched->hal->cpu_local_get == NULL)) {
        return NULL;
    }
    CpuLocal *cpu = sched->hal->cpu_local_get(sched->hal->ctx);
    bool ok = (cpu != NULL && cpu->cpu_id < sched->num_cpus &&
               sched->runqueues[cpu->cpu_id].initialized) != 0;
    return FT_LIKELY(ok) ? &sched->runqueues[cpu->cpu_id] : NULL;
}

static inline SchedError enqueue_checked(Scheduler *sched, ThreadControlBlock *tcb, bool blk) {
    if (FT_UNLIKELY(sched == NULL || tcb == NULL)) {
        return SCHED_ERR_NULL;
    }
    if (FT_UNLIKELY(!sched->initialized || tcb->cpu_id >= sched->num_cpus)) {
        return !sched->initialized ? SCHED_ERR_NOT_INIT : SCHED_ERR_INVALID_CPU;
    }
    if (FT_UNLIKELY(tcb->priority >= SCHED_PRIO_LEVELS)) {
        return SCHED_ERR_BAD_PRIO;
    }
    CpuRunqueue *rq = &sched->runqueues[tcb->cpu_id];
    uint64_t flags = spinlock_lock_irqsave(&rq->lock);
    SchedError err = rq->initialized ? SCHED_ERR_BAD_STATE : SCHED_ERR_NOT_INIT;
    bool state_ok =
        (blk ? (tcb->state == THREAD_STATE_BLOCKED)
             : (tcb->state != THREAD_STATE_DEAD && tcb->state != THREAD_STATE_RUNNING)) != 0;
    if (FT_LIKELY(rq->initialized && !tcb->is_idle && !tcb->in_runqueue && state_ok)) {
        enqueue_locked(rq, tcb);
        err = SCHED_OK;
    }
    spinlock_unlock_irqrestore(&rq->lock, flags);
    return err;
}

static inline void switch_locked(Scheduler *sched, CpuRunqueue *rq, uint64_t flags,
                                 ThreadState next_state) {
    ThreadControlBlock *prev = rq->current;
    if (next_state == THREAD_STATE_READY && !prev->is_idle && prev->state == THREAD_STATE_RUNNING) {
        prev->quantum_remaining = prev->quantum_ticks;
        enqueue_locked(rq, prev);
    } else if (next_state != THREAD_STATE_READY && !prev->is_idle) {
        prev->state = next_state;
    }
    ThreadControlBlock *next = pick_next_locked(rq);
    if (FT_UNLIKELY(next == NULL || next == prev)) {
        prev->state = (prev->state == THREAD_STATE_READY) ? THREAD_STATE_RUNNING : prev->state;
        rq->need_resched = false;
        spinlock_unlock_irqrestore(&rq->lock, flags);
        return;
    }
    if (!next->is_idle && next->quantum_remaining == 0U) {
        next->quantum_remaining = next->quantum_ticks;
    }
    next->state = THREAD_STATE_RUNNING;
    rq->current = next;
    rq->need_resched = false;
    rq->switches++;
    rq->reap_prev = (next_state == THREAD_STATE_DEAD && !prev->is_idle) ? prev : rq->reap_prev;
    sched->hal->context_switch(sched->hal->ctx, prev, next);
    finish_switch_locked(rq);
    spinlock_unlock_irqrestore(&rq->lock, flags);
}

static inline SchedError switch_current(Scheduler *sched, ThreadState next_state) {
    CpuRunqueue *rq = current_rq(sched);
    if (FT_UNLIKELY(rq == NULL)) {
        return SCHED_ERR_NOT_INIT;
    }
    uint64_t flags = spinlock_lock_irqsave(&rq->lock);
    bool blk_idle = (next_state == THREAD_STATE_BLOCKED && rq->current == rq->idle) != 0;
    if (FT_UNLIKELY(rq->current == NULL || blk_idle)) {
        spinlock_unlock_irqrestore(&rq->lock, flags);
        return blk_idle ? SCHED_ERR_BAD_STATE : SCHED_OK;
    }
    switch_locked(sched, rq, flags, next_state);
    return SCHED_OK;
}

SchedError sched_init(Scheduler *sched, uint32_t num_cpus, const SchedHalOps *hal) {
    if (sched == NULL || hal == NULL || hal->cpu_local_get == NULL || hal->context_switch == NULL ||
        hal->online_cpu_count == NULL) {
        return SCHED_ERR_NULL;
    }
    if (num_cpus == 0U || num_cpus > KERNEL_MAX_CPUS) {
        return SCHED_ERR_INVALID_CPU;
    }
    for (uint32_t i = 0U; i < KERNEL_MAX_CPUS; ++i) {
        sched->runqueues[i] = (CpuRunqueue){.cpu_id = i};
        spinlock_init(&sched->runqueues[i].lock);
    }
    atomic_init(&sched->rr_cursor, 0U);
    atomic_init(&sched->next_tid, 1U);
    sched->num_cpus = num_cpus;
    sched->hal = hal;
    sched->initialized = true;
    return SCHED_OK;
}

SchedError sched_init_cpu(Scheduler *sched, uint32_t cpu_id, ThreadControlBlock *idle) {
    if (sched == NULL || (sched->initialized && cpu_id < sched->num_cpus && idle == NULL)) {
        return SCHED_ERR_NULL;
    }
    if (!sched->initialized || cpu_id >= sched->num_cpus) {
        return !sched->initialized ? SCHED_ERR_NOT_INIT : SCHED_ERR_INVALID_CPU;
    }
    CpuRunqueue *rq = &sched->runqueues[cpu_id];
    uint64_t flags = spinlock_lock_irqsave(&rq->lock);
    rq->idle = idle;
    rq->current = idle;
    rq->initialized = true;
    spinlock_unlock_irqrestore(&rq->lock, flags);
    return SCHED_OK;
}

uint32_t sched_assign_cpu_rr(Scheduler *sched) {
    bool ok = (sched != NULL && sched->initialized && sched->num_cpus > 0U) != 0;
    return ok ? (atomic_fetch_add_explicit(&sched->rr_cursor, 1U, memory_order_relaxed) %
                 sched->num_cpus)
              : 0U;
}

uint64_t sched_alloc_tid(Scheduler *sched) {
    bool ok = (sched != NULL && sched->initialized) != 0;
    return ok ? atomic_fetch_add_explicit(&sched->next_tid, 1U, memory_order_relaxed) : 0U;
}

ThreadControlBlock *sched_pick_next(CpuRunqueue *rq) {
    if (FT_UNLIKELY(rq == NULL)) {
        return NULL;
    }
    return pick_next_locked(rq);
}

SchedError sched_enqueue(Scheduler *sched, ThreadControlBlock *tcb) {
    return enqueue_checked(sched, tcb, false);
}

SchedError sched_unblock(Scheduler *sched, ThreadControlBlock *tcb) {
    return enqueue_checked(sched, tcb, true);
}

bool sched_tick(Scheduler *sched, uint32_t cpu_id) {
    if (sched == NULL || !sched->initialized || cpu_id >= sched->num_cpus) {
        return false;
    }
    CpuRunqueue *rq = &sched->runqueues[cpu_id];
    uint64_t flags = spinlock_lock_irqsave(&rq->lock);
    bool res = false;
    ThreadControlBlock *cur = rq->current;
    if (rq->initialized && cur != NULL) {
        rq->ticks++;
        CpuLocal *cpu = sched->hal->cpu_local_get(sched->hal->ctx);
        bool ok = (cpu == NULL || cpu->preempt_count == 0U) != 0;
        if (cur != rq->idle && cur->quantum_remaining > 0U) {
            cur->quantum_remaining--;
        }
        bool need = (cur == rq->idle ? rq->ready_mask != 0U : cur->quantum_remaining == 0U) != 0;
        rq->need_resched = (rq->need_resched || need) != 0;
        res = (need && ok) != 0;
    }
    spinlock_unlock_irqrestore(&rq->lock, flags);
    return res;
}

void ksched_yield(Scheduler *sched) {
    (void)switch_current(sched, THREAD_STATE_READY);
}

void sched_exit_current(Scheduler *sched) {
    (void)switch_current(sched, THREAD_STATE_DEAD);
}

SchedError sched_block_current(Scheduler *sched) {
    return switch_current(sched, THREAD_STATE_BLOCKED);
}

void sched_on_thread_start(Scheduler *sched) {
    CpuRunqueue *rq = current_rq(sched);
    if (rq == NULL) {
        return;
    }
    finish_switch_locked(rq);
    spinlock_unlock(&rq->lock);
}
