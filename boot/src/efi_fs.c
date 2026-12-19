#include <stddef.h>
#include <stdint.h>

#include "efi_fs.h"
#include "uefi.h"

#define EFI_FILE_INFO_BUF_SIZE 512U

EFI_STATUS efi_fs_open_boot_volume(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs,
                                   EFI_FILE_PROTOCOL **out_root) {
    if (bs == NULL || out_root == NULL) {
        return EFI_INVALID_PARAMETER;
    }
    EFI_LOADED_IMAGE_PROTOCOL *loaded_image = NULL;
    EFI_STATUS st =
        bs->HandleProtocol(image_handle, &EFI_LOADED_IMAGE_PROTOCOL_GUID, (VOID **)&loaded_image);
    if (st != EFI_SUCCESS || loaded_image == NULL) {
        return (st != EFI_SUCCESS) ? st : EFI_LOAD_ERROR;
    }
    EFI_SIMPLE_FILE_SYSTEM_PROTOCOL *fs = NULL;
    st = bs->HandleProtocol(loaded_image->DeviceHandle, &EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID,
                            (VOID **)&fs);
    if (st != EFI_SUCCESS || fs == NULL) {
        return (st != EFI_SUCCESS) ? st : EFI_LOAD_ERROR;
    }
    return fs->OpenVolume(fs, out_root);
}

static EFI_STATUS query_file_size(EFI_FILE_PROTOCOL *file, UINT64 *out_size) {
    _Alignas(8) UINT8 info_buf[EFI_FILE_INFO_BUF_SIZE];
    UINTN info_size = sizeof(info_buf);
    EFI_STATUS st = file->GetInfo(file, &EFI_FILE_INFO_GUID, &info_size, info_buf);
    if (st != EFI_SUCCESS) {
        return st;
    }
    const EFI_FILE_INFO *info = (const EFI_FILE_INFO *)(const VOID *)info_buf;
    if (info->FileSize == 0U || info->FileSize > UINT64_MAX - (EFI_PAGE_SIZE - 1U)) {
        return EFI_LOAD_ERROR;
    }
    *out_size = info->FileSize;
    return EFI_SUCCESS;
}

static EFI_STATUS read_opened_file(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *file,
                                   EfiFileData *out_file) {
    UINT64 file_size = 0U;
    EFI_STATUS st = query_file_size(file, &file_size);
    if (st != EFI_SUCCESS) {
        return st;
    }
    UINTN pages = (UINTN)((file_size + EFI_PAGE_SIZE - 1U) / EFI_PAGE_SIZE);
    EFI_PHYSICAL_ADDRESS phys = 0U;
    st = bs->AllocatePages(AllocateAnyPages, EfiLoaderData, pages, &phys);
    if (st != EFI_SUCCESS) {
        return st;
    }
    UINTN read_size = (UINTN)file_size;
    /* Endereco fisico identity-mapped enquanto Boot Services estao ativos. */
    // NOLINTNEXTLINE(performance-no-int-to-ptr)
    st = file->Read(file, &read_size, (VOID *)(uintptr_t)phys);
    if (st != EFI_SUCCESS || read_size != (UINTN)file_size) {
        (void)bs->FreePages(phys, pages);
        return (st != EFI_SUCCESS) ? st : EFI_LOAD_ERROR;
    }
    out_file->phys_base = phys;
    out_file->size = file_size;
    out_file->pages = pages;
    return EFI_SUCCESS;
}

EFI_STATUS efi_fs_read_file(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *root, const CHAR16 *path,
                            EfiFileData *out_file) {
    if (bs == NULL || root == NULL || path == NULL || out_file == NULL) {
        return EFI_INVALID_PARAMETER;
    }
    out_file->phys_base = 0U;
    out_file->size = 0U;
    out_file->pages = 0U;

    EFI_FILE_PROTOCOL *file = NULL;
    EFI_STATUS st = root->Open(root, &file, path, EFI_FILE_MODE_READ, 0U);
    if (st != EFI_SUCCESS || file == NULL) {
        return (st != EFI_SUCCESS) ? st : EFI_NOT_FOUND;
    }
    st = read_opened_file(bs, file, out_file);
    (void)file->Close(file);
    return st;
}

EFI_STATUS efi_fs_read_optional_file(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *root,
                                     const CHAR16 *path, EfiFileData *out_file) {
    EFI_STATUS st = efi_fs_read_file(bs, root, path, out_file);
    if (st == EFI_NOT_FOUND) {
        out_file->phys_base = 0U;
        out_file->size = 0U;
        out_file->pages = 0U;
        return EFI_SUCCESS;
    }
    return st;
}
