#include "desc_tables.h"
#include "compiler.h"

#include <stddef.h>
#include <stdint.h>

#define DESC_LIMIT_MAX UINT32_C(0xFFFFF)
#define DESC_FLAGS_MAX 0x0FU
#define DESC_FLAG_L 0x02U
#define DESC_FLAG_DB 0x04U
#define DESC_FLAG_LD_MASK (DESC_FLAG_L | DESC_FLAG_DB)
#define DESC_PRESENT_BIT 0x80U
#define DESC_DPL_MAX 3U
#define DESC_DPL_SHIFT 5U
#define IDT_IST_MAX 7U

DescError desc_encode_gdt(const GdtEntrySpec *spec, GdtEntry *out) {
    if (FT_UNLIKELY(spec == NULL || out == NULL)) {
        return DESC_ERR_NULL;
    }
    if (FT_UNLIKELY(spec->flags > DESC_FLAGS_MAX ||
                    (spec->flags & DESC_FLAG_LD_MASK) == DESC_FLAG_LD_MASK)) {
        return DESC_ERR_INVALID_FLAGS;
    }
    if (FT_UNLIKELY(spec->limit > DESC_LIMIT_MAX)) {
        return DESC_ERR_INVALID_LIMIT;
    }

    out->limit_low = (uint16_t)(spec->limit & UINT32_C(0xFFFF));
    out->base_low = (uint16_t)(spec->base & UINT32_C(0xFFFF));
    out->base_mid = (uint8_t)((spec->base >> 16U) & UINT32_C(0xFF));
    out->access = spec->access;
    out->gran =
        (uint8_t)(((spec->flags & DESC_FLAGS_MAX) << 4U) | ((spec->limit >> 16U) & UINT32_C(0x0F)));
    out->base_high = (uint8_t)((spec->base >> 24U) & UINT32_C(0xFF));
    return DESC_OK;
}

DescError desc_encode_tss(uint64_t base, uint32_t limit, uint8_t dpl, TssDescriptor *out) {
    if (FT_UNLIKELY(out == NULL)) {
        return DESC_ERR_NULL;
    }
    if (FT_UNLIKELY(dpl > DESC_DPL_MAX)) {
        return DESC_ERR_INVALID_PARAM;
    }
    if (FT_UNLIKELY(limit < (uint32_t)(sizeof(Tss64) - 1U) || limit > DESC_LIMIT_MAX)) {
        return DESC_ERR_INVALID_LIMIT;
    }

    out->limit_low = (uint16_t)(limit & UINT32_C(0xFFFF));
    out->base_low = (uint16_t)(base & UINT64_C(0xFFFF));
    out->base_mid = (uint8_t)((base >> 16U) & UINT64_C(0xFF));
    out->access =
        (uint8_t)(DESC_PRESENT_BIT | ((uint32_t)dpl << DESC_DPL_SHIFT) | TSS_TYPE_AVAILABLE);
    out->gran = (uint8_t)((limit >> 16U) & UINT32_C(0x0F));
    out->base_high = (uint8_t)((base >> 24U) & UINT64_C(0xFF));
    out->base_upper = (uint32_t)((base >> 32U) & UINT64_C(0xFFFFFFFF));
    out->reserved = 0U;
    return DESC_OK;
}

DescError desc_encode_idt(const IdtEntrySpec *spec, IdtEntry *out) {
    if (FT_UNLIKELY(spec == NULL || out == NULL)) {
        return DESC_ERR_NULL;
    }
    if (FT_UNLIKELY(spec->ist > IDT_IST_MAX)) {
        return DESC_ERR_INVALID_IST;
    }
    if (FT_UNLIKELY(spec->type != IDT_TYPE_INTERRUPT && spec->type != IDT_TYPE_TRAP)) {
        return DESC_ERR_INVALID_TYPE;
    }
    if (FT_UNLIKELY(spec->dpl > DESC_DPL_MAX)) {
        return DESC_ERR_INVALID_PARAM;
    }

    out->offset_low = (uint16_t)(spec->offset & UINT64_C(0xFFFF));
    out->selector = spec->selector;
    out->ist = spec->ist;
    out->type_attr =
        (uint8_t)(DESC_PRESENT_BIT | ((uint32_t)spec->dpl << DESC_DPL_SHIFT) | spec->type);
    out->offset_mid = (uint16_t)((spec->offset >> 16U) & UINT64_C(0xFFFF));
    out->offset_high = (uint32_t)((spec->offset >> 32U) & UINT64_C(0xFFFFFFFF));
    out->reserved = 0U;
    return DESC_OK;
}
