#include "arch_halt.h"
#include "arch_init.h"
#include "thread.h"

#include <stdbool.h>
#include <stdint.h>

#define ARCH_CR0_MP (UINT64_C(1) << 1U)
#define ARCH_CR0_EM (UINT64_C(1) << 2U)
#define ARCH_CR0_TS (UINT64_C(1) << 3U)
#define ARCH_CR0_NE (UINT64_C(1) << 5U)
#define ARCH_CR4_OSFXSR (UINT64_C(1) << 9U)
#define ARCH_CR4_OSXMMEXCPT (UINT64_C(1) << 10U)
#define ARCH_MXCSR_DEFAULT UINT32_C(0x1F80)

void arch_fpu_init_cpu(void) {
    uint64_t cr0 = arch_read_cr0();
    cr0 = (cr0 & ~(ARCH_CR0_EM | ARCH_CR0_TS)) | (ARCH_CR0_MP | ARCH_CR0_NE);
    arch_write_cr0(cr0);

    uint64_t cr4 = arch_read_cr4();
    cr4 |= (ARCH_CR4_OSFXSR | ARCH_CR4_OSXMMEXCPT);
    arch_write_cr4(cr4);

    uint32_t mxcsr = ARCH_MXCSR_DEFAULT;
    __asm__ volatile("fninit" : : : "memory");
    __asm__ volatile("ldmxcsr %0" : : "m"(mxcsr) : "memory");
}

bool arch_fpu_verify_cpu(void) {
    uint64_t cr0 = arch_read_cr0();
    uint64_t cr4 = arch_read_cr4();
    uint64_t cr0_req = ARCH_CR0_MP | ARCH_CR0_NE;
    uint64_t cr0_clr = ARCH_CR0_EM | ARCH_CR0_TS;
    uint64_t cr4_req = ARCH_CR4_OSFXSR | ARCH_CR4_OSXMMEXCPT;
    return (((cr0 & cr0_req) == cr0_req) && ((cr0 & cr0_clr) == UINT64_C(0)) &&
            ((cr4 & cr4_req) == cr4_req)) != 0;
}

void arch_fpu_init_state(void *ctx, void *fpu_state) {
    (void)ctx;
    thread_init_fpu_default(fpu_state);
}
