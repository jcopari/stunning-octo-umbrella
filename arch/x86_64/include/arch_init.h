#ifndef FT_ARCH_X86_64_ARCH_INIT_H
#define FT_ARCH_X86_64_ARCH_INIT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal_console.h"

typedef struct __attribute__((packed)) {
    uint16_t limit;
    uint64_t base;
} DescTableReg;

typedef struct {
    uint64_t r15;
    uint64_t r14;
    uint64_t r13;
    uint64_t r12;
    uint64_t r11;
    uint64_t r10;
    uint64_t r9;
    uint64_t r8;
    uint64_t rsi;
    uint64_t rdi;
    uint64_t rbp;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t rbx;
    uint64_t rax;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
} TrapFrame;

_Static_assert(sizeof(DescTableReg) == 10U, "DescTableReg must be 10 bytes");
_Static_assert(sizeof(TrapFrame) == 176U, "TrapFrame must be 176 bytes");
_Static_assert((sizeof(TrapFrame) % 16U) == 0U, "TrapFrame must be 16-byte aligned");

void arch_serial_init(void);
const HalConsoleOps *arch_serial_console(void);

void arch_gdt_init(void);
bool arch_gdt_is_loaded(void);
#ifdef KERNEL_TEST_EXIT
void arch_df_ist1_bounds(uint64_t *bottom_out, uint64_t *top_out);
#endif

void arch_idt_init(void);
bool arch_idt_is_loaded(void);
void arch_exception_dispatch(TrapFrame *tf);

void arch_early_init(void);

extern void arch_load_gdt(const DescTableReg *gdtr);
extern void arch_load_tss(uint16_t selector);
extern void arch_load_idt(const DescTableReg *idtr);

#ifdef KERNEL_TEST_EXIT
bool arch_run_de_test(void);
bool arch_run_df_ist1_test(void);
#endif

#endif /* FT_ARCH_X86_64_ARCH_INIT_H */
