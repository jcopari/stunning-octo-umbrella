#include "kformat.h"

#include <limits.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FMT_LEN_DEFAULT 0U
#define FMT_LEN_LONG 1U
#define FMT_LEN_LLONG 2U

typedef struct {
    char *buf;
    size_t size;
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

static void out_putc(FmtOut *out, char ch) {
    if (out->buf != NULL && out->size > 0U && out->pos < out->size - 1U) {
        out->buf[out->pos] = ch;
    }
    if (out->pos < (size_t)INT_MAX) {
        out->pos++;
    }
}

static void out_repeat(FmtOut *out, char ch, size_t count) {
    for (size_t i = 0; i < count; ++i) {
        out_putc(out, ch);
    }
}

static void out_str_padded(FmtOut *out, const char *str, size_t width) {
    const char *src = (str != NULL) ? str : "(null)";
    size_t len = 0;
    while (src[len] != '\0') {
        len++;
    }
    if (width > len) {
        out_repeat(out, ' ', width - len);
    }
    for (size_t i = 0; i < len; ++i) {
        out_putc(out, src[i]);
    }
}

static size_t format_uint_rev(uint64_t val, uint32_t base, bool upper, char *tmp) {
    static const char lower_hex[] = "0123456789abcdef";
    static const char upper_hex[] = "0123456789ABCDEF";
    const char *digits = upper ? upper_hex : lower_hex;
    size_t len = 0;

    if (val == 0U) {
        tmp[len++] = '0';
        return len;
    }
    while (val != 0U) {
        tmp[len++] = digits[val % base];
        val /= base;
    }
    return len;
}

static void out_number(FmtOut *out, const FmtNumArgs *num) {
    char tmp[32];
    bool upper = (num->spec->spec == 'X');
    size_t digits = format_uint_rev(num->val, num->base, upper, tmp);
    size_t total = digits + (num->prefix != '\0' ? 1U : 0U);
    size_t pad = (num->spec->width > total) ? (num->spec->width - total) : 0U;

    if (!num->spec->zero_pad) {
        out_repeat(out, ' ', pad);
    }
    if (num->prefix != '\0') {
        out_putc(out, num->prefix);
    }
    if (num->spec->zero_pad) {
        out_repeat(out, '0', pad);
    }
    for (size_t i = digits; i > 0U; --i) {
        out_putc(out, tmp[i - 1U]);
    }
}

static void out_pointer(FmtOut *out, const void *ptr) {
    char tmp[16];
    uint64_t addr = (uint64_t)(uintptr_t)ptr;
    size_t digits = format_uint_rev(addr, 16U, false, tmp);

    out_putc(out, '0');
    out_putc(out, 'x');
    if (digits < 16U) {
        out_repeat(out, '0', 16U - digits);
    }
    for (size_t i = digits; i > 0U; --i) {
        out_putc(out, tmp[i - 1U]);
    }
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
    spec->zero_pad = false;
    spec->width = 0;
    spec->length = FMT_LEN_DEFAULT;
    spec->spec = '\0';

    if (*fmt == '0') {
        spec->zero_pad = true;
        fmt++;
    }
    while (*fmt >= '0' && *fmt <= '9') {
        if (spec->width < (size_t)(INT_MAX / 10)) {
            spec->width = (spec->width * 10U) + (size_t)(*fmt - '0');
        }
        fmt++;
    }
    if (*fmt == 'l') {
        spec->length = FMT_LEN_LONG;
        fmt++;
        if (*fmt == 'l') {
            spec->length = FMT_LEN_LLONG;
            fmt++;
        }
    }
    spec->spec = *fmt;
    return (*fmt != '\0') ? (fmt + 1) : fmt;
}

static void dispatch_int_spec(FmtOut *out, const FmtSpec *spec, va_list *ap) {
    if (spec->spec == 'd' || spec->spec == 'i') {
        int64_t val = read_signed_arg(spec->length, ap);
        uint64_t mag = (val < 0) ? (UINT64_C(0) - (uint64_t)val) : (uint64_t)val;
        const FmtNumArgs num = {
            .val = mag,
            .base = 10U,
            .prefix = (val < 0) ? '-' : '\0',
            .spec = spec,
        };
        out_number(out, &num);
        return;
    }
    uint32_t base = (spec->spec == 'u') ? 10U : 16U;
    const FmtNumArgs num = {
        .val = read_unsigned_arg(spec->length, ap),
        .base = base,
        .prefix = '\0',
        .spec = spec,
    };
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

int kvsnprintf(char *buf, size_t size, const char *fmt, va_list ap) {
    FmtOut out = {.buf = buf, .size = size, .pos = 0U};

    if (fmt == NULL) {
        if (buf != NULL && size > 0U) {
            buf[0] = '\0';
        }
        return 0;
    }

    va_list args;
    va_copy(args, ap);
    while (*fmt != '\0') {
        if (*fmt != '%') {
            out_putc(&out, *fmt++);
            continue;
        }
        FmtSpec spec;
        fmt = parse_spec(fmt + 1, &spec);
        dispatch_spec(&out, &spec, &args);
    }
    va_end(args);

    if (buf != NULL && size > 0U) {
        size_t term = (out.pos < size - 1U) ? out.pos : (size - 1U);
        buf[term] = '\0';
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
