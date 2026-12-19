#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "boot_info.h"
#include "memory_map.h"
#include "mmap_norm.h"

#define EFI_DESC_SIZE_STD 40U
#define EFI_DESC_SIZE_OVMF 48U

typedef struct DescSpec {
    uint32_t type;
    uint64_t phys_base;
    uint64_t num_pages;
} DescSpec;

static void put_efi_desc(uint8_t *raw, size_t idx, size_t desc_size, const DescSpec *s) {
    uint8_t *p = raw + idx * desc_size;
    memset(p, 0xCC, desc_size); /* lixo em bytes extras deve ser ignorado */
    uint32_t pad = 0;
    uint64_t virt = 0;
    uint64_t attr = 0;
    memcpy(p + 0, &s->type, sizeof(s->type));
    memcpy(p + 4, &pad, sizeof(pad));
    memcpy(p + 8, &s->phys_base, sizeof(s->phys_base));
    memcpy(p + 16, &virt, sizeof(virt));
    memcpy(p + 24, &s->num_pages, sizeof(s->num_pages));
    memcpy(p + 32, &attr, sizeof(attr));
}

static void test_empty_and_null_and_desc_size(void) {
    MemoryRegion out_buf[8];
    MmapOutBuffer out = {.entries = out_buf, .capacity = 8, .count = 99, .max_ram_end = 99};
    MmapRawInput empty = {.buf = NULL, .buf_size = 0, .desc_size = EFI_DESC_SIZE_OVMF};

    assert(mmap_normalize(&empty, &out) == MMAP_NORM_OK);
    assert(out.count == 0);
    assert(out.max_ram_end == 0);

    assert(mmap_normalize(NULL, &out) == MMAP_NORM_ERR_NULL);
    assert(mmap_normalize(&empty, NULL) == MMAP_NORM_ERR_NULL);

    uint8_t raw[EFI_DESC_SIZE_OVMF];
    MmapRawInput bad_ds = {.buf = raw, .buf_size = sizeof(raw), .desc_size = 32U};
    assert(mmap_normalize(&bad_ds, &out) == MMAP_NORM_ERR_DESC_SIZE);
    bad_ds.desc_size = 0U;
    assert(mmap_normalize(&bad_ds, &out) == MMAP_NORM_ERR_DESC_SIZE);
}

static void test_alignment_overflow_and_zero_filter(void) {
    uint8_t raw[2U * EFI_DESC_SIZE_STD];
    MemoryRegion out_buf[4];
    MmapOutBuffer out = {.entries = out_buf, .capacity = 4, .count = 0, .max_ram_end = 0};

    DescSpec zero_pg = {7U, 0x100000, 0};
    DescSpec valid_pg = {7U, 0x200000, 4};
    put_efi_desc(raw, 0, EFI_DESC_SIZE_STD, &zero_pg);
    put_efi_desc(raw, 1, EFI_DESC_SIZE_STD, &valid_pg);
    MmapRawInput in = {.buf = raw, .buf_size = sizeof(raw), .desc_size = EFI_DESC_SIZE_STD};
    assert(mmap_normalize(&in, &out) == MMAP_NORM_OK);
    assert(out.count == 1);
    assert(out_buf[0].phys_base == 0x200000);
    assert(out_buf[0].length == 4U * KERNEL_PAGE_SIZE);
    assert(out_buf[0].reserved == 0U);

    DescSpec misalign = {7U, 0x100001, 2};
    put_efi_desc(raw, 0, EFI_DESC_SIZE_STD, &misalign);
    in.buf_size = EFI_DESC_SIZE_STD;
    assert(mmap_normalize(&in, &out) == MMAP_NORM_ERR_ALIGNMENT);

    DescSpec mul_ovf = {7U, 0x100000, UINT64_MAX};
    put_efi_desc(raw, 0, EFI_DESC_SIZE_STD, &mul_ovf);
    assert(mmap_normalize(&in, &out) == MMAP_NORM_ERR_OVERFLOW);

    DescSpec add_ovf = {7U, UINT64_MAX - 0xFFFU, 2};
    put_efi_desc(raw, 0, EFI_DESC_SIZE_STD, &add_ovf);
    assert(mmap_normalize(&in, &out) == MMAP_NORM_ERR_OVERFLOW);
}

static void test_sort_merge_and_ovmf_stride(void) {
    uint8_t raw[5U * EFI_DESC_SIZE_OVMF];
    DescSpec specs[5] = {
        {11U, UINT64_C(0xFE000000), 16}, /* MMIO alto (fora de max_ram_end) */
        {7U, 0x202000, 2},               /* adjacente apos 0x200000 */
        {4U, 0x204000, 4},               /* tipo diferente -> nao funde */
        {7U, 0x200000, 2},               /* fora de ordem */
        {9U, 0x208000, 1},               /* ACPI reclaim -> mesmo kind que BootServices */
    };
    for (size_t i = 0; i < 5; ++i) {
        put_efi_desc(raw, i, EFI_DESC_SIZE_OVMF, &specs[i]);
    }
    MemoryRegion out_buf[8];
    MmapOutBuffer out = {.entries = out_buf, .capacity = 8, .count = 0, .max_ram_end = 0};
    MmapRawInput in = {.buf = raw, .buf_size = sizeof(raw), .desc_size = EFI_DESC_SIZE_OVMF};

    assert(mmap_normalize(&in, &out) == MMAP_NORM_OK);
    assert(out.count == 3);
    assert(out_buf[0].phys_base == 0x200000 && out_buf[0].length == 0x4000);
    assert(out_buf[0].kind == MEM_REGION_USABLE && out_buf[0].reserved == 0);
    assert(out_buf[1].phys_base == 0x204000 && out_buf[1].length == 0x5000);
    assert(out_buf[1].kind == MEM_REGION_RECLAIMABLE && out_buf[1].reserved == 0);
    assert(out_buf[2].phys_base == UINT64_C(0xFE000000) && out_buf[2].kind == MEM_REGION_MMIO);
    assert(out_buf[2].reserved == 0);
    assert(out.max_ram_end == 0x209000);
}

static void test_overlap_and_capacity(void) {
    uint8_t raw[3U * EFI_DESC_SIZE_OVMF];
    DescSpec overlap[2] = {
        {7U, 0x100000, 4},
        {11U, 0x102000, 2},
    };
    put_efi_desc(raw, 0, EFI_DESC_SIZE_OVMF, &overlap[0]);
    put_efi_desc(raw, 1, EFI_DESC_SIZE_OVMF, &overlap[1]);
    MemoryRegion out_buf[2];
    MmapOutBuffer out = {.entries = out_buf, .capacity = 2, .count = 0, .max_ram_end = 0};
    MmapRawInput in = {
        .buf = raw, .buf_size = 2U * EFI_DESC_SIZE_OVMF, .desc_size = EFI_DESC_SIZE_OVMF};
    assert(mmap_normalize(&in, &out) == MMAP_NORM_ERR_OVERLAP);

    DescSpec cap[3] = {
        {7U, 0x100000, 1},
        {4U, 0x101000, 1},
        {7U, 0x102000, 1},
    };
    for (size_t i = 0; i < 3; ++i) {
        put_efi_desc(raw, i, EFI_DESC_SIZE_OVMF, &cap[i]);
    }
    in.buf_size = sizeof(raw);
    assert(mmap_normalize(&in, &out) == MMAP_NORM_ERR_CAPACITY);
}

static void test_efi_kind_mapping(void) {
    assert(mmap_kind_from_efi(0U) == MEM_REGION_RESERVED);
    assert(mmap_kind_from_efi(1U) == MEM_REGION_KERNEL_AND_MODULES);
    assert(mmap_kind_from_efi(2U) == MEM_REGION_KERNEL_AND_MODULES);
    assert(mmap_kind_from_efi(3U) == MEM_REGION_RECLAIMABLE);
    assert(mmap_kind_from_efi(4U) == MEM_REGION_RECLAIMABLE);
    assert(mmap_kind_from_efi(5U) == MEM_REGION_RESERVED);
    assert(mmap_kind_from_efi(6U) == MEM_REGION_RESERVED);
    assert(mmap_kind_from_efi(7U) == MEM_REGION_USABLE);
    assert(mmap_kind_from_efi(8U) == MEM_REGION_RESERVED);
    assert(mmap_kind_from_efi(9U) == MEM_REGION_RECLAIMABLE);
    assert(mmap_kind_from_efi(10U) == MEM_REGION_RESERVED);
    assert(mmap_kind_from_efi(11U) == MEM_REGION_MMIO);
    assert(mmap_kind_from_efi(12U) == MEM_REGION_MMIO);
    assert(mmap_kind_from_efi(13U) == MEM_REGION_RESERVED);
    assert(mmap_kind_from_efi(14U) == MEM_REGION_RESERVED);
    assert(mmap_kind_from_efi(99U) == MEM_REGION_RESERVED);
}

static void test_incremental_bsearch_and_merge(void) {
    uint8_t raw[4U * EFI_DESC_SIZE_OVMF];
    DescSpec descs[4] = {
        {7U, 0x102000, 1}, /* entra primeiro */
        {7U, 0x100000, 1}, /* busca binaria: pos 0 */
        {7U, 0x101000, 1}, /* ponte: merge left+cur+right em 1 regiao */
        {4U, 0x200000, 1}, /* tipo distinto no fim */
    };
    for (size_t i = 0; i < 4; ++i) {
        put_efi_desc(raw, i, EFI_DESC_SIZE_OVMF, &descs[i]);
    }
    MemoryRegion out_buf[2];
    MmapOutBuffer out = {.entries = out_buf, .capacity = 2, .count = 0, .max_ram_end = 0};
    MmapRawInput in = {.buf = raw, .buf_size = sizeof(raw), .desc_size = EFI_DESC_SIZE_OVMF};
    assert(mmap_normalize(&in, &out) == MMAP_NORM_OK);
    assert(out.count == 2);
    assert(out_buf[0].phys_base == 0x100000 && out_buf[0].length == 0x3000);
    assert(out_buf[1].phys_base == 0x200000 && out_buf[1].kind == MEM_REGION_RECLAIMABLE);

    DescSpec ov[3] = {
        {7U, 0x102000, 2},
        {7U, 0x100000, 1},
        {11U, 0x102000, 1}, /* overlap no caminho incremental (desc_count=3 > cap=2) */
    };
    for (size_t i = 0; i < 3; ++i) {
        put_efi_desc(raw, i, EFI_DESC_SIZE_OVMF, &ov[i]);
    }
    in.buf_size = 3U * EFI_DESC_SIZE_OVMF;
    assert(mmap_normalize(&in, &out) == MMAP_NORM_ERR_OVERLAP);
}

int main(void) {
    test_empty_and_null_and_desc_size();
    test_alignment_overflow_and_zero_filter();
    test_sort_merge_and_ovmf_stride();
    test_overlap_and_capacity();
    test_incremental_bsearch_and_merge();
    test_efi_kind_mapping();
    printf("PASS [AC-1.03]: test_boot_mmap\n");
    return 0;
}
