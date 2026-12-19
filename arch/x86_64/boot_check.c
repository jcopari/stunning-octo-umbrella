#include "arch_halt.h"
#include "arch_init.h"
#include "boot_info.h"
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

static void cpu_halt_all(void *ctx) {
    (void)ctx;
    arch_halt_forever();
}

static const HalCpuOps g_cpu_ops = {
    .read_rbp = cpu_read_rbp,
    .halt_all = cpu_halt_all,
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

typedef struct {
    uint64_t cr3;
    bool nxe_ok;
    bool wp_ok;
    bool info_ok;
    bool gdt_ok;
    bool idt_ok;
    bool de_ok;
    bool df_ist1_ok;
} BootCheckResult;

static void report_boot_check(const BootCheckResult *r) {
    kprintf("BOOT_CHECK CR3=0x%016lx EFER.NXE=%d CR0.WP=%d BOOT_INFO=%s GDT=%s IDT=%s DE=%s "
            "DF_IST1=%s\n",
            (unsigned long)r->cr3, r->nxe_ok ? 1 : 0, r->wp_ok ? 1 : 0, r->info_ok ? "OK" : "FAIL",
            r->gdt_ok ? "OK" : "FAIL", r->idt_ok ? "OK" : "FAIL", r->de_ok ? "OK" : "FAIL",
            r->df_ist1_ok ? "OK" : "FAIL");
}
static bool run_and_report_boot_checks(BootInfoError err) {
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
    bool cr3_ok = (cr3 != UINT64_C(0)) && ((cr3 & ARCH_PAGE_MASK) == UINT64_C(0));
    report_boot_check(&res);
    return (res.info_ok && cr3_ok && res.nxe_ok && res.wp_ok && res.gdt_ok && res.idt_ok &&
            res.de_ok && res.df_ist1_ok) != 0;
}
#endif

void __attribute__((noreturn)) arch_post_kmain_check(BootInfoError err) {
#ifdef KERNEL_TEST_EXIT
    arch_debug_exit(run_and_report_boot_checks(err) ? ARCH_EXIT_PASS : ARCH_EXIT_FAIL);
#else
    (void)err;
#endif
    arch_halt_forever();
}
