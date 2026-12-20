#define _GNU_SOURCE

#include <stdalign.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "cpu_local.h"
#include "ksched.h"
#include "spinlock.h"
#include "thread.h"

#define BENCH_RUNS 7
#define BENCH_MAX_THREADS 16U
#define BENCH_QUANTUM 4U

typedef struct {
    const char *name;
    size_t iters;
    void (*fn)(size_t iters);
} BenchCase2D;

static volatile uint64_t g_sink;
static alignas(64) CpuLocal g_cpu;
static alignas(16) ThreadControlBlock g_idle;
static alignas(16) ThreadControlBlock g_threads[BENCH_MAX_THREADS];
static Scheduler g_sched;

static CpuLocal *bench_cpu_local_get(void *ctx) {
    (void)ctx;
    return &g_cpu;
}

static void bench_context_switch(void *ctx, ThreadControlBlock *prev, ThreadControlBlock *next) {
    (void)ctx;
    (void)prev;
    g_cpu.current_thread = next;
}

static uint32_t bench_online_cpu_count(void *ctx) {
    (void)ctx;
    return 1U;
}

static const SchedHalOps g_bench_hal = {
    .cpu_local_get = bench_cpu_local_get,
    .context_switch = bench_context_switch,
    .online_cpu_count = bench_online_cpu_count,
    .ctx = NULL,
};

static void init_bench_env(void) {
    spinlock_set_hal(NULL);
    memset(&g_cpu, 0, sizeof(g_cpu));
    g_cpu.self = &g_cpu;
    g_cpu.cpu_id = 0U;
    g_cpu.online = 1U;
    if (sched_init(&g_sched, 1U, &g_bench_hal) != SCHED_OK ||
        thread_init_idle(&g_idle, 1U, 0U, NULL) != THREAD_OK ||
        sched_init_cpu(&g_sched, 0U, &g_idle) != SCHED_OK) {
        fprintf(stderr, "bench_etapa2d init failed\n");
        exit(1);
    }
    g_cpu.idle_thread = &g_idle;
    g_cpu.current_thread = &g_idle;
    for (uint32_t i = 0U; i < BENCH_MAX_THREADS; ++i) {
        memset(&g_threads[i], 0, sizeof(g_threads[i]));
        thread_init_fpu_default(g_threads[i].fpu_state);
        g_threads[i].tid = 2U + i;
        g_threads[i].cpu_id = 0U;
        g_threads[i].priority = (uint8_t)(i % SCHED_PRIO_LEVELS);
        g_threads[i].quantum_ticks = BENCH_QUANTUM;
        g_threads[i].quantum_remaining = BENCH_QUANTUM;
        g_threads[i].state = THREAD_STATE_READY;
        atomic_init(&g_threads[i].detached, 0U);
    }
}

static void reset_runqueue(void) {
    CpuRunqueue *rq = &g_sched.runqueues[0];
    while (rq->total_ready > 0U) {
        ThreadControlBlock *t = sched_pick_next(rq);
        if (t != NULL) {
            t->state = THREAD_STATE_READY;
        }
    }
    for (uint32_t i = 0U; i < BENCH_MAX_THREADS; ++i) {
        g_threads[i].state = THREAD_STATE_READY;
        g_threads[i].in_runqueue = false;
        g_threads[i].priority = (uint8_t)(i % SCHED_PRIO_LEVELS);
        g_threads[i].quantum_remaining = BENCH_QUANTUM;
    }
    rq->current = &g_idle;
    g_cpu.current_thread = &g_idle;
}

static void bench_pick_n(size_t iters, uint32_t count) {
    reset_runqueue();
    CpuRunqueue *rq = &g_sched.runqueues[0];
    for (uint32_t i = 0U; i < count; ++i) {
        if (sched_enqueue(&g_sched, &g_threads[i]) != SCHED_OK) {
            fprintf(stderr, "enqueue failed count=%u\n", count);
            exit(1);
        }
    }
    uint64_t acc = 0U;
    for (size_t it = 0U; it < iters; ++it) {
        for (uint32_t i = 0U; i < count; ++i) {
            ThreadControlBlock *t = sched_pick_next(rq);
            if (t == NULL || t == &g_idle) {
                fprintf(stderr, "unexpected idle count=%u\n", count);
                exit(1);
            }
            acc += t->tid;
            if (sched_enqueue(&g_sched, t) != SCHED_OK) {
                fprintf(stderr, "re-enqueue failed count=%u\n", count);
                exit(1);
            }
        }
    }
    g_sink = acc;
}

static void bench_pick_1t(size_t iters) {
    bench_pick_n(iters, 1U);
}

static void bench_pick_4t(size_t iters) {
    bench_pick_n(iters, 4U);
}

static void bench_pick_16t(size_t iters) {
    bench_pick_n(iters, 16U);
}

static void bench_yield_rr_4t(size_t iters) {
    reset_runqueue();
    CpuRunqueue *rq = &g_sched.runqueues[0];
    for (uint32_t i = 0U; i < 4U; ++i) {
        g_threads[i].priority = 1U;
    }
    g_threads[0].state = THREAD_STATE_RUNNING;
    rq->current = &g_threads[0];
    g_cpu.current_thread = &g_threads[0];
    for (uint32_t i = 1U; i < 4U; ++i) {
        if (sched_enqueue(&g_sched, &g_threads[i]) != SCHED_OK) {
            fprintf(stderr, "yield enqueue failed\n");
            exit(1);
        }
    }
    uint64_t acc = 0U;
    for (size_t it = 0U; it < iters; ++it) {
        ksched_yield(&g_sched);
        acc += rq->current->tid;
    }
    g_sink = acc;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static size_t scale_for_case(const char *name) {
    if (strcmp(name, "sched_pick_next_4t") == 0) {
        return 4U;
    }
    if (strcmp(name, "sched_pick_next_16t") == 0) {
        return 16U;
    }
    return 1U;
}

static void run_case(const BenchCase2D *bc, int quick) {
    size_t iters = quick ? (bc->iters / 10U) : bc->iters;
    if (iters < 1U) {
        iters = 1U;
    }
    size_t scale = scale_for_case(bc->name);
    bc->fn(quick ? 1U : (iters / 4U + 1U));
    double samples[BENCH_RUNS];
    for (int r = 0; r < BENCH_RUNS; ++r) {
        uint64_t t0 = now_ns();
        bc->fn(iters);
        uint64_t t1 = now_ns();
        samples[r] = (double)(t1 - t0) / (double)(iters * scale);
    }
    qsort(samples, BENCH_RUNS, sizeof(double), cmp_double);
    printf("BENCH %s median_ns=%.3f gib_s=0.0000\n", bc->name, samples[BENCH_RUNS / 2]);
}

int main(int argc, char **argv) {
    int quick = (argc > 1 && strcmp(argv[1], "--quick") == 0);
    init_bench_env();
    static const BenchCase2D cases[] = {
        {"sched_pick_next_1t", 200000U, bench_pick_1t},
        {"sched_pick_next_4t", 100000U, bench_pick_4t},
        {"sched_pick_next_16t", 30000U, bench_pick_16t},
        {"ksched_yield_rr_4t", 200000U, bench_yield_rr_4t},
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        run_case(&cases[i], quick);
    }
    return 0;
}