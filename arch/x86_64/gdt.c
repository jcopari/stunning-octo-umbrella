#include "arch_halt.h"
#include "arch_init.h"
#include "cpu_local.h"
#include "desc_tables.h"

#include <stdbool.h>
#include <stdint.h>

#define IST1_STACK_SIZE 16384U
#define IST2_STACK_SIZE 8192U
#define GDT_LIMIT_FLAT UINT32_C(0xFFFFF)
#define GDT_ACCESS_KCODE 0x9AU
#define GDT_ACCESS_KDATA 0x92U
#define GDT_ACCESS_UDATA 0xF2U
#define GDT_ACCESS_UCODE 0xFAU
#define GDT_FLAGS_CODE64 0x0AU
#define GDT_FLAGS_DATA 0x0CU

typedef struct __attribute__((packed)) {
    GdtEntry null_entry;
    GdtEntry kcode;
    GdtEntry kdata;
    GdtEntry udata;
    GdtEntry ucode;
    TssDescriptor tss;
} GdtTable;

typedef struct __attribute__((aligned(64))) {
    GdtTable table;
} AlignedGdt;

typedef struct __attribute__((aligned(64))) {
    Tss64 tss;
} AlignedTss;

_Static_assert(sizeof(GdtTable) == 56U, "GdtTable must be 56 bytes");

static AlignedGdt g_gdts[KERNEL_MAX_CPUS];
static AlignedTss g_tsses[KERNEL_MAX_CPUS];
static uint8_t g_ist1_stacks[KERNEL_MAX_CPUS][IST1_STACK_SIZE] __attribute__((aligned(16)));
static uint8_t g_ist2_stacks[KERNEL_MAX_CPUS][IST2_STACK_SIZE] __attribute__((aligned(16)));
static DescTableReg g_gdtrs[KERNEL_MAX_CPUS];
static bool g_gdt_loaded = false;

static void encode_gdt_or_halt(const GdtEntrySpec *spec, GdtEntry *out) {
    if (desc_encode_gdt(spec, out) != DESC_OK) {
        arch_halt_forever();
    }
}

static void init_tss_state(uint32_t cpu_id) {
    Tss64 *tss = &g_tsses[cpu_id].tss;
    uint8_t *tss_bytes = (uint8_t *)tss;
    for (uint32_t i = 0U; i < sizeof(*tss); ++i) {
        tss_bytes[i] = 0U;
    }
    /* Pilhas IST dedicadas crescem para baixo; topo alinhado a 16 bytes. */
    tss->ist[TSS_IST_DF - 1U] = (uint64_t)(uintptr_t)(g_ist1_stacks[cpu_id] + IST1_STACK_SIZE);
    tss->ist[TSS_IST_NMI - 1U] = (uint64_t)(uintptr_t)(g_ist2_stacks[cpu_id] + IST2_STACK_SIZE);
    tss->iopb_offset = (uint16_t)sizeof(Tss64);
}

static const GdtEntrySpec g_gdt_specs[5] = {
    {.base = 0U, .limit = 0U, .access = 0x00U, .flags = 0x00U},
    {
        .base = 0U,
        .limit = GDT_LIMIT_FLAT,
        .access = GDT_ACCESS_KCODE,
        .flags = GDT_FLAGS_CODE64,
    },
    {
        .base = 0U,
        .limit = GDT_LIMIT_FLAT,
        .access = GDT_ACCESS_KDATA,
        .flags = GDT_FLAGS_DATA,
    },
    {
        .base = 0U,
        .limit = GDT_LIMIT_FLAT,
        .access = GDT_ACCESS_UDATA,
        .flags = GDT_FLAGS_DATA,
    },
    {
        .base = 0U,
        .limit = GDT_LIMIT_FLAT,
        .access = GDT_ACCESS_UCODE,
        .flags = GDT_FLAGS_CODE64,
    },
};

static void encode_standard_gdt_entries(GdtTable *gdt) {
    encode_gdt_or_halt(&g_gdt_specs[0], &gdt->null_entry);
    encode_gdt_or_halt(&g_gdt_specs[1], &gdt->kcode);
    encode_gdt_or_halt(&g_gdt_specs[2], &gdt->kdata);
    encode_gdt_or_halt(&g_gdt_specs[3], &gdt->udata);
    encode_gdt_or_halt(&g_gdt_specs[4], &gdt->ucode);
}

void arch_gdt_init_cpu(uint32_t cpu_id) {
    if (cpu_id >= KERNEL_MAX_CPUS) {
        arch_halt_forever();
    }
    GdtTable *gdt = &g_gdts[cpu_id].table;
    Tss64 *tss = &g_tsses[cpu_id].tss;
    DescTableReg *gdtr = &g_gdtrs[cpu_id];

    init_tss_state(cpu_id);
    encode_standard_gdt_entries(gdt);

    uint64_t tss_base = (uint64_t)(uintptr_t)tss;
    if (desc_encode_tss(tss_base, (uint32_t)(sizeof(Tss64) - 1U), 0U, &gdt->tss) != DESC_OK) {
        arch_halt_forever();
    }

    gdtr->limit = (uint16_t)(sizeof(GdtTable) - 1U);
    gdtr->base = (uint64_t)(uintptr_t)gdt;
    /* Invariante: arch_load_gdt zera GS; sempre chamar antes de gravar IA32_GS_BASE. */
    arch_load_gdt(gdtr);
    arch_load_tss(GDT_SEL_TSS);
    if (cpu_id == 0U) {
        g_gdt_loaded = true;
    }
}

void arch_gdt_init(void) {
    arch_gdt_init_cpu(0U);
}

Tss64 *arch_tss_for_cpu(uint32_t cpu_id) {
    if (cpu_id >= KERNEL_MAX_CPUS) {
        return NULL;
    }
    return &g_tsses[cpu_id].tss;
}

bool arch_ist_bounds_for_cpu(uint32_t cpu_id, uint8_t ist, uint64_t *bottom_out,
                             uint64_t *top_out) {
    if (cpu_id >= KERNEL_MAX_CPUS || bottom_out == NULL || top_out == NULL) {
        return false;
    }
    uint64_t bottom = UINT64_C(0);
    uint64_t size = UINT64_C(0);
    if (ist == TSS_IST_DF) {
        bottom = (uint64_t)(uintptr_t)g_ist1_stacks[cpu_id];
        size = IST1_STACK_SIZE;
    } else if (ist == TSS_IST_NMI) {
        bottom = (uint64_t)(uintptr_t)g_ist2_stacks[cpu_id];
        size = IST2_STACK_SIZE;
    } else {
        return false;
    }
    *bottom_out = bottom;
    *top_out = bottom + size;
    return true;
}

bool arch_gdt_is_loaded(void) {
    if (!g_gdt_loaded) {
        return false;
    }
    DescTableReg cur;
    __asm__ volatile("sgdt %0" : "=m"(cur));
    return ((cur.limit == g_gdtrs[0].limit) && (cur.base == g_gdtrs[0].base)) != 0;
}

#ifdef KERNEL_TEST_EXIT
void arch_df_ist1_bounds(uint64_t *bottom_out, uint64_t *top_out) {
    (void)arch_ist_bounds_for_cpu(0U, TSS_IST_DF, bottom_out, top_out);
}
#endif
