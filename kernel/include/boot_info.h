#ifndef FT_KERNEL_BOOT_INFO_H
#define FT_KERNEL_BOOT_INFO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define FT_BOOT_INFO_MAGIC UINT64_C(0x46545F4B45524E30) /* "FT_KERN0" */
#define FT_BOOT_INFO_VERSION UINT32_C(1)

typedef enum MemoryRegionKind {
    MEM_REGION_RESERVED = 0,
    MEM_REGION_USABLE = 1,
    MEM_REGION_RECLAIMABLE = 2,
    MEM_REGION_MMIO = 3,
    MEM_REGION_KERNEL_AND_MODULES = 4,
    MEM_REGION_FRAMEBUFFER = 5,
} MemoryRegionKind;

typedef struct MemoryRegion {
    uint64_t phys_base;
    uint64_t length;
    MemoryRegionKind kind;
    uint32_t reserved;
} MemoryRegion;

typedef struct MemoryMap {
    const MemoryRegion *entries;
    uint64_t count;
} MemoryMap;

typedef enum PixelFormat {
    PIXEL_FORMAT_UNKNOWN = 0,
    PIXEL_FORMAT_RGBX8888 = 1,
    PIXEL_FORMAT_BGRX8888 = 2,
} PixelFormat;

typedef struct FramebufferInfo {
    uint64_t phys_base;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
    PixelFormat format;
} FramebufferInfo;

typedef struct InitrdInfo {
    uint64_t phys_base;
    uint64_t size;
} InitrdInfo;

typedef struct BootInfo {
    uint64_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint64_t hhdm_offset;
    uint64_t rsdp_phys;
    MemoryMap mmap;
    FramebufferInfo framebuffer;
    InitrdInfo initrd;
} BootInfo;

_Static_assert(sizeof(MemoryRegion) == 24, "MemoryRegion ABI");
_Static_assert(_Alignof(BootInfo) <= 8, "BootInfo alignment");

typedef enum BootInfoError {
    BOOT_INFO_OK = 0,
    BOOT_INFO_ERR_NULL = 1,
    BOOT_INFO_ERR_ALIGNMENT = 2,
    BOOT_INFO_ERR_MAGIC = 3,
    BOOT_INFO_ERR_VERSION = 4,
    BOOT_INFO_ERR_SIZE = 5,
    BOOT_INFO_ERR_HHDM = 6,
    BOOT_INFO_ERR_MMAP = 7,
} BootInfoError;

BootInfoError boot_info_validate(const BootInfo *info);

#endif /* FT_KERNEL_BOOT_INFO_H */
