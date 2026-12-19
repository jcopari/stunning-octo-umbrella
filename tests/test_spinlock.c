#define _POSIX_C_SOURCE 200809L

#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "spinlock.h"

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define STRESS_ITERS 100000U
#define FIFO_WAITERS 4U
#define IRQ_SENTINEL UINT64_C(0x200)
#define IRQ_SENTINEL_ALT UINT64_C(0x246)

_Static_assert(_Alignof(TicketSpinlock) == 64U, "TicketSpinlock alignment must be 64");
_Static_assert((sizeof(TicketSpinlock) % 64U) == 0U, "TicketSpinlock size must be multiple of 64");

typedef struct HalMockState {
    _Atomic uint64_t save_calls;
    _Atomic uint64_t restore_calls;
    _Atomic uint64_t relax_calls;
    _Atomic uint64_t last_flags;
    _Atomic bool irqs_disabled;
} HalMockState;

typedef struct RelaxCtx {
    TicketSpinlock lock;
    HalMockState *hal;
    _Atomic bool entered;
} RelaxCtx;

typedef struct StressCtx {
    TicketSpinlock lock;
    uint64_t counter;
    uint64_t mirror_a;
    uint64_t mirror_b;
    uint32_t iters;
} StressCtx;

typedef struct FifoCtx {
    TicketSpinlock lock;
    uint32_t order[FIFO_WAITERS];
    uint32_t pos;
} FifoCtx;

typedef struct FifoArg {
    FifoCtx *ctx;
    uint32_t id;
} FifoArg;

static uint64_t mock_irq_save_disable(void *ctx) {
    HalMockState *st = (HalMockState *)ctx;
    atomic_fetch_add_explicit(&st->save_calls, 1U, memory_order_relaxed);
    atomic_store_explicit(&st->irqs_disabled, true, memory_order_relaxed);
    return IRQ_SENTINEL;
}

static void mock_irq_restore(void *ctx, uint64_t flags) {
    HalMockState *st = (HalMockState *)ctx;
    atomic_fetch_add_explicit(&st->restore_calls, 1U, memory_order_relaxed);
    atomic_store_explicit(&st->last_flags, flags, memory_order_relaxed);
    atomic_store_explicit(&st->irqs_disabled, false, memory_order_relaxed);
}

static void mock_cpu_relax(void *ctx) {
    HalMockState *st = (HalMockState *)ctx;
    atomic_fetch_add_explicit(&st->relax_calls, 1U, memory_order_relaxed);
    sched_yield();
}

static void test_layout(void) {
    TicketSpinlock locks[2];
    uintptr_t a = (uintptr_t)&locks[0];
    uintptr_t b = (uintptr_t)&locks[1];
    CHECK(_Alignof(TicketSpinlock) == 64U);
    CHECK((sizeof(TicketSpinlock) % 64U) == 0U);
    CHECK((a % 64U) == 0U);
    CHECK((b % 64U) == 0U);
    CHECK((b - a) >= 64U);
}

static void test_init_and_trylock(void) {
    TicketSpinlock lock;
    spinlock_init(&lock);
    CHECK(atomic_load_explicit(&lock.next, memory_order_relaxed) == 0U);
    CHECK(atomic_load_explicit(&lock.serving, memory_order_relaxed) == 0U);

    CHECK(spinlock_trylock(&lock));
    CHECK(atomic_load_explicit(&lock.next, memory_order_relaxed) == 1U);
    CHECK(!spinlock_trylock(&lock));
    CHECK(atomic_load_explicit(&lock.next, memory_order_relaxed) == 1U);

    spinlock_unlock(&lock);
    CHECK(atomic_load_explicit(&lock.serving, memory_order_relaxed) == 1U);
    CHECK(spinlock_trylock(&lock));
    spinlock_unlock(&lock);
    CHECK(atomic_load_explicit(&lock.next, memory_order_relaxed) == 2U);
    CHECK(atomic_load_explicit(&lock.serving, memory_order_relaxed) == 2U);
}

static void test_hal_irq_hooks(void) {
    HalMockState st = {0};
    SpinlockHalOps ops = {
        .irq_save_disable = mock_irq_save_disable,
        .irq_restore = mock_irq_restore,
        .cpu_relax = mock_cpu_relax,
        .ctx = &st,
    };
    TicketSpinlock lock;
    spinlock_set_hal(&ops);
    spinlock_init(&lock);

    uint64_t flags = spinlock_lock_irqsave(&lock);
    CHECK(flags == IRQ_SENTINEL);
    CHECK(atomic_load_explicit(&st.save_calls, memory_order_relaxed) == 1U);
    CHECK(atomic_load_explicit(&st.irqs_disabled, memory_order_relaxed));
    spinlock_unlock_irqrestore(&lock, flags);
    CHECK(atomic_load_explicit(&st.restore_calls, memory_order_relaxed) == 1U);
    CHECK(atomic_load_explicit(&st.last_flags, memory_order_relaxed) == IRQ_SENTINEL);
    CHECK(!atomic_load_explicit(&st.irqs_disabled, memory_order_relaxed));

    (void)spinlock_lock_irqsave(&lock);
    spinlock_unlock_irqrestore(&lock, IRQ_SENTINEL_ALT);
    CHECK(atomic_load_explicit(&st.last_flags, memory_order_relaxed) == IRQ_SENTINEL_ALT);
    spinlock_set_hal(NULL);
}

static void *relax_worker(void *arg) {
    RelaxCtx *ctx = (RelaxCtx *)arg;
    atomic_store_explicit(&ctx->entered, true, memory_order_release);
    spinlock_lock(&ctx->lock);
    spinlock_unlock(&ctx->lock);
    return NULL;
}

static void test_hal_relax_contention(void) {
    HalMockState st = {0};
    SpinlockHalOps ops = {
        .irq_save_disable = mock_irq_save_disable,
        .irq_restore = mock_irq_restore,
        .cpu_relax = mock_cpu_relax,
        .ctx = &st,
    };
    RelaxCtx ctx = {.hal = &st};
    pthread_t th;

    spinlock_set_hal(&ops);
    spinlock_init(&ctx.lock);
    spinlock_lock(&ctx.lock);
    CHECK(pthread_create(&th, NULL, relax_worker, &ctx) == 0);
    while (!atomic_load_explicit(&ctx.entered, memory_order_acquire)) {
        sched_yield();
    }
    while (atomic_load_explicit(&st.relax_calls, memory_order_acquire) == 0U) {
        sched_yield();
    }
    spinlock_unlock(&ctx.lock);
    CHECK(pthread_join(th, NULL) == 0);
    CHECK(atomic_load_explicit(&st.relax_calls, memory_order_relaxed) > 0U);
    spinlock_set_hal(NULL);
}

static void *stress_worker(void *arg) {
    StressCtx *ctx = (StressCtx *)arg;
    for (uint32_t i = 0U; i < ctx->iters; ++i) {
        spinlock_lock(&ctx->lock);
        ctx->counter = ctx->counter + 1U;
        ctx->mirror_a = ctx->mirror_a + 1U;
        ctx->mirror_b = ctx->mirror_b + 1U;
        CHECK(ctx->mirror_a == ctx->mirror_b);
        spinlock_unlock(&ctx->lock);
    }
    return NULL;
}

static void run_stress_case(size_t nthreads, uint32_t iters) {
    pthread_t threads[8];
    StressCtx ctx = {.iters = iters};
    CHECK(nthreads <= 8U);
    spinlock_init(&ctx.lock);

    for (size_t i = 0U; i < nthreads; ++i) {
        CHECK(pthread_create(&threads[i], NULL, stress_worker, &ctx) == 0);
    }
    for (size_t i = 0U; i < nthreads; ++i) {
        CHECK(pthread_join(threads[i], NULL) == 0);
    }
    uint64_t expected = (uint64_t)nthreads * (uint64_t)iters;
    CHECK(ctx.counter == expected);
    CHECK(ctx.mirror_a == expected);
    CHECK(ctx.mirror_b == expected);
}

static void *fifo_worker(void *arg) {
    FifoArg *fa = (FifoArg *)arg;
    spinlock_lock(&fa->ctx->lock);
    CHECK(fa->ctx->pos < FIFO_WAITERS);
    fa->ctx->order[fa->ctx->pos] = fa->id;
    fa->ctx->pos += 1U;
    spinlock_unlock(&fa->ctx->lock);
    return NULL;
}

static void test_fifo_order(void) {
    FifoCtx ctx = {0};
    FifoArg args[FIFO_WAITERS];
    pthread_t threads[FIFO_WAITERS];

    spinlock_init(&ctx.lock);
    spinlock_lock(&ctx.lock);
    for (uint32_t i = 0U; i < FIFO_WAITERS; ++i) {
        args[i].ctx = &ctx;
        args[i].id = i;
        CHECK(pthread_create(&threads[i], NULL, fifo_worker, &args[i]) == 0);
        while (atomic_load_explicit(&ctx.lock.next, memory_order_acquire) < (i + 2U)) {
            sched_yield();
        }
    }
    spinlock_unlock(&ctx.lock);
    for (uint32_t i = 0U; i < FIFO_WAITERS; ++i) {
        CHECK(pthread_join(threads[i], NULL) == 0);
    }
    CHECK(ctx.pos == FIFO_WAITERS);
    for (uint32_t i = 0U; i < FIFO_WAITERS; ++i) {
        CHECK(ctx.order[i] == i);
    }
    CHECK(atomic_load_explicit(&ctx.lock.next, memory_order_relaxed) == (FIFO_WAITERS + 1U));
    CHECK(atomic_load_explicit(&ctx.lock.serving, memory_order_relaxed) == (FIFO_WAITERS + 1U));
}

int main(void) {
    test_layout();
    test_init_and_trylock();
    test_hal_irq_hooks();
    test_hal_relax_contention();
    run_stress_case(4U, STRESS_ITERS);
    run_stress_case(8U, STRESS_ITERS);
    test_fifo_order();
    spinlock_set_hal(NULL);
    (void)printf("PASS [AC-2C.01]: test_spinlock\n");
    return 0;
}
