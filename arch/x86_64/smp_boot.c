#include "acpi_madt.h"
#include "arch_halt.h"
#include "arch_init.h"
#include "boot_info.h"
#include "cpu_local.h"
#include "desc_tables.h"
#include "hal_apic.h"
#include "kprintf.h"

#include <stdatomic.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define AP_STACK_SIZE 16384U
#define AP_MAILBOX_OFFSET UINT64_C(0x0F00)
#define AP_GDT_OFFSET UINT64_C(0x0F30)
#define AP_TIMER_HZ 100U
#define AP_SIPI_DELAY_US 10000U
#define PTE_PRESENT_RX UINT64_C(1)
#define PTE_ADDR_MASK UINT64_C(0x000FFFFFFFFFF000)

typedef struct __attribute__((packed)) {
    uint64_t cr3_phys, stack_top, entry64, cpu_id;
    uint16_t gdtr_limit;
    uint32_t gdtr_base;
    uint16_t pad0;
    uint32_t far32_off;
    uint16_t far32_sel, pad1;
    uint64_t gdt[4];
    uint32_t far64_off;
    uint16_t far64_sel, pad2;
} ApMailbox;

_Static_assert(offsetof(ApMailbox, cr3_phys) == 0x00U, "mailbox cr3_phys offset");
_Static_assert(offsetof(ApMailbox, stack_top) == 0x08U, "mailbox stack_top offset");
_Static_assert(offsetof(ApMailbox, entry64) == 0x10U, "mailbox entry64 offset");
_Static_assert(offsetof(ApMailbox, cpu_id) == 0x18U, "mailbox cpu_id offset");
_Static_assert(offsetof(ApMailbox, gdtr_limit) == 0x20U, "mailbox gdtr offset");
_Static_assert(offsetof(ApMailbox, far32_off) == 0x28U, "mailbox far32 offset");
_Static_assert(offsetof(ApMailbox, gdt) == 0x30U, "mailbox gdt offset");
_Static_assert(offsetof(ApMailbox, far64_off) == 0x50U, "mailbox far64 offset");

extern const uint8_t ap_trampoline_start[];
extern const uint8_t ap_trampoline_end[];
extern const uint8_t ap_pm32[];
extern const uint8_t ap_lm64[];
extern uint8_t stack_bottom[];
extern uint8_t stack_top[];

static CpuLocal g_cpu_locals[KERNEL_MAX_CPUS];
static uint8_t g_ap_stacks[KERNEL_MAX_CPUS][AP_STACK_SIZE] __attribute__((aligned(16)));
static _Atomic uint32_t g_online_cpus = 0U;
static _Atomic uint32_t g_ap_ack = 0U;
static bool g_gs_ready = false;
static bool g_timer_ready = false;
static uint32_t g_madt_cpu_count = 0U;
static uint64_t g_observed_gs[KERNEL_MAX_CPUS];
static uint64_t g_observed_cid[KERNEL_MAX_CPUS];

CpuLocal *hal_cpu_local_get(void) {
    if (!g_gs_ready) {
        return NULL;
    }
    CpuLocal *self = NULL;
    __asm__ volatile("mov %%gs:0, %0" : "=r"(self));
    return self;
}

uint32_t hal_smp_online_count(void) {
    return atomic_load_explicit(&g_online_cpus, memory_order_acquire);
}

uint32_t arch_smp_madt_cpu_count(void) {
    return g_madt_cpu_count;
}

bool arch_smp_timer_ready(void) {
    return g_timer_ready;
}

static void init_cpu_local_slot(uint32_t cpu_id, uint32_t lapic_id, uint64_t stk_base,
                                uint64_t stk_top) {
    CpuLocal *cpu = &g_cpu_locals[cpu_id];
    *cpu = (CpuLocal){
        .self = cpu,
        .cpu_id = cpu_id,
        .lapic_id = lapic_id,
        .tss = arch_tss_for_cpu(cpu_id),
        .kernel_stack_base = stk_base,
        .kernel_stack_top = stk_top,
        .online = 1U,
    };
    arch_wrmsr(ARCH_MSR_IA32_GS_BASE, (uint64_t)(uintptr_t)cpu);
}

static void record_cpu_gs(uint32_t cpu_id) {
    CpuLocal *cur = hal_cpu_local_get();
    g_observed_gs[cpu_id] = arch_rdmsr(ARCH_MSR_IA32_GS_BASE);
    g_observed_cid[cpu_id] = (cur != NULL) ? (uint64_t)cur->cpu_id : UINT64_MAX;
}

static bool poll_ap_ack(uint32_t polls, uint32_t step_us) {
    for (uint32_t i = 0U; i < polls; ++i) {
        if (atomic_load_explicit(&g_ap_ack, memory_order_acquire) != 0U) {
            return true;
        }
        arch_pit_delay_us(step_us);
    }
    return atomic_load_explicit(&g_ap_ack, memory_order_acquire) != 0U;
}

static void fill_trampoline_mailbox(volatile ApMailbox *mb, uint64_t tramp_phys, uint64_t cr3) {
    uintptr_t start = (uintptr_t)ap_trampoline_start;
    mb->cr3_phys = cr3;
    mb->entry64 = (uint64_t)(uintptr_t)&arch_ap_entry;
    mb->gdtr_limit = 31U;
    mb->gdtr_base = (uint32_t)(tramp_phys + AP_GDT_OFFSET);
    mb->far32_off = (uint32_t)(tramp_phys + ((uintptr_t)ap_pm32 - start));
    mb->far32_sel = 0x08U;
    mb->gdt[0] = UINT64_C(0);
    mb->gdt[1] = UINT64_C(0x00CF9A000000FFFF);
    mb->gdt[2] = UINT64_C(0x00CF92000000FFFF);
    mb->gdt[3] = UINT64_C(0x00AF9A000000FFFF);
    mb->far64_off = (uint32_t)(tramp_phys + ((uintptr_t)ap_lm64 - start));
    mb->far64_sel = 0x18U;
}

static bool prepare_trampoline(uint64_t tramp_phys, volatile ApMailbox **out_mb) {
    uint64_t cr3_phys = arch_read_cr3() & PTE_ADDR_MASK;
    uintptr_t len = (uintptr_t)ap_trampoline_end - (uintptr_t)ap_trampoline_start;
    if ((cr3_phys >> 32U) != UINT64_C(0) || len == 0U || len > AP_MAILBOX_OFFSET) {
        return false;
    }
    uint64_t tramp_va = arch_early_mmu_hhdm_offset() + tramp_phys;
    /* Invariante: pagina fisica do trampoline esta mapeada no HHDM. */
    uint8_t *dst = (uint8_t *)(uintptr_t)tramp_va; // NOLINT(performance-no-int-to-ptr)
    for (size_t i = 0U; i < len; ++i) {
        dst[i] = ap_trampoline_start[i];
    }
    /* Invariante: mailbox fica em tramp_va + 0x0F00. */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    volatile ApMailbox *mb = (volatile ApMailbox *)(uintptr_t)(tramp_va + AP_MAILBOX_OFFSET);
    fill_trampoline_mailbox(mb, tramp_phys, cr3_phys);
    *out_mb = mb;
    return arch_early_mmu_map_4k(tramp_phys, tramp_phys, PTE_PRESENT_RX);
}

static bool boot_single_ap(volatile ApMailbox *mb, uint64_t tramp_phys, uint32_t cpu_id,
                           uint32_t apic_id) {
    mb->stack_top = (uint64_t)(uintptr_t)(g_ap_stacks[cpu_id] + AP_STACK_SIZE);
    mb->cpu_id = (uint64_t)cpu_id;
    atomic_store_explicit(&g_ap_ack, 0U, memory_order_release);
    atomic_thread_fence(memory_order_seq_cst);

    hal_lapic_send_init(apic_id);
    arch_pit_delay_us(AP_SIPI_DELAY_US);

    uint8_t vector_page = (uint8_t)(tramp_phys >> 12U);
    hal_lapic_send_sipi(apic_id, vector_page);
    if (poll_ap_ack(20U, 10U)) {
        return true;
    }
    hal_lapic_send_sipi(apic_id, vector_page);
    return poll_ap_ack(100U, 1000U);
}

static bool boot_all_aps(const BootInfo *info, const AcpiMadtInfo *madt, uint32_t bsp_apic_id) {
    uint64_t tramp_phys = UINT64_C(0);
    if (!smp_select_trampoline_page(&info->mmap, SMP_TRAMPOLINE_DEFAULT_PHYS, &tramp_phys)) {
        return false;
    }
    volatile ApMailbox *mb = NULL;
    if (!prepare_trampoline(tramp_phys, &mb)) {
        return false;
    }
    bool all_ok = true;
    uint32_t next_cpu_id = 1U;
    for (uint32_t i = 0U; i < madt->cpu_count; ++i) {
        uint32_t apic_id = madt->cpus[i].apic_id;
        if (apic_id == bsp_apic_id) {
            continue;
        }
        if (next_cpu_id >= KERNEL_MAX_CPUS) {
            all_ok = false;
            break;
        }
        if (!boot_single_ap(mb, tramp_phys, next_cpu_id, apic_id)) {
            all_ok = false;
            break;
        }
        next_cpu_id++;
    }
    arch_early_mmu_unmap_4k(tramp_phys);
    return all_ok;
}

void arch_ap_entry(uint64_t cpu_id) {
    if (cpu_id >= KERNEL_MAX_CPUS) {
        arch_halt_forever();
    }
    uint32_t cid = (uint32_t)cpu_id;
    arch_gdt_init_cpu(cid);
    arch_idt_load_cpu();
    hal_lapic_init_ap();

    uint64_t stk_base = (uint64_t)(uintptr_t)g_ap_stacks[cid];
    init_cpu_local_slot(cid, hal_lapic_id(), stk_base, stk_base + AP_STACK_SIZE);
    record_cpu_gs(cid);

    hal_apic_timer_init_ap();
    atomic_fetch_add_explicit(&g_online_cpus, 1U, memory_order_release);
    atomic_store_explicit(&g_ap_ack, 1U, memory_order_release);

    arch_sti();
    for (;;) {
        __asm__ volatile("hlt");
    }
}

static void map_madt_ioapics(const AcpiMadtInfo *madt) {
    for (uint32_t i = 0U; i < madt->ioapic_count; ++i) {
        (void)arch_early_mmu_map_mmio((uint64_t)madt->ioapics[i].mmio_phys);
    }
}

static void init_bsp_cpu_local(uint32_t bsp_apic_id) {
    init_cpu_local_slot(0U, bsp_apic_id, (uint64_t)(uintptr_t)stack_bottom,
                        (uint64_t)(uintptr_t)stack_top);
    g_gs_ready = true;
    record_cpu_gs(0U);
    atomic_store_explicit(&g_online_cpus, 1U, memory_order_release);
}

bool arch_smp_init(const BootInfo *info) {
    if (info == NULL) {
        return false;
    }
    arch_early_mmu_init(info->hhdm_offset);
    hal_pic_mask_all();
    AcpiMadtInfo madt;
    if (acpi_parse_madt(info->rsdp_phys, arch_early_mmu_acpi_map, NULL, &madt) != ACPI_OK ||
        madt.cpu_count == 0U || !hal_lapic_init_bsp(madt.lapic_phys)) {
        return false;
    }
    g_madt_cpu_count = madt.cpu_count;
    map_madt_ioapics(&madt);
    uint32_t bsp_apic_id = hal_lapic_id();
    init_bsp_cpu_local(bsp_apic_id);
    g_timer_ready = hal_apic_timer_init_bsp(AP_TIMER_HZ);
    bool aps_ok = ((madt.cpu_count <= 1U) || boot_all_aps(info, &madt, bsp_apic_id)) != 0;
    kprintf("ft_kernel: SMP ready (madt_cpus=%u online_cpus=%u)\n", g_madt_cpu_count,
            hal_smp_online_count());
    return (g_timer_ready && aps_ok) != 0;
}

bool arch_smp_verify_gs_distinct(void) {
    uint32_t online = hal_smp_online_count();
    if (g_madt_cpu_count == 0U || online != g_madt_cpu_count || online > KERNEL_MAX_CPUS) {
        return false;
    }
    for (uint32_t i = 0U; i < online; ++i) {
        if (g_observed_gs[i] == UINT64_C(0) || g_observed_cid[i] != (uint64_t)i) {
            return false;
        }
        for (uint32_t j = i + 1U; j < online; ++j) {
            if (g_observed_gs[i] == g_observed_gs[j]) {
                return false;
            }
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
    return false;
}
