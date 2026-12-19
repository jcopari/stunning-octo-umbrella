#include "arch_halt.h"
#include "arch_init.h"
#include "hal_console.h"

#include <stdatomic.h>
#include <stddef.h>
#include <stdint.h>

#define UART_LSR_OFFSET 5U
#define UART_LSR_THRE 0x20U
#define UART_TX_GUARD 100000U

static _Atomic uint32_t g_serial_lock = 0U;
static uint64_t g_serial_saved_rflags = 0U;

static void serial_lock(void *ctx) {
    (void)ctx;
    uint64_t rflags = arch_read_rflags();
    arch_cli();
    while (atomic_exchange_explicit(&g_serial_lock, 1U, memory_order_acquire) != 0U) {
        arch_pause();
    }
    g_serial_saved_rflags = rflags;
}

static void serial_unlock(void *ctx) {
    (void)ctx;
    uint64_t saved = g_serial_saved_rflags;
    atomic_store_explicit(&g_serial_lock, 0U, memory_order_release);
    if ((saved & ARCH_RFLAGS_IF) != UINT64_C(0)) {
        arch_sti();
    }
}

static void serial_put_byte(uint8_t byte) {
    uint32_t guard = UART_TX_GUARD;
    while (((arch_inb((uint16_t)(ARCH_COM1_PORT + UART_LSR_OFFSET)) & UART_LSR_THRE) == 0U) &&
           guard > 0U) {
        guard--;
    }
    arch_outb(ARCH_COM1_PORT, byte);
}

static void serial_write_char(void *ctx, char ch) {
    (void)ctx;
    if (ch == '\n') {
        serial_put_byte((uint8_t)'\r');
    }
    serial_put_byte((uint8_t)ch);
}

static void serial_write_str(void *ctx, const char *str, size_t len) {
    if (str == NULL) {
        return;
    }
    for (size_t i = 0; i < len; ++i) {
        serial_write_char(ctx, str[i]);
    }
}

static const HalConsoleOps g_serial_ops = {
    .write_char = serial_write_char,
    .write_str = serial_write_str,
    .lock = serial_lock,
    .unlock = serial_unlock,
    .ctx = NULL,
};

void arch_serial_init(void) {
    arch_outb((uint16_t)(ARCH_COM1_PORT + 1U), 0x00U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 3U), 0x80U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 0U), 0x01U); /* Divisor 1 -> 115200 baud */
    arch_outb((uint16_t)(ARCH_COM1_PORT + 1U), 0x00U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 3U), 0x03U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 2U), 0xC7U);
    arch_outb((uint16_t)(ARCH_COM1_PORT + 4U), 0x0BU);
}

const HalConsoleOps *arch_serial_console(void) {
    return &g_serial_ops;
}
