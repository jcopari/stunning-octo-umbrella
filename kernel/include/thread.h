#ifndef FT_KERNEL_THREAD_H
#define FT_KERNEL_THREAD_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "kstack.h"
#include "vmm.h"

#define SCHED_PRIO_LEVELS 4U
#define SCHED_DEFAULT_QUANTUM 5U
#define THREAD_FPU_STATE_SIZE 512U
#define THREAD_FPU_ALIGN 16U
#define THREAD_CPU_ANY UINT32_MAX

typedef void (*ThreadEntryFn)(void *arg);

typedef enum ThreadState {
    THREAD_STATE_READY = 0,
    THREAD_STATE_RUNNING = 1,
    THREAD_STATE_BLOCKED = 2,
    THREAD_STATE_DEAD = 3,
} ThreadState;

typedef enum ThreadError {
    THREAD_OK = 0,
    THREAD_ERR_NULL = 1,
    THREAD_ERR_INVALID_ARG = 2,
    THREAD_ERR_BAD_PRIO = 3,
    THREAD_ERR_NO_MEM = 4,
    THREAD_ERR_BAD_STATE = 5,
} ThreadError;

typedef struct ThreadControlBlock ThreadControlBlock;

struct ThreadControlBlock {
    uint8_t fpu_state[THREAD_FPU_STATE_SIZE] __attribute__((aligned(THREAD_FPU_ALIGN)));
    uint64_t tid;
    uint64_t saved_rsp;
    uint64_t kstack_virt;
    uint64_t kstack_top;
    uint64_t kstack_pages;
    AddressSpace *aspace;
    ThreadControlBlock *rq_next;
    ThreadControlBlock *rq_prev;
    ThreadEntryFn entry;
    void *arg;
    KstackInfo kstack_info;
    uint32_t cpu_id;
    uint32_t quantum_ticks;
    uint32_t quantum_remaining;
    _Atomic uint32_t detached;
    ThreadState state;
    uint8_t priority;
    bool is_idle;
    bool in_runqueue;
    bool has_kstack;
};

_Static_assert(_Alignof(ThreadControlBlock) >= THREAD_FPU_ALIGN,
               "ThreadControlBlock must be 16-byte aligned for fxsave/fxrstor");
_Static_assert((offsetof(ThreadControlBlock, fpu_state) % THREAD_FPU_ALIGN) == 0U,
               "fpu_state must be 16-byte aligned inside ThreadControlBlock");
_Static_assert(sizeof(ThreadControlBlock) <= 1024U,
               "ThreadControlBlock exceeded compact size budget");

typedef struct ThreadAllocOps {
    ThreadControlBlock *(*alloc_tcb)(void *ctx);
    void (*free_tcb)(void *ctx, ThreadControlBlock *tcb);
    bool (*alloc_stack)(void *ctx, size_t pages, KstackInfo *out);
    void (*free_stack)(void *ctx, const KstackInfo *info);
    void (*init_fpu)(void *ctx, void *fpu_state);
    void (*init_stack)(void *ctx, ThreadControlBlock *tcb);
    void *ctx;
} ThreadAllocOps;

typedef struct ThreadCreateConfig {
    ThreadEntryFn entry;
    void *arg;
    AddressSpace *aspace;
    size_t stack_pages;
    uint32_t cpu_id;
    uint32_t quantum;
    uint8_t priority;
    bool is_idle;
} ThreadCreateConfig;

void thread_init_fpu_default(void *fpu_state);
ThreadError thread_validate_tcb(const ThreadControlBlock *tcb);
ThreadError thread_create(const ThreadAllocOps *ops, const ThreadCreateConfig *cfg, uint64_t tid,
                          ThreadControlBlock **out);
ThreadError thread_init_idle(ThreadControlBlock *tcb, uint64_t tid, uint32_t cpu_id,
                             AddressSpace *aspace);
ThreadError thread_destroy(const ThreadAllocOps *ops, ThreadControlBlock *tcb);

#endif /* FT_KERNEL_THREAD_H */