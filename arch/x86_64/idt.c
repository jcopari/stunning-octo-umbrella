#include "arch_halt.h"
#include "arch_init.h"
#include "desc_tables.h"
#include "hal_apic.h"
#include "kpanic.h"
#include "kprintf.h"

#include <stdbool.h>
#include <stdint.h>

#define IDT_ENTRY_COUNT 256U
#define VEC_DE 0U
#define VEC_NMI 2U
#define VEC_DF 8U
#define VEC_GP 13U
#define VEC_PF 14U

extern const uint64_t isr_stub_table[IDT_ENTRY_COUNT];

static IdtEntry g_idt[IDT_ENTRY_COUNT] __attribute__((aligned(16)));
static DescTableReg g_idtr;
static bool g_idt_loaded = false;

#ifdef KERNEL_TEST_EXIT
extern char arch_de_test_resume[];
extern void arch_trigger_de_test(void);
extern char arch_probe_guard_resume[];
extern void arch_probe_guard_read(uint64_t addr);

uint64_t arch_df_test_armed = 0U;
static volatile bool g_de_test_armed = false;
static volatile bool g_de_ok = false;
static volatile bool g_df_ist1_ok = false;
static volatile bool g_pf_guard_armed = false;
static volatile uint64_t g_pf_guard_addr = 0U;
static volatile bool g_pf_guard_ok = false;
#endif

static uint8_t ist_for_vector(uint32_t vector) {
    if (vector == VEC_NMI) {
        return TSS_IST_NMI;
    }
    if (vector == VEC_DF) {
        return TSS_IST_DF;
    }
    return 0U;
}

void arch_idt_init(void) {
    for (uint32_t vec = 0U; vec < IDT_ENTRY_COUNT; ++vec) {
        const IdtEntrySpec spec = {
            .offset = isr_stub_table[vec],
            .selector = GDT_SEL_KCODE,
            .ist = ist_for_vector(vec),
            .type = IDT_TYPE_INTERRUPT,
            .dpl = 0U,
        };
        if (desc_encode_idt(&spec, &g_idt[vec]) != DESC_OK) {
            arch_halt_forever();
        }
    }

    g_idtr.limit = (uint16_t)(sizeof(g_idt) - 1U);
    g_idtr.base = (uint64_t)(uintptr_t)g_idt;
    arch_load_idt(&g_idtr);
    g_idt_loaded = true;
}

void arch_idt_load_cpu(void) {
    arch_load_idt(&g_idtr);
}

bool arch_idt_is_loaded(void) {
    if (!g_idt_loaded) {
        return false;
    }
    DescTableReg cur;
    __asm__ volatile("sidt %0" : "=m"(cur));
    return ((cur.limit == g_idtr.limit) && (cur.base == g_idtr.base)) != 0;
}

static void handle_divide_error(TrapFrame *tf) {
#ifdef KERNEL_TEST_EXIT
    if (g_de_test_armed) {
        g_de_ok = true;
        g_de_test_armed = false;
        tf->rip = (uint64_t)(uintptr_t)arch_de_test_resume;
        return;
    }
#endif
    kprintf_emergency("#DE rip=0x%016lx cs=0x%04lx rsp=0x%016lx\n", (unsigned long)tf->rip,
                      (unsigned long)tf->cs, (unsigned long)tf->rsp);
    kpanic("exception: #DE divide error");
}

static void handle_double_fault(TrapFrame *tf) {
#ifdef KERNEL_TEST_EXIT
    if (arch_df_test_armed != 0U) {
        uint64_t bottom = 0U;
        uint64_t top = 0U;
        uint64_t frame_addr = (uint64_t)(uintptr_t)tf;
        arch_df_ist1_bounds(&bottom, &top);
        bool in_bounds = (frame_addr >= bottom) && ((frame_addr + sizeof(TrapFrame)) <= top);
        bool aligned = (frame_addr & UINT64_C(0xF)) == UINT64_C(0);
        g_df_ist1_ok = in_bounds && aligned;
        arch_df_test_armed = 0U;
        return;
    }
#endif
    kprintf_emergency("#DF err=0x%lx rip=0x%016lx rsp=0x%016lx\n", (unsigned long)tf->error_code,
                      (unsigned long)tf->rip, (unsigned long)tf->rsp);
    kpanic("exception: #DF double fault");
}

static void handle_page_fault(TrapFrame *tf) {
    uint64_t cr2 = arch_read_cr2();
#ifdef KERNEL_TEST_EXIT
    if (g_pf_guard_armed && cr2 == g_pf_guard_addr) {
        g_pf_guard_ok = true;
        g_pf_guard_armed = false;
        tf->rip = (uint64_t)(uintptr_t)arch_probe_guard_resume;
        return;
    }
#endif
    uint64_t ec = tf->error_code;
    kprintf_emergency("#PF cr2=0x%016lx rip=0x%016lx flags[P=%u W=%u U=%u R=%u I=%u]\n",
                      (unsigned long)cr2, (unsigned long)tf->rip, (unsigned)(ec & 1U),
                      (unsigned)((ec >> 1U) & 1U), (unsigned)((ec >> 2U) & 1U),
                      (unsigned)((ec >> 3U) & 1U), (unsigned)((ec >> 4U) & 1U));
    kpanic("exception: #PF page fault");
}

static void dispatch_cpu_exception(TrapFrame *tf) {
    switch (tf->vector) {
    case VEC_DE:
        handle_divide_error(tf);
        break;
    case VEC_NMI:
        kprintf_emergency("#NMI rip=0x%016lx rsp=0x%016lx\n", (unsigned long)tf->rip,
                          (unsigned long)tf->rsp);
        kpanic("exception: #NMI");
        break;
    case VEC_DF:
        handle_double_fault(tf);
        break;
    case VEC_GP:
        kprintf_emergency("#GP err=0x%lx rip=0x%016lx cs=0x%04lx rsp=0x%016lx\n",
                          (unsigned long)tf->error_code, (unsigned long)tf->rip,
                          (unsigned long)tf->cs, (unsigned long)tf->rsp);
        kpanic("exception: #GP general protection fault");
        break;
    case VEC_PF:
        handle_page_fault(tf);
        break;
    default:
        kprintf_emergency("EXC vec=%lu err=0x%lx rip=0x%016lx\n", (unsigned long)tf->vector,
                          (unsigned long)tf->error_code, (unsigned long)tf->rip);
        kpanic("exception: unhandled");
        break;
    }
}

void arch_exception_dispatch(TrapFrame *tf) {
    if (tf->vector == IRQ_VEC_APIC_TIMER) {
        arch_apic_timer_irq_handler();
        return;
    }
    if (tf->vector == IRQ_VEC_TLB_SHOOTDOWN) {
        arch_tlb_shootdown_irq_handler();
        return;
    }
    if (tf->vector == IRQ_VEC_APIC_SPURIOUS) {
        /* Spurious APIC interrupt: nao enviar EOI. */
        return;
    }
    dispatch_cpu_exception(tf);
}

#ifdef KERNEL_TEST_EXIT
bool arch_run_de_test(void) {
    g_de_ok = false;
    g_de_test_armed = true;
    arch_trigger_de_test();
    g_de_test_armed = false;
    return g_de_ok;
}

bool arch_run_df_ist1_test(void) {
    g_df_ist1_ok = false;
    arch_df_test_armed = 1U;
    __asm__ volatile("int $8");
    arch_df_test_armed = 0U;
    return g_df_ist1_ok;
}

bool arch_run_guard_pf_test(uint64_t guard_addr) {
    g_pf_guard_ok = false;
    g_pf_guard_addr = guard_addr;
    g_pf_guard_armed = true;
    arch_probe_guard_read(guard_addr);
    g_pf_guard_armed = false;
    return g_pf_guard_ok;
}
#endif
