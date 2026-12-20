#include "spinlock.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler.h"

static const SpinlockHalOps *g_hal = NULL;

static __attribute__((noinline)) void spinlock_wait_contended(TicketSpinlock *lock,
                                                              uint32_t my_ticket) {
    const SpinlockHalOps *hal = g_hal;
    while (atomic_load_explicit(&lock->serving, memory_order_acquire) != my_ticket) {
        if (FT_LIKELY(hal != NULL && hal->cpu_relax != NULL)) {
            hal->cpu_relax(hal->ctx);
        }
    }
}

static inline void spinlock_lock_raw(TicketSpinlock *lock) {
    uint32_t my_ticket = atomic_fetch_add_explicit(&lock->next, 1U, memory_order_relaxed);
    if (FT_UNLIKELY(atomic_load_explicit(&lock->serving, memory_order_acquire) != my_ticket)) {
        spinlock_wait_contended(lock, my_ticket);
    }
}

static inline void spinlock_unlock_raw(TicketSpinlock *lock) {
    uint32_t cur = atomic_load_explicit(&lock->serving, memory_order_relaxed);
    atomic_store_explicit(&lock->serving, cur + 1U, memory_order_release);
}

void spinlock_set_hal(const SpinlockHalOps *ops) {
    g_hal = ops;
}

void spinlock_init(TicketSpinlock *lock) {
    if (FT_UNLIKELY(lock == NULL)) {
        return;
    }
    atomic_init(&lock->next, 0U);
    atomic_init(&lock->serving, 0U);
}

void spinlock_lock(TicketSpinlock *lock) {
    if (FT_UNLIKELY(lock == NULL)) {
        return;
    }
    spinlock_lock_raw(lock);
}

bool spinlock_trylock(TicketSpinlock *lock) {
    if (FT_UNLIKELY(lock == NULL)) {
        return false;
    }
    uint32_t cur = atomic_load_explicit(&lock->serving, memory_order_acquire);
    return atomic_compare_exchange_strong_explicit(&lock->next, &cur, cur + 1U,
                                                   memory_order_acquire, memory_order_relaxed);
}

void spinlock_unlock(TicketSpinlock *lock) {
    if (FT_UNLIKELY(lock == NULL)) {
        return;
    }
    spinlock_unlock_raw(lock);
}

uint64_t spinlock_lock_irqsave(TicketSpinlock *lock) {
    if (FT_UNLIKELY(lock == NULL)) {
        return 0U;
    }
    const SpinlockHalOps *hal = g_hal;
    uint64_t flags = 0U;
    if (FT_LIKELY(hal != NULL && hal->irq_save_disable != NULL)) {
        flags = hal->irq_save_disable(hal->ctx);
    }
    spinlock_lock_raw(lock);
    return flags;
}

void spinlock_unlock_irqrestore(TicketSpinlock *lock, uint64_t flags) {
    if (FT_UNLIKELY(lock == NULL)) {
        return;
    }
    spinlock_unlock_raw(lock);
    const SpinlockHalOps *hal = g_hal;
    if (FT_LIKELY(hal != NULL && hal->irq_restore != NULL)) {
        hal->irq_restore(hal->ctx, flags);
    }
}
