#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "boot_info.h"
#include "elf_loader.h"
#include "memory_map.h"
#include "mmap_norm.h"
#include "paging_builder.h"

#define INT_ARENA_PAGES 128U
#define INT_ARENA_BASE UINT64_C(0x00200000)
#define INT_TWO_MIB UINT64_C(0x00200000)
#define EFI_DESC_OVMF 48U

typedef struct BumpArena {
    _Alignas(4096) uint8_t mem[INT_ARENA_PAGES * 4096U];
    size_t used_pages;
} BumpArena;

static int bump_alloc_pages(void *ctx, size_t pages, uint64_t *out_phys) {
    BumpArena *a = (BumpArena *)ctx;
    if (pages == 0 || pages > INT_ARENA_PAGES - a->used_pages) {
        return -1;
    }
    *out_phys = INT_ARENA_BASE + (uint64_t)(a->used_pages * 4096U);
    a->used_pages += pages;
    return 0;
}

static int bump_alloc_zeroed_page(void *ctx, uint64_t *out_phys) {
    uint64_t phys = 0;
    if (bump_alloc_pages(ctx, 1, &phys) != 0) {
        return -1;
    }
    BumpArena *a = (BumpArena *)ctx;
    memset(&a->mem[phys - INT_ARENA_BASE], 0, 4096U);
    *out_phys = phys;
    return 0;
}

static void *bump_phys_to_ptr(void *ctx, uint64_t phys) {
    BumpArena *a = (BumpArena *)ctx;
    if (phys < INT_ARENA_BASE || phys - INT_ARENA_BASE >= sizeof(a->mem)) {
        return NULL;
    }
    return &a->mem[phys - INT_ARENA_BASE];
}

static void put_u16(uint8_t *p, uint16_t v) {
    memcpy(p, &v, sizeof(v));
}

static void put_u32(uint8_t *p, uint32_t v) {
    memcpy(p, &v, sizeof(v));
}

static void put_u64(uint8_t *p, uint64_t v) {
    memcpy(p, &v, sizeof(v));
}

static void write_ehdr(uint8_t *img) {
    img[0] = 0x7FU;
    img[1] = 'E';
    img[2] = 'L';
    img[3] = 'F';
    img[4] = 2U;
    img[5] = 1U;
    img[6] = 1U;
    put_u16(img + 16, 2U);
    put_u16(img + 18, 62U);
    put_u32(img + 20, 1U);
    put_u64(img + 24, KERNEL_IMAGE_BASE);
    put_u64(img + 32, 64U);
    put_u16(img + 52, 64U);
    put_u16(img + 54, 56U);
    put_u16(img + 56, 3U);
}

static size_t build_kernel_elf(uint8_t *img, size_t cap) {
    memset(img, 0, cap);
    write_ehdr(img);
    uint32_t flags[3] = {ELF_PF_R | ELF_PF_X, ELF_PF_R, ELF_PF_R | ELF_PF_W};
    uint64_t filesz[3] = {16, 16, 8};
    uint64_t memsz[3] = {16, 16, 128};
    for (size_t i = 0; i < 3; ++i) {
        uint8_t *p = img + 64U + i * 56U;
        uint64_t va = KERNEL_IMAGE_BASE + i * KERNEL_PAGE_SIZE;
        put_u32(p + 0, 1U);
        put_u32(p + 4, flags[i]);
        put_u64(p + 8, 0x1000U + i * 0x100U);
        put_u64(p + 16, va);
        put_u64(p + 24, va);
        put_u64(p + 32, filesz[i]);
        put_u64(p + 40, memsz[i]);
        put_u64(p + 48, KERNEL_PAGE_SIZE);
    }
    return 0x1400U;
}

static void put_desc(uint8_t *raw, size_t idx, uint32_t type, uint64_t phys) {
    uint8_t *p = raw + idx * EFI_DESC_OVMF;
    uint64_t pages = 16U;
    memset(p, 0, EFI_DESC_OVMF);
    memcpy(p + 0, &type, sizeof(type));
    memcpy(p + 8, &phys, sizeof(phys));
    memcpy(p + 24, &pages, sizeof(pages));
}

static uint64_t align_up_2m(uint64_t v) {
    return (v + (INT_TWO_MIB - 1U)) & ~(INT_TWO_MIB - 1U);
}

static void fill_raw_mmap(uint8_t *raw_mmap) {
    put_desc(raw_mmap, 0, 7U, 0x100000);    /* USABLE */
    put_desc(raw_mmap, 1, 2U, 0x200000);    /* KERNEL_AND_MODULES */
    put_desc(raw_mmap, 2, 9U, 0x280000);    /* RECLAIMABLE */
    put_desc(raw_mmap, 3, 11U, 0xFE000000); /* MMIO alto */
}

static void build_and_verify_boot_info(const MemoryRegion *regions, uint64_t count) {
    BootInfo info = {
        .magic = FT_BOOT_INFO_MAGIC,
        .version = FT_BOOT_INFO_VERSION,
        .struct_size = (uint32_t)sizeof(BootInfo),
        .hhdm_offset = KERNEL_HHDM_BASE,
        .rsdp_phys = 0,
        .mmap = {.entries = regions, .count = count},
        .framebuffer = {.format = PIXEL_FORMAT_UNKNOWN},
        .initrd = {.phys_base = 0, .size = 0},
    };
    assert(boot_info_validate(&info) == BOOT_INFO_OK);

    info.hhdm_offset = UINT64_C(0x0000800000000000);
    assert(boot_info_validate(&info) == BOOT_INFO_ERR_HHDM);
}

static void run_paging_step(BumpArena *arena, const LoadedKernel *loaded, uint64_t max_ram_end) {
    PhysRange id_ranges[2] = {
        {.phys_start = INT_ARENA_BASE, .length = 0x8000, .writable = false, .executable = true},
        {.phys_start = INT_ARENA_BASE + 0x8000,
         .length = 0x8000,
         .writable = true,
         .executable = false},
    };
    PagingRequest pg_req = {
        .kernel = loaded,
        .hhdm_size = align_up_2m(max_ram_end),
        .identity_ranges = id_ranges,
        .identity_count = 2,
    };
    PageAllocOps pg_ops = {
        .ctx = arena,
        .alloc_zeroed_page = bump_alloc_zeroed_page,
        .phys_to_ptr = bump_phys_to_ptr,
    };
    uint64_t pml4_phys = 0;
    assert(paging_build_pml4(&pg_req, &pg_ops, &pml4_phys) == PAGING_OK);
    assert(pml4_phys != 0 && (pml4_phys % KERNEL_PAGE_SIZE) == 0);
}

static void test_integrated_boot_info(void) {
    uint8_t elf_img[0x2000];
    size_t elf_sz = build_kernel_elf(elf_img, sizeof(elf_img));

    BumpArena arena = {.used_pages = 0};
    ElfAllocOps elf_ops = {
        .ctx = &arena, .alloc_pages = bump_alloc_pages, .phys_to_ptr = bump_phys_to_ptr};
    ElfBuffer elf_buf = {.data = elf_img, .size = elf_sz};
    LoadedKernel loaded = {0};
    assert(elf_load_kernel(&elf_buf, &elf_ops, &loaded) == ELF_LOAD_OK);

    uint8_t raw_mmap[4U * EFI_DESC_OVMF];
    fill_raw_mmap(raw_mmap);
    MemoryRegion regions[16];
    MmapRawInput mmap_in = {
        .buf = raw_mmap, .buf_size = sizeof(raw_mmap), .desc_size = EFI_DESC_OVMF};
    MmapOutBuffer mmap_out = {.entries = regions, .capacity = 16, .count = 0, .max_ram_end = 0};
    assert(mmap_normalize(&mmap_in, &mmap_out) == MMAP_NORM_OK);
    assert(mmap_out.count == 4);
    for (size_t i = 0; i < mmap_out.count; ++i) {
        assert(regions[i].reserved == 0U);
    }

    run_paging_step(&arena, &loaded, mmap_out.max_ram_end);
    build_and_verify_boot_info(regions, mmap_out.count);
}

int main(void) {
    test_integrated_boot_info();
    printf("PASS [AC-1.05]: test_boot_integration\n");
    return 0;
}
