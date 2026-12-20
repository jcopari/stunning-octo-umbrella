#include "arch_init.h"
#include "cpu_local.h"
#include "desc_tables.h"
#include "hal_apic.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stdint.h>

static _Atomic uint32_t g_cpu_apic_ids[KERNEL_MAX_CPUS];
static _Atomic uint64_t g_online_mask = UINT64_C(0);
static _Atomic bool g_pat_ok[KERNEL_MAX_CPUS];
static _Atomic bool g_fpu_ok[KERNEL_MAX_CPUS];

void arch_smp_record_online(uint32_t cpu_id, uint32_t apic_id, bool pat_ok) {
    if (cpu_id >= KERNEL_MAX_CPUS) {
        return;
    }
    atomic_store_explicit(&g_cpu_apic_ids[cpu_id], apic_id, memory_order_release);
    atomic_store_explicit(&g_pat_ok[cpu_id], pat_ok, memory_order_release);
    if (cpu_id < 64U) {
        (void)atomic_fetch_or_explicit(&g_online_mask, UINT64_C(1) << cpu_id, memory_order_release);
    }
}

void arch_smp_record_fpu(uint32_t cpu_id, bool fpu_ok) {
    if (cpu_id >= KERNEL_MAX_CPUS) {
        return;
    }
    atomic_store_explicit(&g_fpu_ok[cpu_id], fpu_ok, memory_order_release);
}

uint32_t arch_smp_apic_id_for_cpu(uint32_t cpu_id) {
    if (cpu_id >= KERNEL_MAX_CPUS) {
        return 0U;
    }
    return atomic_load_explicit(&g_cpu_apic_ids[cpu_id], memory_order_acquire);
}

uint64_t arch_smp_online_mask(void) {
    return atomic_load_explicit(&g_online_mask, memory_order_acquire);
}

bool arch_smp_all_pat_ok(void) {
    uint32_t online = hal_smp_online_count();
    if (online == 0U || online > KERNEL_MAX_CPUS) {
        return false;
    }
    for (uint32_t i = 0U; i < online; ++i) {
        if (!atomic_load_explicit(&g_pat_ok[i], memory_order_acquire)) {
            return false;
        }
    }
    return true;
}

bool arch_smp_all_fpu_ok(void) {
    uint32_t online = hal_smp_online_count();
    if (online == 0U || online > KERNEL_MAX_CPUS) {
        return false;
    }
    for (uint32_t i = 0U; i < online; ++i) {
        if (!atomic_load_explicit(&g_fpu_ok[i], memory_order_acquire)) {
            return false;
        }
    }
    return true;
}

bool arch_smp_stack_bounds(uint64_t rbp, uint64_t *min_out, uint64_t *max_out) {
    if (min_out == NULL || max_out == NULL) {
        return false;
    }
    CpuLocal *cpu = hal_cpu_local_get();
    if (cpu == NULL) {
        return false;
    }
    if (rbp >= cpu->kernel_stack_base && rbp < cpu->kernel_stack_top) {
        *min_out = cpu->kernel_stack_base;
        *max_out = cpu->kernel_stack_top;
        return true;
    }
    static const uint8_t ists[2] = {TSS_IST_DF, TSS_IST_NMI};
    for (uint32_t i = 0U; i < 2U; ++i) {
        uint64_t bot = UINT64_C(0);
        uint64_t top = UINT64_C(0);
        if (arch_ist_bounds_for_cpu(cpu->cpu_id, ists[i], &bot, &top) && rbp >= bot && rbp < top) {
            *min_out = bot;
            *max_out = top;
            return true;
        }
    }
    /* Fora da stack do kernel e IST1/IST2: aborta unwind com 0 frames. */
    *min_out = UINT64_C(1);
    *max_out = UINT64_C(1);
    return true;
}
