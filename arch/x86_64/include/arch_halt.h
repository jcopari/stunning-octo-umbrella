#ifndef FT_ARCH_X86_64_ARCH_HALT_H
#define FT_ARCH_X86_64_ARCH_HALT_H

#include <stdint.h>

#include "boot_info.h"

#define ARCH_COM1_PORT UINT16_C(0x3F8)
#define ARCH_DEBUG_EXIT_PORT UINT16_C(0xF4)
#define ARCH_MSR_IA32_APIC_BASE UINT32_C(0x1B)
#define ARCH_MSR_IA32_PAT UINT32_C(0x277)
#define ARCH_MSR_IA32_EFER UINT32_C(0xC0000080)
#define ARCH_MSR_IA32_GS_BASE UINT32_C(0xC0000101)
#define ARCH_RFLAGS_IF (UINT64_C(1) << 9U)

static inline void arch_outb(uint16_t port, uint8_t value) {
    __asm__ volatile("outb %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint8_t arch_inb(uint16_t port) {
    uint8_t value = 0;
    __asm__ volatile("inb %1, %0" : "=a"(value) : "Nd"(port));
    return value;
}

static inline void arch_outl(uint16_t port, uint32_t value) {
    __asm__ volatile("outl %0, %1" : : "a"(value), "Nd"(port));
}

static inline uint64_t arch_rdmsr(uint32_t msr) {
    uint32_t lo = 0U;
    uint32_t hi = 0U;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(msr));
    return ((uint64_t)hi << 32U) | (uint64_t)lo;
}

static inline void arch_wrmsr(uint32_t msr, uint64_t val) {
    uint32_t lo = (uint32_t)(val & UINT32_MAX);
    uint32_t hi = (uint32_t)(val >> 32U);
    __asm__ volatile("wrmsr" : : "c"(msr), "a"(lo), "d"(hi) : "memory");
}

static inline uint64_t arch_read_rflags(void) {
    uint64_t val = 0U;
    __asm__ volatile("pushfq; pop %0" : "=r"(val));
    return val;
}

static inline void arch_write_rflags(uint64_t val) {
    __asm__ volatile("push %0; popfq" : : "r"(val) : "cc", "memory");
}

static inline void arch_wbinvd(void) {
    __asm__ volatile("wbinvd" : : : "memory");
}

static inline void arch_invlpg(uint64_t virt) {
    __asm__ volatile("invlpg (%0)" : : "r"(virt) : "memory");
}

static inline void arch_pause(void) {
    __asm__ volatile("pause");
}

static inline void arch_cli(void) {
    __asm__ volatile("cli" : : : "memory");
}

static inline void arch_sti(void) {
    __asm__ volatile("sti" : : : "memory");
}

static inline uint64_t arch_read_cr2(void) {
    uint64_t val = 0;
    __asm__ volatile("mov %%cr2, %0" : "=r"(val));
    return val;
}

static inline uint64_t arch_read_cr0(void) {
    uint64_t val = 0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(val));
    return val;
}

static inline void arch_write_cr0(uint64_t val) {
    __asm__ volatile("mov %0, %%cr0" : : "r"(val) : "memory");
}

static inline uint64_t arch_read_cr3(void) {
    uint64_t val = 0;
    __asm__ volatile("mov %%cr3, %0" : "=r"(val));
    return val;
}

static inline void arch_write_cr3(uint64_t val) {
    __asm__ volatile("mov %0, %%cr3" : : "r"(val) : "memory");
}

static inline uint64_t arch_read_cr4(void) {
    uint64_t val = 0;
    __asm__ volatile("mov %%cr4, %0" : "=r"(val));
    return val;
}

static inline void arch_write_cr4(uint64_t val) {
    __asm__ volatile("mov %0, %%cr4" : : "r"(val) : "memory");
}

static inline uint64_t arch_read_efer(void) {
    return arch_rdmsr(ARCH_MSR_IA32_EFER);
}

static inline void arch_debug_exit(uint32_t code) {
#ifdef KERNEL_TEST_EXIT
    arch_outl(ARCH_DEBUG_EXIT_PORT, code);
#else
    (void)code;
#endif
}

static inline __attribute__((noreturn)) void arch_halt_forever(void) {
    for (;;) {
        __asm__ volatile("cli; hlt");
    }
}

void __attribute__((noreturn)) arch_post_kmain_check(BootInfoError err, const BootInfo *info);

#endif /* FT_ARCH_X86_64_ARCH_HALT_H */
