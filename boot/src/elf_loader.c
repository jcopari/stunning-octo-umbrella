#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler.h"
#include "elf_loader.h"
#include "memory_map.h"

#define ELF_EHDR_SIZE 64U
#define ELF_PHDR_SIZE 56U
#define ELF_PT_LOAD UINT32_C(1)
#define ELF_CLASS_64 2U
#define ELF_DATA_2LSB 1U
#define ELF_VERSION_CURRENT 1U
#define ELF_TYPE_EXEC 2U
#define ELF_MACHINE_X86_64 62U
#define ELF_PAGE_MASK (KERNEL_PAGE_SIZE - UINT64_C(1))

typedef struct ParsedPhdr {
    uint64_t offset;
    uint64_t vaddr;
    uint64_t filesz;
    uint64_t memsz;
    uint64_t virt_start;
    uint64_t virt_end;
    uint32_t flags;
    uint32_t reserved;
} ParsedPhdr;

typedef struct ParsedElf {
    uint64_t entry;
    uint64_t alloc_base;
    uint64_t alloc_end;
    size_t count;
    ParsedPhdr segs[ELF_MAX_LOAD_SEGMENTS];
} ParsedElf;

static uint16_t read_u16_le(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8U));
}

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static uint64_t read_u64_le(const uint8_t *p) {
    uint64_t lo = (uint64_t)read_u32_le(p);
    uint64_t hi = (uint64_t)read_u32_le(p + 4U);
    return lo | (hi << 32U);
}

static void zero_words_u64(uint64_t *d, size_t words) {
    size_t w = 0;
    for (; w + 4U <= words; w += 4U) {
        d[w] = 0U;
        d[w + 1U] = 0U;
        d[w + 2U] = 0U;
        d[w + 3U] = 0U;
    }
    for (; w < words; ++w) {
        d[w] = 0U;
    }
}

static void zero_mem(uint8_t *dst, size_t n) {
    size_t prolog = (FT_ALIGN_BYTES - ((uintptr_t)dst & 7U)) & 7U;
    prolog = (prolog > n) ? n : prolog;
    for (size_t i = 0; i < prolog; ++i) {
        dst[i] = 0U;
    }
    size_t words = (n - prolog) >> 3U;
    if (words > 0U) {
        zero_words_u64((uint64_t *)(void *)(dst + prolog), words);
    }
    for (size_t i = prolog + (words << 3U); i < n; ++i) {
        dst[i] = 0U;
    }
}

static void copy_mem(uint8_t *dst, const uint8_t *src, size_t n) {
    size_t i = 0;
    if (n >= 16U && (((uintptr_t)dst & 7U) == ((uintptr_t)src & 7U))) {
        size_t prolog = (FT_ALIGN_BYTES - ((uintptr_t)dst & 7U)) & 7U;
        for (; i < prolog; ++i) {
            dst[i] = src[i];
        }
        size_t words = (n - i) >> 3U;
        uint64_t *d = (uint64_t *)(void *)(dst + i);
        const uint64_t *s = (const uint64_t *)(const void *)(src + i);
        for (size_t w = 0; w < words; ++w) {
            d[w] = s[w];
        }
        i += words << 3U;
    }
    for (; i < n; ++i) {
        dst[i] = src[i];
    }
}

static ElfLoadError validate_ehdr(const ElfBuffer *buf, uint64_t *phoff_out, uint16_t *phnum_out) {
    const uint8_t *b = buf->data;
    if (buf->size < ELF_EHDR_SIZE) {
        return ELF_LOAD_ERR_TRUNCATED;
    }
    if (b[0] != 0x7FU || b[1] != 'E' || b[2] != 'L' || b[3] != 'F') {
        return ELF_LOAD_ERR_MAGIC;
    }
    if (b[4] != ELF_CLASS_64 || b[5] != ELF_DATA_2LSB || b[6] != ELF_VERSION_CURRENT ||
        read_u16_le(b + 16U) != ELF_TYPE_EXEC || read_u16_le(b + 18U) != ELF_MACHINE_X86_64 ||
        read_u32_le(b + 20U) != ELF_VERSION_CURRENT || read_u16_le(b + 52U) != ELF_EHDR_SIZE ||
        read_u16_le(b + 54U) != ELF_PHDR_SIZE) {
        return ELF_LOAD_ERR_FORMAT;
    }
    uint64_t phoff = read_u64_le(b + 32U);
    uint16_t phnum = read_u16_le(b + 56U);
    uint64_t table_sz = (uint64_t)phnum * (uint64_t)ELF_PHDR_SIZE;
    if (phoff > UINT64_MAX - table_sz) {
        return ELF_LOAD_ERR_OVERFLOW;
    }
    if (phoff + table_sz > (uint64_t)buf->size) {
        return ELF_LOAD_ERR_TRUNCATED;
    }
    *phoff_out = phoff;
    *phnum_out = phnum;
    return ELF_LOAD_OK;
}

static ElfLoadError parse_single_phdr(const ElfBuffer *buf, const uint8_t *p, ParsedPhdr *seg) {
    seg->flags = read_u32_le(p + 4U);
    seg->offset = read_u64_le(p + 8U);
    seg->vaddr = read_u64_le(p + 16U);
    seg->filesz = read_u64_le(p + 32U);
    seg->memsz = read_u64_le(p + 40U);
    seg->reserved = 0U;

    if ((seg->flags & (ELF_PF_W | ELF_PF_X)) == (ELF_PF_W | ELF_PF_X)) {
        return ELF_LOAD_ERR_WX_VIOLATION;
    }
    if (seg->offset > UINT64_MAX - seg->filesz || seg->vaddr > UINT64_MAX - seg->memsz) {
        return ELF_LOAD_ERR_OVERFLOW;
    }
    if (seg->filesz > seg->memsz || seg->offset + seg->filesz > (uint64_t)buf->size) {
        return ELF_LOAD_ERR_PHDR_BOUNDS;
    }
    uint64_t seg_end = seg->vaddr + seg->memsz;
    if (!is_canonical_addr(seg->vaddr) || seg->vaddr < KERNEL_IMAGE_BASE ||
        (seg->memsz > 0U && !is_canonical_addr(seg_end - UINT64_C(1)))) {
        return ELF_LOAD_ERR_VADDR_RANGE;
    }
    if (seg_end > UINT64_MAX - ELF_PAGE_MASK) {
        return ELF_LOAD_ERR_OVERFLOW;
    }
    seg->virt_start = seg->vaddr & ~ELF_PAGE_MASK;
    seg->virt_end = (seg_end + ELF_PAGE_MASK) & ~ELF_PAGE_MASK;
    return ELF_LOAD_OK;
}

static ElfLoadError collect_load_segments(const ElfBuffer *buf, uint64_t phoff, uint16_t phnum,
                                          ParsedElf *parsed) {
    for (uint16_t i = 0; i < phnum; ++i) {
        const uint8_t *p = buf->data + phoff + ((uint64_t)i * ELF_PHDR_SIZE);
        if (read_u32_le(p) != ELF_PT_LOAD) {
            continue;
        }
        if (parsed->count >= ELF_MAX_LOAD_SEGMENTS) {
            return ELF_LOAD_ERR_SEGMENT_COUNT;
        }
        ParsedPhdr seg = {0};
        ElfLoadError err = parse_single_phdr(buf, p, &seg);
        if (err != ELF_LOAD_OK) {
            return err;
        }
        if (seg.memsz == 0U) {
            continue;
        }
        parsed->segs[parsed->count] = seg;
        parsed->count++;
    }
    return ELF_LOAD_OK;
}

static bool segments_overlap(const ParsedPhdr *a, const ParsedPhdr *b) {
    /* Em C11 operadores relacionais/logicos tem tipo int. */
    // NOLINTNEXTLINE(readability-implicit-bool-conversion)
    return (a->virt_start < b->virt_end) && (b->virt_start < a->virt_end);
}

static bool has_overlap_from(const ParsedElf *parsed, size_t idx) {
    const ParsedPhdr *si = &parsed->segs[idx];
    for (size_t j = idx + 1U; j < parsed->count; ++j) {
        if (segments_overlap(si, &parsed->segs[j])) {
            return true;
        }
    }
    return false;
}

static ElfLoadError validate_layout_and_entry(ParsedElf *parsed) {
    if (parsed->count == 0U) {
        return ELF_LOAD_ERR_FORMAT;
    }
    uint64_t min_v = parsed->segs[0].virt_start;
    uint64_t max_v = parsed->segs[0].virt_end;
    bool entry_ok = false;
    for (size_t i = 0; i < parsed->count; ++i) {
        const ParsedPhdr *si = &parsed->segs[i];
        if (si->virt_start < min_v) {
            min_v = si->virt_start;
        }
        if (si->virt_end > max_v) {
            max_v = si->virt_end;
        }
        if ((si->flags & ELF_PF_X) != 0U && parsed->entry >= si->vaddr &&
            parsed->entry < si->vaddr + si->memsz) {
            entry_ok = true;
        }
        if (has_overlap_from(parsed, i)) {
            return ELF_LOAD_ERR_VADDR_RANGE;
        }
    }
    if (!entry_ok) {
        return ELF_LOAD_ERR_VADDR_RANGE;
    }
    parsed->alloc_base = min_v;
    parsed->alloc_end = max_v;
    return ELF_LOAD_OK;
}

static void copy_segments_to_out(const ElfBuffer *buf, const ParsedElf *parsed, uint8_t *dst_base,
                                 LoadedKernel *out) {
    for (size_t i = 0; i < parsed->count; ++i) {
        const ParsedPhdr *s = &parsed->segs[i];
        uint64_t off_from_base = s->vaddr - parsed->alloc_base;
        copy_mem(dst_base + off_from_base, buf->data + s->offset, (size_t)s->filesz);
        out->segments[i].virt_start = s->virt_start;
        out->segments[i].phys_start = out->phys_base + (s->virt_start - parsed->alloc_base);
        out->segments[i].page_count = (s->virt_end - s->virt_start) / KERNEL_PAGE_SIZE;
        out->segments[i].flags = s->flags & (ELF_PF_R | ELF_PF_W | ELF_PF_X);
        out->segments[i].reserved = 0U;
    }
}

static ElfLoadError load_into_memory(const ElfBuffer *buf, const ElfAllocOps *alloc,
                                     const ParsedElf *parsed, LoadedKernel *out) {
    uint64_t total_bytes = parsed->alloc_end - parsed->alloc_base;
    uint64_t total_pages = total_bytes / KERNEL_PAGE_SIZE;
    if (total_pages == 0U || total_pages > (uint64_t)SIZE_MAX / KERNEL_PAGE_SIZE) {
        return ELF_LOAD_ERR_OVERFLOW;
    }
    uint64_t phys_base = 0U;
    if (alloc->alloc_pages(alloc->ctx, (size_t)total_pages, &phys_base) != 0 ||
        (phys_base & ELF_PAGE_MASK) != 0U || phys_base > UINT64_MAX - total_bytes) {
        return ELF_LOAD_ERR_ALLOC;
    }
    uint8_t *dst_base = (uint8_t *)alloc->phys_to_ptr(alloc->ctx, phys_base);
    if (dst_base == NULL) {
        return ELF_LOAD_ERR_ALLOC;
    }
    zero_mem(dst_base, (size_t)total_bytes);
    out->entry_virt = parsed->entry;
    out->virt_base = parsed->alloc_base;
    out->phys_base = phys_base;
    out->total_pages = total_pages;
    out->segment_count = parsed->count;
    copy_segments_to_out(buf, parsed, dst_base, out);
    return ELF_LOAD_OK;
}

ElfLoadError elf_load_kernel(const ElfBuffer *buf, const ElfAllocOps *alloc, LoadedKernel *out) {
    if (buf == NULL || buf->data == NULL || alloc == NULL || out == NULL ||
        alloc->alloc_pages == NULL || alloc->phys_to_ptr == NULL) {
        return ELF_LOAD_ERR_NULL;
    }
    uint64_t phoff = 0U;
    uint16_t phnum = 0U;
    ElfLoadError err = validate_ehdr(buf, &phoff, &phnum);
    if (err != ELF_LOAD_OK) {
        return err;
    }
    ParsedElf parsed = {.entry = read_u64_le(buf->data + 24U)};
    err = collect_load_segments(buf, phoff, phnum, &parsed);
    if (err != ELF_LOAD_OK) {
        return err;
    }
    err = validate_layout_and_entry(&parsed);
    if (err != ELF_LOAD_OK) {
        return err;
    }
    return load_into_memory(buf, alloc, &parsed, out);
}
