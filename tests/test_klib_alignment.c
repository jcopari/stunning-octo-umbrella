#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "klib.h"

#define SENTINEL 0xA5U
#define GUARD_SIZE 32U
#define MAX_LEN 136U
#define PAGE_SIZE 4096U

static void fill_pattern(uint8_t *buf, size_t len, uint8_t seed) {
    for (size_t i = 0; i < len; ++i) {
        buf[i] = (uint8_t)((i * 31U + seed) & 0xFFU);
    }
}

static void assert_guards(const uint8_t *buf, size_t start, size_t len, size_t total) {
    for (size_t i = 0; i < start; ++i) {
        assert(buf[i] == SENTINEL);
    }
    for (size_t i = start + len; i < total; ++i) {
        assert(buf[i] == SENTINEL);
    }
}

static void test_memcpy_offsets(void) {
    uint8_t src[GUARD_SIZE + MAX_LEN + GUARD_SIZE];
    uint8_t dst[GUARD_SIZE + MAX_LEN + GUARD_SIZE];
    fill_pattern(src, sizeof(src), 7U);

    for (size_t so = 0; so < 8U; ++so) {
        for (size_t doff = 0; doff < 8U; ++doff) {
            for (size_t len = 0; len <= MAX_LEN; len = (len < 20U) ? (len + 1U) : (len + 13U)) {
                memset(dst, (int)SENTINEL, sizeof(dst));
                void *ret = memcpy(dst + GUARD_SIZE + doff, src + GUARD_SIZE + so, len);
                assert(ret == dst + GUARD_SIZE + doff);
                assert_guards(dst, GUARD_SIZE + doff, len, sizeof(dst));
                assert(memcmp(dst + GUARD_SIZE + doff, src + GUARD_SIZE + so, len) == 0);
            }
        }
    }
}

static void test_memcpy_page_size(void) {
    static _Alignas(64) uint8_t src[PAGE_SIZE + 16U];
    static _Alignas(64) uint8_t dst[PAGE_SIZE + 16U];
    fill_pattern(src, sizeof(src), 19U);

    for (size_t so = 0; so < 8U; ++so) {
        for (size_t doff = 0; doff < 8U; ++doff) {
            memset(dst, (int)SENTINEL, sizeof(dst));
            memcpy(dst + doff, src + so, PAGE_SIZE);
            assert_guards(dst, doff, PAGE_SIZE, sizeof(dst));
            assert(memcmp(dst + doff, src + so, PAGE_SIZE) == 0);
        }
    }
}

static void test_memset_offsets(void) {
    uint8_t buf[GUARD_SIZE + MAX_LEN + GUARD_SIZE];

    for (size_t off = 0; off < 8U; ++off) {
        for (size_t len = 0; len <= MAX_LEN; ++len) {
            memset(buf, (int)SENTINEL, sizeof(buf));
            void *ret = memset(buf + GUARD_SIZE + off, 0x5C, len);
            assert(ret == buf + GUARD_SIZE + off);
            assert_guards(buf, GUARD_SIZE + off, len, sizeof(buf));
            for (size_t i = 0; i < len; ++i) {
                assert(buf[GUARD_SIZE + off + i] == 0x5CU);
            }
        }
    }
}

static void test_memmove_overlap_offsets(void) {
    uint8_t ref[256];
    uint8_t buf[256];

    for (size_t delta = 0; delta < 24U; ++delta) {
        for (size_t len = 0; len <= 128U; len = (len < 18U) ? (len + 1U) : (len + 11U)) {
            fill_pattern(ref, sizeof(ref), 3U);
            fill_pattern(buf, sizeof(buf), 3U);
            memmove(buf + 32U, buf + 32U + delta, len);
            for (size_t i = 0; i < len; ++i) {
                assert(buf[32U + i] == ref[32U + delta + i]);
            }

            fill_pattern(buf, sizeof(buf), 3U);
            memmove(buf + 32U + delta, buf + 32U, len);
            for (size_t i = 0; i < len; ++i) {
                assert(buf[32U + delta + i] == ref[32U + i]);
            }
        }
    }
}

static void test_memcmp_positions(void) {
    uint8_t a[128];
    uint8_t b[128];
    fill_pattern(a, sizeof(a), 11U);
    memcpy(b, a, sizeof(a));

    assert(memcmp(a, b, sizeof(a)) == 0);
    for (size_t off = 0; off < 8U; ++off) {
        for (size_t pos = 0; pos < 64U; ++pos) {
            b[off + pos] = 0xFEU;
            a[off + pos] = 0x7FU;
            assert(memcmp(a + off, b + off, 64U) < 0);
            assert(memcmp(b + off, a + off, 64U) > 0);
            a[off + pos] = (uint8_t)((((off + pos) * 31U) + 11U) & 0xFFU);
            b[off + pos] = a[off + pos];
        }
    }
    /* Offsets relativos diferentes (caminho cmp_bytes) e divergencia no ultimo byte. */
    fill_pattern(a, sizeof(a), 5U);
    memcpy(b + 1U, a, 64U);
    assert(memcmp(a, b + 1U, 64U) == 0);
    b[1U + 63U] ^= 0x01U;
    assert(memcmp(a, b + 1U, 64U) != 0);
}

static void test_strlen_swar_high_bytes(void) {
    uint8_t raw[64];
    for (size_t off = 0; off < 8U; ++off) {
        for (size_t len = 0; len <= 32U; ++len) {
            for (size_t i = 0; i < sizeof(raw); ++i) {
                raw[i] = (uint8_t)(0x80U + (i % 0x80U));
            }
            raw[off + len] = 0U;
            assert(strlen((const char *)(raw + off)) == len);
            if (len > 0U) {
                raw[off] = 0x01U;
                assert(strlen((const char *)(raw + off)) == len);
            }
        }
    }
}

int main(void) {
    test_memcpy_offsets();
    test_memcpy_page_size();
    test_memset_offsets();
    test_memmove_overlap_offsets();
    test_memcmp_positions();
    test_strlen_swar_high_bytes();
    puts("PASS [AC-06-ALIGN]: test_klib_alignment");
    return 0;
}
