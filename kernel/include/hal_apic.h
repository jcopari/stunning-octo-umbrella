#ifndef FT_KERNEL_HAL_APIC_H
#define FT_KERNEL_HAL_APIC_H

#include <stdbool.h>
#include <stdint.h>

#include "cpu_local.h"

#define IRQ_VEC_APIC_TIMER 0x20U
#define IRQ_VEC_TLB_SHOOTDOWN 0xFEU
#define IRQ_VEC_APIC_SPURIOUS 0xFFU

void hal_pic_mask_all(void);
bool hal_lapic_init_bsp(uint64_t lapic_phys);
void hal_lapic_init_ap(void);
uint32_t hal_lapic_id(void);
void hal_lapic_eoi(void);
void hal_lapic_send_init(uint32_t apic_id);
void hal_lapic_send_sipi(uint32_t apic_id, uint8_t vector_page);
void hal_lapic_send_ipi(uint32_t apic_id, uint8_t vector);
bool hal_apic_timer_init_bsp(uint32_t hz);
void hal_apic_timer_init_ap(void);
CpuLocal *hal_cpu_local_get(void);
uint32_t hal_smp_online_count(void);

#endif /* FT_KERNEL_HAL_APIC_H */
