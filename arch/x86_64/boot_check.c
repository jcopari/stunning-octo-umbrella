#include "arch_halt.h"
#include "arch_init.h"
#include "boot_info.h"
#ifdef KERNEL_TEST_EXIT
#include "cpu_local.h"
#include "hal_apic.h"
#include "smp_stress.h"
#endif
#include "hal_cpu.h"
#include "kpanic.h"
#include "kprintf.h"

#include <stdbool.h>
#include <stdint.h>

static uint64_t cpu_read_rbp(void *ctx) {
    (void)ctx;
    uint64_t rbp = 0U;
    __asm__ volatile("mov %%rbp, %0" : "=r"(rbp));
    return rbp;
}

static bool cpu_stack_bounds(void *ctx, uint64_t *min_out, uint64_t *max_out) {
    return arch_smp_stack_bounds(cpu_read_rbp(ctx), min_out, max_out);
}

static void cpu_halt_all(void *ctx) {
    (void)ctx;
    arch_halt_forever();
}

static const HalCpuOps g_cpu_ops = {
    .read_rbp = cpu_read_rbp,
    .halt_all = cpu_halt_all,
    .stack_bounds = cpu_stack_bounds,
    .ctx = NULL,
};

void arch_early_init(void) {
    arch_serial_init();
    kprintf_set_console(arch_serial_console());
    arch_gdt_init();
    arch_idt_init();
    kpanic_set_hal(&g_cpu_ops);
    kprintf("ft_kernel: COM1/GDT/TSS/IDT ready\n");
}

#ifdef KERNEL_TEST_EXIT
#define ARCH_EFER_NXE_BIT (UINT64_C(1) << 11U)
#define ARCH_CR0_WP_BIT (UINT64_C(1) << 16U)
#define ARCH_PAGE_MASK UINT64_C(0xFFF)
#define ARCH_EXIT_PASS UINT32_C(0x10)
#define ARCH_EXIT_FAIL UINT32_C(0x11)
#define ARCH_TIMER_MIN_TICKS UINT64_C(3)
#define ARCH_TIMER_WAIT_ITERS 64U

typedef struct {
    uint64_t cr3;
    uint32_t madt_cpus;
    uint32_t online_cpus;
    bool nxe_ok;
    bool wp_ok;
    bool info_ok;
    bool gdt_ok;
    bool idt_ok;
    bool de_ok;
    bool df_ist1_ok;
    bool pic_masked;
    bool timer_ok;
    bool gs_distinct;
    bool mem_ok;
    bool fpu_ok;
    MemTestResults mem;
    SmpStressResult stress;
} BootCheckResult;

static bool wait_for_bsp_ticks(uint64_t target) {
    CpuLocal *cpu = hal_cpu_local_get();
    if (cpu == NULL) {
        return false;
    }
    arch_sti();
    for (uint32_t i = 0U; i < ARCH_TIMER_WAIT_ITERS; ++i) {
        if (__atomic_load_n(&cpu->tick_count, __ATOMIC_RELAXED) >= target) {
            break;
        }
        __asm__ volatile("hlt" : : : "memory");
    }
    arch_cli();
    return __atomic_load_n(&cpu->tick_count, __ATOMIC_RELAXED) >= target;
}

static const char *ok_str(bool ok) {
    return ok ? "OK" : "FAIL";
}

static void report_boot_check(const BootCheckResult *r) {
    kprintf("BOOT_CHECK CR3=0x%016lx EFER.NXE=%d CR0.WP=%d BOOT_INFO=%s GDT=%s IDT=%s DE=%s "
            "DF_IST1=%s PIC_MASKED=%s MADT_CPUS=%u APIC_TIMER=%s ONLINE_CPUS=%u GS_DISTINCT=%s "
            "PAT=%s PMM=%s SLAB=%s TLB_SD=%s GUARD_PF=%s FPU=%s\n",
            (unsigned long)r->cr3, r->nxe_ok ? 1 : 0, r->wp_ok ? 1 : 0, ok_str(r->info_ok),
            ok_str(r->gdt_ok), ok_str(r->idt_ok), ok_str(r->de_ok), ok_str(r->df_ist1_ok),
            ok_str(r->pic_masked), (unsigned)r->madt_cpus, ok_str(r->timer_ok),
            (unsigned)r->online_cpus, ok_str(r->gs_distinct), ok_str(r->mem.pat_ok),
            ok_str(r->mem.pmm_ok), ok_str(r->mem.slab_ok), ok_str(r->mem.tlb_sd_ok),
            ok_str(r->mem.guard_pf_ok), ok_str(r->fpu_ok));
    kprintf("SMP_STRESS=%s CPUS=%u OPS=%lu CORRUPT=%lu FPU_ERR=%lu LEAKS=%s\n",
            ok_str(r->stress.ok), (unsigned)r->stress.cpus_participated,
            (unsigned long)r->stress.total_ops, (unsigned long)r->stress.corruptions,
            (unsigned long)r->stress.fpu_errors, r->stress.leaks_zero ? "ZERO" : "LEAK");
}

static void run_smp_mem_checks(BootInfoError err, const BootInfo *info, BootCheckResult *res) {
    bool smp_ok = ((err == BOOT_INFO_OK) && arch_smp_init(info)) != 0;
    bool mem_ok = (smp_ok && arch_mem_init(info)) != 0;
    bool ticks_ok =
        (smp_ok && arch_smp_timer_ready() && wait_for_bsp_ticks(ARCH_TIMER_MIN_TICKS)) != 0;
    if (mem_ok) {
        arch_sti();
        (void)arch_run_mem_self_tests(&res->mem);
        arch_cli();
    }
    res->fpu_ok = (smp_ok && arch_fpu_verify_cpu() && arch_smp_all_fpu_ok()) != 0;
    if (mem_ok && ticks_ok && arch_sched_init()) {
        arch_sti();
        (void)arch_run_smp_stress(&res->stress);
        arch_cli();
    }
    res->madt_cpus = arch_smp_madt_cpu_count();
    res->online_cpus = hal_smp_online_count();
    res->pic_masked = arch_pic_is_masked();
    res->timer_ok = ticks_ok;
    res->gs_distinct = (smp_ok && arch_smp_verify_gs_distinct()) != 0;
    res->mem_ok = mem_ok;
}

static bool run_and_report_boot_checks(BootInfoError err, const BootInfo *info) {
    uint64_t cr3 = arch_read_cr3();
    BootCheckResult res = {
        .cr3 = cr3,
        .nxe_ok = (arch_read_efer() & ARCH_EFER_NXE_BIT) != UINT64_C(0),
        .wp_ok = (arch_read_cr0() & ARCH_CR0_WP_BIT) != UINT64_C(0),
        .info_ok = (err == BOOT_INFO_OK),
        .gdt_ok = arch_gdt_is_loaded(),
        .idt_ok = arch_idt_is_loaded(),
        .de_ok = arch_run_de_test(),
        .df_ist1_ok = arch_run_df_ist1_test(),
    };
    run_smp_mem_checks(err, info, &res);

    bool cr3_ok = ((cr3 != UINT64_C(0)) && ((cr3 & ARCH_PAGE_MASK) == UINT64_C(0))) != 0;
    bool mem_tests_ok = (res.mem_ok && res.mem.pat_ok && res.mem.pmm_ok && res.mem.slab_ok &&
                         res.mem.tlb_sd_ok && res.mem.guard_pf_ok) != 0;
    bool all_ok = (res.info_ok && cr3_ok && res.nxe_ok && res.wp_ok && res.gdt_ok && res.idt_ok &&
                   res.de_ok && res.df_ist1_ok && res.pic_masked && (res.madt_cpus > 0U) &&
                   res.timer_ok && (res.online_cpus == res.madt_cpus) && res.gs_distinct &&
                   mem_tests_ok && res.fpu_ok && res.stress.ok) != 0;
    report_boot_check(&res);
    return all_ok;
}
#endif

void __attribute__((noreturn)) arch_post_kmain_check(BootInfoError err, const BootInfo *info) {
#ifdef KERNEL_TEST_EXIT
    arch_debug_exit(run_and_report_boot_checks(err, info) ? ARCH_EXIT_PASS : ARCH_EXIT_FAIL);
    arch_halt_forever();
#else
    if (err == BOOT_INFO_OK && arch_smp_init(info) && arch_mem_init(info) && arch_sched_init()) {
        arch_sti();
        for (;;) {
            __asm__ volatile("hlt");
        }
    }
    arch_halt_forever();
#endif
}
