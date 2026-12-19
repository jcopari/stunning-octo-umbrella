#ifndef FT_KERNEL_DESC_TABLES_H
#define FT_KERNEL_DESC_TABLES_H

#include <stdint.h>

#define GDT_SEL_NULL 0x00U
#define GDT_SEL_KCODE 0x08U
#define GDT_SEL_KDATA 0x10U
#define GDT_SEL_UDATA 0x18U
#define GDT_SEL_UCODE 0x20U
#define GDT_SEL_TSS 0x28U

#define IDT_TYPE_INTERRUPT 0x0EU
#define IDT_TYPE_TRAP 0x0FU
#define TSS_TYPE_AVAILABLE 0x09U

#define TSS_IST_DF 1U
#define TSS_IST_NMI 2U

typedef enum {
    DESC_OK = 0,
    DESC_ERR_NULL,
    DESC_ERR_INVALID_PARAM,
    DESC_ERR_INVALID_IST,
    DESC_ERR_INVALID_TYPE,
    DESC_ERR_INVALID_FLAGS,
    DESC_ERR_INVALID_LIMIT,
} DescError;

typedef struct __attribute__((packed)) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_mid;
    uint8_t access;
    uint8_t gran;
    uint8_t base_high;
} GdtEntry;

typedef struct __attribute__((packed)) {
    uint16_t limit_low;
    uint16_t base_low;
    uint8_t base_mid;
    uint8_t access;
    uint8_t gran;
    uint8_t base_high;
    uint32_t base_upper;
    uint32_t reserved;
} TssDescriptor;

typedef struct __attribute__((packed)) {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} IdtEntry;

typedef struct __attribute__((packed)) {
    uint32_t reserved0;
    uint64_t rsp[3];
    uint64_t reserved1;
    uint64_t ist[7];
    uint64_t reserved2;
    uint16_t reserved3;
    uint16_t iopb_offset;
} Tss64;

_Static_assert(sizeof(GdtEntry) == 8U, "GdtEntry must be 8 bytes");
_Static_assert(sizeof(TssDescriptor) == 16U, "TssDescriptor must be 16 bytes");
_Static_assert(sizeof(IdtEntry) == 16U, "IdtEntry must be 16 bytes");
_Static_assert(sizeof(Tss64) == 104U, "Tss64 must be 104 bytes");

typedef struct {
    uint32_t base;
    uint32_t limit;
    uint8_t access;
    uint8_t flags;
} GdtEntrySpec;

typedef struct {
    uint64_t offset;
    uint16_t selector;
    uint8_t ist;
    uint8_t type;
    uint8_t dpl;
} IdtEntrySpec;

DescError desc_encode_gdt(const GdtEntrySpec *spec, GdtEntry *out);
DescError desc_encode_tss(uint64_t base, uint32_t limit, uint8_t dpl, TssDescriptor *out);
DescError desc_encode_idt(const IdtEntrySpec *spec, IdtEntry *out);

#endif /* FT_KERNEL_DESC_TABLES_H */
