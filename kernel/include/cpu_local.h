#ifndef FT_KERNEL_CPU_LOCAL_H
#define FT_KERNEL_CPU_LOCAL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "boot_info.h"
#include "desc_tables.h"

#define KERNEL_MAX_CPUS 64U
#define SMP_TRAMPOLINE_PAGE_SIZE UINT64_C(0x1000)
#define SMP_TRAMPOLINE_MAX_PHYS UINT64_C(0x100000)
#define SMP_TRAMPOLINE_CONV_MAX UINT64_C(0xA0000)
#define SMP_TRAMPOLINE_DEFAULT_PHYS UINT64_C(0x8000)

typedef struct CpuLocal CpuLocal;

struct __attribute__((aligned(64))) CpuLocal {
    /* Cache line 0 (0..63): campos quentes acessados via %gs:offset. */
    CpuLocal *self;
    uint32_t cpu_id;
    uint32_t lapic_id;
    void *current_thread;
    void *idle_thread;
    uint64_t kernel_stack_top;
    uint32_t preempt_count;
    uint32_t irq_depth;
    uint64_t tick_count;
    Tss64 *tss;
    /* Cache line 1 (64..127): campos frios. */
    uint64_t kernel_stack_base;
    uint32_t online;
    uint32_t reserved;
};

_Static_assert(_Alignof(CpuLocal) == 64U, "CpuLocal must be 64-byte aligned");
_Static_assert(offsetof(CpuLocal, self) == 0U, "CpuLocal.self must be at offset 0");
_Static_assert(offsetof(CpuLocal, tss) == 56U, "CpuLocal.tss must fit in cache line 0");
_Static_assert((sizeof(CpuLocal) % 64U) == 0U, "CpuLocal size must be multiple of 64 bytes");

static inline bool smp_trampoline_addr_valid(uint64_t phys) {
    uint64_t page_mask = SMP_TRAMPOLINE_PAGE_SIZE - UINT64_C(1);
    return ((phys >= SMP_TRAMPOLINE_PAGE_SIZE) && (phys < SMP_TRAMPOLINE_MAX_PHYS) &&
            ((phys & page_mask) == UINT64_C(0))) != 0;
}

bool smp_select_trampoline_page(const MemoryMap *mmap, uint64_t preferred_phys, uint64_t *out_phys);

#endif /* FT_KERNEL_CPU_LOCAL_H */
