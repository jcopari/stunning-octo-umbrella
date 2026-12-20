#include "ubsan.h"

static UbsanPanicFn g_ubsan_handler = NULL;

static void ubsan_report(const char *kind, const void *data) {
    if (g_ubsan_handler == NULL) {
        return;
    }
    /* ABI do Clang UBSan: UbsanSourceLocation e o primeiro membro no offset 0. */
    const UbsanSourceLocation *loc = (const UbsanSourceLocation *)data;
    UbsanEvent event = {.kind = kind, .loc = loc};
    g_ubsan_handler(&event);
}

void ubsan_set_handler(UbsanPanicFn handler) {
    g_ubsan_handler = handler;
}

void __ubsan_handle_type_mismatch_v1(void *data, void *ptr) {
    (void)ptr;
    ubsan_report("type_mismatch_v1", data);
}

void __ubsan_handle_add_overflow(void *data, void *lhs, void *rhs) {
    (void)lhs;
    (void)rhs;
    ubsan_report("add_overflow", data);
}

void __ubsan_handle_sub_overflow(void *data, void *lhs, void *rhs) {
    (void)lhs;
    (void)rhs;
    ubsan_report("sub_overflow", data);
}

void __ubsan_handle_mul_overflow(void *data, void *lhs, void *rhs) {
    (void)lhs;
    (void)rhs;
    ubsan_report("mul_overflow", data);
}

void __ubsan_handle_negate_overflow(void *data, void *old_val) {
    (void)old_val;
    ubsan_report("negate_overflow", data);
}

void __ubsan_handle_divrem_overflow(void *data, void *lhs, void *rhs) {
    (void)lhs;
    (void)rhs;
    ubsan_report("divrem_overflow", data);
}

void __ubsan_handle_shift_out_of_bounds(void *data, void *lhs, void *rhs) {
    (void)lhs;
    (void)rhs;
    ubsan_report("shift_out_of_bounds", data);
}

void __ubsan_handle_out_of_bounds(void *data, void *index) {
    (void)index;
    ubsan_report("out_of_bounds", data);
}

void __ubsan_handle_pointer_overflow(void *data, void *base, void *result) {
    (void)base;
    (void)result;
    ubsan_report("pointer_overflow", data);
}

void __ubsan_handle_builtin_unreachable(void *data) {
    ubsan_report("builtin_unreachable", data);
}

void __ubsan_handle_load_invalid_value(void *data, void *val) {
    (void)val;
    ubsan_report("load_invalid_value", data);
}

void __ubsan_handle_nonnull_arg(void *data) {
    ubsan_report("nonnull_arg", data);
}

void __ubsan_handle_function_type_mismatch(void *data, void *ptr) {
    (void)ptr;
    ubsan_report("function_type_mismatch", data);
}

void __ubsan_handle_invalid_builtin(void *data) {
    ubsan_report("invalid_builtin", data);
}
