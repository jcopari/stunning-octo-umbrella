#ifndef FT_KERNEL_COMPILER_H
#define FT_KERNEL_COMPILER_H

#define FT_ALIGN_BYTES 8U

#if defined(__clang__) || defined(__GNUC__)
#define FT_LIKELY(x) __builtin_expect(!!(x), 1)
#define FT_UNLIKELY(x) __builtin_expect(!!(x), 0)
#else
#define FT_LIKELY(x) (x)
#define FT_UNLIKELY(x) (x)
#endif

#endif /* FT_KERNEL_COMPILER_H */
