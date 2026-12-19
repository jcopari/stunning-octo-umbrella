#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "klib.h"

static void test_memcpy(void) {
    const uint8_t src[6] = {1, 2, 3, 4, 5, 6};
    uint8_t dst[6] = {0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA};

    assert(memcpy(dst, src, 0) == dst);
    assert(dst[0] == 0xAA);

    assert(memcpy(dst, src, sizeof(src)) == dst);
    for (size_t i = 0; i < sizeof(src); ++i) {
        assert(dst[i] == src[i]);
    }
}

static void test_memset(void) {
    uint8_t buf[8] = {1, 2, 3, 4, 5, 6, 7, 8};

    assert(memset(buf, 0x5A, 0) == buf);
    assert(buf[0] == 1);

    assert(memset(buf, 0x5A, 5) == buf);
    for (size_t i = 0; i < 5; ++i) {
        assert(buf[i] == 0x5A);
    }
    assert(buf[5] == 6);
}

static void test_memmove_overlap(void) {
    uint8_t fwd[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    assert(memmove(fwd, fwd + 2, 0) == fwd);
    assert(memmove(fwd, fwd + 2, 6) == fwd);
    const uint8_t exp_fwd[10] = {2, 3, 4, 5, 6, 7, 6, 7, 8, 9};
    assert(memcmp(fwd, exp_fwd, sizeof(fwd)) == 0);

    uint8_t bwd[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
    assert(memmove(bwd + 2, bwd, 6) == bwd + 2);
    const uint8_t exp_bwd[10] = {0, 1, 0, 1, 2, 3, 4, 5, 8, 9};
    assert(memcmp(bwd, exp_bwd, sizeof(bwd)) == 0);

    uint8_t same[4] = {9, 8, 7, 6};
    assert(memmove(same, same, sizeof(same)) == same);
    assert(same[0] == 9 && same[3] == 6);
}

static void test_memcmp_unsigned(void) {
    const uint8_t a[3] = {0x01, 0x02, 0x03};
    const uint8_t b[3] = {0x01, 0x02, 0x03};
    const uint8_t low[1] = {0x7F};
    const uint8_t high[1] = {0x80};

    assert(memcmp(low, high, 0) == 0);
    assert(memcmp(a, b, sizeof(a)) == 0);
    assert(memcmp(low, high, 1) < 0);
    assert(memcmp(high, low, 1) > 0);
}

static void test_strlen(void) {
    assert(strlen("") == 0);
    assert(strlen("a") == 1);
    assert(strlen("ft_kernel") == 9);
}

int main(void) {
    test_memcpy();
    test_memset();
    test_memmove_overlap();
    test_memcmp_unsigned();
    test_strlen();
    printf("PASS [AC-06]: test_klib\n");
    return 0;
}
