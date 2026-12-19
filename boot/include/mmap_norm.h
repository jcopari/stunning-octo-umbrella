#ifndef FT_BOOT_MMAP_NORM_H
#define FT_BOOT_MMAP_NORM_H

#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"

typedef enum MmapNormError {
    MMAP_NORM_OK = 0,
    MMAP_NORM_ERR_NULL = 1,
    MMAP_NORM_ERR_DESC_SIZE = 2, /* desc_size < sizeof(EfiMemoryDescLite) */
    MMAP_NORM_ERR_ALIGNMENT = 3, /* phys_base nao multiplo de 4K */
    MMAP_NORM_ERR_OVERFLOW = 4,  /* num_pages * 4096 ou phys_base + len */
    MMAP_NORM_ERR_CAPACITY = 5,  /* sem truncamento silencioso */
    MMAP_NORM_ERR_OVERLAP = 6,   /* regioes sobrepostas com tipos distintos */
} MmapNormError;

typedef struct MmapRawInput {
    const uint8_t *buf;
    size_t buf_size;
    size_t desc_size;
} MmapRawInput;

typedef struct MmapOutBuffer {
    MemoryRegion *entries;
    size_t capacity;
    size_t count;
    uint64_t max_ram_end; /* maior phys_base+length de regioes RAM/reclaim/kernel */
} MmapOutBuffer;

MemoryRegionKind mmap_kind_from_efi(uint32_t efi_type);
MmapNormError mmap_normalize(const MmapRawInput *in, MmapOutBuffer *out);

#endif /* FT_BOOT_MMAP_NORM_H */
