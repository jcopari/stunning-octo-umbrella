#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

#include "cpu_local.h"
#include "hal_apic.h"

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond);                  \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

#define HOT_IN_LINE0(field)                                                                        \
    _Static_assert(offsetof(CpuLocal, field) + sizeof(((CpuLocal *)0)->field) <= 64U,              \
                   #field " must fit in cache line 0")

_Static_assert(_Alignof(CpuLocal) == 64U, "CpuLocal alignment must be 64 bytes");
_Static_assert(offsetof(CpuLocal, self) == 0U, "CpuLocal.self must be at offset 0");
_Static_assert((sizeof(CpuLocal) % 64U) == 0U, "CpuLocal size must be multiple of 64 bytes");
HOT_IN_LINE0(self);
HOT_IN_LINE0(cpu_id);
HOT_IN_LINE0(lapic_id);
HOT_IN_LINE0(current_thread);
HOT_IN_LINE0(idle_thread);
HOT_IN_LINE0(kernel_stack_top);
HOT_IN_LINE0(preempt_count);
HOT_IN_LINE0(irq_depth);
HOT_IN_LINE0(tick_count);
HOT_IN_LINE0(tss);

static void test_cpu_local_layout(void) {
    CpuLocal cpus[4];
    CHECK(_Alignof(CpuLocal) == 64U);
    CHECK(offsetof(CpuLocal, self) == 0U);
    CHECK((sizeof(CpuLocal) % 64U) == 0U);
    CHECK(offsetof(CpuLocal, self) + sizeof(cpus[0].self) <= 64U);
    CHECK(offsetof(CpuLocal, cpu_id) + sizeof(cpus[0].cpu_id) <= 64U);
    CHECK(offsetof(CpuLocal, lapic_id) + sizeof(cpus[0].lapic_id) <= 64U);
    CHECK(offsetof(CpuLocal, current_thread) + sizeof(cpus[0].current_thread) <= 64U);
    CHECK(offsetof(CpuLocal, idle_thread) + sizeof(cpus[0].idle_thread) <= 64U);
    CHECK(offsetof(CpuLocal, kernel_stack_top) + sizeof(cpus[0].kernel_stack_top) <= 64U);
    CHECK(offsetof(CpuLocal, preempt_count) + sizeof(cpus[0].preempt_count) <= 64U);
    CHECK(offsetof(CpuLocal, irq_depth) + sizeof(cpus[0].irq_depth) <= 64U);
    CHECK(offsetof(CpuLocal, tick_count) + sizeof(cpus[0].tick_count) <= 64U);
    CHECK(offsetof(CpuLocal, tss) + sizeof(cpus[0].tss) <= 64U);
    CHECK(((uintptr_t)&cpus[0] % 64U) == 0U);
    CHECK(((uintptr_t)&cpus[1] % 64U) == 0U);
}

static void test_trampoline_addr_valid(void) {
    const struct {
        uint64_t addr;
        bool valid;
    } cases[] = {
        {UINT64_C(0x0), false},    {UINT64_C(0x1000), true},    {UINT64_C(0x8000), true},
        {UINT64_C(0x8001), false}, {UINT64_C(0x8FFF), false},   {UINT64_C(0x9F000), true},
        {UINT64_C(0xFF000), true}, {UINT64_C(0x100000), false}, {UINT64_MAX, false},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        CHECK(smp_trampoline_addr_valid(cases[i].addr) == cases[i].valid);
    }
}

static void test_select_preferred_and_fallback(void) {
    uint64_t out = 0;
    const MemoryRegion all_low[] = {{0x1000U, 0x8F000U, MEM_REGION_USABLE, 0U}};
    const MemoryMap map_all = {all_low, 1U};
    CHECK(smp_select_trampoline_page(&map_all, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(out == UINT64_C(0x8000));

    CHECK(smp_select_trampoline_page(&map_all, UINT64_C(0x10000), &out));
    CHECK(out == UINT64_C(0x10000));

    const MemoryRegion resv_8k[] = {
        {0x5000U, 0x2000U, MEM_REGION_USABLE, 0U},
        {0x8000U, 0x1000U, MEM_REGION_RESERVED, 0U},
        {0x1000U, 0x3000U, MEM_REGION_USABLE, 0U},
    };
    const MemoryMap map_resv = {resv_8k, 3U};
    CHECK(smp_select_trampoline_page(&map_resv, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(out == UINT64_C(0x1000));

    const MemoryRegion high_conv[] = {{0x9F000U, 0x1000U, MEM_REGION_USABLE, 0U}};
    const MemoryMap map_high_conv = {high_conv, 1U};
    CHECK(smp_select_trampoline_page(&map_high_conv, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(out == UINT64_C(0x9F000));
}

static void test_select_bounds_and_kinds(void) {
    uint64_t out = 0;
    const MemoryRegion from_zero[] = {{0x0U, 0x2000U, MEM_REGION_USABLE, 0U}};
    const MemoryMap map_zero = {from_zero, 1U};
    CHECK(smp_select_trampoline_page(&map_zero, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(out == UINT64_C(0x1000));

    const MemoryRegion only_zero[] = {{0x0U, 0x1000U, MEM_REGION_USABLE, 0U}};
    const MemoryMap map_only_zero = {only_zero, 1U};
    CHECK(!smp_select_trampoline_page(&map_only_zero, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));

    const MemoryRegion above_conv[] = {{0xA0000U, 0x100000U, MEM_REGION_USABLE, 0U}};
    const MemoryMap map_above = {above_conv, 1U};
    CHECK(!smp_select_trampoline_page(&map_above, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));

    const MemoryRegion non_usable[] = {
        {0x1000U, 0x10000U, MEM_REGION_RESERVED, 0U},
        {0x1000U, 0x10000U, MEM_REGION_RECLAIMABLE, 0U},
        {0x1000U, 0x10000U, MEM_REGION_MMIO, 0U},
    };
    const MemoryMap map_non = {non_usable, 3U};
    CHECK(!smp_select_trampoline_page(&map_non, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
}

static void test_select_alignment_and_overflow(void) {
    uint64_t out = 0;
    const MemoryRegion unaligned_miss[] = {{0x1200U, 0x1600U, MEM_REGION_USABLE, 0U}};
    const MemoryMap map_miss = {unaligned_miss, 1U};
    CHECK(!smp_select_trampoline_page(&map_miss, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));

    const MemoryRegion unaligned_hit[] = {{0x1200U, 0x1E00U, MEM_REGION_USABLE, 0U}};
    const MemoryMap map_hit = {unaligned_hit, 1U};
    CHECK(smp_select_trampoline_page(&map_hit, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(out == UINT64_C(0x2000));

    const MemoryRegion overflow_only[] = {
        {UINT64_MAX - UINT64_C(0x100), UINT64_C(0x200), MEM_REGION_USABLE, 0U},
        {0x8000U, 0U, MEM_REGION_USABLE, 0U},
    };
    const MemoryMap map_ovf = {overflow_only, 2U};
    CHECK(!smp_select_trampoline_page(&map_ovf, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));

    const MemoryRegion overflow_plus[] = {
        {UINT64_MAX - UINT64_C(0x100), UINT64_C(0x200), MEM_REGION_USABLE, 0U},
        {0x4000U, 0x1000U, MEM_REGION_USABLE, 0U},
    };
    const MemoryMap map_ovf_ok = {overflow_plus, 2U};
    CHECK(smp_select_trampoline_page(&map_ovf_ok, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(out == UINT64_C(0x4000));
}

static void test_select_invalid_args_and_preferred(void) {
    uint64_t out = 0;
    const MemoryRegion usable[] = {
        {0x2000U, 0x3000U, MEM_REGION_USABLE, 0U},
        {0xA0000U, 0x10000U, MEM_REGION_USABLE, 0U},
    };
    const MemoryMap map_ok = {usable, 2U};
    const MemoryMap map_empty = {usable, 0U};
    const MemoryMap map_null_entries = {NULL, 1U};
    const uint64_t bad_prefs[] = {UINT64_C(0x0), UINT64_C(0x8001), UINT64_C(0xA0000)};

    CHECK(!smp_select_trampoline_page(NULL, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(!smp_select_trampoline_page(&map_ok, SMP_TRAMPOLINE_DEFAULT_PHYS, NULL));
    CHECK(!smp_select_trampoline_page(&map_empty, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));
    CHECK(!smp_select_trampoline_page(&map_null_entries, SMP_TRAMPOLINE_DEFAULT_PHYS, &out));

    for (size_t i = 0; i < sizeof(bad_prefs) / sizeof(bad_prefs[0]); ++i) {
        CHECK(smp_select_trampoline_page(&map_ok, bad_prefs[i], &out));
        CHECK(out == UINT64_C(0x2000));
    }
}

int main(void) {
    test_cpu_local_layout();
    test_trampoline_addr_valid();
    test_select_preferred_and_fallback();
    test_select_bounds_and_kinds();
    test_select_alignment_and_overflow();
    test_select_invalid_args_and_preferred();
    (void)printf("PASS [AC-2B.02]: test_cpu_local\n");
    return 0;
}
