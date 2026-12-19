#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "memory_map.h"
#include "mmap_norm.h"

#define EFI_DESC_LITE_SIZE 40U
#define EFI_LOADER_CODE 1U
#define EFI_LOADER_DATA 2U
#define EFI_BOOT_SERVICES_CODE 3U
#define EFI_BOOT_SERVICES_DATA 4U
#define EFI_CONVENTIONAL_MEMORY 7U
#define EFI_ACPI_RECLAIM_MEMORY 9U
#define EFI_MMIO 11U
#define EFI_MMIO_PORT_SPACE 12U

static uint32_t read_u32_le(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static uint64_t read_u64_le(const uint8_t *p) {
    uint64_t lo = (uint64_t)read_u32_le(p);
    uint64_t hi = (uint64_t)read_u32_le(p + 4U);
    return lo | (hi << 32U);
}

MemoryRegionKind mmap_kind_from_efi(uint32_t efi_type) {
    switch (efi_type) {
    case EFI_CONVENTIONAL_MEMORY:
        return MEM_REGION_USABLE;
    case EFI_LOADER_CODE:
    case EFI_LOADER_DATA:
        return MEM_REGION_KERNEL_AND_MODULES;
    case EFI_BOOT_SERVICES_CODE:
    case EFI_BOOT_SERVICES_DATA:
    case EFI_ACPI_RECLAIM_MEMORY:
        return MEM_REGION_RECLAIMABLE;
    case EFI_MMIO:
    case EFI_MMIO_PORT_SPACE:
        return MEM_REGION_MMIO;
    default:
        return MEM_REGION_RESERVED;
    }
}

static size_t find_insert_pos(const MmapOutBuffer *out, uint64_t phys_base) {
    size_t pos = out->count;
    while (pos > 0U && out->entries[pos - 1U].phys_base > phys_base) {
        pos--;
    }
    return pos;
}

static bool overlaps_neighbors(const MmapOutBuffer *out, size_t pos, const MemoryRegion *cur) {
    uint64_t cur_end = cur->phys_base + cur->length;
    if (pos > 0U) {
        const MemoryRegion *left = &out->entries[pos - 1U];
        if (left->phys_base + left->length > cur->phys_base) {
            return true;
        }
    }
    if (pos < out->count && cur_end > out->entries[pos].phys_base) {
        return true;
    }
    return false;
}

static bool try_merge_left(MmapOutBuffer *out, size_t pos, const MemoryRegion *cur) {
    if (pos == 0U) {
        return false;
    }
    MemoryRegion *left = &out->entries[pos - 1U];
    if (left->phys_base + left->length != cur->phys_base || left->kind != cur->kind) {
        return false;
    }
    left->length += cur->length;
    if (pos < out->count) {
        const MemoryRegion *right = &out->entries[pos];
        if (left->phys_base + left->length == right->phys_base && left->kind == right->kind) {
            left->length += right->length;
            for (size_t i = pos; i + 1U < out->count; ++i) {
                out->entries[i] = out->entries[i + 1U];
            }
            out->count--;
        }
    }
    return true;
}

static bool try_merge_right(MmapOutBuffer *out, size_t pos, const MemoryRegion *cur) {
    if (pos >= out->count) {
        return false;
    }
    MemoryRegion *right = &out->entries[pos];
    if (cur->phys_base + cur->length != right->phys_base || cur->kind != right->kind) {
        return false;
    }
    right->phys_base = cur->phys_base;
    right->length += cur->length;
    return true;
}

static MmapNormError insert_region(MmapOutBuffer *out, const MemoryRegion *cur) {
    size_t pos = find_insert_pos(out, cur->phys_base);
    if (overlaps_neighbors(out, pos, cur)) {
        return MMAP_NORM_ERR_OVERLAP;
    }
    if (try_merge_left(out, pos, cur) || try_merge_right(out, pos, cur)) {
        return MMAP_NORM_OK;
    }
    if (out->count >= out->capacity) {
        return MMAP_NORM_ERR_CAPACITY;
    }
    for (size_t i = out->count; i > pos; --i) {
        out->entries[i] = out->entries[i - 1U];
    }
    out->entries[pos] = *cur;
    out->count++;
    return MMAP_NORM_OK;
}

static MmapNormError decode_desc(const uint8_t *p, MemoryRegion *region, bool *skip) {
    uint32_t efi_type = read_u32_le(p);
    uint64_t phys_base = read_u64_le(p + 8U);
    uint64_t num_pages = read_u64_le(p + 24U);
    if (num_pages == 0U) {
        *skip = true;
        return MMAP_NORM_OK;
    }
    *skip = false;
    if ((phys_base % KERNEL_PAGE_SIZE) != 0U) {
        return MMAP_NORM_ERR_ALIGNMENT;
    }
    if (num_pages > UINT64_MAX / KERNEL_PAGE_SIZE) {
        return MMAP_NORM_ERR_OVERFLOW;
    }
    uint64_t len = num_pages * KERNEL_PAGE_SIZE;
    if (phys_base > UINT64_MAX - len) {
        return MMAP_NORM_ERR_OVERFLOW;
    }
    region->phys_base = phys_base;
    region->length = len;
    region->kind = mmap_kind_from_efi(efi_type);
    region->reserved = 0U;
    return MMAP_NORM_OK;
}

static MmapNormError process_one_desc(const uint8_t *p, MmapOutBuffer *out) {
    MemoryRegion region = {0};
    bool skip = false;
    MmapNormError err = decode_desc(p, &region, &skip);
    if (err != MMAP_NORM_OK || skip) {
        return err;
    }
    err = insert_region(out, &region);
    if (err != MMAP_NORM_OK) {
        return err;
    }
    if (region.kind != MEM_REGION_MMIO) {
        uint64_t end = region.phys_base + region.length;
        if (end > out->max_ram_end) {
            out->max_ram_end = end;
        }
    }
    return MMAP_NORM_OK;
}

MmapNormError mmap_normalize(const MmapRawInput *in, MmapOutBuffer *out) {
    if (in == NULL || out == NULL) {
        return MMAP_NORM_ERR_NULL;
    }
    if (in->desc_size < EFI_DESC_LITE_SIZE) {
        return MMAP_NORM_ERR_DESC_SIZE;
    }
    out->count = 0U;
    out->max_ram_end = 0U;
    if (in->buf_size == 0U) {
        return MMAP_NORM_OK;
    }
    if (in->buf == NULL || (out->capacity > 0U && out->entries == NULL)) {
        return MMAP_NORM_ERR_NULL;
    }
    size_t desc_count = in->buf_size / in->desc_size;
    for (size_t i = 0; i < desc_count; ++i) {
        MmapNormError err = process_one_desc(in->buf + (i * in->desc_size), out);
        if (err != MMAP_NORM_OK) {
            return err;
        }
    }
    return MMAP_NORM_OK;
}
