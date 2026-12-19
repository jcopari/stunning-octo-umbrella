#include "arch_halt.h"
#include "boot_info.h"

#ifdef KERNEL_TEST_EXIT
#include <stdbool.h>
#include <stdint.h>

#define ARCH_EFER_NXE_BIT (UINT64_C(1) << 11U)
#define ARCH_CR0_WP_BIT (UINT64_C(1) << 16U)
#define ARCH_PAGE_MASK UINT64_C(0xFFF)
#define ARCH_EXIT_PASS UINT32_C(0x10)
#define ARCH_EXIT_FAIL UINT32_C(0x11)

static void serial_write_hex64(uint64_t value) {
    static const char hex[] = "0123456789ABCDEF";
    char buf[19];
    buf[0] = '0';
    buf[1] = 'x';
    for (unsigned i = 0; i < 16U; ++i) {
        unsigned shift = (15U - i) * 4U;
        buf[2U + i] = hex[(value >> shift) & UINT64_C(0xF)];
    }
    buf[18] = '\0';
    arch_serial_write_str(buf);
}

static void report_boot_check(uint64_t cr3, bool nxe_ok, bool wp_ok, bool info_ok) {
    arch_serial_write_str("BOOT_CHECK CR3=");
    serial_write_hex64(cr3);
    arch_serial_write_str(nxe_ok ? " EFER.NXE=1" : " EFER.NXE=0");
    arch_serial_write_str(wp_ok ? " CR0.WP=1" : " CR0.WP=0");
    arch_serial_write_str(info_ok ? " BOOT_INFO=OK\n" : " BOOT_INFO=FAIL\n");
}
#endif

void __attribute__((noreturn)) arch_post_kmain_check(BootInfoError err) {
#ifdef KERNEL_TEST_EXIT
    arch_serial_init();
    uint64_t cr3 = arch_read_cr3();
    uint64_t cr0 = arch_read_cr0();
    uint64_t efer = arch_read_efer();

    bool nxe_ok = (efer & ARCH_EFER_NXE_BIT) != UINT64_C(0);
    bool wp_ok = (cr0 & ARCH_CR0_WP_BIT) != UINT64_C(0);
    bool cr3_ok = (cr3 != UINT64_C(0)) && ((cr3 & ARCH_PAGE_MASK) == UINT64_C(0));
    bool info_ok = (err == BOOT_INFO_OK);

    report_boot_check(cr3, nxe_ok, wp_ok, info_ok);

    if (info_ok && cr3_ok && nxe_ok && wp_ok) {
        arch_debug_exit(ARCH_EXIT_PASS);
    } else {
        arch_debug_exit(ARCH_EXIT_FAIL);
    }
#else
    (void)err;
#endif
    arch_halt_forever();
}
