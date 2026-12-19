#include <assert.h>
#include <stdint.h>
#include <stdio.h>

#include "memory_map.h"

static void test_constants(void) {
    assert(KERNEL_USER_BASE == UINT64_C(0x0000000000400000));
    assert(KERNEL_USER_END == UINT64_C(0x00007FFFFFFFFFFF));
    assert(KERNEL_HHDM_BASE == UINT64_C(0xFFFF800000000000));
    assert(KERNEL_HHDM_END == UINT64_C(0xFFFF8FFFFFFFFFFF));
    assert(KERNEL_HEAP_BASE == UINT64_C(0xFFFF900000000000));
    assert(KERNEL_HEAP_END == UINT64_C(0xFFFF9FFFFFFFFFFF));
    assert(KERNEL_IMAGE_BASE == UINT64_C(0xFFFFFFFF80000000));
    assert(KERNEL_IMAGE_END == UINT64_C(0xFFFFFFFFFFFFFFFF));
    assert(KERNEL_PAGE_SIZE == UINT64_C(0x1000));
}

static void test_ordering_and_alignment(void) {
    assert(KERNEL_USER_BASE < KERNEL_USER_END);
    assert(KERNEL_USER_END < KERNEL_HHDM_BASE);
    assert(KERNEL_HHDM_BASE < KERNEL_HHDM_END);
    assert(KERNEL_HHDM_END < KERNEL_HEAP_BASE);
    assert(KERNEL_HEAP_BASE < KERNEL_HEAP_END);
    assert(KERNEL_HEAP_END < KERNEL_IMAGE_BASE);
    assert(KERNEL_IMAGE_BASE < KERNEL_IMAGE_END);

    assert((KERNEL_USER_BASE % KERNEL_PAGE_SIZE) == 0);
    assert((KERNEL_HHDM_BASE % KERNEL_PAGE_SIZE) == 0);
    assert((KERNEL_HEAP_BASE % KERNEL_PAGE_SIZE) == 0);
    assert((KERNEL_IMAGE_BASE % KERNEL_PAGE_SIZE) == 0);
}

static void test_canonical_helper(void) {
    assert(is_canonical_addr(UINT64_C(0x0000000000000000)));
    assert(is_canonical_addr(KERNEL_USER_BASE));
    assert(is_canonical_addr(KERNEL_USER_END));
    assert(is_canonical_addr(KERNEL_HHDM_BASE));
    assert(is_canonical_addr(KERNEL_HHDM_END));
    assert(is_canonical_addr(KERNEL_HEAP_BASE));
    assert(is_canonical_addr(KERNEL_HEAP_END));
    assert(is_canonical_addr(KERNEL_IMAGE_BASE));
    assert(is_canonical_addr(KERNEL_IMAGE_END));

    assert(!is_canonical_addr(UINT64_C(0x0000800000000000)));
    assert(!is_canonical_addr(UINT64_C(0xFFFF7FFFFFFFFFFF)));
    assert(!is_canonical_addr(UINT64_C(0x0001000000000000)));
    assert(!is_canonical_addr(UINT64_C(0xFFFE800000000000)));
    assert(!is_canonical_addr(UINT64_C(0x8000000000000000)));
}

int main(void) {
    test_constants();
    test_ordering_and_alignment();
    test_canonical_helper();
    printf("PASS [AC-04]: test_memory_map\n");
    return 0;
}
