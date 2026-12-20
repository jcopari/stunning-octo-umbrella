#include "arch_halt.h"
#include "arch_init.h"
#include "cpu_local.h"
#include "hal_apic.h"
#include "ksched.h"
#include "slab.h"
#ifdef KERNEL_TEST_EXIT
#include "kstack.h"
#include "smp_stress.h"
#endif
#include "thread.h"
#include "vmm.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

_Static_assert((sizeof(SlabPageHeader) % 16U) == 0U,
               "SlabPageHeader must remain 16-byte aligned for TCB allocations");

extern void arch_context_switch(uint64_t *prev_rsp, uint64_t next_rsp, void *prev_fpu,
                                const void *next_fpu);
#ifdef KERNEL_TEST_EXIT
extern void arch_thread_trampoline(void);
extern void arch_fpu_write_xmm0(uint64_t lo, uint64_t hi);
extern void arch_fpu_read_xmm0(uint64_t *lo, uint64_t *hi);
#endif

static Scheduler g_sched;
static ThreadControlBlock g_idle_tcbs[KERNEL_MAX_CPUS] __attribute__((aligned(16)));
static ArchMemHandles g_mem;
static _Atomic uint32_t g_sched_active = 0U;

#ifdef KERNEL_TEST_EXIT
static ThreadControlBlock *arch_alloc_tcb(void *ctx) {
    (void)ctx;
    void *ptr = slab_alloc(g_mem.slab, sizeof(ThreadControlBlock));
    if (ptr == NULL) {
        return NULL;
    }
    if (((uintptr_t)ptr & UINT64_C(0xF)) != UINT64_C(0)) {
        (void)slab_free(g_mem.slab, ptr);
        return NULL;
    }
    return (ThreadControlBlock *)ptr;
}

static void arch_free_tcb(void *ctx, ThreadControlBlock *tcb) {
    (void)ctx;
    (void)slab_free(g_mem.slab, tcb);
}

static bool arch_alloc_stack(void *ctx, size_t pages, KstackInfo *out) {
    (void)ctx;
    return kstack_alloc(g_mem.kstack, pages, out) == KSTACK_OK;
}

static void arch_free_stack(void *ctx, const KstackInfo *info) {
    (void)ctx;
    (void)kstack_free(g_mem.kstack, info);
}

static void arch_init_thread_stack(void *ctx, ThreadControlBlock *tcb) {
    (void)ctx;
    if (tcb == NULL || tcb->kstack_top < 64U) {
        return;
    }
    uint64_t top = tcb->kstack_top & ~UINT64_C(0xF);
    /* Invariante: kstack_top aponta para o topo de uma stack valida do kernel. */
    uint64_t *frame = (uint64_t *)(uintptr_t)(top - 56U); // NOLINT(performance-no-int-to-ptr)
    frame[0] = UINT64_C(0);
    frame[1] = UINT64_C(0);
    frame[2] = (uint64_t)(uintptr_t)tcb->arg;
    frame[3] = (uint64_t)(uintptr_t)tcb->entry;
    frame[4] = UINT64_C(0);
    frame[5] = UINT64_C(0);
    frame[6] = (uint64_t)(uintptr_t)&arch_thread_trampoline;
    tcb->saved_rsp = top - 56U;
}

static const ThreadAllocOps g_thread_alloc_ops = {
    arch_alloc_tcb,         arch_free_tcb, arch_alloc_stack, arch_free_stack, arch_fpu_init_state,
    arch_init_thread_stack, NULL,
};
#endif

static CpuLocal *arch_sched_cpu_local_get(void *ctx) {
    (void)ctx;
    return hal_cpu_local_get();
}

static uint32_t arch_sched_online_cpu_count(void *ctx) {
    (void)ctx;
    return hal_smp_online_count();
}

static void arch_ctx_switch(void *ctx, ThreadControlBlock *prev, ThreadControlBlock *next) {
    (void)ctx;
    if (prev == NULL || next == NULL) {
        return;
    }
    CpuLocal *cpu = hal_cpu_local_get();
    if (cpu != NULL) {
        cpu->current_thread = next;
        cpu->kernel_stack_top = next->kstack_top;
        cpu->kernel_stack_base = next->kstack_virt;
        if (cpu->tss != NULL && next->kstack_top != UINT64_C(0)) {
            cpu->tss->rsp[0] = next->kstack_top;
        }
    }
    if (next->aspace != NULL && prev->aspace != NULL &&
        next->aspace->pml4_phys != prev->aspace->pml4_phys) {
        arch_write_cr3(next->aspace->pml4_phys);
    }
    arch_context_switch(&prev->saved_rsp, next->saved_rsp, prev->fpu_state, next->fpu_state);
}

static const SchedHalOps g_sched_hal = {
    .cpu_local_get = arch_sched_cpu_local_get,
    .context_switch = arch_ctx_switch,
    .online_cpu_count = arch_sched_online_cpu_count,
    .ctx = NULL,
};

bool arch_sched_init(void) {
    if (!arch_mem_get_handles(&g_mem) || g_mem.pmm == NULL || g_mem.slab == NULL ||
        g_mem.aspace == NULL || g_mem.kstack == NULL) {
        return false;
    }
    uint32_t online = hal_smp_online_count();
    if (online == 0U || online > KERNEL_MAX_CPUS ||
        sched_init(&g_sched, online, &g_sched_hal) != SCHED_OK) {
        return false;
    }
    for (uint32_t cid = 0U; cid < online; ++cid) {
        CpuLocal *cpu = arch_smp_cpu_local(cid);
        if (cpu == NULL ||
            thread_init_idle(&g_idle_tcbs[cid], sched_alloc_tid(&g_sched), cid, g_mem.aspace) !=
                THREAD_OK ||
            sched_init_cpu(&g_sched, cid, &g_idle_tcbs[cid]) != SCHED_OK) {
            return false;
        }
        g_idle_tcbs[cid].kstack_virt = cpu->kernel_stack_base;
        g_idle_tcbs[cid].kstack_top = cpu->kernel_stack_top;
        cpu->idle_thread = &g_idle_tcbs[cid];
        cpu->current_thread = &g_idle_tcbs[cid];
    }
    atomic_store_explicit(&g_sched_active, 1U, memory_order_release);
    return true;
}

void arch_sched_on_timer_tick(CpuLocal *cpu) {
    if (cpu != NULL && atomic_load_explicit(&g_sched_active, memory_order_acquire) != 0U &&
        sched_tick(&g_sched, cpu->cpu_id)) {
        ksched_yield(&g_sched);
    }
}

void arch_sched_thread_trampoline_enter(void) {
    sched_on_thread_start(&g_sched);
    arch_sti();
}

void arch_sched_thread_exit(void) {
    sched_exit_current(&g_sched);
    arch_halt_forever();
}

void arch_sched_yield(void) {
    ksched_yield(&g_sched);
}

#ifdef KERNEL_TEST_EXIT
static uint32_t arch_current_cpu_id(void *ctx) {
    (void)ctx;
    CpuLocal *cpu = hal_cpu_local_get();
    return (cpu != NULL) ? cpu->cpu_id : UINT32_MAX;
}

static void arch_idle_wait(void *ctx) {
    (void)ctx;
    arch_sti();
    __asm__ volatile("hlt" : : : "memory");
}

static bool arch_fpu_probe(void *ctx, uint64_t seed) {
    (void)ctx;
    uint64_t hi_in = ~seed;
    arch_fpu_write_xmm0(seed, hi_in);
    arch_sched_yield();
    uint64_t lo_out = UINT64_C(0);
    uint64_t hi_out = UINT64_C(0);
    arch_fpu_read_xmm0(&lo_out, &hi_out);
    return ((lo_out == seed) && (hi_out == hi_in)) != 0;
}

bool arch_run_smp_stress(SmpStressResult *out) {
    if (out == NULL) {
        return false;
    }
    SmpStressConfig cfg = {
        .sched = &g_sched,
        .alloc_ops = &g_thread_alloc_ops,
        .pmm = g_mem.pmm,
        .slab = g_mem.slab,
        .aspace = g_mem.aspace,
        .current_cpu_id = arch_current_cpu_id,
        .idle_wait = arch_idle_wait,
        .fpu_probe = arch_fpu_probe,
        .ctx = NULL,
        .expected_cpus = hal_smp_online_count(),
    };
    return smp_stress_run(&cfg, out);
}
#endif
