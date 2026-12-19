#ifndef FT_KERNEL_KPRINTF_H
#define FT_KERNEL_KPRINTF_H

#include "hal_console.h"

#define KPRINTF_BUF_SIZE 256U

void kprintf_set_console(const HalConsoleOps *ops);
int kprintf(const char *fmt, ...);
int kprintf_emergency(const char *fmt, ...);

#endif /* FT_KERNEL_KPRINTF_H */
