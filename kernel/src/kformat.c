#include "kformat.h"

#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler.h"

#define FMT_LEN_DEFAULT 0U
#define FMT_LEN_LONG 1U
#define FMT_LEN_LLONG 2U

typedef struct {
    char *buf;
    size_t cap;
    size_t pos;
} FmtOut;

typedef struct {
    bool zero_pad;
    size_t width;
    uint8_t length;
    char spec;
} FmtSpec;

typedef struct {
    uint64_t val;
    uint32_t base;
    char prefix;
    const FmtSpec *spec;
} FmtNumArgs;

static inline void out_putc(FmtOut *out, char ch) {
    if (FT_LIKELY(out->pos < out->cap)) {
        out->buf[out->pos] = ch;
    }
    if (FT_LIKELY(out->pos < (size_t)INT_MAX)) {
        out->pos++;
    }
}

static inline void out_advance(FmtOut *out, size_t delta) {
    size_t max_pos = (size_t)INT_MAX;
    out->pos = (delta < max_pos - out->pos) ? (out->pos + delta) : max_pos;
}

static void out_write_bytes(FmtOut *out, const char *src, size_t len) {
    if (FT_LIKELY(out->buf != NULL && out->pos < out->cap)) {
        size_t avail = out->cap - out->pos;
        size_t copy = (len < avail) ? len : avail;
        for (size_t i = 0; i < copy; ++i) {
            out->buf[out->pos + i] = src[i];
        }
    }
    out_advance(out, len);
}

static void out_repeat(FmtOut *out, char ch, size_t count) {
    if (FT_LIKELY(out->buf != NULL && out->pos < out->cap)) {
        size_t avail = out->cap - out->pos;
        size_t fill = (count < avail) ? count : avail;
        for (size_t i = 0; i < fill; ++i) {
            out->buf[out->pos + i] = ch;
        }
    }
    out_advance(out, count);
}

static void out_str_padded(FmtOut *out, const char *str, size_t width) {
    const char *src = (str != NULL) ? str : "(null)";
    size_t len = 0;
    while (src[len] != '\0') {
        len++;
    }
    if (FT_UNLIKELY(width > len)) {
        out_repeat(out, ' ', width - len);
    }
    out_write_bytes(out, src, len);
}

static const char g_hex_lower[] = "0123456789abcdef";
static const char g_hex_upper[] = "0123456789ABCDEF";

static size_t format_hex_fwd(uint64_t val, bool upper, char *dst) {
    const char *digits = upper ? g_hex_upper : g_hex_lower;
    char tmp[16];
    size_t len = 0;
    if (FT_UNLIKELY(val == 0U)) {
        dst[0] = '0';
        return 1U;
    }
    while (val != 0U) {
        tmp[len++] = digits[val & UINT64_C(0xF)];
        val >>= 4U;
    }
    for (size_t i = 0; i < len; ++i) {
        dst[i] = tmp[len - 1U - i];
    }
    return len;
}

static const char g_dec_pairs[] =
    "00010203040506070809101112131415161718192021222324252627282930313233343536373839404142434445"
    "46474849505152535455565758596061626364656667686970717273747576777879808182838485868788899091"
    "9293949596979899";

static size_t format_dec_fwd(uint64_t val, char *dst) {
    char tmp[24];
    size_t pos = sizeof(tmp);
    while (val >= UINT64_C(100)) {
        size_t idx = (size_t)(val % UINT64_C(100)) << 1U;
        val /= UINT64_C(100);
        tmp[--pos] = g_dec_pairs[idx + 1U];
        tmp[--pos] = g_dec_pairs[idx];
    }
    if (val >= UINT64_C(10)) {
        size_t idx = (size_t)val << 1U;
        tmp[--pos] = g_dec_pairs[idx + 1U];
        tmp[--pos] = g_dec_pairs[idx];
    } else {
        tmp[--pos] = (char)('0' + (char)val);
    }
    size_t len = sizeof(tmp) - pos;
    for (size_t i = 0; i < len; ++i) {
        dst[i] = tmp[pos + i];
    }
    return len;
}

static void out_number(FmtOut *out, const FmtNumArgs *num) {
    char dbuf[24];
    size_t digits = (num->base == 16U) ? format_hex_fwd(num->val, num->spec->spec == 'X', dbuf)
                                       : format_dec_fwd(num->val, dbuf);
    size_t total = digits + (num->prefix != '\0' ? 1U : 0U);
    size_t pad = (num->spec->width > total) ? (num->spec->width - total) : 0U;
    if (pad > 0U && !num->spec->zero_pad) {
        out_repeat(out, ' ', pad);
    }
    if (num->prefix != '\0') {
        out_putc(out, num->prefix);
    }
    if (pad > 0U && num->spec->zero_pad) {
        out_repeat(out, '0', pad);
    }
    out_write_bytes(out, dbuf, digits);
}

static void out_pointer(FmtOut *out, const void *ptr) {
    uint64_t addr = (uint64_t)(uintptr_t)ptr;
    char tmp[18];
    tmp[0] = '0';
    tmp[1] = 'x';
    for (size_t i = 0; i < 16U; ++i) {
        tmp[2U + i] = g_hex_lower[(addr >> ((15U - i) << 2U)) & UINT64_C(0xF)];
    }
    out_write_bytes(out, tmp, sizeof(tmp));
}

static int64_t read_signed_arg(uint8_t length, va_list *ap) {
    if (length == FMT_LEN_LLONG) {
        return (int64_t)va_arg(*ap, long long);
    }
    if (length == FMT_LEN_LONG) {
        return (int64_t)va_arg(*ap, long);
    }
    return (int64_t)va_arg(*ap, int);
}

static uint64_t read_unsigned_arg(uint8_t length, va_list *ap) {
    if (length == FMT_LEN_LLONG) {
        return (uint64_t)va_arg(*ap, unsigned long long);
    }
    if (length == FMT_LEN_LONG) {
        return (uint64_t)va_arg(*ap, unsigned long);
    }
    return (uint64_t)va_arg(*ap, unsigned int);
}

static const char *parse_spec(const char *fmt, FmtSpec *spec) {
    *spec = (FmtSpec){.zero_pad = false, .width = 0U, .length = FMT_LEN_DEFAULT, .spec = '\0'};
    if (*fmt == '0') {
        spec->zero_pad = true;
        fmt++;
    }
    while (*fmt >= '0' && *fmt <= '9') {
        if (FT_LIKELY(spec->width < (size_t)(INT_MAX / 10))) {
            spec->width = (spec->width * 10U) + (size_t)(*fmt - '0');
        }
        fmt++;
    }
    if (*fmt == 'l') {
        spec->length = (*++fmt == 'l') ? (fmt++, FMT_LEN_LLONG) : FMT_LEN_LONG;
    }
    spec->spec = *fmt;
    return (*fmt != '\0') ? (fmt + 1) : fmt;
}

static void dispatch_int_spec(FmtOut *out, const FmtSpec *spec, va_list *ap) {
    uint64_t val = 0U;
    char prefix = '\0';
    uint32_t base = 16U;
    if (spec->spec == 'd' || spec->spec == 'i') {
        int64_t sval = read_signed_arg(spec->length, ap);
        prefix = (sval < 0) ? '-' : '\0';
        val = (sval < 0) ? (UINT64_C(0) - (uint64_t)sval) : (uint64_t)sval;
        base = 10U;
    } else {
        val = read_unsigned_arg(spec->length, ap);
        base = (spec->spec == 'u') ? 10U : 16U;
    }
    const FmtNumArgs num = {.val = val, .base = base, .prefix = prefix, .spec = spec};
    out_number(out, &num);
}

static void dispatch_spec(FmtOut *out, const FmtSpec *spec, va_list *ap) {
    switch (spec->spec) {
    case '%':
        out_putc(out, '%');
        break;
    case 'c':
        out_putc(out, (char)va_arg(*ap, int));
        break;
    case 's':
        out_str_padded(out, va_arg(*ap, const char *), spec->width);
        break;
    case 'd':
    case 'i':
    case 'u':
    case 'x':
    case 'X':
        dispatch_int_spec(out, spec, ap);
        break;
    case 'p':
        out_pointer(out, va_arg(*ap, const void *));
        break;
    default:
        out_putc(out, '%');
        if (spec->spec != '\0') {
            out_putc(out, spec->spec);
        }
        break;
    }
}

static void run_format_loop(FmtOut *out, const char *fmt, va_list *args) {
    while (*fmt != '\0') {
        const char *lit = fmt;
        while (*fmt != '\0' && *fmt != '%') {
            fmt++;
        }
        if (fmt > lit) {
            out_write_bytes(out, lit, (size_t)(fmt - lit));
        }
        if (*fmt == '%') {
            FmtSpec spec;
            fmt = parse_spec(fmt + 1, &spec);
            dispatch_spec(out, &spec, args);
        }
    }
}

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    int has_buf = (buf != NULL && size > 0U);
    size_t cap = has_buf ? (size - 1U) : 0U;
    FmtOut out = {.buf = buf, .cap = cap, .pos = 0U};
    if (FT_UNLIKELY(fmt == NULL)) {
        if (has_buf) {
            buf[0] = '\0';
        }
        return 0;
    }
    va_list args;
    va_copy(args, ap);
    run_format_loop(&out, fmt, &args);
    va_end(args);
    if (has_buf) {
        buf[(out.pos < cap) ? out.pos : cap] = '\0';
    }
    return (int)out.pos;
}

int ksnprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return ret;
}
