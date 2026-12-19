/*
 * Contrato esperado para AC-2A.03:
 *   hal_console.h: HalConsoleOps { write_char, write_str, lock, unlock, ctx }
 *   hal_cpu.h:     HalCpuOps { read_rbp, halt_all, ctx }
 *   kprintf.h:     void kprintf_set_console(const HalConsoleOps *ops);
 *                  int kprintf(const char *fmt, ...);
 *   kpanic.h:      KPANIC_MAX_FRAMES (32U), KpanicReadFrameFn, KpanicUnwindConfig,
 *                  size_t kpanic_unwind(const KpanicUnwindConfig *cfg,
 *                                       uint64_t *out_rips, size_t out_cap);
 *                  void kpanic_set_hal(const HalCpuOps *ops);
 *                  [_Noreturn] void kpanic(const char *msg);
 */

#include <assert.h>
#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "hal_console.h"
#include "hal_cpu.h"
#include "kpanic.h"
#include "kprintf.h"

#define TEST_STACK_MIN UINT64_C(0xFFFF900000001000)
#define TEST_STACK_MAX UINT64_C(0xFFFF900000005000)

typedef struct {
    uint64_t rbp;
    uint64_t next_rbp;
    uint64_t rip;
} FakeFrame;

typedef struct {
    const FakeFrame *frames;
    size_t count;
    size_t calls;
} FakeStack;

static bool fake_read_frame(void *ctx, uint64_t rbp, uint64_t *next_rbp, uint64_t *ret_rip) {
    FakeStack *stack = (FakeStack *)ctx;
    stack->calls++;
    for (size_t i = 0; i < stack->count; ++i) {
        if (stack->frames[i].rbp == rbp) {
            *next_rbp = stack->frames[i].next_rbp;
            *ret_rip = stack->frames[i].rip;
            return true;
        }
    }
    return false;
}

static KpanicUnwindConfig make_cfg(uint64_t initial_rbp, size_t max_frames, FakeStack *stack) {
    KpanicUnwindConfig cfg = {
        .initial_rbp = initial_rbp,
        .stack_min = TEST_STACK_MIN,
        .stack_max = TEST_STACK_MAX,
        .max_frames = max_frames,
        .read_frame = fake_read_frame,
        .ctx = stack,
    };
    return cfg;
}

static void test_valid_chain(void) {
    const FakeFrame frames[] = {
        {TEST_STACK_MIN + 0x100U, TEST_STACK_MIN + 0x200U, UINT64_C(0xFFFFFFFF80001111)},
        {TEST_STACK_MIN + 0x200U, TEST_STACK_MIN + 0x300U, UINT64_C(0xFFFFFFFF80002222)},
        {TEST_STACK_MIN + 0x300U, UINT64_C(0), UINT64_C(0xFFFFFFFF80003333)},
    };
    FakeStack stack = {.frames = frames, .count = 3, .calls = 0};
    KpanicUnwindConfig cfg = make_cfg(frames[0].rbp, KPANIC_MAX_FRAMES, &stack);
    uint64_t rips[8] = {0};

    size_t got = kpanic_unwind(&cfg, rips, 8);
    assert(got == 3);
    assert(rips[0] == UINT64_C(0xFFFFFFFF80001111));
    assert(rips[1] == UINT64_C(0xFFFFFFFF80002222));
    assert(rips[2] == UINT64_C(0xFFFFFFFF80003333));
}

static void test_stop_on_zero_and_noncanonical(void) {
    FakeStack empty = {.frames = NULL, .count = 0, .calls = 0};
    uint64_t rips[4] = {0};

    KpanicUnwindConfig cfg = make_cfg(0, KPANIC_MAX_FRAMES, &empty);
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);

    cfg = make_cfg(UINT64_C(0x0000800000001000), KPANIC_MAX_FRAMES, &empty);
    cfg.stack_min = 0;
    cfg.stack_max = 0;
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);

    cfg = make_cfg(UINT64_C(0xFFFF7FFFFFFFE000), KPANIC_MAX_FRAMES, &empty);
    cfg.stack_min = 0;
    cfg.stack_max = 0;
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);
}

static void test_stop_on_misaligned_and_bounds(void) {
    FakeStack empty = {.frames = NULL, .count = 0, .calls = 0};
    uint64_t rips[4] = {0};

    KpanicUnwindConfig cfg = make_cfg(TEST_STACK_MIN + 0x08U, KPANIC_MAX_FRAMES, &empty);
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);

    cfg = make_cfg(TEST_STACK_MIN - 0x10U, KPANIC_MAX_FRAMES, &empty);
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);

    cfg = make_cfg(TEST_STACK_MAX, KPANIC_MAX_FRAMES, &empty);
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);

    cfg = make_cfg(TEST_STACK_MAX - 0x08U, KPANIC_MAX_FRAMES, &empty);
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);

    cfg = make_cfg(UINT64_C(0xFFFFFFFFFFFFFFF0), KPANIC_MAX_FRAMES, &empty);
    cfg.stack_min = 0;
    cfg.stack_max = UINT64_MAX;
    assert(kpanic_unwind(&cfg, rips, 4) == 0);
    assert(empty.calls == 0);
}

static void test_stop_on_cycle_and_regression(void) {
    uint64_t rips[8] = {0};

    const FakeFrame cycle_frames[] = {
        {TEST_STACK_MIN + 0x100U, TEST_STACK_MIN + 0x100U, UINT64_C(0xFFFFFFFF8000AAAA)},
    };
    FakeStack cycle = {.frames = cycle_frames, .count = 1, .calls = 0};
    KpanicUnwindConfig cfg = make_cfg(cycle_frames[0].rbp, KPANIC_MAX_FRAMES, &cycle);
    assert(kpanic_unwind(&cfg, rips, 8) == 1);
    assert(rips[0] == UINT64_C(0xFFFFFFFF8000AAAA));

    const FakeFrame reg_frames[] = {
        {TEST_STACK_MIN + 0x200U, TEST_STACK_MIN + 0x100U, UINT64_C(0xFFFFFFFF8000BBBB)},
        {TEST_STACK_MIN + 0x100U, TEST_STACK_MIN + 0x300U, UINT64_C(0xFFFFFFFF8000CCCC)},
    };
    FakeStack reg = {.frames = reg_frames, .count = 2, .calls = 0};
    cfg = make_cfg(reg_frames[0].rbp, KPANIC_MAX_FRAMES, &reg);
    assert(kpanic_unwind(&cfg, rips, 8) == 1);
    assert(rips[0] == UINT64_C(0xFFFFFFFF8000BBBB));
}

static void test_max_frames_cap_32(void) {
    FakeFrame frames[40];
    for (size_t i = 0; i < 40; ++i) {
        uint64_t rbp = TEST_STACK_MIN + (uint64_t)(i * 0x20U);
        frames[i].rbp = rbp;
        frames[i].next_rbp = rbp + 0x20U;
        frames[i].rip = UINT64_C(0xFFFFFFFF80010000) + (uint64_t)i;
    }
    FakeStack stack = {.frames = frames, .count = 40, .calls = 0};
    KpanicUnwindConfig cfg = make_cfg(frames[0].rbp, 40U, &stack);
    uint64_t rips[40] = {0};

    size_t got = kpanic_unwind(&cfg, rips, 40);
    assert(got == 32U);
    assert(rips[0] == UINT64_C(0xFFFFFFFF80010000));
    assert(rips[31] == UINT64_C(0xFFFFFFFF8001001F));

    assert(kpanic_unwind(NULL, rips, 40) == 0);
    assert(kpanic_unwind(&cfg, NULL, 40) == 0);
    assert(kpanic_unwind(&cfg, rips, 0) == 0);
}

typedef struct {
    char buf[1024];
    size_t len;
    size_t locks;
    size_t unlocks;
} CaptureConsole;

static void cap_write_char(void *ctx, char c) {
    CaptureConsole *cap = (CaptureConsole *)ctx;
    if (cap->len + 1U < sizeof(cap->buf)) {
        cap->buf[cap->len++] = c;
        cap->buf[cap->len] = '\0';
    }
}

static void cap_write_str(void *ctx, const char *str, size_t len) {
    for (size_t i = 0; i < len; ++i) {
        cap_write_char(ctx, str[i]);
    }
}

static void cap_lock(void *ctx) {
    ((CaptureConsole *)ctx)->locks++;
}

static void cap_unlock(void *ctx) {
    ((CaptureConsole *)ctx)->unlocks++;
}

static jmp_buf g_panic_jmp;
static volatile bool g_halt_called = false;

static uint64_t mock_read_rbp(void *ctx) {
    (void)ctx;
    return 0;
}

static void mock_halt_all(void *ctx) {
    (void)ctx;
    g_halt_called = true;
    longjmp(g_panic_jmp, 1);
}

static void test_kpanic_console_and_halt(void) {
    CaptureConsole cap;
    memset(&cap, 0, sizeof(cap));
    g_halt_called = false;

    const HalConsoleOps con_ops = {
        .write_char = cap_write_char,
        .write_str = cap_write_str,
        .lock = cap_lock,
        .unlock = cap_unlock,
        .ctx = &cap,
    };
    const HalCpuOps cpu_ops = {
        .read_rbp = mock_read_rbp,
        .halt_all = mock_halt_all,
        .ctx = NULL,
    };

    kprintf_set_console(&con_ops);
    kpanic_set_hal(&cpu_ops);

    if (setjmp(g_panic_jmp) == 0) {
        kpanic("boom");
    }

    assert(g_halt_called);
    assert(cap.len > 0);
    assert(strstr(cap.buf, "boom") != NULL);
    assert(cap.locks == cap.unlocks);
}

int main(void) {
    test_valid_chain();
    test_stop_on_zero_and_noncanonical();
    test_stop_on_misaligned_and_bounds();
    test_stop_on_cycle_and_regression();
    test_max_frames_cap_32();
    test_kpanic_console_and_halt();
    printf("PASS [AC-2A.03]: test_kpanic_unwind\n");
    return 0;
}
