#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "elf_loader.h"
#include "memory_map.h"

#define TEST_ELF_ARENA_SIZE (64U * 4096U)
#define TEST_PHYS_BASE UINT64_C(0x00200000)

typedef struct TestArena {
    uint8_t mem[TEST_ELF_ARENA_SIZE];
    size_t used;
    bool fail_alloc;
} TestArena;

typedef struct PhdrSpec {
    uint32_t type;
    uint32_t flags;
    uint64_t offset;
    uint64_t vaddr;
    uint64_t filesz;
    uint64_t memsz;
} PhdrSpec;

static int arena_alloc_pages(void *ctx, size_t pages, uint64_t *out_phys) {
    TestArena *a = (TestArena *)ctx;
    if (a->fail_alloc || pages == 0 || pages > (TEST_ELF_ARENA_SIZE / 4096U)) {
        return -1;
    }
    size_t bytes = pages * 4096U;
    if (bytes > TEST_ELF_ARENA_SIZE - a->used) {
        return -1;
    }
    *out_phys = TEST_PHYS_BASE + a->used;
    a->used += bytes;
    return 0;
}

static void *arena_phys_to_ptr(void *ctx, uint64_t phys) {
    TestArena *a = (TestArena *)ctx;
    if (phys < TEST_PHYS_BASE || phys - TEST_PHYS_BASE >= TEST_ELF_ARENA_SIZE) {
        return NULL;
    }
    return &a->mem[phys - TEST_PHYS_BASE];
}

static ElfAllocOps make_ops(TestArena *a, bool fail_alloc) {
    memset(a->mem, 0xAA, sizeof(a->mem));
    a->used = 0;
    a->fail_alloc = fail_alloc;
    ElfAllocOps ops = {
        .ctx = a, .alloc_pages = arena_alloc_pages, .phys_to_ptr = arena_phys_to_ptr};
    return ops;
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

static void write_ehdr(uint8_t *buf, uint64_t entry, uint16_t phnum) {
    memset(buf, 0, 64);
    buf[0] = 0x7FU;
    buf[1] = 'E';
    buf[2] = 'L';
    buf[3] = 'F';
    buf[4] = 2U;            /* ELFCLASS64 */
    buf[5] = 1U;            /* ELFDATA2LSB */
    buf[6] = 1U;            /* EV_CURRENT */
    put_u16(buf + 16, 2U);  /* ET_EXEC */
    put_u16(buf + 18, 62U); /* EM_X86_64 */
    put_u32(buf + 20, 1U);  /* EV_CURRENT */
    put_u64(buf + 24, entry);
    put_u64(buf + 32, 64U); /* e_phoff */
    put_u16(buf + 52, 64U); /* e_ehsize */
    put_u16(buf + 54, 56U); /* e_phentsize */
    put_u16(buf + 56, phnum);
}

static void write_phdr(uint8_t *buf, size_t idx, const PhdrSpec *s) {
    uint8_t *p = buf + 64U + idx * 56U;
    memset(p, 0, 56);
    put_u32(p + 0, s->type);
    put_u32(p + 4, s->flags);
    put_u64(p + 8, s->offset);
    put_u64(p + 16, s->vaddr);
    put_u64(p + 24, s->vaddr);
    put_u64(p + 32, s->filesz);
    put_u64(p + 40, s->memsz);
    put_u64(p + 48, KERNEL_PAGE_SIZE);
}

static size_t build_valid_3seg(uint8_t *img, size_t img_cap) {
    memset(img, 0, img_cap);
    write_ehdr(img, KERNEL_IMAGE_BASE, 3);
    PhdrSpec segs[3] = {
        {1U, ELF_PF_R | ELF_PF_X, 0x1000, KERNEL_IMAGE_BASE, 16, 16},
        {1U, ELF_PF_R, 0x1100, KERNEL_IMAGE_BASE + 0x1000, 12, 12},
        {1U, ELF_PF_R | ELF_PF_W, 0x1200, KERNEL_IMAGE_BASE + 0x2000, 8, 64},
    };
    for (size_t i = 0; i < 3; ++i) {
        write_phdr(img, i, &segs[i]);
    }
    memset(img + 0x1000, 0x90, 16);
    memcpy(img + 0x1100, "FT_RODATA_OK", 12);
    memcpy(img + 0x1200, "\x11\x22\x33\x44\x55\x66\x77\x88", 8);
    return 0x1400;
}

static void assert_seg_zeroed(const uint8_t *page, size_t data_len) {
    for (size_t i = data_len; i < 4096U; ++i) {
        assert(page[i] == 0U);
    }
}

static void test_valid_3seg_and_bss_zero(void) {
    uint8_t img[0x2000];
    size_t sz = build_valid_3seg(img, sizeof(img));
    TestArena arena;
    ElfAllocOps ops = make_ops(&arena, false);
    ElfBuffer buf = {.data = img, .size = sz};
    LoadedKernel out = {0};

    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_OK);
    assert(out.entry_virt == KERNEL_IMAGE_BASE);
    assert(out.virt_base == KERNEL_IMAGE_BASE);
    assert(out.segment_count == 3);
    assert(out.total_pages >= 3);
    assert((out.phys_base % KERNEL_PAGE_SIZE) == 0);
    assert(out.segments[0].flags == (ELF_PF_R | ELF_PF_X));
    assert(out.segments[1].flags == ELF_PF_R);
    assert(out.segments[2].flags == (ELF_PF_R | ELF_PF_W));

    const uint8_t *s0 = (const uint8_t *)arena_phys_to_ptr(&arena, out.segments[0].phys_start);
    const uint8_t *s1 = (const uint8_t *)arena_phys_to_ptr(&arena, out.segments[1].phys_start);
    const uint8_t *s2 = (const uint8_t *)arena_phys_to_ptr(&arena, out.segments[2].phys_start);
    assert(s0 != NULL && s1 != NULL && s2 != NULL);
    assert(memcmp(s0, img + 0x1000, 16) == 0);
    assert(memcmp(s1, "FT_RODATA_OK", 12) == 0);
    assert(memcmp(s2, "\x11\x22\x33\x44\x55\x66\x77\x88", 8) == 0);
    assert_seg_zeroed(s2, 8);
}

static void test_format_fields(uint8_t *img, ElfBuffer *buf, ElfAllocOps *ops) {
    LoadedKernel out = {0};
    build_valid_3seg(img, 0x2000);
    img[4] = 1U; /* ELFCLASS32 */
    assert(elf_load_kernel(buf, ops, &out) == ELF_LOAD_ERR_FORMAT);
    img[4] = 2U;
    img[5] = 2U; /* ELFDATA2MSB */
    assert(elf_load_kernel(buf, ops, &out) == ELF_LOAD_ERR_FORMAT);
    img[5] = 1U;
    put_u16(img + 16, 3U); /* ET_DYN */
    assert(elf_load_kernel(buf, ops, &out) == ELF_LOAD_ERR_FORMAT);
    put_u16(img + 16, 2U);
    put_u16(img + 18, 3U); /* EM_386 */
    assert(elf_load_kernel(buf, ops, &out) == ELF_LOAD_ERR_FORMAT);
}

static void test_null_truncated_magic_format(void) {
    uint8_t img[0x2000];
    size_t sz = build_valid_3seg(img, sizeof(img));
    TestArena arena;
    ElfAllocOps ops = make_ops(&arena, false);
    ElfBuffer buf = {.data = img, .size = sz};
    LoadedKernel out = {0};

    assert(elf_load_kernel(NULL, &ops, &out) == ELF_LOAD_ERR_NULL);
    assert(elf_load_kernel(&buf, NULL, &out) == ELF_LOAD_ERR_NULL);
    assert(elf_load_kernel(&buf, &ops, NULL) == ELF_LOAD_ERR_NULL);
    ElfBuffer null_data = {.data = NULL, .size = 128};
    assert(elf_load_kernel(&null_data, &ops, &out) == ELF_LOAD_ERR_NULL);

    ElfBuffer trunc = {.data = img, .size = 32};
    assert(elf_load_kernel(&trunc, &ops, &out) == ELF_LOAD_ERR_TRUNCATED);

    img[0] = 0x00;
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_MAGIC);
    test_format_fields(img, &buf, &ops);
}

static void test_wx_vaddr_and_page_overlap(void) {
    uint8_t img[0x2000];
    size_t sz = build_valid_3seg(img, sizeof(img));
    TestArena arena;
    ElfAllocOps ops = make_ops(&arena, false);
    ElfBuffer buf = {.data = img, .size = sz};
    LoadedKernel out = {0};

    PhdrSpec wx = {1U, ELF_PF_R | ELF_PF_W | ELF_PF_X, 0x1000, KERNEL_IMAGE_BASE, 16, 16};
    write_phdr(img, 0, &wx);
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_WX_VIOLATION);

    build_valid_3seg(img, sizeof(img));
    PhdrSpec low = {1U, ELF_PF_R | ELF_PF_X, 0x1000, UINT64_C(0x00100000), 16, 16};
    write_phdr(img, 0, &low);
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_VADDR_RANGE);

    build_valid_3seg(img, sizeof(img));
    PhdrSpec non_can = {1U, ELF_PF_R | ELF_PF_X, 0x1000, UINT64_C(0x0000800000000000), 16, 16};
    write_phdr(img, 0, &non_can);
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_VADDR_RANGE);

    build_valid_3seg(img, sizeof(img));
    PhdrSpec share_page = {1U, ELF_PF_R, 0x1100, KERNEL_IMAGE_BASE + 0x800, 12, 12};
    write_phdr(img, 1, &share_page);
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_VADDR_RANGE);
}

static void test_overflow_bounds_and_entry(void) {
    uint8_t img[0x2000];
    size_t sz = build_valid_3seg(img, sizeof(img));
    TestArena arena;
    ElfAllocOps ops = make_ops(&arena, false);
    ElfBuffer buf = {.data = img, .size = sz};
    LoadedKernel out = {0};

    PhdrSpec ovf = {1U, ELF_PF_R | ELF_PF_X, UINT64_MAX - 8U, KERNEL_IMAGE_BASE, 32, 32};
    write_phdr(img, 0, &ovf);
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_OVERFLOW);

    build_valid_3seg(img, sizeof(img));
    PhdrSpec vovf = {1U, ELF_PF_R | ELF_PF_X, 0x1000, KERNEL_IMAGE_BASE, 16, UINT64_MAX};
    write_phdr(img, 0, &vovf);
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_OVERFLOW);

    build_valid_3seg(img, sizeof(img));
    PhdrSpec bad_sz = {1U, ELF_PF_R | ELF_PF_W, 0x1200, KERNEL_IMAGE_BASE + 0x2000, 64, 16};
    write_phdr(img, 2, &bad_sz);
    assert(elf_load_kernel(&buf, &ops, &out) == ELF_LOAD_ERR_PHDR_BOUNDS);

    build_valid_3seg(img, sizeof(img));
    put_u64(img + 24, KERNEL_IMAGE_BASE + 0x2000); /* entry in .data (non-exec) */
    assert(elf_load_kernel(&buf, &ops, &out) != ELF_LOAD_OK);
}

static void test_alloc_failure_and_too_many_segs(void) {
    uint8_t img[0x2000];
    size_t sz = build_valid_3seg(img, sizeof(img));
    TestArena arena;
    ElfAllocOps fail_ops = make_ops(&arena, true);
    ElfBuffer buf = {.data = img, .size = sz};
    LoadedKernel out = {0};

    assert(elf_load_kernel(&buf, &fail_ops, &out) == ELF_LOAD_ERR_ALLOC);

    ElfAllocOps ok_ops = make_ops(&arena, false);
    memset(img, 0, sizeof(img));
    write_ehdr(img, KERNEL_IMAGE_BASE, (uint16_t)(ELF_MAX_LOAD_SEGMENTS + 1U));
    for (size_t i = 0; i < ELF_MAX_LOAD_SEGMENTS + 1U; ++i) {
        uint64_t va = KERNEL_IMAGE_BASE + i * KERNEL_PAGE_SIZE;
        PhdrSpec s = {1U, (i == 0) ? (ELF_PF_R | ELF_PF_X) : ELF_PF_R, 0x1000, va, 8, 8};
        write_phdr(img, i, &s);
    }
    assert(elf_load_kernel(&buf, &ok_ops, &out) == ELF_LOAD_ERR_SEGMENT_COUNT);
}

int main(void) {
    test_valid_3seg_and_bss_zero();
    test_null_truncated_magic_format();
    test_wx_vaddr_and_page_overlap();
    test_overflow_bounds_and_entry();
    test_alloc_failure_and_too_many_segs();
    printf("PASS [AC-1.02]: test_boot_elf\n");
    return 0;
}
