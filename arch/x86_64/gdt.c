#include "arch_halt.h"
#include "arch_init.h"
#include "desc_tables.h"

#include <stdbool.h>
#include <stdint.h>

#define IST_STACK_SIZE 16384U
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

_Static_assert(sizeof(GdtTable) == 56U, "GdtTable must be 56 bytes");

static GdtTable g_gdt __attribute__((aligned(16)));
static Tss64 g_tss __attribute__((aligned(16)));
static uint8_t g_ist1_stack[IST_STACK_SIZE] __attribute__((aligned(16)));
static uint8_t g_ist2_stack[IST_STACK_SIZE] __attribute__((aligned(16)));
static DescTableReg g_gdtr;
static bool g_gdt_loaded = false;

static void encode_gdt_or_halt(const GdtEntrySpec *spec, GdtEntry *out) {
    if (desc_encode_gdt(spec, out) != DESC_OK) {
        arch_halt_forever();
    }
}

static void init_tss_state(void) {
    uint8_t *tss_bytes = (uint8_t *)&g_tss;
    for (uint32_t i = 0; i < sizeof(g_tss); ++i) {
        tss_bytes[i] = 0U;
    }
    /* Pilhas IST dedicadas crescem para baixo; topo alinhado a 16 bytes. */
    g_tss.ist[TSS_IST_DF - 1U] = (uint64_t)(uintptr_t)(g_ist1_stack + sizeof(g_ist1_stack));
    g_tss.ist[TSS_IST_NMI - 1U] = (uint64_t)(uintptr_t)(g_ist2_stack + sizeof(g_ist2_stack));
    g_tss.iopb_offset = (uint16_t)sizeof(Tss64);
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

static void encode_standard_gdt_entries(void) {
    encode_gdt_or_halt(&g_gdt_specs[0], &g_gdt.null_entry);
    encode_gdt_or_halt(&g_gdt_specs[1], &g_gdt.kcode);
    encode_gdt_or_halt(&g_gdt_specs[2], &g_gdt.kdata);
    encode_gdt_or_halt(&g_gdt_specs[3], &g_gdt.udata);
    encode_gdt_or_halt(&g_gdt_specs[4], &g_gdt.ucode);
}

void arch_gdt_init(void) {
    init_tss_state();
    encode_standard_gdt_entries();

    uint64_t tss_base = (uint64_t)(uintptr_t)&g_tss;
    if (desc_encode_tss(tss_base, (uint32_t)(sizeof(Tss64) - 1U), 0U, &g_gdt.tss) != DESC_OK) {
        arch_halt_forever();
    }

    g_gdtr.limit = (uint16_t)(sizeof(GdtTable) - 1U);
    g_gdtr.base = (uint64_t)(uintptr_t)&g_gdt;
    arch_load_gdt(&g_gdtr);
    arch_load_tss(GDT_SEL_TSS);
    g_gdt_loaded = true;
}

bool arch_gdt_is_loaded(void) {
    if (!g_gdt_loaded) {
        return false;
    }
    DescTableReg cur;
    __asm__ volatile("sgdt %0" : "=m"(cur));
    return ((cur.limit == g_gdtr.limit) && (cur.base == g_gdtr.base)) != 0;
}

#ifdef KERNEL_TEST_EXIT
void arch_df_ist1_bounds(uint64_t *bottom_out, uint64_t *top_out) {
    uint64_t bottom = (uint64_t)(uintptr_t)g_ist1_stack;
    if (bottom_out != 0) {
        *bottom_out = bottom;
    }
    if (top_out != 0) {
        *top_out = bottom + (uint64_t)sizeof(g_ist1_stack);
    }
}
#endif
