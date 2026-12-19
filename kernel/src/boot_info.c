#include <stdint.h>

#include "boot_info.h"
#include "memory_map.h"

BootInfoError boot_info_validate(const BootInfo *info) {
    if (info == NULL) {
        return BOOT_INFO_ERR_NULL;
    }
    /* Invariante de ABI: BootInfo deve estar alinhado a _Alignof(BootInfo). */
    if (((uintptr_t)info % _Alignof(BootInfo)) != 0U) {
        return BOOT_INFO_ERR_ALIGNMENT;
    }
    if (info->magic != FT_BOOT_INFO_MAGIC) {
        return BOOT_INFO_ERR_MAGIC;
    }
    if (info->version != FT_BOOT_INFO_VERSION) {
        return BOOT_INFO_ERR_VERSION;
    }
    if (info->struct_size != (uint32_t)sizeof(BootInfo)) {
        return BOOT_INFO_ERR_SIZE;
    }
    if (!is_canonical_addr(info->hhdm_offset) || info->hhdm_offset < KERNEL_HHDM_BASE ||
        info->hhdm_offset > KERNEL_HHDM_END) {
        return BOOT_INFO_ERR_HHDM;
    }
    if (info->mmap.count > 0U && info->mmap.entries == NULL) {
        return BOOT_INFO_ERR_MMAP;
    }
    return BOOT_INFO_OK;
}
