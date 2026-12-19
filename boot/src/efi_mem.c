#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "efi_fs.h"
#include "efi_mem.h"
#include "efi_pe.h"
#include "elf_loader.h"
#include "memory_map.h"
#include "mmap_norm.h"
#include "paging_builder.h"
#include "uefi.h"

#define TWO_MIB UINT64_C(0x200000)
#define HHDM_MAX_SIZE ((KERNEL_HHDM_END - KERNEL_HHDM_BASE) + UINT64_C(1))
#define EXIT_BS_MAX_RETRIES 8U
#define MANDATORY_ID_RANGES 6U

static uint64_t align_up_u64(uint64_t v, uint64_t align) {
    return (v + (align - 1U)) & ~(align - 1U);
}

static bool update_max_end(uint64_t base, uint64_t len, uint64_t *max_end) {
    if (base > UINT64_MAX - len) {
        return false;
    }
    uint64_t end = base + len;
    if (end > *max_end) {
        *max_end = end;
    }
    return true;
}

void *efi_mem_identity_ptr(void *ctx, uint64_t phys) {
    (void)ctx;
    /* Antes da troca de CR3, UEFI mantem mapeamento identidade. */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    return (void *)(uintptr_t)phys;
}

int efi_mem_pool_alloc_zeroed(void *ctx, uint64_t *out_phys) {
    BumpPool *pool = (BumpPool *)ctx;
    if (pool->used_pages >= pool->total_pages) {
        return -1;
    }
    uint64_t phys = pool->base_phys + ((uint64_t)pool->used_pages * EFI_PAGE_SIZE);
    pool->used_pages++;
    /* Pool esta identity-mapped durante paging_build_pml4. */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    uint64_t *p = (uint64_t *)(uintptr_t)phys;
    for (size_t i = 0U; i < EFI_PAGE_SIZE / sizeof(uint64_t); ++i) {
        p[i] = UINT64_C(0);
    }
    *out_phys = phys;
    return 0;
}

static bool alloc_buf_pages(EFI_BOOT_SERVICES *bs, UINTN pages, EFI_PHYSICAL_ADDRESS *out) {
    return bs->AllocatePages(AllocateAnyPages, EfiLoaderData, pages, out) == EFI_SUCCESS;
}

EFI_STATUS efi_mem_alloc_buffers(EFI_BOOT_SERVICES *bs, BootBuffers *bufs) {
    UINTN map_size = 0U;
    UINTN map_key = 0U;
    UINTN desc_size = 0U;
    UINT32 desc_ver = 0U;
    EFI_STATUS st = bs->GetMemoryMap(&map_size, NULL, &map_key, &desc_size, &desc_ver);
    if (st != EFI_BUFFER_TOO_SMALL || desc_size < sizeof(EFI_MEMORY_DESCRIPTOR)) {
        return (st == EFI_SUCCESS) ? EFI_LOAD_ERROR : st;
    }
    UINTN map_cap =
        (UINTN)align_up_u64((uint64_t)map_size + (16U * (uint64_t)desc_size), EFI_PAGE_SIZE);
    UINTN reg_pages =
        (UINTN)(align_up_u64(EFI_MEM_MMAP_MAX_REGIONS * sizeof(MemoryRegion), EFI_PAGE_SIZE) /
                EFI_PAGE_SIZE);
    if (!alloc_buf_pages(bs, 1U, &bufs->boot_info_phys) ||
        !alloc_buf_pages(bs, reg_pages, &bufs->regions_phys) ||
        !alloc_buf_pages(bs, 1U, &bufs->params_phys) ||
        !alloc_buf_pages(bs, EFI_MEM_TRANS_STACK_PAGES, &bufs->stack_phys) ||
        !alloc_buf_pages(bs, map_cap / EFI_PAGE_SIZE, &bufs->map_buf_phys) ||
        !alloc_buf_pages(bs, EFI_MEM_PT_POOL_PAGES, &bufs->pt_pool.base_phys)) {
        return EFI_OUT_OF_RESOURCES;
    }
    bufs->map_buf_size = map_cap;
    bufs->pt_pool.total_pages = EFI_MEM_PT_POOL_PAGES;
    bufs->pt_pool.used_pages = 0U;
    return EFI_SUCCESS;
}

static size_t fill_mandatory_ranges(const BootBuffers *bufs, PhysRange *ranges) {
    uint64_t reg_len = align_up_u64(EFI_MEM_MMAP_MAX_REGIONS * sizeof(MemoryRegion), EFI_PAGE_SIZE);
    PhysRange mandatory[MANDATORY_ID_RANGES] = {
        {bufs->boot_info_phys, EFI_PAGE_SIZE, true, false},
        {bufs->regions_phys, reg_len, true, false},
        {bufs->params_phys, EFI_PAGE_SIZE, true, false},
        {bufs->stack_phys, EFI_MEM_TRANS_STACK_PAGES * EFI_PAGE_SIZE, true, false},
        {bufs->map_buf_phys, (uint64_t)bufs->map_buf_size, true, false},
        {bufs->pt_pool.base_phys, (uint64_t)bufs->pt_pool.total_pages * EFI_PAGE_SIZE, true, false},
    };
    for (size_t i = 0U; i < MANDATORY_ID_RANGES; ++i) {
        ranges[i] = mandatory[i];
    }
    return MANDATORY_ID_RANGES;
}

EFI_STATUS efi_mem_build_id_ranges(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs,
                                   const BootBuffers *bufs, PhysRange *ranges, size_t *out_count) {
    if (EFI_MEM_MAX_ID_RANGES < MANDATORY_ID_RANGES) {
        return EFI_OUT_OF_RESOURCES;
    }
    size_t count = fill_mandatory_ranges(bufs, ranges);
    EFI_LOADED_IMAGE_PROTOCOL *lip = NULL;
    EFI_STATUS st =
        bs->HandleProtocol(image_handle, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (VOID **)&lip);
    if (st != EFI_SUCCESS) {
        return st;
    }
    if (!efi_pe_collect_ranges(lip, ranges, EFI_MEM_MAX_ID_RANGES, &count)) {
        return EFI_OUT_OF_RESOURCES;
    }
    *out_count = count;
    return EFI_SUCCESS;
}

static bool max_ram_from_regions(const MmapOutBuffer *out, uint64_t *max_end) {
    /* Buracos PCI/firmware altos reportados como MEM_REGION_RESERVED no Q35/OVMF
     * ficam fora do HHDM de boot para caber no PT_POOL_PAGES fixo. */
    for (size_t i = 0U; i < out->count; ++i) {
        const MemoryRegion *r = &out->entries[i];
        if ((r->kind == MEM_REGION_USABLE || r->kind == MEM_REGION_RECLAIMABLE ||
             r->kind == MEM_REGION_KERNEL_AND_MODULES) &&
            !update_max_end(r->phys_base, r->length, max_end)) {
            return false;
        }
    }
    return true;
}

static EFI_STATUS ram_end_from_mmap(EFI_BOOT_SERVICES *bs, const BootBuffers *bufs,
                                    uint64_t *max_end) {
    UINTN map_size = bufs->map_buf_size;
    UINTN map_key = 0U;
    UINTN desc_size = 0U;
    UINT32 desc_ver = 0U;
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    EFI_MEMORY_DESCRIPTOR *map_ptr = (EFI_MEMORY_DESCRIPTOR *)(uintptr_t)bufs->map_buf_phys;
    EFI_STATUS st = bs->GetMemoryMap(&map_size, map_ptr, &map_key, &desc_size, &desc_ver);
    if (st != EFI_SUCCESS) {
        return st;
    }
    MmapRawInput in = {(const uint8_t *)map_ptr, (size_t)map_size, desc_size};
    MmapOutBuffer out = {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        (MemoryRegion *)(uintptr_t)bufs->regions_phys,
        EFI_MEM_MMAP_MAX_REGIONS,
        0U,
        0U,
    };
    if (mmap_normalize(&in, &out) != MMAP_NORM_OK) {
        return EFI_DEVICE_ERROR;
    }
    return max_ram_from_regions(&out, max_end) ? EFI_SUCCESS : EFI_OUT_OF_RESOURCES;
}

static bool include_alloc_ends(const BootBuffers *bufs, const HhdmInputs *inputs,
                               uint64_t *max_end) {
    uint64_t reg_len = EFI_MEM_MMAP_MAX_REGIONS * sizeof(MemoryRegion);
    uint64_t stack_len = EFI_MEM_TRANS_STACK_PAGES * EFI_PAGE_SIZE;
    uint64_t pool_len = (uint64_t)bufs->pt_pool.total_pages * EFI_PAGE_SIZE;
    uint64_t kern_len = inputs->loaded->total_pages * EFI_PAGE_SIZE;
    if (!update_max_end(bufs->boot_info_phys, EFI_PAGE_SIZE, max_end) ||
        !update_max_end(bufs->regions_phys, reg_len, max_end) ||
        !update_max_end(bufs->params_phys, EFI_PAGE_SIZE, max_end) ||
        !update_max_end(bufs->stack_phys, stack_len, max_end) ||
        !update_max_end(bufs->pt_pool.base_phys, pool_len, max_end) ||
        !update_max_end(inputs->loaded->phys_base, kern_len, max_end)) {
        return false;
    }
    if (inputs->initrd->size > 0U &&
        !update_max_end(inputs->initrd->phys_base, inputs->initrd->size, max_end)) {
        return false;
    }
    if (inputs->rsdp_phys != 0U && !update_max_end(inputs->rsdp_phys, EFI_PAGE_SIZE, max_end)) {
        return false;
    }
    return true;
}

EFI_STATUS efi_mem_compute_hhdm(EFI_BOOT_SERVICES *bs, const BootBuffers *bufs,
                                const HhdmInputs *inputs, uint64_t *out_hhdm_size) {
    uint64_t max_end = TWO_MIB;
    EFI_STATUS st = ram_end_from_mmap(bs, bufs, &max_end);
    if (st != EFI_SUCCESS) {
        return st;
    }
    if (!include_alloc_ends(bufs, inputs, &max_end)) {
        return EFI_OUT_OF_RESOURCES;
    }
    if (max_end > UINT64_MAX - (TWO_MIB - 1U)) {
        return EFI_OUT_OF_RESOURCES;
    }
    uint64_t aligned = align_up_u64(max_end, TWO_MIB);
    if (aligned > HHDM_MAX_SIZE) {
        return EFI_OUT_OF_RESOURCES;
    }
    *out_hhdm_size = aligned;
    return EFI_SUCCESS;
}

static EFI_STATUS try_exit_once(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs, BootBuffers *bufs,
                                uint64_t *out_count) {
    UINTN map_size = bufs->map_buf_size;
    UINTN map_key = 0U;
    UINTN desc_size = 0U;
    UINT32 desc_ver = 0U;
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    EFI_MEMORY_DESCRIPTOR *map_ptr = (EFI_MEMORY_DESCRIPTOR *)(uintptr_t)bufs->map_buf_phys;
    EFI_STATUS st = bs->GetMemoryMap(&map_size, map_ptr, &map_key, &desc_size, &desc_ver);
    if (st != EFI_SUCCESS) {
        return st;
    }
    MmapRawInput in = {(const uint8_t *)map_ptr, (size_t)map_size, desc_size};
    MmapOutBuffer out = {
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        (MemoryRegion *)(uintptr_t)bufs->regions_phys,
        EFI_MEM_MMAP_MAX_REGIONS,
        0U,
        0U,
    };
    if (mmap_normalize(&in, &out) != MMAP_NORM_OK) {
        return EFI_DEVICE_ERROR;
    }
    st = bs->ExitBootServices(image_handle, map_key);
    if (st == EFI_SUCCESS) {
        *out_count = (uint64_t)out.count;
    }
    return st;
}

EFI_STATUS efi_mem_exit_bs_retry(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs, BootBuffers *bufs,
                                 uint64_t *out_count) {
    for (unsigned i = 0U; i < EXIT_BS_MAX_RETRIES; ++i) {
        EFI_STATUS st = try_exit_once(image_handle, bs, bufs, out_count);
        if (st == EFI_SUCCESS || st != EFI_INVALID_PARAMETER) {
            return st;
        }
    }
    return EFI_DEVICE_ERROR;
}
