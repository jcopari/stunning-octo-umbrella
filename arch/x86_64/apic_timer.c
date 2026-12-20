#include "arch_halt.h"
#include "arch_init.h"
#include "cpu_local.h"
#include "hal_apic.h"

#include <stdbool.h>
#include <stdint.h>

#define PIT_PORT_CH2 UINT16_C(0x42)
#define PIT_PORT_MODE UINT16_C(0x43)
#define PIT_PORT_CTRL_B UINT16_C(0x61)

#define PIT_FREQ_HZ UINT64_C(1193182)
#define PIT_MAX_CHUNK_US UINT32_C(50000)
#define PIT_MODE_CH2_ONESHOT UINT8_C(0xB0)
#define PIT_CTRL_GATE2 0x01U
#define PIT_CTRL_SPKR 0x02U
#define PIT_CTRL_OUT2 0x20U
#define PIT_POLL_GUARD UINT32_C(10000000)

#define LAPIC_REG_LVT_TIMER UINT32_C(0x320)
#define LAPIC_REG_TIMER_INIT UINT32_C(0x380)
#define LAPIC_REG_TIMER_CUR UINT32_C(0x390)
#define LAPIC_REG_TIMER_DIV UINT32_C(0x3E0)

#define LAPIC_TIMER_DIV_16 UINT32_C(0x03)
#define LAPIC_LVT_MASKED (UINT32_C(1) << 16U)
#define LAPIC_LVT_PERIODIC (UINT32_C(1) << 17U)
#define APIC_CALIB_WINDOW_US UINT32_C(10000)

static uint32_t g_timer_init_count = 0U;

static void pit_wait_chunk(uint32_t chunk_us) {
    uint64_t ticks64 = ((uint64_t)chunk_us * PIT_FREQ_HZ) / UINT64_C(1000000);
    uint32_t ticks = (ticks64 == UINT64_C(0)) ? 1U : (uint32_t)ticks64;
    uint32_t raw_ctrl = (uint32_t)arch_inb(PIT_PORT_CTRL_B);
    uint8_t ctrl = (uint8_t)(raw_ctrl & ~(PIT_CTRL_GATE2 | PIT_CTRL_SPKR));

    arch_outb(PIT_PORT_CTRL_B, ctrl);
    arch_outb(PIT_PORT_MODE, PIT_MODE_CH2_ONESHOT);
    arch_outb(PIT_PORT_CH2, (uint8_t)(ticks & 0xFFU));
    arch_outb(PIT_PORT_CH2, (uint8_t)((ticks >> 8U) & 0xFFU));
    arch_outb(PIT_PORT_CTRL_B, (uint8_t)((uint32_t)ctrl | PIT_CTRL_GATE2));

    uint32_t guard = PIT_POLL_GUARD;
    while ((((uint32_t)arch_inb(PIT_PORT_CTRL_B) & PIT_CTRL_OUT2) == 0U) && guard > 0U) {
        arch_pause();
        guard--;
    }
    arch_outb(PIT_PORT_CTRL_B, ctrl);
}

void arch_pit_delay_us(uint32_t us) {
    uint32_t remaining = us;
    while (remaining > 0U) {
        uint32_t chunk = (remaining > PIT_MAX_CHUNK_US) ? PIT_MAX_CHUNK_US : remaining;
        pit_wait_chunk(chunk);
        remaining -= chunk;
    }
}

bool hal_apic_timer_init_bsp(uint32_t hz) {
    if (hz == 0U) {
        return false;
    }
    arch_lapic_write(LAPIC_REG_TIMER_DIV, LAPIC_TIMER_DIV_16);
    arch_lapic_write(LAPIC_REG_LVT_TIMER, LAPIC_LVT_MASKED | IRQ_VEC_APIC_TIMER);
    arch_lapic_write(LAPIC_REG_TIMER_INIT, UINT32_MAX);

    arch_pit_delay_us(APIC_CALIB_WINDOW_US);

    uint32_t cur = arch_lapic_read(LAPIC_REG_TIMER_CUR);
    arch_lapic_write(LAPIC_REG_LVT_TIMER, LAPIC_LVT_MASKED | IRQ_VEC_APIC_TIMER);

    uint32_t ticks_10ms = UINT32_MAX - cur;
    if (ticks_10ms == 0U) {
        return false;
    }
    uint64_t scaled = ((uint64_t)ticks_10ms * UINT64_C(100)) / (uint64_t)hz;
    if (scaled == UINT64_C(0)) {
        scaled = UINT64_C(1);
    } else if (scaled > (uint64_t)UINT32_MAX) {
        scaled = (uint64_t)UINT32_MAX;
    }
    g_timer_init_count = (uint32_t)scaled;
    hal_apic_timer_init_ap();
    return true;
}

void hal_apic_timer_init_ap(void) {
    if (g_timer_init_count == 0U) {
        return;
    }
    arch_lapic_write(LAPIC_REG_TIMER_DIV, LAPIC_TIMER_DIV_16);
    arch_lapic_write(LAPIC_REG_LVT_TIMER, LAPIC_LVT_PERIODIC | IRQ_VEC_APIC_TIMER);
    arch_lapic_write(LAPIC_REG_TIMER_INIT, g_timer_init_count);
}

void arch_apic_timer_irq_handler(void) {
    CpuLocal *cpu = hal_cpu_local_get();
    if (cpu != NULL) {
        (void)__atomic_add_fetch(&cpu->tick_count, UINT64_C(1), __ATOMIC_RELAXED);
    }
    hal_lapic_eoi();
    arch_sched_on_timer_tick(cpu);
}
