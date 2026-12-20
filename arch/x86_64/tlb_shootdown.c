#include "arch_halt.h"
#include "arch_init.h"
#include "cpu_local.h"
#include "hal_apic.h"
#include "kpanic.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

#define TLB_SD_WAIT_GUARD UINT32_C(100000000)

_Static_assert(KERNEL_MAX_CPUS <= 64U, "target_mask is 64-bit");

static _Atomic uint32_t g_sd_lock __attribute__((aligned(64))) = 0U;
static _Atomic uint64_t g_sd_pending_mask __attribute__((aligned(64))) = UINT64_C(0);
static _Atomic uint64_t g_sd_virt __attribute__((aligned(64))) = UINT64_C(0);
static _Atomic uint64_t g_sd_gen __attribute__((aligned(64))) = UINT64_C(0);
static _Atomic uint64_t g_sd_ack_gen[KERNEL_MAX_CPUS] __attribute__((aligned(64)));
static uint64_t g_last_acks[KERNEL_MAX_CPUS];

static void poll_shootdown_irqoff(void) {
    uint64_t gen = atomic_load_explicit(&g_sd_gen, memory_order_acquire);
    CpuLocal *cpu = hal_cpu_local_get();
    if (gen == UINT64_C(0) || cpu == NULL || cpu->cpu_id >= KERNEL_MAX_CPUS) {
        return;
    }
    uint32_t cid = cpu->cpu_id;
    if (atomic_load_explicit(&g_sd_ack_gen[cid], memory_order_relaxed) >= gen) {
        return;
    }
    uint64_t bit = UINT64_C(1) << cid;
    if ((atomic_load_explicit(&g_sd_pending_mask, memory_order_acquire) & bit) == UINT64_C(0)) {
        return;
    }
    uint64_t virt = atomic_load_explicit(&g_sd_virt, memory_order_acquire);
    if (atomic_load_explicit(&g_sd_gen, memory_order_acquire) != gen) {
        return;
    }
    arch_invlpg(virt);
    atomic_store_explicit(&g_sd_ack_gen[cid], gen, memory_order_release);
}

void arch_tlb_shootdown_poll(void) {
    uint64_t rflags = arch_read_rflags();
    arch_cli();
    poll_shootdown_irqoff();
    if ((rflags & ARCH_RFLAGS_IF) != UINT64_C(0)) {
        arch_sti();
    }
}

void arch_tlb_shootdown_irq_handler(void) {
    arch_tlb_shootdown_poll();
    hal_lapic_eoi();
}

uint64_t arch_tlb_shootdown_last_acks(void) {
    CpuLocal *self = hal_cpu_local_get();
    if (self == NULL || self->cpu_id >= KERNEL_MAX_CPUS) {
        return UINT64_C(0);
    }
    return g_last_acks[self->cpu_id];
}

static void acquire_sd_lock(void) {
    while (atomic_exchange_explicit(&g_sd_lock, 1U, memory_order_acquire) != 0U) {
        /* Evita deadlock se outro core detem o lock aguardando ack deste core com IF=0. */
        arch_tlb_shootdown_poll();
        arch_pause();
    }
}

static void send_shootdown_ipis(uint64_t target_mask) {
    uint64_t remaining = target_mask;
    while (remaining != UINT64_C(0)) {
        uint32_t cid = (uint32_t)__builtin_ctzll(remaining);
        hal_lapic_send_ipi(arch_smp_apic_id_for_cpu(cid), (uint8_t)IRQ_VEC_TLB_SHOOTDOWN);
        remaining &= remaining - UINT64_C(1);
    }
}

static uint64_t poll_remaining_acks(uint64_t waiting, uint64_t gen, uint64_t *acked) {
    uint64_t scan = waiting;
    while (scan != UINT64_C(0)) {
        uint32_t cid = (uint32_t)__builtin_ctzll(scan);
        if (cid < KERNEL_MAX_CPUS &&
            atomic_load_explicit(&g_sd_ack_gen[cid], memory_order_acquire) >= gen) {
            waiting &= ~(UINT64_C(1) << cid);
            (*acked)++;
        }
        scan &= scan - UINT64_C(1);
    }
    return waiting;
}

static uint64_t wait_shootdown_acks(uint64_t target_mask, uint64_t gen) {
    uint64_t waiting = target_mask;
    uint64_t acked = UINT64_C(0);
    uint32_t guard = TLB_SD_WAIT_GUARD;
    while (waiting != UINT64_C(0) && guard > 0U) {
        waiting = poll_remaining_acks(waiting, gen, &acked);
        if (waiting != UINT64_C(0)) {
            arch_pause();
            guard--;
        }
    }
    if (waiting != UINT64_C(0)) {
        kpanic("tlb_shootdown: timeout waiting for AP acks");
    }
    return acked;
}

void arch_tlb_shootdown(void *ctx, uint64_t aspace_id, uint64_t active_cpu_mask,
                        uint64_t virt_addr) {
    (void)ctx;
    (void)aspace_id;
    arch_invlpg(virt_addr);
    CpuLocal *self = hal_cpu_local_get();
    if (self == NULL || self->cpu_id >= KERNEL_MAX_CPUS) {
        return;
    }
    uint64_t target_mask =
        active_cpu_mask & arch_smp_online_mask() & ~(UINT64_C(1) << self->cpu_id);
    if (target_mask == UINT64_C(0)) {
        g_last_acks[self->cpu_id] = UINT64_C(0);
        return;
    }
    acquire_sd_lock();
    uint64_t gen = atomic_load_explicit(&g_sd_gen, memory_order_relaxed) + UINT64_C(1);
    atomic_store_explicit(&g_sd_virt, virt_addr, memory_order_release);
    atomic_store_explicit(&g_sd_pending_mask, target_mask, memory_order_release);
    atomic_store_explicit(&g_sd_gen, gen, memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);
    send_shootdown_ipis(target_mask);
    uint64_t acked = wait_shootdown_acks(target_mask, gen);
    atomic_store_explicit(&g_sd_pending_mask, UINT64_C(0), memory_order_release);
    g_last_acks[self->cpu_id] = acked;
    atomic_store_explicit(&g_sd_lock, 0U, memory_order_release);
}
