#ifndef FT_KERNEL_KLIB_H
#define FT_KERNEL_KLIB_H

#include <stddef.h>
#include <stdint.h>

void *memcpy(void *restrict dst, const void *restrict src, size_t n);
void *memset(void *dst, int value, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *lhs, const void *rhs, size_t n);
size_t strlen(const char *str);

#endif /* FT_KERNEL_KLIB_H */
