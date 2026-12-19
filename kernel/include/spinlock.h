#ifndef FT_KERNEL_SPINLOCK_H
#define FT_KERNEL_SPINLOCK_H

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

typedef struct SpinlockHalOps {
    uint64_t (*irq_save_disable)(void *ctx);
    void (*irq_restore)(void *ctx, uint64_t flags);
    void (*cpu_relax)(void *ctx);
    void *ctx;
} SpinlockHalOps;

typedef struct __attribute__((aligned(64))) TicketSpinlock {
    _Atomic uint32_t next;
    _Atomic uint32_t serving;
} TicketSpinlock;

_Static_assert(_Alignof(TicketSpinlock) == 64U, "TicketSpinlock must be 64-byte aligned");
_Static_assert((sizeof(TicketSpinlock) % 64U) == 0U,
               "TicketSpinlock size must be multiple of 64 bytes");

void spinlock_set_hal(const SpinlockHalOps *ops);
void spinlock_init(TicketSpinlock *lock);
void spinlock_lock(TicketSpinlock *lock);
bool spinlock_trylock(TicketSpinlock *lock);
void spinlock_unlock(TicketSpinlock *lock);
uint64_t spinlock_lock_irqsave(TicketSpinlock *lock);
void spinlock_unlock_irqrestore(TicketSpinlock *lock, uint64_t flags);

#endif /* FT_KERNEL_SPINLOCK_H */
