/* Implementacao freestanding de simbolos padrao sem libc: suprime falso positivo
 * do misc-include-cleaner do Clang 23 sobre definicoes sem <string.h>. */
// NOLINTBEGIN(misc-include-cleaner)

#include <stddef.h>
#include <stdint.h>

#include "klib.h"

void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
    uint8_t *out = (uint8_t *)dst;
    const uint8_t *in = (const uint8_t *)src;

    for (size_t i = 0; i < n; ++i) {
        out[i] = in[i];
    }
    return dst;
}

void *memset(void *dst, int value, size_t n) {
    uint8_t *out = (uint8_t *)dst;
    uint8_t byte = (uint8_t)value;

    for (size_t i = 0; i < n; ++i) {
        out[i] = byte;
    }
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *out = (uint8_t *)dst;
    const uint8_t *in = (const uint8_t *)src;

    if (n == 0U || out == in) {
        return dst;
    }
    /* Compara enderecos como inteiros para evitar UB entre objetos distintos. */
    if ((uintptr_t)out < (uintptr_t)in) {
        for (size_t i = 0; i < n; ++i) {
            out[i] = in[i];
        }
    } else {
        for (size_t i = n; i > 0U; --i) {
            out[i - 1U] = in[i - 1U];
        }
    }
    return dst;
}

int memcmp(const void *lhs, const void *rhs, size_t n) {
    const uint8_t *a = (const uint8_t *)lhs;
    const uint8_t *b = (const uint8_t *)rhs;

    for (size_t i = 0; i < n; ++i) {
        if (a[i] != b[i]) {
            return (int)a[i] - (int)b[i];
        }
    }
    return 0;
}

size_t strlen(const char *str) {
    size_t len = 0;

    while (str[len] != '\0') {
        ++len;
    }
    return len;
}

// NOLINTEND(misc-include-cleaner)
