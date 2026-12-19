/*
 * Contrato esperado para kernel/include/desc_tables.h (AC-2A.02):
 *
 * Seletores GDT:
 *   GDT_SEL_NULL  (0x00), GDT_SEL_KCODE (0x08), GDT_SEL_KDATA (0x10),
 *   GDT_SEL_UDATA (0x18), GDT_SEL_UCODE (0x20), GDT_SEL_TSS   (0x28).
 * Constantes:
 *   IDT_TYPE_INTERRUPT (0x0E), IDT_TYPE_TRAP (0x0F), TSS_TYPE_AVAILABLE (0x09),
 *   TSS_IST_DF (1), TSS_IST_NMI (2).
 * Enum DescError:
 *   DESC_OK, DESC_ERR_NULL, DESC_ERR_INVALID_PARAM, DESC_ERR_INVALID_IST,
 *   DESC_ERR_INVALID_TYPE, DESC_ERR_INVALID_FLAGS, DESC_ERR_INVALID_LIMIT.
 * Structs packed:
 *   GdtEntry (8B): limit_low, base_low, base_mid, access, gran, base_high.
 *   TssDescriptor (16B): limit_low, base_low, base_mid, access, gran,
 *                        base_high, base_upper, reserved.
 *   IdtEntry (16B): offset_low, selector, ist, type_attr, offset_mid,
 *                   offset_high, reserved.
 *   Tss64 (104B): reserved0, rsp[3], reserved1, ist[7], reserved2,
 *                 reserved3, iopb_offset.
 * Specs:
 *   GdtEntrySpec { uint32_t base; uint32_t limit; uint8_t access; uint8_t flags; }
 *   IdtEntrySpec { uint64_t offset; uint16_t selector; uint8_t ist; uint8_t type; uint8_t dpl; }
 * Funcoes:
 *   DescError desc_encode_gdt(const GdtEntrySpec *spec, GdtEntry *out);
 *   DescError desc_encode_tss(uint64_t base, uint32_t limit, uint8_t dpl, TssDescriptor *out);
 *   DescError desc_encode_idt(const IdtEntrySpec *spec, IdtEntry *out);
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "desc_tables.h"

_Static_assert(sizeof(GdtEntry) == 8, "GdtEntry must be 8 bytes");
_Static_assert(sizeof(TssDescriptor) == 16, "TssDescriptor must be 16 bytes");
_Static_assert(sizeof(IdtEntry) == 16, "IdtEntry must be 16 bytes");
_Static_assert(sizeof(Tss64) == 104, "Tss64 must be 104 bytes");

_Static_assert(GDT_SEL_NULL == 0x00, "GDT_SEL_NULL mismatch");
_Static_assert(GDT_SEL_KCODE == 0x08, "GDT_SEL_KCODE mismatch");
_Static_assert(GDT_SEL_KDATA == 0x10, "GDT_SEL_KDATA mismatch");
_Static_assert(GDT_SEL_UDATA == 0x18, "GDT_SEL_UDATA mismatch");
_Static_assert(GDT_SEL_UCODE == 0x20, "GDT_SEL_UCODE mismatch");
_Static_assert(GDT_SEL_TSS == 0x28, "GDT_SEL_TSS mismatch");

static void test_gdt_standard_entries(void) {
    GdtEntry entry;

    const GdtEntrySpec null_spec = {.base = 0, .limit = 0, .access = 0x00, .flags = 0x00};
    assert(desc_encode_gdt(&null_spec, &entry) == DESC_OK);
    const uint8_t zeros[8] = {0};
    assert(memcmp(&entry, zeros, sizeof(entry)) == 0);

    const GdtEntrySpec kcode = {.base = 0, .limit = 0xFFFFFU, .access = 0x9AU, .flags = 0x0AU};
    assert(desc_encode_gdt(&kcode, &entry) == DESC_OK);
    assert(entry.access == 0x9AU);
    assert(entry.gran == 0xAFU);
    assert(entry.limit_low == 0xFFFFU);

    const GdtEntrySpec kdata = {.base = 0, .limit = 0xFFFFFU, .access = 0x92U, .flags = 0x0CU};
    assert(desc_encode_gdt(&kdata, &entry) == DESC_OK);
    assert(entry.access == 0x92U);
    assert(entry.gran == 0xCFU);

    const GdtEntrySpec udata = {.base = 0, .limit = 0xFFFFFU, .access = 0xF2U, .flags = 0x0CU};
    assert(desc_encode_gdt(&udata, &entry) == DESC_OK);
    assert(entry.access == 0xF2U);
    assert(entry.gran == 0xCFU);

    const GdtEntrySpec ucode = {.base = 0, .limit = 0xFFFFFU, .access = 0xFAU, .flags = 0x0AU};
    assert(desc_encode_gdt(&ucode, &entry) == DESC_OK);
    assert(entry.access == 0xFAU);
    assert(entry.gran == 0xAFU);
}

static void test_gdt_bit_split_and_errors(void) {
    GdtEntry entry;
    const GdtEntrySpec split = {
        .base = 0x12345678U,
        .limit = 0xABCDEU,
        .access = 0x9AU,
        .flags = 0x0AU,
    };
    assert(desc_encode_gdt(&split, &entry) == DESC_OK);
    assert(entry.limit_low == 0xBCDEU);
    assert(entry.base_low == 0x5678U);
    assert(entry.base_mid == 0x34U);
    assert(entry.access == 0x9AU);
    assert(entry.gran == 0xAAU);
    assert(entry.base_high == 0x12U);

    assert(desc_encode_gdt(NULL, &entry) == DESC_ERR_NULL);
    assert(desc_encode_gdt(&split, NULL) == DESC_ERR_NULL);

    const GdtEntrySpec bad_ld = {.base = 0, .limit = 0xFFFFFU, .access = 0x9AU, .flags = 0x06U};
    assert(desc_encode_gdt(&bad_ld, &entry) == DESC_ERR_INVALID_FLAGS);

    const GdtEntrySpec bad_flags = {.base = 0, .limit = 0xFFFFFU, .access = 0x9AU, .flags = 0x10U};
    assert(desc_encode_gdt(&bad_flags, &entry) == DESC_ERR_INVALID_FLAGS);

    const GdtEntrySpec bad_limit = {.base = 0, .limit = 0x100000U, .access = 0x9AU, .flags = 0x0AU};
    assert(desc_encode_gdt(&bad_limit, &entry) == DESC_ERR_INVALID_LIMIT);
}

static void test_tss_descriptor(void) {
    TssDescriptor tss_desc;
    const uint64_t base = UINT64_C(0xFFFF8000DEADBEE0);
    const uint32_t limit = (uint32_t)(sizeof(Tss64) - 1U);

    assert(desc_encode_tss(base, limit, 0, &tss_desc) == DESC_OK);
    assert(tss_desc.limit_low == 0x0067U);
    assert(tss_desc.base_low == 0xBEE0U);
    assert(tss_desc.base_mid == 0xADU);
    assert(tss_desc.access == (uint8_t)(0x80U | TSS_TYPE_AVAILABLE));
    assert(tss_desc.gran == 0x00U);
    assert(tss_desc.base_high == 0xDEU);
    assert(tss_desc.base_upper == 0xFFFF8000U);
    assert(tss_desc.reserved == 0U);

    assert(desc_encode_tss(base, 0x12345U, 3, &tss_desc) == DESC_OK);
    assert(tss_desc.access == (uint8_t)(0x80U | (3U << 5U) | TSS_TYPE_AVAILABLE));
    assert(tss_desc.limit_low == 0x2345U);
    assert(tss_desc.gran == 0x01U);

    assert(desc_encode_tss(base, limit, 0, NULL) == DESC_ERR_NULL);
    assert(desc_encode_tss(base, limit - 1U, 0, &tss_desc) == DESC_ERR_INVALID_LIMIT);
    assert(desc_encode_tss(base, 0x100000U, 0, &tss_desc) == DESC_ERR_INVALID_LIMIT);
    assert(desc_encode_tss(base, limit, 4, &tss_desc) == DESC_ERR_INVALID_PARAM);
}

static void test_idt_interrupt_gates(void) {
    IdtEntry idt;
    const uint64_t offset = UINT64_C(0xFFFFFFFF80123456);

    const IdtEntrySpec df_spec = {
        .offset = offset,
        .selector = GDT_SEL_KCODE,
        .ist = TSS_IST_DF,
        .type = IDT_TYPE_INTERRUPT,
        .dpl = 0,
    };
    assert(desc_encode_idt(&df_spec, &idt) == DESC_OK);
    assert(idt.offset_low == 0x3456U);
    assert(idt.selector == GDT_SEL_KCODE);
    assert(idt.ist == 1U);
    assert(idt.type_attr == 0x8EU);
    assert(idt.offset_mid == 0x8012U);
    assert(idt.offset_high == 0xFFFFFFFFU);
    assert(idt.reserved == 0U);

    const IdtEntrySpec nmi_spec = {
        .offset = offset,
        .selector = GDT_SEL_KCODE,
        .ist = TSS_IST_NMI,
        .type = IDT_TYPE_INTERRUPT,
        .dpl = 0,
    };
    assert(desc_encode_idt(&nmi_spec, &idt) == DESC_OK);
    assert(idt.ist == 2U);
}

static void test_idt_trap_and_ist7(void) {
    IdtEntry idt;
    const uint64_t offset = UINT64_C(0xFFFFFFFF80123456);

    const IdtEntrySpec trap_spec = {
        .offset = offset,
        .selector = GDT_SEL_KCODE,
        .ist = 0U,
        .type = IDT_TYPE_TRAP,
        .dpl = 3U,
    };
    assert(desc_encode_idt(&trap_spec, &idt) == DESC_OK);
    assert(idt.ist == 0U);
    assert(idt.type_attr == 0xEFU);

    const IdtEntrySpec ist7_spec = {
        .offset = offset,
        .selector = GDT_SEL_KCODE,
        .ist = 7U,
        .type = IDT_TYPE_INTERRUPT,
        .dpl = 0,
    };
    assert(desc_encode_idt(&ist7_spec, &idt) == DESC_OK);
    assert(idt.ist == 7U);
}

static void test_idt_errors(void) {
    IdtEntry idt;
    const IdtEntrySpec base = {
        .offset = UINT64_C(0xFFFFFFFF80001000),
        .selector = GDT_SEL_KCODE,
        .ist = 0,
        .type = IDT_TYPE_INTERRUPT,
        .dpl = 0,
    };
    assert(desc_encode_idt(NULL, &idt) == DESC_ERR_NULL);
    assert(desc_encode_idt(&base, NULL) == DESC_ERR_NULL);

    IdtEntrySpec bad = base;
    bad.ist = 8;
    assert(desc_encode_idt(&bad, &idt) == DESC_ERR_INVALID_IST);

    bad = base;
    bad.type = 0x09U;
    assert(desc_encode_idt(&bad, &idt) == DESC_ERR_INVALID_TYPE);

    bad = base;
    bad.dpl = 4;
    assert(desc_encode_idt(&bad, &idt) == DESC_ERR_INVALID_PARAM);
}

int main(void) {
    test_gdt_standard_entries();
    test_gdt_bit_split_and_errors();
    test_tss_descriptor();
    test_idt_interrupt_gates();
    test_idt_trap_and_ist7();
    test_idt_errors();
    printf("PASS [AC-2A.02]: test_desc_tables\n");
    return 0;
}
