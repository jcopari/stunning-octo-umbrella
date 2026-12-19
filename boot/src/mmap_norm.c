#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "compiler.h"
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

static void update_max_ram(MmapOutBuffer *out, const MemoryRegion *r) {
    if (r->kind != MEM_REGION_MMIO) {
        uint64_t end = r->phys_base + r->length;
        if (end > out->max_ram_end) {
            out->max_ram_end = end;
        }
    }
}

static size_t find_insert_pos(const MmapOutBuffer *out, uint64_t phys_base) {
    size_t lo = 0U;
    size_t hi = out->count;
    if (hi > 0U && phys_base >= out->entries[hi - 1U].phys_base) {
        return hi;
    }
    while (lo < hi) {
        size_t mid = lo + ((hi - lo) >> 1U);
        if (out->entries[mid].phys_base < phys_base) {
            lo = mid + 1U;
        } else {
            hi = mid;
        }
    }
    return lo;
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
    if (FT_UNLIKELY(overlaps_neighbors(out, pos, cur))) {
        return MMAP_NORM_ERR_OVERLAP;
    }
    if (try_merge_left(out, pos, cur) || try_merge_right(out, pos, cur)) {
        return MMAP_NORM_OK;
    }
    if (FT_UNLIKELY(out->count >= out->capacity)) {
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
    if (FT_UNLIKELY(num_pages == 0U)) {
        *skip = true;
        return MMAP_NORM_OK;
    }
    *skip = false;
    if (FT_UNLIKELY((phys_base % KERNEL_PAGE_SIZE) != 0U)) {
        return MMAP_NORM_ERR_ALIGNMENT;
    }
    if (FT_UNLIKELY(num_pages > UINT64_MAX / KERNEL_PAGE_SIZE)) {
        return MMAP_NORM_ERR_OVERFLOW;
    }
    uint64_t len = num_pages * KERNEL_PAGE_SIZE;
    if (FT_UNLIKELY(phys_base > UINT64_MAX - len)) {
        return MMAP_NORM_ERR_OVERFLOW;
    }
    region->phys_base = phys_base;
    region->length = len;
    region->kind = mmap_kind_from_efi(efi_type);
    region->reserved = 0U;
    return MMAP_NORM_OK;
}

static inline void swap_region(MemoryRegion *a, MemoryRegion *b) {
    MemoryRegion tmp = *a;
    *a = *b;
    *b = tmp;
}

static void sift_down(MemoryRegion *arr, size_t start, size_t end) {
    size_t root = start;
    while ((root << 1U) + 1U < end) {
        size_t child = (root << 1U) + 1U;
        size_t swap_idx = (arr[root].phys_base < arr[child].phys_base) ? child : root;
        if (child + 1U < end && arr[swap_idx].phys_base < arr[child + 1U].phys_base) {
            swap_idx = child + 1U;
        }
        if (swap_idx == root) {
            break;
        }
        swap_region(&arr[root], &arr[swap_idx]);
        root = swap_idx;
    }
}

static void heapsort_regions(MemoryRegion *arr, size_t count) {
    if (count < 2U) {
        return;
    }
    for (size_t i = count >> 1U; i > 0U; --i) {
        sift_down(arr, i - 1U, count);
    }
    for (size_t end = count - 1U; end > 0U; --end) {
        swap_region(&arr[0], &arr[end]);
        sift_down(arr, 0U, end);
    }
}

static MmapNormError compact_sorted(MmapOutBuffer *out, size_t raw_count) {
    if (raw_count == 0U) {
        return MMAP_NORM_OK;
    }
    size_t write = 0U;
    update_max_ram(out, &out->entries[0]);
    for (size_t i = 1U; i < raw_count; ++i) {
        MemoryRegion cur = out->entries[i];
        MemoryRegion *prev = &out->entries[write];
        uint64_t prev_end = prev->phys_base + prev->length;
        if (FT_UNLIKELY(prev_end > cur.phys_base)) {
            return MMAP_NORM_ERR_OVERLAP;
        }
        update_max_ram(out, &cur);
        if (prev_end == cur.phys_base && prev->kind == cur.kind) {
            prev->length += cur.length;
        } else {
            write++;
            out->entries[write] = cur;
        }
    }
    out->count = write + 1U;
    return MMAP_NORM_OK;
}

static MmapNormError normalize_batch(const MmapRawInput *in, MmapOutBuffer *out, size_t count) {
    size_t n = 0U;
    bool sorted = true;
    uint64_t prev_phys = 0U;
    for (size_t i = 0U; i < count; ++i) {
        MemoryRegion region = {0};
        bool skip = false;
        MmapNormError err = decode_desc(in->buf + (i * in->desc_size), &region, &skip);
        if (FT_UNLIKELY(err != MMAP_NORM_OK)) {
            return err;
        }
        if (skip) {
            continue;
        }
        if (n > 0U && region.phys_base < prev_phys) {
            sorted = false;
        }
        prev_phys = region.phys_base;
        out->entries[n++] = region;
    }
    if (!sorted) {
        heapsort_regions(out->entries, n);
    }
    return compact_sorted(out, n);
}

static MmapNormError normalize_incremental(const MmapRawInput *in, MmapOutBuffer *out,
                                           size_t count) {
    for (size_t i = 0U; i < count; ++i) {
        MemoryRegion region = {0};
        bool skip = false;
        MmapNormError err = decode_desc(in->buf + (i * in->desc_size), &region, &skip);
        if (FT_UNLIKELY(err != MMAP_NORM_OK)) {
            return err;
        }
        if (skip) {
            continue;
        }
        err = insert_region(out, &region);
        if (FT_UNLIKELY(err != MMAP_NORM_OK)) {
            return err;
        }
        update_max_ram(out, &region);
    }
    return MMAP_NORM_OK;
}

MmapNormError mmap_normalize(const MmapRawInput *in, MmapOutBuffer *out) {
    if (FT_UNLIKELY(in == NULL || out == NULL)) {
        return MMAP_NORM_ERR_NULL;
    }
    if (FT_UNLIKELY(in->desc_size < EFI_DESC_LITE_SIZE)) {
        return MMAP_NORM_ERR_DESC_SIZE;
    }
    out->count = 0U;
    out->max_ram_end = 0U;
    if (FT_UNLIKELY(in->buf_size == 0U)) {
        return MMAP_NORM_OK;
    }
    if (FT_UNLIKELY(in->buf == NULL || (out->capacity > 0U && out->entries == NULL))) {
        return MMAP_NORM_ERR_NULL;
    }
    size_t desc_count = in->buf_size / in->desc_size;
    if (FT_LIKELY(desc_count <= out->capacity)) {
        return normalize_batch(in, out, desc_count);
    }
    return normalize_incremental(in, out, desc_count);
}
