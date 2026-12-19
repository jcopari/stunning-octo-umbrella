#include "kprintf.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>

#include "hal_console.h"
#include "kformat.h"

static const HalConsoleOps *g_console = NULL;

void kprintf_set_console(const HalConsoleOps *ops) {
    g_console = ops;
}

static void console_emit_unlocked(const HalConsoleOps *con, const char *buf, size_t len) {
    if (con->write_str != NULL) {
        con->write_str(con->ctx, buf, len);
        return;
    }
    if (con->write_char != NULL) {
        for (size_t i = 0; i < len; ++i) {
            con->write_char(con->ctx, buf[i]);
        }
    }
}

static int kprintf_impl(const char *fmt, va_list ap, bool use_lock) {
    char buf[KPRINTF_BUF_SIZE];
    int total = kvsnprintf(buf, sizeof(buf), fmt, ap);

    if (g_console == NULL || total <= 0) {
        return total;
    }

    size_t write_len = (size_t)total;
    if (write_len >= sizeof(buf)) {
        write_len = sizeof(buf) - 1U;
    }
    if (use_lock && g_console->lock != NULL) {
        g_console->lock(g_console->ctx);
    }
    console_emit_unlocked(g_console, buf, write_len);
    if (use_lock && g_console->unlock != NULL) {
        g_console->unlock(g_console->ctx);
    }
    return total;
}

int kprintf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int total = kprintf_impl(fmt, ap, true);
    va_end(ap);
    return total;
}

int kprintf_emergency(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int total = kprintf_impl(fmt, ap, false);
    va_end(ap);
    return total;
}
