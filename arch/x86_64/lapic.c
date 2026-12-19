#include "arch_halt.h"
#include "arch_init.h"
#include "hal_apic.h"

#include <stdbool.h>
#include <stdint.h>

#define LAPIC_MSR_ENABLE (UINT64_C(1) << 11U)
#define LAPIC_REG_ID UINT32_C(0x020)
#define LAPIC_REG_TPR UINT32_C(0x080)
#define LAPIC_REG_EOI UINT32_C(0x0B0)
#define LAPIC_REG_SVR UINT32_C(0x0F0)
#define LAPIC_REG_ESR UINT32_C(0x280)
#define LAPIC_REG_ICR_LO UINT32_C(0x300)
#define LAPIC_REG_ICR_HI UINT32_C(0x310)

#define LAPIC_SVR_ENABLE UINT32_C(0x100)
#define LAPIC_ICR_PENDING (UINT32_C(1) << 12U)
#define LAPIC_ICR_FIXED_ASSERT UINT32_C(0x00004000)
#define LAPIC_ICR_INIT_ASSERT UINT32_C(0x00004500)
#define LAPIC_ICR_SIPI_BASE UINT32_C(0x00004600)
#define LAPIC_ICR_WAIT_GUARD UINT32_C(1000000)

static volatile uint32_t *g_lapic_mmio = NULL;

uint32_t arch_lapic_read(uint32_t reg) {
    if (g_lapic_mmio == NULL) {
        return 0U;
    }
    return g_lapic_mmio[reg >> 2U];
}

void arch_lapic_write(uint32_t reg, uint32_t val) {
    if (g_lapic_mmio == NULL) {
        return;
    }
    g_lapic_mmio[reg >> 2U] = val;
}

static void lapic_enable_msr(void) {
    uint64_t apic_base = arch_rdmsr(ARCH_MSR_IA32_APIC_BASE);
    if ((apic_base & LAPIC_MSR_ENABLE) == UINT64_C(0)) {
        arch_wrmsr(ARCH_MSR_IA32_APIC_BASE, apic_base | LAPIC_MSR_ENABLE);
    }
}

static void lapic_wait_icr_idle(void) {
    uint32_t guard = LAPIC_ICR_WAIT_GUARD;
    while (((arch_lapic_read(LAPIC_REG_ICR_LO) & LAPIC_ICR_PENDING) != 0U) && guard > 0U) {
        arch_pause();
        guard--;
    }
}

bool hal_lapic_init_bsp(uint64_t lapic_phys) {
    if (lapic_phys == UINT64_C(0)) {
        return false;
    }
    void *mapped = arch_early_mmu_map_mmio(lapic_phys);
    if (mapped == NULL) {
        return false;
    }
    g_lapic_mmio = (volatile uint32_t *)mapped;
    lapic_enable_msr();
    arch_lapic_write(LAPIC_REG_TPR, 0U);
    arch_lapic_write(LAPIC_REG_SVR, LAPIC_SVR_ENABLE | IRQ_VEC_APIC_SPURIOUS);
    return true;
}

void hal_lapic_init_ap(void) {
    lapic_enable_msr();
    arch_lapic_write(LAPIC_REG_TPR, 0U);
    arch_lapic_write(LAPIC_REG_SVR, LAPIC_SVR_ENABLE | IRQ_VEC_APIC_SPURIOUS);
}

uint32_t hal_lapic_id(void) {
    return arch_lapic_read(LAPIC_REG_ID) >> 24U;
}

void hal_lapic_eoi(void) {
    arch_lapic_write(LAPIC_REG_EOI, 0U);
}

void hal_lapic_send_init(uint32_t apic_id) {
    if (g_lapic_mmio == NULL) {
        return;
    }
    arch_lapic_write(LAPIC_REG_ESR, 0U);
    lapic_wait_icr_idle();
    arch_lapic_write(LAPIC_REG_ICR_HI, apic_id << 24U);
    arch_lapic_write(LAPIC_REG_ICR_LO, LAPIC_ICR_INIT_ASSERT);
    lapic_wait_icr_idle();
}

void hal_lapic_send_sipi(uint32_t apic_id, uint8_t vector_page) {
    if (g_lapic_mmio == NULL) {
        return;
    }
    arch_lapic_write(LAPIC_REG_ESR, 0U);
    lapic_wait_icr_idle();
    arch_lapic_write(LAPIC_REG_ICR_HI, apic_id << 24U);
    arch_lapic_write(LAPIC_REG_ICR_LO, LAPIC_ICR_SIPI_BASE | (uint32_t)vector_page);
    lapic_wait_icr_idle();
}

void hal_lapic_send_ipi(uint32_t apic_id, uint8_t vector) {
    if (g_lapic_mmio == NULL) {
        return;
    }
    arch_lapic_write(LAPIC_REG_ESR, 0U);
    lapic_wait_icr_idle();
    arch_lapic_write(LAPIC_REG_ICR_HI, apic_id << 24U);
    arch_lapic_write(LAPIC_REG_ICR_LO, LAPIC_ICR_FIXED_ASSERT | (uint32_t)vector);
    lapic_wait_icr_idle();
}
