#ifndef FT_KERNEL_KFORMAT_H
#define FT_KERNEL_KFORMAT_H

#include <stdarg.h>
#include <stddef.h>

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int ksnprintf(char *buf, size_t size, const char *fmt, ...);

#endif /* FT_KERNEL_KFORMAT_H */
