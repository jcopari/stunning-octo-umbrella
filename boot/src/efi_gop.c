#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "efi_gop.h"
#include "uefi.h"

static PixelFormat map_gop_pixel_format(EFI_GRAPHICS_PIXEL_FORMAT fmt) {
    if (fmt == PixelRedGreenBlueReserved8BitPerColor) {
        return PIXEL_FORMAT_RGBX8888;
    }
    if (fmt == PixelBlueGreenRedReserved8BitPerColor) {
        return PIXEL_FORMAT_BGRX8888;
    }
    return PIXEL_FORMAT_UNKNOWN;
}

void efi_gop_query(EFI_BOOT_SERVICES *bs, FramebufferInfo *out_fb) {
    if (out_fb == NULL) {
        return;
    }
    *out_fb = (FramebufferInfo){0};
    if (bs == NULL) {
        return;
    }
    EFI_GRAPHICS_OUTPUT_PROTOCOL *gop = NULL;
    EFI_STATUS st = bs->LocateProtocol(&EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID, NULL, (VOID **)&gop);
    if (st != EFI_SUCCESS || gop == NULL || gop->Mode == NULL || gop->Mode->Info == NULL) {
        return;
    }
    const EFI_GRAPHICS_OUTPUT_MODE_INFORMATION *info = gop->Mode->Info;
    if (info->PixelsPerScanLine > UINT32_MAX / 4U) {
        return;
    }
    out_fb->phys_base = gop->Mode->FrameBufferBase;
    out_fb->width = info->HorizontalResolution;
    out_fb->height = info->VerticalResolution;
    out_fb->pitch = info->PixelsPerScanLine * 4U;
    out_fb->bpp = 32U;
    out_fb->format = map_gop_pixel_format(info->PixelFormat);
}

uint64_t efi_find_acpi20_rsdp(const EFI_SYSTEM_TABLE *st) {
    if (st == NULL || st->ConfigurationTable == NULL) {
        return 0U;
    }
    for (UINTN i = 0U; i < st->NumberOfTableEntries; ++i) {
        const EFI_CONFIGURATION_TABLE *entry = &st->ConfigurationTable[i];
        if (efi_guid_eq(&entry->VendorGuid, &EFI_ACPI_20_TABLE_GUID)) {
            return (uint64_t)(uintptr_t)entry->VendorTable;
        }
    }
    return 0U;
}
