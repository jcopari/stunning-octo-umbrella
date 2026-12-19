#include "acpi_madt.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "compiler.h"

#define ACPI_RSDP_V1_LEN 20U
#define ACPI_RSDP_V2_LEN 36U
#define ACPI_SDT_HDR_LEN 36U
#define ACPI_MADT_HDR_LEN 44U
#define ACPI_LAPIC_ENABLED_OR_CAPABLE 0x03U
#define ACPI_SIG_RSDP UINT64_C(0x2052545020445352) /* "RSD PTR " */
#define ACPI_SIG_XSDT UINT32_C(0x54445358)         /* "XSDT" */
#define ACPI_SIG_APIC UINT32_C(0x43495041)         /* "APIC" */
#define ACPI_MADT_TYPE_LAPIC 0U
#define ACPI_MADT_TYPE_IOAPIC 1U
#define ACPI_MADT_TYPE_ISO 2U
#define ACPI_MADT_TYPE_NMI 4U
#define ACPI_MADT_TYPE_LAPIC_OVERRIDE 5U

typedef struct {
    AcpiPhysMapFn map;
    void *ctx;
} AcpiCtx;
typedef struct {
    const uint8_t *data;
    uint32_t len;
} AcpiTableView;
typedef struct {
    uint64_t phys;
    uint32_t min_len;
    uint32_t sig;
} AcpiSdtQuery;

static inline uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8U));
}

static inline uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static inline uint64_t read_le64(const uint8_t *p) {
    uint64_t lo = (uint64_t)read_le32(p);
    uint64_t hi = (uint64_t)read_le32(p + 4U);
    return lo | (hi << 32U);
}

static inline void reset_madt_info(AcpiMadtInfo *out) {
    out->lapic_phys = UINT64_C(0);
    out->madt_flags = 0U;
    out->cpu_count = 0U;
    out->ioapic_count = 0U;
    out->iso_count = 0U;
    out->nmi_count = 0U;
}

bool acpi_checksum_valid(const uint8_t *data, size_t len) {
    if (FT_UNLIKELY(data == NULL || len == 0U)) {
        return false;
    }
    uint8_t s[4] = {0U, 0U, 0U, 0U};
    size_t i = 0U;
    for (; i + 4U <= len; i += 4U) {
        s[0] = (uint8_t)(s[0] + data[i]);
        s[1] = (uint8_t)(s[1] + data[i + 1U]);
        s[2] = (uint8_t)(s[2] + data[i + 2U]);
        s[3] = (uint8_t)(s[3] + data[i + 3U]);
    }
    for (; i < len; ++i) {
        s[0] = (uint8_t)(s[0] + data[i]);
    }
    return ((uint8_t)(s[0] + s[1] + s[2] + s[3])) == 0U;
}

static AcpiError validate_rsdp_v1(const AcpiCtx *acpi, uint64_t rsdp_phys) {
    const uint8_t *rsdp = (const uint8_t *)acpi->map(acpi->ctx, rsdp_phys, ACPI_RSDP_V1_LEN);
    if (FT_UNLIKELY(rsdp == NULL)) {
        return ACPI_ERR_TRUNCATED;
    }
    if (FT_UNLIKELY(read_le64(rsdp) != ACPI_SIG_RSDP)) {
        return ACPI_ERR_BAD_SIG;
    }
    if (FT_UNLIKELY(rsdp[15] < 2U)) {
        return ACPI_ERR_UNSUPPORTED_REV;
    }
    return FT_LIKELY(acpi_checksum_valid(rsdp, ACPI_RSDP_V1_LEN)) ? ACPI_OK : ACPI_ERR_BAD_CHECKSUM;
}

static AcpiError parse_rsdp_xsdt(const AcpiCtx *acpi, uint64_t rsdp_phys, uint64_t *out_xsdt) {
    AcpiError err = validate_rsdp_v1(acpi, rsdp_phys);
    if (FT_UNLIKELY(err != ACPI_OK)) {
        return err;
    }
    const uint8_t *rsdp36 = (const uint8_t *)acpi->map(acpi->ctx, rsdp_phys, ACPI_RSDP_V2_LEN);
    if (FT_UNLIKELY(rsdp36 == NULL)) {
        return ACPI_ERR_TRUNCATED;
    }
    uint32_t rsdp_len = read_le32(rsdp36 + 20U);
    if (FT_UNLIKELY(rsdp_len < ACPI_RSDP_V2_LEN)) {
        return ACPI_ERR_TRUNCATED;
    }
    const uint8_t *rsdp_full = rsdp36;
    if (FT_LIKELY(rsdp_len == ACPI_RSDP_V2_LEN)) {
        if (FT_UNLIKELY(!acpi_checksum_valid(rsdp36, ACPI_RSDP_V2_LEN))) {
            return ACPI_ERR_BAD_CHECKSUM;
        }
    } else {
        rsdp_full = (const uint8_t *)acpi->map(acpi->ctx, rsdp_phys, rsdp_len);
        if (FT_UNLIKELY(rsdp_full == NULL)) {
            return ACPI_ERR_TRUNCATED;
        }
        if (FT_UNLIKELY(!acpi_checksum_valid(rsdp_full, rsdp_len))) {
            return ACPI_ERR_BAD_CHECKSUM;
        }
    }
    *out_xsdt = read_le64(rsdp_full + 24U);
    return FT_UNLIKELY(*out_xsdt == UINT64_C(0)) ? ACPI_ERR_TRUNCATED : ACPI_OK;
}

static AcpiError map_checked_sdt(const AcpiCtx *acpi, const AcpiSdtQuery *q,
                                 AcpiTableView *out_tbl) {
    const uint8_t *hdr = (const uint8_t *)acpi->map(acpi->ctx, q->phys, ACPI_SDT_HDR_LEN);
    if (FT_UNLIKELY(hdr == NULL)) {
        return ACPI_ERR_TRUNCATED;
    }
    if (read_le32(hdr) != q->sig) {
        return (q->sig == ACPI_SIG_APIC) ? ACPI_ERR_NO_MADT : ACPI_ERR_BAD_SIG;
    }
    uint32_t len = read_le32(hdr + 4U);
    if (FT_UNLIKELY(len < q->min_len)) {
        return ACPI_ERR_TRUNCATED;
    }
    if (FT_UNLIKELY(q->sig == ACPI_SIG_XSDT && ((len - ACPI_SDT_HDR_LEN) & 7U) != 0U)) {
        return ACPI_ERR_TRUNCATED;
    }
    const uint8_t *tbl = (const uint8_t *)acpi->map(acpi->ctx, q->phys, len);
    if (FT_UNLIKELY(tbl == NULL)) {
        return ACPI_ERR_TRUNCATED;
    }
    if (FT_UNLIKELY(read_le32(tbl) != q->sig)) {
        return ACPI_ERR_BAD_SIG;
    }
    if (FT_UNLIKELY(!acpi_checksum_valid(tbl, len))) {
        return ACPI_ERR_BAD_CHECKSUM;
    }
    out_tbl->data = tbl;
    out_tbl->len = len;
    return ACPI_OK;
}

static AcpiError find_madt_in_xsdt(const AcpiCtx *acpi, const AcpiTableView *xsdt,
                                   AcpiTableView *out_madt) {
    const uint8_t *entries = xsdt->data + ACPI_SDT_HDR_LEN;
    uint32_t count = (xsdt->len - ACPI_SDT_HDR_LEN) >> 3U;
    for (uint32_t i = 0U; i < count; ++i) {
        uint64_t ent_phys = read_le64(entries + ((size_t)i << 3U));
        if (FT_UNLIKELY(ent_phys == UINT64_C(0))) {
            continue;
        }
        AcpiSdtQuery q = {ent_phys, ACPI_MADT_HDR_LEN, ACPI_SIG_APIC};
        AcpiError err = map_checked_sdt(acpi, &q, out_madt);
        if (err != ACPI_ERR_NO_MADT) {
            return err;
        }
    }
    return ACPI_ERR_NO_MADT;
}

static inline AcpiError parse_lapic_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (FT_UNLIKELY(rec_len < 8U)) {
        return ACPI_ERR_TRUNCATED;
    }
    uint32_t flags = read_le32(rec + 4U);
    if ((flags & ACPI_LAPIC_ENABLED_OR_CAPABLE) == 0U) {
        return ACPI_OK;
    }
    if (FT_UNLIKELY(out->cpu_count >= ACPI_MAX_CPUS)) {
        return ACPI_ERR_CAPACITY;
    }
    out->cpus[out->cpu_count++] = (AcpiCpuInfo){rec[2], rec[3], flags};
    return ACPI_OK;
}

static inline AcpiError parse_ioapic_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (FT_UNLIKELY(rec_len < 12U)) {
        return ACPI_ERR_TRUNCATED;
    }
    if (FT_UNLIKELY(out->ioapic_count >= ACPI_MAX_IOAPICS)) {
        return ACPI_ERR_CAPACITY;
    }
    out->ioapics[out->ioapic_count++] =
        (AcpiIoApicInfo){rec[2], read_le32(rec + 4U), read_le32(rec + 8U)};
    return ACPI_OK;
}

static inline AcpiError parse_iso_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (FT_UNLIKELY(rec_len < 10U)) {
        return ACPI_ERR_TRUNCATED;
    }
    if (FT_UNLIKELY(out->iso_count >= ACPI_MAX_ISOS)) {
        return ACPI_ERR_CAPACITY;
    }
    out->isos[out->iso_count++] =
        (AcpiIsoInfo){rec[2], rec[3], read_le32(rec + 4U), read_le16(rec + 8U)};
    return ACPI_OK;
}

static inline AcpiError parse_nmi_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (FT_UNLIKELY(rec_len < 6U)) {
        return ACPI_ERR_TRUNCATED;
    }
    if (FT_UNLIKELY(out->nmi_count >= ACPI_MAX_NMIS)) {
        return ACPI_ERR_CAPACITY;
    }
    out->nmis[out->nmi_count++] = (AcpiNmiInfo){rec[2], read_le16(rec + 3U), rec[5]};
    return ACPI_OK;
}

static inline AcpiError parse_madt_record(const uint8_t *rec, uint8_t rec_type, uint8_t rec_len,
                                          AcpiMadtInfo *out) {
    switch (rec_type) {
    case ACPI_MADT_TYPE_LAPIC:
        return parse_lapic_rec(rec, rec_len, out);
    case ACPI_MADT_TYPE_IOAPIC:
        return parse_ioapic_rec(rec, rec_len, out);
    case ACPI_MADT_TYPE_ISO:
        return parse_iso_rec(rec, rec_len, out);
    case ACPI_MADT_TYPE_NMI:
        return parse_nmi_rec(rec, rec_len, out);
    case ACPI_MADT_TYPE_LAPIC_OVERRIDE:
        if (FT_UNLIKELY(rec_len < 12U)) {
            return ACPI_ERR_TRUNCATED;
        }
        out->lapic_phys = read_le64(rec + 4U);
        return ACPI_OK;
    default:
        return ACPI_OK;
    }
}

static AcpiError parse_madt_records(const AcpiTableView *madt, AcpiMadtInfo *out) {
    out->lapic_phys = (uint64_t)read_le32(madt->data + 36U);
    out->madt_flags = read_le32(madt->data + 40U);

    uint32_t off = ACPI_MADT_HDR_LEN;
    uint32_t total_len = madt->len;
    const uint8_t *base = madt->data;
    while (off < total_len) {
        uint32_t rem = total_len - off;
        if (FT_UNLIKELY(rem < 2U)) {
            return ACPI_ERR_TRUNCATED;
        }
        const uint8_t *rec = base + off;
        uint8_t rec_len = rec[1];
        if (FT_UNLIKELY(rec_len < 2U || rec_len > rem)) {
            return ACPI_ERR_TRUNCATED;
        }
        AcpiError err = parse_madt_record(rec, rec[0], rec_len, out);
        if (FT_UNLIKELY(err != ACPI_OK)) {
            return err;
        }
        off += rec_len;
    }
    return ACPI_OK;
}

AcpiError acpi_parse_madt(uint64_t rsdp_phys, AcpiPhysMapFn phys_map, void *ctx,
                          AcpiMadtInfo *out) {
    if (FT_LIKELY(out != NULL)) {
        reset_madt_info(out);
    }
    if (FT_UNLIKELY(rsdp_phys == UINT64_C(0) || phys_map == NULL || out == NULL)) {
        return ACPI_ERR_NULL;
    }
    AcpiCtx acpi = {.map = phys_map, .ctx = ctx};
    uint64_t xsdt_phys = UINT64_C(0);
    AcpiError err = parse_rsdp_xsdt(&acpi, rsdp_phys, &xsdt_phys);
    if (FT_UNLIKELY(err != ACPI_OK)) {
        return err;
    }
    AcpiTableView xsdt = {0};
    AcpiSdtQuery xsdt_q = {xsdt_phys, ACPI_SDT_HDR_LEN, ACPI_SIG_XSDT};
    err = map_checked_sdt(&acpi, &xsdt_q, &xsdt);
    if (FT_UNLIKELY(err != ACPI_OK)) {
        return err;
    }
    AcpiTableView madt = {0};
    err = find_madt_in_xsdt(&acpi, &xsdt, &madt);
    if (FT_UNLIKELY(err != ACPI_OK)) {
        return err;
    }
    return parse_madt_records(&madt, out);
}
