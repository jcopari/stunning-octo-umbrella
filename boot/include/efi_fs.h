#ifndef FT_BOOT_EFI_FS_H
#define FT_BOOT_EFI_FS_H

#include "uefi.h"

typedef struct EfiFileData {
    EFI_PHYSICAL_ADDRESS phys_base;
    UINT64 size;
    UINTN pages;
} EfiFileData;

EFI_STATUS efi_fs_open_boot_volume(EFI_HANDLE image_handle, EFI_BOOT_SERVICES *bs,
                                   EFI_FILE_PROTOCOL **out_root);

EFI_STATUS efi_fs_read_file(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *root, const CHAR16 *path,
                            EfiFileData *out_file);

EFI_STATUS efi_fs_read_optional_file(EFI_BOOT_SERVICES *bs, EFI_FILE_PROTOCOL *root,
                                     const CHAR16 *path, EfiFileData *out_file);

#endif /* FT_BOOT_EFI_FS_H */
