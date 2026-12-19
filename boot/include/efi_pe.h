#ifndef FT_BOOT_EFI_PE_H
#define FT_BOOT_EFI_PE_H

#include <stdbool.h>
#include <stddef.h>

#include "paging_builder.h"
#include "uefi.h"

bool efi_pe_collect_ranges(const EFI_LOADED_IMAGE_PROTOCOL *lip, PhysRange *ranges,
                           size_t max_ranges, size_t *count);

#endif /* FT_BOOT_EFI_PE_H */
