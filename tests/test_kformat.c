#include <assert.h>
#include <limits.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "kformat.h"

static int call_kvsnprintf(char *buf, size_t size, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    int ret = kvsnprintf(buf, size, fmt, ap);
    va_end(ap);
    return ret;
}

static void test_char_and_string(void) {
    char buf[64];

    assert(ksnprintf(buf, sizeof(buf), "%c-%c-%c", 'A', '0', '\n') == 5);
    assert(strcmp(buf, "A-0-\n") == 0);

    assert(ksnprintf(buf, sizeof(buf), "hello %s!", "kernel") == 13);
    assert(strcmp(buf, "hello kernel!") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%s", "") == 0);
    assert(strcmp(buf, "") == 0);

    const char *null_str = NULL;
    assert(ksnprintf(buf, sizeof(buf), "s=%s", null_str) == 8);
    assert(strcmp(buf, "s=(null)") == 0);

    assert(ksnprintf(buf, sizeof(buf), "100%% ok") == 7);
    assert(strcmp(buf, "100% ok") == 0);
}

static void test_signed_integers(void) {
    char buf[64];

    assert(ksnprintf(buf, sizeof(buf), "%d", 0) == 1);
    assert(strcmp(buf, "0") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%d %i", 42, -1234) == 8);
    assert(strcmp(buf, "42 -1234") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%d", INT_MIN) == 11);
    assert(strcmp(buf, "-2147483648") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%i", INT_MAX) == 10);
    assert(strcmp(buf, "2147483647") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%lld", (long long)INT64_MIN) == 20);
    assert(strcmp(buf, "-9223372036854775808") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%lld", (long long)INT64_MAX) == 19);
    assert(strcmp(buf, "9223372036854775807") == 0);
}

static void test_unsigned_and_hex(void) {
    char buf[64];

    assert(ksnprintf(buf, sizeof(buf), "%u", 0U) == 1);
    assert(strcmp(buf, "0") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%u", UINT_MAX) == 10);
    assert(strcmp(buf, "4294967295") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%x %X", 0xDEADBEEFU, 0xCAFEBABEU) == 17);
    assert(strcmp(buf, "deadbeef CAFEBABE") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%x", 0U) == 1);
    assert(strcmp(buf, "0") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%lu", (unsigned long)UINT64_MAX) == 20);
    assert(strcmp(buf, "18446744073709551615") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%lx", (unsigned long)UINT64_MAX) == 16);
    assert(strcmp(buf, "ffffffffffffffff") == 0);
}

static void test_pointers(void) {
    char buf[64];

    const void *null_ptr = NULL;
    assert(ksnprintf(buf, sizeof(buf), "%p", null_ptr) == 18);
    assert(strcmp(buf, "0x0000000000000000") == 0);

    const void *high_ptr = (const void *)(uintptr_t)UINT64_C(0xDEADBEEFCAFEBABE);
    assert(ksnprintf(buf, sizeof(buf), "%p", high_ptr) == 18);
    assert(strcmp(buf, "0xdeadbeefcafebabe") == 0);

    const void *small_ptr = (const void *)(uintptr_t)UINT64_C(0x1234);
    assert(ksnprintf(buf, sizeof(buf), "%p", small_ptr) == 18);
    assert(strcmp(buf, "0x0000000000001234") == 0);
}

static void test_width_and_zero_pad(void) {
    char buf[64];

    assert(ksnprintf(buf, sizeof(buf), "%04u", 42U) == 4);
    assert(strcmp(buf, "0042") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%08x", 0x1AU) == 8);
    assert(strcmp(buf, "0000001a") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%08X", 0x1AU) == 8);
    assert(strcmp(buf, "0000001A") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%5s", "hi") == 5);
    assert(strcmp(buf, "   hi") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%5s", "hello!") == 6);
    assert(strcmp(buf, "hello!") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%05d", -7) == 5);
    assert(strcmp(buf, "-0007") == 0);

    assert(ksnprintf(buf, sizeof(buf), "%04d", 12345) == 5);
    assert(strcmp(buf, "12345") == 0);
}

static void test_truncation(void) {
    char buf[16];
    memset(buf, 0x5A, sizeof(buf));

    assert(ksnprintf(NULL, 0, "abcdef") == 6);
    assert(ksnprintf(buf, 0, "abcdef") == 6);
    assert((unsigned char)buf[0] == 0x5A);

    assert(ksnprintf(buf, 1, "abcdef") == 6);
    assert(buf[0] == '\0');
    assert((unsigned char)buf[1] == 0x5A);

    memset(buf, 0x5A, sizeof(buf));
    assert(ksnprintf(buf, 4, "abcdef") == 6);
    assert(strcmp(buf, "abc") == 0);
    assert((unsigned char)buf[4] == 0x5A);

    memset(buf, 0x5A, sizeof(buf));
    assert(ksnprintf(buf, 7, "abcdef") == 6);
    assert(strcmp(buf, "abcdef") == 0);
    assert((unsigned char)buf[7] == 0x5A);
}

static void test_kvsnprintf_and_unknown_spec(void) {
    char buf[64];

    int ret = call_kvsnprintf(buf, sizeof(buf), "%s:%04u:%x", "cpu", 3U, 0x2AU);
    assert(ret == 11);
    assert(strcmp(buf, "cpu:0003:2a") == 0);

    memset(buf, 0x5A, sizeof(buf));
    ret = ksnprintf(buf, sizeof(buf), "a%qb");
    assert(ret >= 0);
    assert(memchr(buf, '\0', sizeof(buf)) != NULL);
    assert((size_t)ret == strlen(buf));

    memset(buf, 0x5A, sizeof(buf));
    ret = ksnprintf(buf, sizeof(buf), "end%");
    assert(ret >= 0);
    assert(memchr(buf, '\0', sizeof(buf)) != NULL);
    assert((size_t)ret == strlen(buf));
}

int main(void) {
    test_char_and_string();
    test_signed_integers();
    test_unsigned_and_hex();
    test_pointers();
    test_width_and_zero_pad();
    test_truncation();
    test_kvsnprintf_and_unknown_spec();
    printf("PASS [AC-2A.01]: test_kformat\n");
    return 0;
}
