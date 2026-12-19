#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "efi_pe.h"
#include "paging_builder.h"
#include "uefi.h"

#define PE_SCN_MEM_EXECUTE UINT32_C(0x20000000)
#define PE_SCN_MEM_WRITE UINT32_C(0x80000000)
#define PE_PAGE_MASK (EFI_PAGE_SIZE - UINT64_C(1))

typedef struct PeCollectCtx {
    uint64_t img_phys;
    uint64_t img_size;
    PhysRange *ranges;
    size_t max_ranges;
    size_t count;
} PeCollectCtx;

static uint16_t pe_read_u16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8U));
}

static uint32_t pe_read_u32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static bool push_range(PeCollectCtx *ctx, const PhysRange *r) {
    if (r->length == 0U) {
        return true;
    }
    if (ctx->count >= ctx->max_ranges) {
        return false;
    }
    ctx->ranges[ctx->count] = *r;
    ctx->count++;
    return true;
}

static bool add_section_range(PeCollectCtx *ctx, const uint8_t *sh) {
    uint64_t vsize = (uint64_t)pe_read_u32(sh + 8U);
    uint64_t vaddr = (uint64_t)pe_read_u32(sh + 12U);
    uint64_t rsize = (uint64_t)pe_read_u32(sh + 16U);
    uint32_t chars = pe_read_u32(sh + 36U);
    uint64_t span = (vsize > rsize) ? vsize : rsize;
    if (span == 0U) {
        return true;
    }
    if (vaddr > ctx->img_size || span > ctx->img_size - vaddr) {
        return false;
    }
    if (ctx->img_phys > UINT64_MAX - vaddr || (vaddr + span) > UINT64_MAX - ctx->img_phys) {
        return false;
    }
    uint64_t raw_start = ctx->img_phys + vaddr;
    uint64_t raw_end = raw_start + span;
    if (raw_end > UINT64_MAX - PE_PAGE_MASK) {
        return false;
    }
    uint64_t s = raw_start & ~PE_PAGE_MASK;
    uint64_t e = (raw_end + PE_PAGE_MASK) & ~PE_PAGE_MASK;
    bool exec = (chars & PE_SCN_MEM_EXECUTE) != 0U;
    bool write = (chars & PE_SCN_MEM_WRITE) != 0U;
    if (exec) {
        write = false;
    }
    PhysRange r = {.phys_start = s, .length = e - s, .writable = write, .executable = exec};
    return push_range(ctx, &r);
}

static bool parse_pe_header(const uint8_t *base, uint64_t img_size, uint64_t *sec_off_out,
                            uint16_t *num_sec_out) {
    if (img_size < 0x100U) {
        return false;
    }
    uint64_t pe_off = (uint64_t)pe_read_u32(base + 0x3CU);
    if (pe_off > img_size || img_size - pe_off < 24U) {
        return false;
    }
    if (base[pe_off] != 'P' || base[pe_off + 1U] != 'E' || base[pe_off + 2U] != 0U ||
        base[pe_off + 3U] != 0U) {
        return false;
    }
    uint16_t num_sec = pe_read_u16(base + pe_off + 6U);
    uint16_t opt_sz = pe_read_u16(base + pe_off + 20U);
    uint64_t sec_hdr_bytes = (uint64_t)num_sec * 40U;
    uint64_t sec_off = pe_off + 24U + (uint64_t)opt_sz;
    if (sec_off > img_size || sec_hdr_bytes > img_size - sec_off) {
        return false;
    }
    *sec_off_out = sec_off;
    *num_sec_out = num_sec;
    return true;
}

bool efi_pe_collect_ranges(const EFI_LOADED_IMAGE_PROTOCOL *lip, PhysRange *ranges,
                           size_t max_ranges, size_t *count) {
    if (lip == NULL || lip->ImageBase == NULL || ranges == NULL || count == NULL) {
        return false;
    }
    const uint8_t *base = (const uint8_t *)lip->ImageBase;
    uint64_t sec_off = 0U;
    uint16_t num_sec = 0U;
    if (!parse_pe_header(base, lip->ImageSize, &sec_off, &num_sec)) {
        return false;
    }
    PeCollectCtx ctx = {
        (uint64_t)(uintptr_t)lip->ImageBase, lip->ImageSize, ranges, max_ranges, *count,
    };
    PhysRange hdr = {ctx.img_phys & ~PE_PAGE_MASK, EFI_PAGE_SIZE, false, false};
    if (!push_range(&ctx, &hdr)) {
        return false;
    }
    for (uint16_t i = 0U; i < num_sec; ++i) {
        if (!add_section_range(&ctx, base + sec_off + ((uint64_t)i * 40U))) {
            return false;
        }
    }
    *count = ctx.count;
    return true;
}
