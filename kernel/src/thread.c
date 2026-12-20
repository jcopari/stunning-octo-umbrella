#include "thread.h"
#include "kstack.h"
#include "vmm.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define THREAD_FPU_FCW_DEFAULT 0x037FU
#define THREAD_FPU_MXCSR_OFFSET 24U
#define THREAD_FPU_MXCSR_DEFAULT 0x1F80U

static bool alloc_ops_valid(const ThreadAllocOps *ops) {
    return (ops != NULL && ops->alloc_tcb != NULL && ops->free_tcb != NULL &&
            ops->alloc_stack != NULL && ops->free_stack != NULL && ops->init_stack != NULL) != 0;
}

static bool tcb_ptrs_aligned(const ThreadControlBlock *tcb) {
    uintptr_t mask = (uintptr_t)(THREAD_FPU_ALIGN - 1U);
    return ((((uintptr_t)tcb & mask) == 0U) && (((uintptr_t)tcb->fpu_state & mask) == 0U)) != 0;
}

void thread_init_fpu_default(void *fpu_state) {
    if (fpu_state == NULL) {
        return;
    }
    uint8_t *bytes = (uint8_t *)fpu_state;
    for (size_t i = 0U; i < THREAD_FPU_STATE_SIZE; ++i) {
        bytes[i] = 0U;
    }
    bytes[0] = (uint8_t)(THREAD_FPU_FCW_DEFAULT & 0xFFU);
    bytes[1] = (uint8_t)((THREAD_FPU_FCW_DEFAULT >> 8U) & 0xFFU);
    bytes[THREAD_FPU_MXCSR_OFFSET] = (uint8_t)(THREAD_FPU_MXCSR_DEFAULT & 0xFFU);
    bytes[THREAD_FPU_MXCSR_OFFSET + 1U] = (uint8_t)((THREAD_FPU_MXCSR_DEFAULT >> 8U) & 0xFFU);
    bytes[THREAD_FPU_MXCSR_OFFSET + 2U] = (uint8_t)((THREAD_FPU_MXCSR_DEFAULT >> 16U) & 0xFFU);
    bytes[THREAD_FPU_MXCSR_OFFSET + 3U] = (uint8_t)((THREAD_FPU_MXCSR_DEFAULT >> 24U) & 0xFFU);
}

ThreadError thread_validate_tcb(const ThreadControlBlock *tcb) {
    if (tcb == NULL) {
        return THREAD_ERR_NULL;
    }
    if (!tcb_ptrs_aligned(tcb)) {
        return THREAD_ERR_INVALID_ARG;
    }
    if (tcb->priority >= SCHED_PRIO_LEVELS) {
        return THREAD_ERR_BAD_PRIO;
    }
    if ((uint32_t)tcb->state > (uint32_t)THREAD_STATE_DEAD) {
        return THREAD_ERR_BAD_STATE;
    }
    return THREAD_OK;
}

static ThreadError validate_create_args(const ThreadAllocOps *ops, const ThreadCreateConfig *cfg,
                                        ThreadControlBlock **out) {
    if (!alloc_ops_valid(ops) || cfg == NULL || out == NULL) {
        return THREAD_ERR_NULL;
    }
    if ((cfg->entry == NULL && !cfg->is_idle) || cfg->stack_pages == 0U) {
        return THREAD_ERR_INVALID_ARG;
    }
    if (cfg->priority >= SCHED_PRIO_LEVELS) {
        return THREAD_ERR_BAD_PRIO;
    }
    return THREAD_OK;
}

static void populate_tcb(ThreadControlBlock *tcb, const ThreadCreateConfig *cfg,
                         const KstackInfo *ks, uint64_t tid) {
    uint32_t quantum = (cfg->quantum == 0U) ? SCHED_DEFAULT_QUANTUM : cfg->quantum;
    *tcb = (ThreadControlBlock){
        .tid = tid,
        .kstack_virt = ks->stack_base,
        .kstack_top = ks->stack_top,
        .kstack_pages = ks->stack_pages,
        .aspace = cfg->aspace,
        .entry = cfg->entry,
        .arg = cfg->arg,
        .kstack_info = *ks,
        .cpu_id = cfg->cpu_id,
        .quantum_ticks = quantum,
        .quantum_remaining = quantum,
        .state = THREAD_STATE_READY,
        .priority = cfg->priority,
        .is_idle = cfg->is_idle,
        .in_runqueue = false,
        .has_kstack = true,
    };
    atomic_init(&tcb->detached, 0U);
}

ThreadError thread_create(const ThreadAllocOps *ops, const ThreadCreateConfig *cfg, uint64_t tid,
                          ThreadControlBlock **out) {
    ThreadError err = validate_create_args(ops, cfg, out);
    if (err != THREAD_OK) {
        return err;
    }
    ThreadControlBlock *tcb = ops->alloc_tcb(ops->ctx);
    if (tcb == NULL) {
        return THREAD_ERR_NO_MEM;
    }
    KstackInfo ks = {0};
    if (!ops->alloc_stack(ops->ctx, cfg->stack_pages, &ks)) {
        ops->free_tcb(ops->ctx, tcb);
        return THREAD_ERR_NO_MEM;
    }
    populate_tcb(tcb, cfg, &ks, tid);
    if (ops->init_fpu != NULL) {
        ops->init_fpu(ops->ctx, tcb->fpu_state);
    } else {
        thread_init_fpu_default(tcb->fpu_state);
    }
    ops->init_stack(ops->ctx, tcb);
    *out = tcb;
    return THREAD_OK;
}

ThreadError thread_init_idle(ThreadControlBlock *tcb, uint64_t tid, uint32_t cpu_id,
                             AddressSpace *aspace) {
    if (tcb == NULL) {
        return THREAD_ERR_NULL;
    }
    if (!tcb_ptrs_aligned(tcb)) {
        return THREAD_ERR_INVALID_ARG;
    }
    *tcb = (ThreadControlBlock){
        .tid = tid,
        .aspace = aspace,
        .cpu_id = cpu_id,
        .quantum_ticks = SCHED_DEFAULT_QUANTUM,
        .quantum_remaining = SCHED_DEFAULT_QUANTUM,
        .state = THREAD_STATE_RUNNING,
        .priority = (uint8_t)(SCHED_PRIO_LEVELS - 1U),
        .is_idle = true,
        .in_runqueue = false,
        .has_kstack = false,
    };
    atomic_init(&tcb->detached, 0U);
    thread_init_fpu_default(tcb->fpu_state);
    return THREAD_OK;
}

ThreadError thread_destroy(const ThreadAllocOps *ops, ThreadControlBlock *tcb) {
    if (ops == NULL || tcb == NULL || ops->free_tcb == NULL || ops->free_stack == NULL) {
        return THREAD_ERR_NULL;
    }
    if (tcb->state == THREAD_STATE_RUNNING || tcb->in_runqueue || tcb->is_idle) {
        return THREAD_ERR_BAD_STATE;
    }
    if (tcb->has_kstack) {
        ops->free_stack(ops->ctx, &tcb->kstack_info);
    }
    ops->free_tcb(ops->ctx, tcb);
    return THREAD_OK;
}
