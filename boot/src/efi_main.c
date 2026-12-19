#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "efi_fs.h"
#include "efi_gop.h"
#include "efi_mem.h"
#include "elf_loader.h"
#include "handover.h"
#include "memory_map.h"
#include "paging_builder.h"
#include "uefi.h"

typedef struct HandoverCtx {
    const BootBuffers *bufs;
    const FramebufferInfo *fb;
    const EfiFileData *initrd;
    uint64_t rsdp_phys;
    uint64_t mmap_count;
    uint64_t pml4_phys;
    uint64_t entry_virt;
} HandoverCtx;

static bool cpu_supports_nx(void) {
    uint32_t eax = 0U;
    uint32_t ebx = 0U;
    uint32_t ecx = 0U;
    uint32_t edx = 0U;
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000000U));
    if (eax < 0x80000001U) {
        return false;
    }
    __asm__ volatile("cpuid" : "=a"(eax), "=b"(ebx), "=c"(ecx), "=d"(edx) : "a"(0x80000001U));
    return (edx & (1U << 20U)) != 0U;
}

static int efi_elf_alloc_pages(void *ctx, size_t pages, uint64_t *out_phys) {
    EFI_BOOT_SERVICES *bs = (EFI_BOOT_SERVICES *)ctx;
    EFI_PHYSICAL_ADDRESS phys = 0U;
    if (bs->AllocatePages(AllocateAnyPages, EfiLoaderData, (UINTN)pages, &phys) != EFI_SUCCESS) {
        return -1;
    }
    *out_phys = (uint64_t)phys;
    return 0;
}

static EFI_STATUS load_assets(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *st, LoadedKernel *loaded,
                              EfiFileData *initrd) {
    static const CHAR16 k_kernel[] = {'k', 'e', 'r', 'n', 'e', 'l', '.', 'e', 'l', 'f', 0};
    static const CHAR16 k_initrd[] = {'i', 'n', 'i', 't', 'r', 'd', '.', 't', 'a', 'r', 0};
    EFI_FILE_PROTOCOL *root = NULL;
    EFI_STATUS s = efi_fs_open_boot_volume(image_handle, st->BootServices, &root);
    if (s != EFI_SUCCESS) {
        return s;
    }
    EfiFileData kf = {0};
    s = efi_fs_read_file(st->BootServices, root, k_kernel, &kf);
    if (s != EFI_SUCCESS) {
        (void)root->Close(root);
        return s;
    }
    s = efi_fs_read_optional_file(st->BootServices, root, k_initrd, initrd);
    (void)root->Close(root);
    if (s != EFI_SUCCESS) {
        (void)st->BootServices->FreePages(kf.phys_base, kf.pages);
        return s;
    }
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    ElfBuffer eb = {(const uint8_t *)(uintptr_t)kf.phys_base, (size_t)kf.size};
    ElfAllocOps eo = {st->BootServices, efi_elf_alloc_pages, efi_mem_identity_ptr};
    ElfLoadError err = elf_load_kernel(&eb, &eo, loaded);
    (void)st->BootServices->FreePages(kf.phys_base, kf.pages);
    return (err == ELF_LOAD_OK) ? EFI_SUCCESS : EFI_LOAD_ERROR;
}

static void __attribute__((noreturn)) fill_and_handover(const HandoverCtx *ctx) {
    /* Preenche BootInfo usando acesso fisico (ainda antes de mov cr3). */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    BootInfo *bi = (BootInfo *)(uintptr_t)ctx->bufs->boot_info_phys;
    *bi = (BootInfo){0};
    bi->magic = FT_BOOT_INFO_MAGIC;
    bi->version = FT_BOOT_INFO_VERSION;
    bi->struct_size = (uint32_t)sizeof(BootInfo);
    bi->hhdm_offset = KERNEL_HHDM_BASE;
    bi->rsdp_phys = ctx->rsdp_phys;
    bi->mmap.entries =
        // NOLINTNEXTLINE(performance-no-int-to-ptr)
        (const MemoryRegion *)(uintptr_t)(KERNEL_HHDM_BASE + ctx->bufs->regions_phys);
    bi->mmap.count = ctx->mmap_count;
    bi->framebuffer = *ctx->fb;
    bi->initrd.phys_base = (uint64_t)ctx->initrd->phys_base;
    bi->initrd.size = ctx->initrd->size;

    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    HandoverParams *hp = (HandoverParams *)(uintptr_t)ctx->bufs->params_phys;
    hp->pml4_phys = ctx->pml4_phys;
    hp->entry_virt = ctx->entry_virt;
    hp->boot_info_virt = KERNEL_HHDM_BASE + ctx->bufs->boot_info_phys;
    hp->stack_top_virt =
        KERNEL_HHDM_BASE + ctx->bufs->stack_phys + (EFI_MEM_TRANS_STACK_PAGES * EFI_PAGE_SIZE);
    boot_handover(hp);
}

static EFI_STATUS fail_tag(EFI_SYSTEM_TABLE *st, const CHAR16 *tag, EFI_STATUS code) {
    efi_puts(st, tag);
    return code;
}

static EFI_STATUS build_pml4_step(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs, BootBuffers *bufs,
                                  const HhdmInputs *inputs, uint64_t *out_pml4) {
    PhysRange id_ranges[EFI_MEM_MAX_ID_RANGES];
    size_t id_count = 0U;
    EFI_STATUS s = efi_mem_build_id_ranges(image_handle, bs, bufs, id_ranges, &id_count);
    if (s != EFI_SUCCESS) {
        return s;
    }
    uint64_t hhdm_size = 0U;
    s = efi_mem_compute_hhdm(bs, bufs, inputs, &hhdm_size);
    if (s != EFI_SUCCESS) {
        return s;
    }
    PagingRequest req = {inputs->loaded, hhdm_size, id_ranges, id_count};
    PageAllocOps ops = {&bufs->pt_pool, efi_mem_pool_alloc_zeroed, efi_mem_identity_ptr};
    return (paging_build_pml4(&req, &ops, out_pml4) == PAGING_OK) ? EFI_SUCCESS
                                                                  : EFI_OUT_OF_RESOURCES;
}

static const CHAR16 K_ERR_ASSET[] = {'E', 'R', 'R', ':', 'A', '\r', '\n', 0};
static const CHAR16 K_ERR_BUF[] = {'E', 'R', 'R', ':', 'B', '\r', '\n', 0};
static const CHAR16 K_ERR_PG[] = {'E', 'R', 'R', ':', 'P', '\r', '\n', 0};
static const CHAR16 K_ERR_EBS[] = {'E', 'R', 'R', ':', 'E', '\r', '\n', 0};

static EFI_STATUS run_boot_pipeline(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *st) {
    EFI_BOOT_SERVICES *bs = st->BootServices;
    LoadedKernel loaded = {0};
    EfiFileData initrd = {0};
    FramebufferInfo fb = {0};
    BootBuffers bufs = {0};
    EFI_STATUS s = load_assets(image_handle, st, &loaded, &initrd);
    if (s != EFI_SUCCESS) {
        return fail_tag(st, K_ERR_ASSET, s);
    }
    efi_gop_query(bs, &fb);
    s = efi_mem_alloc_buffers(bs, &bufs);
    if (s != EFI_SUCCESS) {
        return fail_tag(st, K_ERR_BUF, s);
    }
    HhdmInputs inputs = {&loaded, &initrd, efi_find_acpi20_rsdp(st)};
    HandoverCtx ctx = {&bufs, &fb, &initrd, inputs.rsdp_phys, 0U, 0U, loaded.entry_virt};
    s = build_pml4_step(image_handle, bs, &bufs, &inputs, &ctx.pml4_phys);
    if (s != EFI_SUCCESS) {
        return fail_tag(st, K_ERR_PG, s);
    }
    s = efi_mem_exit_bs_retry(image_handle, bs, &bufs, &ctx.mmap_count);
    if (s != EFI_SUCCESS) {
        return fail_tag(st, K_ERR_EBS, s);
    }
    fill_and_handover(&ctx);
}

/* Simbolo de entrada PE/COFF (/entry:efi_main) referenciado pelo linker. */
// NOLINTNEXTLINE(misc-use-internal-linkage)
EFI_STATUS EFIAPI efi_main(EFI_HANDLE image_handle, EFI_SYSTEM_TABLE *system_table) {
    static const CHAR16 k_err[] = {'E', 'R', 'R', '\r', '\n', 0};
    if (!cpu_supports_nx()) {
        efi_puts(system_table, k_err);
        return EFI_UNSUPPORTED;
    }
    EFI_STATUS st = run_boot_pipeline(image_handle, system_table);
    efi_puts(system_table, k_err);
    return st;
}
