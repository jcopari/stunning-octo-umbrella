#ifndef FT_KERNEL_KPANIC_H
#define FT_KERNEL_KPANIC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "hal_cpu.h"

#define KPANIC_MAX_FRAMES 32U

typedef bool (*KpanicReadFrameFn)(void *ctx, uint64_t rbp, uint64_t *next_rbp, uint64_t *ret_rip);

typedef struct {
    uint64_t initial_rbp;
    uint64_t stack_min;
    uint64_t stack_max;
    size_t max_frames;
    KpanicReadFrameFn read_frame;
    void *ctx;
} KpanicUnwindConfig;

size_t kpanic_unwind(const KpanicUnwindConfig *cfg, uint64_t *out_rips, size_t out_cap);
void kpanic_set_hal(const HalCpuOps *ops);
void kpanic(const char *msg);

#endif /* FT_KERNEL_KPANIC_H */
