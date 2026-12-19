#include "kpanic.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal_cpu.h"
#include "kprintf.h"

#define KPANIC_FRAME_SIZE UINT64_C(16)
#define KPANIC_ALIGN_MASK UINT64_C(0xF)
#define KPANIC_CANONICAL_SHIFT 47U
#define KPANIC_CANONICAL_HIGH UINT64_C(0x1FFFF)
#define KPANIC_KERNEL_MIN_ADDR UINT64_C(0xFFFF800000000000)

static const HalCpuOps *g_cpu_hal = NULL;

static bool is_canonical_addr(uint64_t addr) {
    uint64_t top = addr >> KPANIC_CANONICAL_SHIFT;
    return ((top == UINT64_C(0)) || (top == KPANIC_CANONICAL_HIGH)) != 0;
}

static bool is_valid_frame_rbp(uint64_t rbp, const KpanicUnwindConfig *cfg) {
    if (rbp == UINT64_C(0) || !is_canonical_addr(rbp)) {
        return false;
    }
    if ((rbp & KPANIC_ALIGN_MASK) != UINT64_C(0)) {
        return false;
    }
    if (rbp > (UINT64_MAX - KPANIC_FRAME_SIZE)) {
        return false;
    }
    if (cfg->stack_max != UINT64_C(0)) {
        if (rbp < cfg->stack_min || (rbp + KPANIC_FRAME_SIZE) > cfg->stack_max) {
            return false;
        }
    }
    return true;
}

static size_t clamp_frame_limit(size_t requested, size_t out_cap) {
    size_t limit = out_cap;
    if (requested < limit) {
        limit = requested;
    }
    if (KPANIC_MAX_FRAMES < limit) {
        limit = KPANIC_MAX_FRAMES;
    }
    return limit;
}

size_t kpanic_unwind(const KpanicUnwindConfig *cfg, uint64_t *out_rips, size_t out_cap) {
    if (cfg == NULL || cfg->read_frame == NULL || out_rips == NULL || out_cap == 0U) {
        return 0U;
    }

    size_t limit = clamp_frame_limit(cfg->max_frames, out_cap);
    size_t count = 0U;
    uint64_t rbp = cfg->initial_rbp;

    while (count < limit && is_valid_frame_rbp(rbp, cfg)) {
        uint64_t next_rbp = UINT64_C(0);
        uint64_t ret_rip = UINT64_C(0);
        if (!cfg->read_frame(cfg->ctx, rbp, &next_rbp, &ret_rip)) {
            break;
        }
        out_rips[count++] = ret_rip;
        if (next_rbp == UINT64_C(0) || next_rbp <= rbp) {
            break;
        }
        rbp = next_rbp;
    }
    return count;
}

static bool direct_read_frame(void *ctx, uint64_t rbp, uint64_t *next_rbp, uint64_t *ret_rip) {
    (void)ctx;
    if (rbp < KPANIC_KERNEL_MIN_ADDR) {
        return false;
    }
    /* Invariante x86-64: frame pointer valido em higher-half contem [prev_rbp, ret_rip]. */
    const uint64_t *frame = (const uint64_t *)(uintptr_t)rbp; // NOLINT(performance-no-int-to-ptr)
    *next_rbp = frame[0];
    *ret_rip = frame[1];
    return true;
}

void kpanic_set_hal(const HalCpuOps *ops) {
    g_cpu_hal = ops;
}

static void kpanic_print_trace(void) {
    uint64_t rips[KPANIC_MAX_FRAMES];
    KpanicUnwindConfig cfg = {
        .initial_rbp = g_cpu_hal->read_rbp(g_cpu_hal->ctx),
        .stack_min = 0U,
        .stack_max = 0U,
        .max_frames = KPANIC_MAX_FRAMES,
        .read_frame = direct_read_frame,
        .ctx = NULL,
    };
    if (g_cpu_hal->stack_bounds != NULL &&
        !g_cpu_hal->stack_bounds(g_cpu_hal->ctx, &cfg.stack_min, &cfg.stack_max)) {
        cfg.stack_min = 0U;
        cfg.stack_max = 0U;
    }
    size_t depth = kpanic_unwind(&cfg, rips, KPANIC_MAX_FRAMES);
    for (size_t i = 0U; i < depth; ++i) {
        kprintf_emergency("  #%02u: 0x%016lx\n", (unsigned)i, (unsigned long)rips[i]);
    }
}

void kpanic(const char *msg) {
    /* Usa escrita sem lock para evitar deadlock caso o panico ocorra com g_serial_lock preso. */
    kprintf_emergency("\nKERNEL PANIC: %s\n", (msg != NULL) ? msg : "(no message)");
    if (g_cpu_hal != NULL && g_cpu_hal->read_rbp != NULL) {
        kpanic_print_trace();
    }
    if (g_cpu_hal != NULL && g_cpu_hal->halt_all != NULL) {
        g_cpu_hal->halt_all(g_cpu_hal->ctx);
    }
    for (;;) {
    }
}
