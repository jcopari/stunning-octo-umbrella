#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "ubsan.h"

extern void __ubsan_handle_add_overflow(void *data, void *lhs, void *rhs);
extern void __ubsan_handle_sub_overflow(void *data, void *lhs, void *rhs);
extern void __ubsan_handle_mul_overflow(void *data, void *lhs, void *rhs);
extern void __ubsan_handle_out_of_bounds(void *data, void *index);
extern void __ubsan_handle_builtin_unreachable(void *data);

static int g_call_count = 0;
static const char *g_last_kind = NULL;
static const UbsanSourceLocation *g_last_loc = NULL;

static void record_ubsan_event(const UbsanEvent *event) {
    g_call_count++;
    g_last_kind = event->kind;
    g_last_loc = event->loc;
}

static void reset_recorder(void) {
    g_call_count = 0;
    g_last_kind = NULL;
    g_last_loc = NULL;
}

static void test_handler_dispatch(void) {
    UbsanSourceLocation loc = {.filename = "test_ubsan.c", .line = 42, .column = 7};
    UbsanTypeDescriptor type = {.kind = 0, .info = 0, .name = {'i'}};
    struct {
        UbsanSourceLocation loc;
        const UbsanTypeDescriptor *type;
    } data = {.loc = loc, .type = &type};

    ubsan_set_handler(record_ubsan_event);

    reset_recorder();
    __ubsan_handle_add_overflow(&data, NULL, NULL);
    assert(g_call_count == 1);
    assert(g_last_kind != NULL && strlen(g_last_kind) > 0);
    assert(g_last_loc != NULL);
    assert(g_last_loc->line == 42 && g_last_loc->column == 7);

    reset_recorder();
    __ubsan_handle_sub_overflow(&data, NULL, NULL);
    assert(g_call_count == 1);

    reset_recorder();
    __ubsan_handle_mul_overflow(&data, NULL, NULL);
    assert(g_call_count == 1);

    reset_recorder();
    __ubsan_handle_out_of_bounds(&data, NULL);
    assert(g_call_count == 1);

    reset_recorder();
    __ubsan_handle_builtin_unreachable(&data.loc);
    assert(g_call_count == 1);
}

int main(void) {
    test_handler_dispatch();
    printf("PASS [AC-07]: test_ubsan\n");
    return 0;
}
