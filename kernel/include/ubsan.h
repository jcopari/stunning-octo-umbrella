#ifndef FT_KERNEL_UBSAN_H
#define FT_KERNEL_UBSAN_H

#include <stddef.h>
#include <stdint.h>

typedef struct UbsanSourceLocation {
    const char *filename;
    uint32_t line;
    uint32_t column;
} UbsanSourceLocation;

typedef struct UbsanTypeDescriptor {
    uint16_t kind;
    uint16_t info;
    char name[1];
} UbsanTypeDescriptor;

typedef struct UbsanEvent {
    const char *kind;
    const UbsanSourceLocation *loc;
} UbsanEvent;

typedef void (*UbsanPanicFn)(const UbsanEvent *event);

void ubsan_set_handler(UbsanPanicFn handler);

/* Simbolos obrigatorios da ABI do runtime Clang UBSan. */
// NOLINTBEGIN(bugprone-reserved-identifier)
void __ubsan_handle_type_mismatch_v1(void *data, void *ptr);
void __ubsan_handle_add_overflow(void *data, void *lhs, void *rhs);
void __ubsan_handle_sub_overflow(void *data, void *lhs, void *rhs);
void __ubsan_handle_mul_overflow(void *data, void *lhs, void *rhs);
void __ubsan_handle_negate_overflow(void *data, void *old_val);
void __ubsan_handle_divrem_overflow(void *data, void *lhs, void *rhs);
void __ubsan_handle_shift_out_of_bounds(void *data, void *lhs, void *rhs);
void __ubsan_handle_out_of_bounds(void *data, void *index);
void __ubsan_handle_pointer_overflow(void *data, void *base, void *result);
void __ubsan_handle_builtin_unreachable(void *data);
void __ubsan_handle_load_invalid_value(void *data, void *val);
void __ubsan_handle_nonnull_arg(void *data);
void __ubsan_handle_function_type_mismatch(void *data, void *ptr);
void __ubsan_handle_invalid_builtin(void *data);
// NOLINTEND(bugprone-reserved-identifier)

#endif /* FT_KERNEL_UBSAN_H */
