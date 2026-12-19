#ifndef FT_BOOT_ELF_LOADER_H
#define FT_BOOT_ELF_LOADER_H

#include <stddef.h>
#include <stdint.h>

#include "memory_map.h"

#define ELF_MAX_LOAD_SEGMENTS 16U

#define ELF_PF_X UINT32_C(0x1)
#define ELF_PF_W UINT32_C(0x2)
#define ELF_PF_R UINT32_C(0x4)

typedef enum ElfLoadError {
    ELF_LOAD_OK = 0,
    ELF_LOAD_ERR_NULL = 1,
    ELF_LOAD_ERR_TRUNCATED = 2,
    ELF_LOAD_ERR_MAGIC = 3,
    ELF_LOAD_ERR_FORMAT = 4, /* != ELF64/LE/EV_CURRENT/ET_EXEC/EM_X86_64 */
    ELF_LOAD_ERR_PHDR_BOUNDS = 5,
    ELF_LOAD_ERR_WX_VIOLATION = 6,
    ELF_LOAD_ERR_VADDR_RANGE = 7, /* < KERNEL_IMAGE_BASE ou nao-canonico */
    ELF_LOAD_ERR_OVERFLOW = 8,
    ELF_LOAD_ERR_SEGMENT_COUNT = 9,
    ELF_LOAD_ERR_ALLOC = 10,
} ElfLoadError;

typedef struct ElfBuffer {
    const uint8_t *data;
    size_t size;
} ElfBuffer;

typedef struct LoadedSegment {
    uint64_t virt_start; /* alinhado a KERNEL_PAGE_SIZE */
    uint64_t phys_start; /* alinhado a KERNEL_PAGE_SIZE */
    uint64_t page_count;
    uint32_t flags; /* PF_R, PF_W, PF_X (nunca W|X) */
    uint32_t reserved;
} LoadedSegment;

typedef struct LoadedKernel {
    uint64_t entry_virt;
    uint64_t virt_base;
    uint64_t phys_base;
    uint64_t total_pages;
    size_t segment_count;
    LoadedSegment segments[ELF_MAX_LOAD_SEGMENTS];
} LoadedKernel;

typedef struct ElfAllocOps {
    void *ctx;
    int (*alloc_pages)(void *ctx, size_t pages, uint64_t *out_phys);
    void *(*phys_to_ptr)(void *ctx, uint64_t phys);
} ElfAllocOps;

ElfLoadError elf_load_kernel(const ElfBuffer *buf, const ElfAllocOps *alloc, LoadedKernel *out);

#endif /* FT_BOOT_ELF_LOADER_H */
