#ifndef FT_KERNEL_HAL_CPU_H
#define FT_KERNEL_HAL_CPU_H

#include <stdint.h>

typedef struct {
    uint64_t (*read_rbp)(void *ctx);
    void (*halt_all)(void *ctx);
    void *ctx;
} HalCpuOps;

#endif /* FT_KERNEL_HAL_CPU_H */
