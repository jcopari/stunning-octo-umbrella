#include "arch_halt.h"
#include "arch_init.h"

#include <stdbool.h>
#include <stdint.h>

/* PAT0=WB(06), PAT1=WT(04), PAT2=UC-(07), PAT3=UC(00),
 * PAT4=WC(01), PAT5=WT(04), PAT6=UC-(07), PAT7=UC(00). */
#define ARCH_PAT_VALUE UINT64_C(0x0007040100070406)
#define ARCH_CR0_NW (UINT64_C(1) << 29U)
#define ARCH_CR0_CD (UINT64_C(1) << 30U)

void arch_pat_init_cpu(void) {
    uint64_t rflags = arch_read_rflags();
    arch_cli();

    uint64_t cr0 = arch_read_cr0();
    uint64_t cr0_nc = (cr0 | ARCH_CR0_CD) & ~ARCH_CR0_NW;
    arch_write_cr0(cr0_nc);
    arch_wbinvd();
    arch_write_cr3(arch_read_cr3());

    arch_wrmsr(ARCH_MSR_IA32_PAT, ARCH_PAT_VALUE);

    arch_wbinvd();
    arch_write_cr3(arch_read_cr3());
    arch_write_cr0(cr0);

    if ((rflags & ARCH_RFLAGS_IF) != UINT64_C(0)) {
        arch_sti();
    }
}

bool arch_pat_verify_cpu(void) {
    return arch_rdmsr(ARCH_MSR_IA32_PAT) == ARCH_PAT_VALUE;
}
