#ifndef FT_ARCH_X86_64_ARCH_HALT_H
#define FT_ARCH_X86_64_ARCH_HALT_H

#include <stdint.h>

#include "boot_info.h"

#define ARCH_COM1_PORT UINT16_C(0x3F8)
#define ARCH_DEBUG_EXIT_PORT UINT16_C(0xF4)
#define ARCH_MSR_IA32_EFER UINT32_C(0xC0000080)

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

static inline void arch_serial_init(void) {
    arch_outb((uint16_t)(ARCH_COM1_PORT + 1U), 0x00U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 3U), 0x80U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 0U), 0x03U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 1U), 0x00U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 3U), 0x03U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 2U), 0xC7U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 4U), 0x0BU);
}

static inline void arch_serial_write_char(char ch) {
    uint32_t guard = 100000U;
    while (((arch_inb((uint16_t)(ARCH_COM1_PORT + 5U)) & 0x20U) == 0U) && guard > 0U) {
        guard--;
    }
    arch_outb(ARCH_COM1_PORT, (uint8_t)ch);
}

static inline void arch_serial_write_str(const char *str) {
    if (str == 0) {
        return;
    }
    while (*str != '\0') {
        if (*str == '\n') {
            arch_serial_write_char('\r');
        }
        arch_serial_write_char(*str);
        str++;
    }
}

static inline uint64_t arch_read_cr0(void) {
    uint64_t val = 0;
    __asm__ volatile("mov %%cr0, %0" : "=r"(val));
    return val;
}

static inline uint64_t arch_read_cr3(void) {
    uint64_t val = 0;
    __asm__ volatile("mov %%cr3, %0" : "=r"(val));
    return val;
}

static inline uint64_t arch_read_efer(void) {
    uint32_t lo = 0;
    uint32_t hi = 0;
    __asm__ volatile("rdmsr" : "=a"(lo), "=d"(hi) : "c"(ARCH_MSR_IA32_EFER));
    return ((uint64_t)hi << 32U) | (uint64_t)lo;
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

void __attribute__((noreturn)) arch_post_kmain_check(BootInfoError err);

#endif /* FT_ARCH_X86_64_ARCH_HALT_H */
