#ifndef FT_BOOT_EFI_GOP_H
#define FT_BOOT_EFI_GOP_H

#include "boot_info.h"
#include "uefi.h"

void efi_gop_query(EFI_BOOT_SERVICES *bs, FramebufferInfo *out_fb);
uint64_t efi_find_acpi20_rsdp(const EFI_SYSTEM_TABLE *st);

#endif /* FT_BOOT_EFI_GOP_H */
