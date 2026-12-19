#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#include "boot_info.h"
#include "memory_map.h"

_Static_assert(sizeof(MemoryRegion) == 24, "MemoryRegion ABI size");
_Static_assert(_Alignof(BootInfo) <= 8, "BootInfo alignment");

static BootInfo make_valid_info(const MemoryRegion *regions, uint64_t count) {
    BootInfo info = {
        .magic = FT_BOOT_INFO_MAGIC,
        .version = FT_BOOT_INFO_VERSION,
        .struct_size = (uint32_t)sizeof(BootInfo),
        .hhdm_offset = KERNEL_HHDM_BASE,
        .rsdp_phys = 0,
        .mmap = {.entries = regions, .count = count},
        .framebuffer = {.phys_base = 0,
                        .width = 0,
                        .height = 0,
                        .pitch = 0,
                        .bpp = 0,
                        .format = PIXEL_FORMAT_UNKNOWN},
        .initrd = {.phys_base = 0, .size = 0},
    };
    return info;
}

static void test_valid_cases(void) {
    const MemoryRegion regions[1] = {
        {.phys_base = 0x100000, .length = 0x10000, .kind = MEM_REGION_USABLE, .reserved = 0},
    };
    BootInfo with_mmap = make_valid_info(regions, 1);
    assert(boot_info_validate(&with_mmap) == BOOT_INFO_OK);

    BootInfo empty_mmap = make_valid_info(NULL, 0);
    assert(boot_info_validate(&empty_mmap) == BOOT_INFO_OK);
}

static void test_null_and_alignment(void) {
    assert(boot_info_validate(NULL) == BOOT_INFO_ERR_NULL);

    _Alignas(16) uint8_t raw[sizeof(BootInfo) + 8];
    for (size_t i = 0; i < sizeof(raw); ++i) {
        raw[i] = 0;
    }
    const BootInfo *unaligned = (const BootInfo *)(raw + 1);
    assert(((uintptr_t)unaligned % 8) != 0);
    assert(boot_info_validate(unaligned) == BOOT_INFO_ERR_ALIGNMENT);
}

static void test_header_errors(void) {
    BootInfo info = make_valid_info(NULL, 0);
    info.magic = FT_BOOT_INFO_MAGIC ^ UINT64_C(1);
    assert(boot_info_validate(&info) == BOOT_INFO_ERR_MAGIC);

    info = make_valid_info(NULL, 0);
    info.version = FT_BOOT_INFO_VERSION + 1;
    assert(boot_info_validate(&info) == BOOT_INFO_ERR_VERSION);

    info = make_valid_info(NULL, 0);
    info.struct_size = (uint32_t)(sizeof(BootInfo) - 1);
    assert(boot_info_validate(&info) == BOOT_INFO_ERR_SIZE);
}

static void test_hhdm_and_mmap_errors(void) {
    BootInfo info = make_valid_info(NULL, 0);
    info.hhdm_offset = UINT64_C(0x0000800000000000);
    assert(boot_info_validate(&info) == BOOT_INFO_ERR_HHDM);

    info = make_valid_info(NULL, 0);
    info.hhdm_offset = UINT64_C(0x0000000000400000);
    assert(boot_info_validate(&info) == BOOT_INFO_ERR_HHDM);

    info = make_valid_info(NULL, 1);
    assert(boot_info_validate(&info) == BOOT_INFO_ERR_MMAP);
}

int main(void) {
    test_valid_cases();
    test_null_and_alignment();
    test_header_errors();
    test_hhdm_and_mmap_errors();
    printf("PASS [AC-05]: test_boot_info\n");
    return 0;
}
