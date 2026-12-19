#ifndef FT_BOOT_EFI_MEM_H
#define FT_BOOT_EFI_MEM_H

#include <stddef.h>
#include <stdint.h>

#include "efi_fs.h"
#include "elf_loader.h"
#include "paging_builder.h"
#include "uefi.h"

#define EFI_MEM_MMAP_MAX_REGIONS 512U
#define EFI_MEM_PT_POOL_PAGES 128U
#define EFI_MEM_TRANS_STACK_PAGES 4U
#define EFI_MEM_MAX_ID_RANGES 32U

typedef struct BumpPool {
    uint64_t base_phys;
    size_t total_pages;
    size_t used_pages;
} BumpPool;

typedef struct BootBuffers {
    uint64_t boot_info_phys;
    uint64_t regions_phys;
    uint64_t params_phys;
    uint64_t stack_phys;
    uint64_t map_buf_phys;
    UINTN map_buf_size;
    BumpPool pt_pool;
} BootBuffers;

typedef struct HhdmInputs {
    const LoadedKernel *loaded;
    const EfiFileData *initrd;
    uint64_t rsdp_phys;
} HhdmInputs;

void *efi_mem_identity_ptr(void *ctx, uint64_t phys);
int efi_mem_pool_alloc_zeroed(void *ctx, uint64_t *out_phys);
EFI_STATUS efi_mem_alloc_buffers(EFI_BOOT_SERVICES *bs, BootBuffers *bufs);
EFI_STATUS efi_mem_build_id_ranges(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs,
                                   const BootBuffers *bufs, PhysRange *ranges, size_t *out_count);
EFI_STATUS efi_mem_compute_hhdm(EFI_BOOT_SERVICES *bs, const BootBuffers *bufs,
                                const HhdmInputs *inputs, uint64_t *out_hhdm_size);
EFI_STATUS efi_mem_exit_bs_retry(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs, BootBuffers *bufs,
                                 uint64_t *out_count);

#endif /* FT_BOOT_EFI_MEM_H */
