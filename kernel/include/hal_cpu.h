#ifndef FT_KERNEL_HAL_CPU_H
#define FT_KERNEL_HAL_CPU_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint64_t (*read_rbp)(void *ctx);
    void (*halt_all)(void *ctx);
    bool (*stack_bounds)(void *ctx, uint64_t *min_out, uint64_t *max_out);
    void *ctx;
} HalCpuOps;

#endif /* FT_KERNEL_HAL_CPU_H */
