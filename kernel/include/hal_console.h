#ifndef FT_KERNEL_HAL_CONSOLE_H
#define FT_KERNEL_HAL_CONSOLE_H

#include <stddef.h>

typedef struct {
    void (*write_char)(void *ctx, char c);
    void (*write_str)(void *ctx, const char *str, size_t len);
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    void *ctx;
} HalConsoleOps;

#endif /* FT_KERNEL_HAL_CONSOLE_H */
