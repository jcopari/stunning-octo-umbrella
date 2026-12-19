/* Implementacao freestanding de simbolos padrao sem libc: suprime falso positivo
 * do misc-include-cleaner do Clang 23 sobre definicoes sem <string.h>. */
// NOLINTBEGIN(misc-include-cleaner)

#include <stddef.h>
#include <stdint.h>

#include "compiler.h"
#include "klib.h"

#define SWAR_ONES UINT64_C(0x0101010101010101)
#define SWAR_HIGHS UINT64_C(0x8080808080808080)
#define WORD_THRESHOLD 16U

#if defined(__BYTE_ORDER__) && defined(__ORDER_LITTLE_ENDIAN__)
_Static_assert(__BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__,
               "klib word-at-a-time paths assume little-endian byte order");
#endif

static inline void copy_bytes_fwd(uint8_t *out, const uint8_t *in, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        out[i] = in[i];
    }
}

static void copy_aligned_u64(uint8_t *out, const uint8_t *in, size_t n) {
    size_t prolog = (FT_ALIGN_BYTES - ((uintptr_t)out & 7U)) & 7U;
    copy_bytes_fwd(out, in, prolog);
    out += prolog;
    in += prolog;
    n -= prolog;

    uint64_t *d = (uint64_t *)(void *)out;
    const uint64_t *s = (const uint64_t *)(const void *)in;
    size_t words = n >> 3U;
    size_t i = 0;

    for (; i + 4U <= words; i += 4U) {
        d[i] = s[i];
        d[i + 1U] = s[i + 1U];
        d[i + 2U] = s[i + 2U];
        d[i + 3U] = s[i + 3U];
    }
    for (; i < words; ++i) {
        d[i] = s[i];
    }
    copy_bytes_fwd(out + (words << 3U), in + (words << 3U), n & 7U);
}

static void copy_unaligned_u64(uint8_t *out, const uint8_t *in, size_t n) {
    size_t prolog = (FT_ALIGN_BYTES - ((uintptr_t)out & 7U)) & 7U;
    copy_bytes_fwd(out, in, prolog);
    out += prolog;
    in += prolog;
    n -= prolog;

    size_t shift = (uintptr_t)in & 7U;
    size_t rshift = shift << 3U;
    size_t lshift = 64U - rshift;
    /* Leituras alinhadas a 8 bytes ficam na mesma word (nao cruzam pagina de 4 KiB). */
    /* (n - 1) >> 3 evita abrir a word seguinte quando n e multiplo exato de 8. */
    size_t words = (n >= 8U) ? ((n - 1U) >> 3U) : 0U;
    const uint64_t *s = (const uint64_t *)(const void *)(in - shift);
    uint64_t *d = (uint64_t *)(void *)out;
    uint64_t prev = s[0];

    for (size_t i = 0; i < words; ++i) {
        uint64_t next = s[i + 1U];
        d[i] = (prev >> rshift) | (next << lshift);
        prev = next;
    }
    size_t done = words << 3U;
    copy_bytes_fwd(out + done, in + done, n - done);
}

static void copy_forward(uint8_t *out, const uint8_t *in, size_t n) {
    if (FT_UNLIKELY(n < WORD_THRESHOLD)) {
        copy_bytes_fwd(out, in, n);
        return;
    }
    if (((uintptr_t)out & 7U) == ((uintptr_t)in & 7U)) {
        copy_aligned_u64(out, in, n);
        return;
    }
    copy_unaligned_u64(out, in, n);
}

static void copy_bytes_bwd(uint8_t *out, const uint8_t *in, size_t n) {
    for (size_t i = n; i > 0U; --i) {
        out[i - 1U] = in[i - 1U];
    }
}

static void copy_backward_u64(uint8_t *out, const uint8_t *in, size_t n) {
    size_t tail = (uintptr_t)(out + n) & 7U;
    copy_bytes_bwd(out + n - tail, in + n - tail, tail);
    n -= tail;

    size_t words = n >> 3U;
    size_t head = n & 7U;
    uint64_t *d = (uint64_t *)(void *)(out + head);
    const uint64_t *s = (const uint64_t *)(const void *)(in + head);

    for (size_t i = words; i > 0U; --i) {
        d[i - 1U] = s[i - 1U];
    }
    copy_bytes_bwd(out, in, head);
}

void *memcpy(void *restrict dst, const void *restrict src, size_t n) {
    copy_forward((uint8_t *)dst, (const uint8_t *)src, n);
    return dst;
}

static void fill_aligned_u64(uint8_t *out, uint8_t byte, size_t n) {
    size_t prolog = (FT_ALIGN_BYTES - ((uintptr_t)out & 7U)) & 7U;
    for (size_t i = 0; i < prolog; ++i) {
        out[i] = byte;
    }
    out += prolog;
    n -= prolog;

    uint64_t word = SWAR_ONES * (uint64_t)byte;
    uint64_t *d = (uint64_t *)(void *)out;
    size_t words = n >> 3U;
    size_t i = 0;

    for (; i + 4U <= words; i += 4U) {
        d[i] = word;
        d[i + 1U] = word;
        d[i + 2U] = word;
        d[i + 3U] = word;
    }
    for (; i < words; ++i) {
        d[i] = word;
    }
    uint8_t *rem = out + (words << 3U);
    for (size_t j = 0; j < (n & 7U); ++j) {
        rem[j] = byte;
    }
}

void *memset(void *dst, int value, size_t n) {
    uint8_t *out = (uint8_t *)dst;
    uint8_t byte = (uint8_t)value;

    if (FT_UNLIKELY(n < WORD_THRESHOLD)) {
        for (size_t i = 0; i < n; ++i) {
            out[i] = byte;
        }
        return dst;
    }
    fill_aligned_u64(out, byte, n);
    return dst;
}

void *memmove(void *dst, const void *src, size_t n) {
    uint8_t *out = (uint8_t *)dst;
    const uint8_t *in = (const uint8_t *)src;

    if (FT_UNLIKELY(n == 0U || out == in)) {
        return dst;
    }
    /* Compara enderecos como inteiros para evitar UB entre objetos distintos. */
    uintptr_t dst_addr = (uintptr_t)out;
    uintptr_t src_addr = (uintptr_t)in;
    if (dst_addr < src_addr || (dst_addr - src_addr) >= n) {
        copy_forward(out, in, n);
        return dst;
    }
    if (n >= WORD_THRESHOLD && ((dst_addr + n) & 7U) == ((src_addr + n) & 7U)) {
        copy_backward_u64(out, in, n);
        return dst;
    }
    copy_bytes_bwd(out, in, n);
    return dst;
}

static int cmp_bytes(const uint8_t *a, const uint8_t *b, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        if (FT_UNLIKELY(a[i] != b[i])) {
            return (int)a[i] - (int)b[i];
        }
    }
    return 0;
}

static int cmp_aligned_u64(const uint8_t *a, const uint8_t *b, size_t n) {
    size_t prolog = (FT_ALIGN_BYTES - ((uintptr_t)a & 7U)) & 7U;
    int res = cmp_bytes(a, b, prolog);
    if (FT_UNLIKELY(res != 0)) {
        return res;
    }
    a += prolog;
    b += prolog;
    n -= prolog;

    const uint64_t *wa = (const uint64_t *)(const void *)a;
    const uint64_t *wb = (const uint64_t *)(const void *)b;
    size_t words = n >> 3U;

    for (size_t i = 0; i < words; ++i) {
        uint64_t diff = wa[i] ^ wb[i];
        if (FT_UNLIKELY(diff != 0U)) {
            /* Little-endian x86-64: byte divergente mais baixo esta em ctzll(diff) / 8. */
            size_t off = (i << 3U) + ((size_t)__builtin_ctzll(diff) >> 3U);
            return (int)a[off] - (int)b[off];
        }
    }
    return cmp_bytes(a + (words << 3U), b + (words << 3U), n & 7U);
}

int memcmp(const void *lhs, const void *rhs, size_t n) {
    const uint8_t *a = (const uint8_t *)lhs;
    const uint8_t *b = (const uint8_t *)rhs;

    if (n >= WORD_THRESHOLD && ((uintptr_t)a & 7U) == ((uintptr_t)b & 7U)) {
        return cmp_aligned_u64(a, b, n);
    }
    return cmp_bytes(a, b, n);
}

size_t strlen(const char *str) {
    const uint8_t *p = (const uint8_t *)str;

    while (((uintptr_t)p & 7U) != 0U) {
        if (FT_UNLIKELY(*p == 0U)) {
            return (size_t)(p - (const uint8_t *)str);
        }
        ++p;
    }

    const uint64_t *wp = (const uint64_t *)(const void *)p;
    for (;;) {
        uint64_t w = *wp;
        uint64_t zero_mask = (w - SWAR_ONES) & ~w & SWAR_HIGHS;
        if (FT_UNLIKELY(zero_mask != 0U)) {
            size_t idx = (size_t)__builtin_ctzll(zero_mask) >> 3U;
            return (size_t)((const uint8_t *)wp - (const uint8_t *)str) + idx;
        }
        ++wp;
    }
}

// NOLINTEND(misc-include-cleaner)