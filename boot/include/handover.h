#ifndef FT_BOOT_HANDOVER_H
#define FT_BOOT_HANDOVER_H

#include <stdint.h>

typedef struct HandoverParams {
    uint64_t pml4_phys;
    uint64_t entry_virt;
    uint64_t boot_info_virt;
    uint64_t stack_top_virt;
} HandoverParams;

_Static_assert(sizeof(HandoverParams) == 32U, "HandoverParams ABI");

void __attribute__((noreturn)) boot_handover(const HandoverParams *params);

#endif /* FT_BOOT_HANDOVER_H */
