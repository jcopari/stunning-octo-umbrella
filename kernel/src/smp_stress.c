#ifdef KERNEL_TEST_EXIT

#include "smp_stress.h"
#include "cpu_local.h"
#include "ksched.h"
#include "kstack.h"
#include "pmm.h"
#include "slab.h"
#include "thread.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SMP_STRESS_MAX_CPUS 4U
#define SMP_STRESS_WORKERS_PER_CPU 2U
#define SMP_STRESS_MAX_WORKERS (SMP_STRESS_MAX_CPUS * SMP_STRESS_WORKERS_PER_CPU)
#define SMP_STRESS_ITERS 64U
#define SMP_STRESS_QUANTUM 2U
#define SMP_STRESS_PRIO 1U
#define SMP_STRESS_SPIN_LIMIT 1000000U
#define SMP_STRESS_PATTERN_MULT UINT64_C(0x9E3779B97F4A7C15)

typedef struct SmpStressState {
    const SmpStressConfig *cfg;
    ThreadControlBlock *tcbs[SMP_STRESS_MAX_WORKERS];
    uint64_t seeds[SMP_STRESS_MAX_WORKERS];
    _Atomic uint64_t cpu_ops[KERNEL_MAX_CPUS];
    _Atomic uint64_t total_ops;
    _Atomic uint64_t corruptions;
    _Atomic uint64_t fpu_errors;
    _Atomic uint32_t done_workers;
} SmpStressState;

static const size_t k_stress_sizes[4] = {32U, 128U, 512U, 1024U};
static SmpStressState g_stress;

static bool cfg_valid(const SmpStressConfig *cfg, const SmpStressResult *out) {
    if (cfg == NULL || out == NULL || cfg->pmm == NULL || cfg->slab == NULL || cfg->sched == NULL ||
        cfg->alloc_ops == NULL || cfg->current_cpu_id == NULL || cfg->idle_wait == NULL) {
        return false;
    }
    return (cfg->expected_cpus > 0U && cfg->expected_cpus <= SMP_STRESS_MAX_CPUS &&
            cfg->expected_cpus <= cfg->sched->num_cpus) != 0;
}

static void reset_stress_state(const SmpStressConfig *cfg) {
    g_stress.cfg = cfg;
    for (uint32_t i = 0U; i < SMP_STRESS_MAX_WORKERS; ++i) {
        g_stress.tcbs[i] = NULL;
        g_stress.seeds[i] = 0U;
    }
    for (uint32_t c = 0U; c < KERNEL_MAX_CPUS; ++c) {
        atomic_init(&g_stress.cpu_ops[c], 0U);
    }
    atomic_init(&g_stress.total_ops, 0U);
    atomic_init(&g_stress.corruptions, 0U);
    atomic_init(&g_stress.fpu_errors, 0U);
    atomic_init(&g_stress.done_workers, 0U);
}

static bool pattern_op(uint8_t *buf, size_t sz, uint64_t pat, bool verify) {
    for (size_t i = 0U; i < sz; ++i) {
        uint8_t byte = (uint8_t)((pat >> ((i & 7U) * 8U)) & 0xFFU);
        if (verify && buf[i] != byte) {
            return false;
        }
        buf[i] = byte;
    }
    return true;
}

static void add_cnt(_Atomic uint64_t *counter) {
    atomic_fetch_add_explicit(counter, 1U, memory_order_relaxed);
}

static void stress_worker_step(uint64_t seed, uint64_t iter) {
    const SmpStressConfig *cfg = g_stress.cfg;
    size_t sz = k_stress_sizes[iter & 3U];
    uint8_t *blk = (uint8_t *)slab_alloc(cfg->slab, sz);
    if (blk == NULL) {
        add_cnt(&g_stress.corruptions);
        return;
    }
    uint64_t pat = (seed ^ iter) * SMP_STRESS_PATTERN_MULT;
    (void)pattern_op(blk, sz, pat, false);
    if (cfg->fpu_probe != NULL && !cfg->fpu_probe(cfg->ctx, seed)) {
        add_cnt(&g_stress.fpu_errors);
    }
    if (!pattern_op(blk, sz, pat, true) || slab_free(cfg->slab, blk) != SLAB_OK) {
        add_cnt(&g_stress.corruptions);
    }
    uint64_t phys = pmm_alloc_pages(cfg->pmm, 0U);
    if (phys == 0U || pmm_free_pages(cfg->pmm, phys, 0U) != PMM_OK) {
        add_cnt(&g_stress.corruptions);
    }
    uint32_t cid = cfg->current_cpu_id(cfg->ctx);
    if (cid < KERNEL_MAX_CPUS) {
        add_cnt(&g_stress.cpu_ops[cid]);
    }
    add_cnt(&g_stress.total_ops);
}

static void stress_worker_entry(void *raw_arg) {
    uint64_t seed = *(const uint64_t *)raw_arg;
    for (uint64_t i = 0U; i < SMP_STRESS_ITERS; ++i) {
        stress_worker_step(seed, i);
    }
    atomic_fetch_add_explicit(&g_stress.done_workers, 1U, memory_order_release);
}

static void destroy_workers(const SmpStressConfig *cfg, uint32_t count) {
    for (uint32_t i = 0U; i < count; ++i) {
        if (g_stress.tcbs[i] != NULL) {
            (void)thread_destroy(cfg->alloc_ops, g_stress.tcbs[i]);
            g_stress.tcbs[i] = NULL;
        }
    }
}

static bool spawn_workers(const SmpStressConfig *cfg, uint32_t worker_count) {
    for (uint32_t i = 0U; i < worker_count; ++i) {
        uint64_t tid = sched_alloc_tid(cfg->sched);
        g_stress.seeds[i] = tid ^ ((uint64_t)i + UINT64_C(1));
        ThreadCreateConfig tcfg = {
            .entry = stress_worker_entry,
            .arg = &g_stress.seeds[i],
            .aspace = cfg->aspace,
            .stack_pages = KSTACK_DEFAULT_PAGES,
            .cpu_id = sched_assign_cpu_rr(cfg->sched),
            .quantum = SMP_STRESS_QUANTUM,
            .priority = SMP_STRESS_PRIO,
            .is_idle = false,
        };
        if (thread_create(cfg->alloc_ops, &tcfg, tid, &g_stress.tcbs[i]) != THREAD_OK) {
            destroy_workers(cfg, i);
            return false;
        }
    }
    for (uint32_t i = 0U; i < worker_count; ++i) {
        if (sched_enqueue(cfg->sched, g_stress.tcbs[i]) != SCHED_OK) {
            for (uint32_t j = i; j < worker_count; ++j) {
                (void)thread_destroy(cfg->alloc_ops, g_stress.tcbs[j]);
                g_stress.tcbs[j] = NULL;
            }
            return false;
        }
    }
    return true;
}

static bool wait_detached(const SmpStressConfig *cfg, const ThreadControlBlock *tcb) {
    uint32_t spins = 0U;
    while (atomic_load_explicit(&tcb->detached, memory_order_acquire) == 0U &&
           spins < SMP_STRESS_SPIN_LIMIT) {
        cfg->idle_wait(cfg->ctx);
        spins++;
    }
    return atomic_load_explicit(&tcb->detached, memory_order_acquire) == 1U;
}

static uint32_t reap_workers(const SmpStressConfig *cfg, uint32_t worker_count) {
    uint32_t spins = 0U;
    while (atomic_load_explicit(&g_stress.done_workers, memory_order_acquire) < worker_count &&
           spins < SMP_STRESS_SPIN_LIMIT) {
        cfg->idle_wait(cfg->ctx);
        spins++;
    }
    uint32_t reaped = 0U;
    for (uint32_t i = 0U; i < worker_count; ++i) {
        ThreadControlBlock *tcb = g_stress.tcbs[i];
        if (tcb != NULL && wait_detached(cfg, tcb)) {
            (void)thread_destroy(cfg->alloc_ops, tcb);
            g_stress.tcbs[i] = NULL;
            reaped++;
        }
    }
    return reaped;
}

static bool collect_cpu_stats(const SmpStressConfig *cfg, SmpStressResult *out) {
    uint32_t participated = 0U;
    bool all_switches_ok = true;
    for (uint32_t c = 0U; c < cfg->expected_cpus; ++c) {
        uint64_t ops = atomic_load_explicit(&g_stress.cpu_ops[c], memory_order_relaxed);
        out->cpu_ops[c] = ops;
        out->cpu_switches[c] =
            __atomic_load_n(&cfg->sched->runqueues[c].switches, __ATOMIC_RELAXED);
        participated += (ops > 0U) ? 1U : 0U;
        all_switches_ok = (all_switches_ok && out->cpu_switches[c] > 0U) != 0;
    }
    out->cpus_participated = participated;
    return all_switches_ok;
}

static bool check_leaks_zero(const PmmStats *pb, const PmmStats *pa, const SlabStats *sb,
                             const SlabStats *sa) {
    return ((pa->allocated_pages == pb->allocated_pages) && (pa->free_pages == pb->free_pages) &&
            (sa->active_objects == sb->active_objects) && (sa->active_slabs == sb->active_slabs) &&
            (sa->large_allocs == sb->large_allocs)) != 0;
}

static bool finalize_stress(const SmpStressConfig *cfg, uint32_t worker_count, uint32_t reaped,
                            SmpStressResult *out) {
    uint32_t done = atomic_load_explicit(&g_stress.done_workers, memory_order_acquire);
    out->total_ops = atomic_load_explicit(&g_stress.total_ops, memory_order_relaxed);
    out->corruptions = atomic_load_explicit(&g_stress.corruptions, memory_order_relaxed);
    out->fpu_errors = atomic_load_explicit(&g_stress.fpu_errors, memory_order_relaxed);
    bool sw_ok = collect_cpu_stats(cfg, out);
    out->ok =
        ((done == worker_count) && (reaped == worker_count) &&
         (out->total_ops == out->expected_ops) && (out->cpus_participated == cfg->expected_cpus) &&
         (out->corruptions == 0U) && (out->fpu_errors == 0U) && out->leaks_zero && sw_ok) != 0;
    return out->ok;
}

bool smp_stress_run(const SmpStressConfig *cfg, SmpStressResult *out) {
    if (!cfg_valid(cfg, out)) {
        return false;
    }
    *out = (SmpStressResult){.ok = false};
    reset_stress_state(cfg);
    PmmStats pmm_before = {0};
    PmmStats pmm_after = {0};
    SlabStats slab_before = {0};
    SlabStats slab_after = {0};
    pmm_get_stats(cfg->pmm, &pmm_before);
    slab_get_stats(cfg->slab, &slab_before);
    uint32_t worker_count = cfg->expected_cpus * SMP_STRESS_WORKERS_PER_CPU;
    out->expected_ops = (uint64_t)worker_count * SMP_STRESS_ITERS;
    if (!spawn_workers(cfg, worker_count)) {
        return false;
    }
    uint32_t reaped = reap_workers(cfg, worker_count);
    pmm_get_stats(cfg->pmm, &pmm_after);
    slab_get_stats(cfg->slab, &slab_after);
    out->leaks_zero = check_leaks_zero(&pmm_before, &pmm_after, &slab_before, &slab_after);
    return finalize_stress(cfg, worker_count, reaped, out);
}

#endif /* KERNEL_TEST_EXIT */
