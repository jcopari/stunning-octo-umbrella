#include "acpi_madt.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ACPI_RSDP_V1_LEN 20U
#define ACPI_RSDP_V2_LEN 36U
#define ACPI_SDT_HDR_LEN 36U
#define ACPI_MADT_HDR_LEN 44U
#define ACPI_LAPIC_ENABLED_OR_CAPABLE 0x03U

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

static uint16_t read_le16(const uint8_t *p) {
    return (uint16_t)((uint16_t)p[0] | (uint16_t)((uint16_t)p[1] << 8U));
}

static uint32_t read_le32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8U) | ((uint32_t)p[2] << 16U) |
           ((uint32_t)p[3] << 24U);
}

static uint64_t read_le64(const uint8_t *p) {
    uint64_t lo = (uint64_t)read_le32(p);
    uint64_t hi = (uint64_t)read_le32(p + 4U);
    return lo | (hi << 32U);
}

static bool sig_matches(const uint8_t *p, const char *sig, size_t len) {
    for (size_t i = 0U; i < len; ++i) {
        if (p[i] != (uint8_t)sig[i]) {
            return false;
        }
    }
    return true;
}

bool acpi_checksum_valid(const uint8_t *data, size_t len) {
    if (data == NULL || len == 0U) {
        return false;
    }
    uint8_t sum = 0U;
    for (size_t i = 0U; i < len; ++i) {
        sum = (uint8_t)(sum + data[i]);
    }
    return sum == 0U;
}

static AcpiError validate_rsdp_v1(const AcpiCtx *acpi, uint64_t rsdp_phys) {
    const uint8_t *rsdp = (const uint8_t *)acpi->map(acpi->ctx, rsdp_phys, ACPI_RSDP_V1_LEN);
    if (rsdp == NULL) {
        return ACPI_ERR_TRUNCATED;
    }
    if (!sig_matches(rsdp, "RSD PTR ", 8U)) {
        return ACPI_ERR_BAD_SIG;
    }
    if (rsdp[15] < 2U) {
        return ACPI_ERR_UNSUPPORTED_REV;
    }
    return acpi_checksum_valid(rsdp, ACPI_RSDP_V1_LEN) ? ACPI_OK : ACPI_ERR_BAD_CHECKSUM;
}

static AcpiError parse_rsdp_xsdt(const AcpiCtx *acpi, uint64_t rsdp_phys, uint64_t *out_xsdt) {
    AcpiError err = validate_rsdp_v1(acpi, rsdp_phys);
    if (err != ACPI_OK) {
        return err;
    }
    const uint8_t *rsdp36 = (const uint8_t *)acpi->map(acpi->ctx, rsdp_phys, ACPI_RSDP_V2_LEN);
    if (rsdp36 == NULL) {
        return ACPI_ERR_TRUNCATED;
    }
    uint32_t rsdp_len = read_le32(rsdp36 + 20U);
    if (rsdp_len < ACPI_RSDP_V2_LEN) {
        return ACPI_ERR_TRUNCATED;
    }
    const uint8_t *rsdp_full = (const uint8_t *)acpi->map(acpi->ctx, rsdp_phys, rsdp_len);
    if (rsdp_full == NULL) {
        return ACPI_ERR_TRUNCATED;
    }
    if (!acpi_checksum_valid(rsdp_full, rsdp_len)) {
        return ACPI_ERR_BAD_CHECKSUM;
    }
    *out_xsdt = read_le64(rsdp_full + 24U);
    return (*out_xsdt == UINT64_C(0)) ? ACPI_ERR_TRUNCATED : ACPI_OK;
}

static AcpiError map_xsdt_table(const AcpiCtx *acpi, uint64_t xsdt_phys, AcpiTableView *out_tbl) {
    const uint8_t *hdr = (const uint8_t *)acpi->map(acpi->ctx, xsdt_phys, ACPI_SDT_HDR_LEN);
    if (hdr == NULL) {
        return ACPI_ERR_TRUNCATED;
    }
    if (!sig_matches(hdr, "XSDT", 4U)) {
        return ACPI_ERR_BAD_SIG;
    }
    uint32_t len = read_le32(hdr + 4U);
    if (len < ACPI_SDT_HDR_LEN || ((len - ACPI_SDT_HDR_LEN) % 8U) != 0U) {
        return ACPI_ERR_TRUNCATED;
    }
    const uint8_t *tbl = (const uint8_t *)acpi->map(acpi->ctx, xsdt_phys, len);
    if (tbl == NULL) {
        return ACPI_ERR_TRUNCATED;
    }
    if (!acpi_checksum_valid(tbl, len)) {
        return ACPI_ERR_BAD_CHECKSUM;
    }
    out_tbl->data = tbl;
    out_tbl->len = len;
    return ACPI_OK;
}

static AcpiError map_madt_candidate(const AcpiCtx *acpi, uint64_t ent_phys,
                                    AcpiTableView *out_madt) {
    const uint8_t *hdr = (const uint8_t *)acpi->map(acpi->ctx, ent_phys, ACPI_SDT_HDR_LEN);
    if (hdr == NULL) {
        return ACPI_ERR_TRUNCATED;
    }
    if (!sig_matches(hdr, "APIC", 4U)) {
        return ACPI_ERR_NO_MADT;
    }
    uint32_t madt_len = read_le32(hdr + 4U);
    if (madt_len < ACPI_MADT_HDR_LEN) {
        return ACPI_ERR_TRUNCATED;
    }
    const uint8_t *madt = (const uint8_t *)acpi->map(acpi->ctx, ent_phys, madt_len);
    if (madt == NULL) {
        return ACPI_ERR_TRUNCATED;
    }
    if (!sig_matches(madt, "APIC", 4U)) {
        return ACPI_ERR_BAD_SIG;
    }
    if (!acpi_checksum_valid(madt, madt_len)) {
        return ACPI_ERR_BAD_CHECKSUM;
    }
    out_madt->data = madt;
    out_madt->len = madt_len;
    return ACPI_OK;
}

static AcpiError find_madt_in_xsdt(const AcpiCtx *acpi, const AcpiTableView *xsdt,
                                   AcpiTableView *out_madt) {
    uint32_t count = (xsdt->len - ACPI_SDT_HDR_LEN) / 8U;
    for (uint32_t i = 0U; i < count; ++i) {
        uint64_t ent_phys = read_le64(xsdt->data + ACPI_SDT_HDR_LEN + ((size_t)i * 8U));
        if (ent_phys == UINT64_C(0)) {
            continue;
        }
        AcpiError err = map_madt_candidate(acpi, ent_phys, out_madt);
        if (err != ACPI_ERR_NO_MADT) {
            return err;
        }
    }
    return ACPI_ERR_NO_MADT;
}

static AcpiError parse_lapic_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (rec_len < 8U) {
        return ACPI_ERR_TRUNCATED;
    }
    uint32_t flags = read_le32(rec + 4U);
    if ((flags & ACPI_LAPIC_ENABLED_OR_CAPABLE) == 0U) {
        return ACPI_OK;
    }
    if (out->cpu_count >= ACPI_MAX_CPUS) {
        return ACPI_ERR_CAPACITY;
    }
    out->cpus[out->cpu_count++] = (AcpiCpuInfo){rec[2], rec[3], flags};
    return ACPI_OK;
}

static AcpiError parse_ioapic_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (rec_len < 12U) {
        return ACPI_ERR_TRUNCATED;
    }
    if (out->ioapic_count >= ACPI_MAX_IOAPICS) {
        return ACPI_ERR_CAPACITY;
    }
    out->ioapics[out->ioapic_count++] =
        (AcpiIoApicInfo){rec[2], read_le32(rec + 4U), read_le32(rec + 8U)};
    return ACPI_OK;
}

static AcpiError parse_iso_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (rec_len < 10U) {
        return ACPI_ERR_TRUNCATED;
    }
    if (out->iso_count >= ACPI_MAX_ISOS) {
        return ACPI_ERR_CAPACITY;
    }
    out->isos[out->iso_count++] =
        (AcpiIsoInfo){rec[2], rec[3], read_le32(rec + 4U), read_le16(rec + 8U)};
    return ACPI_OK;
}

static AcpiError parse_nmi_rec(const uint8_t *rec, uint8_t rec_len, AcpiMadtInfo *out) {
    if (rec_len < 6U) {
        return ACPI_ERR_TRUNCATED;
    }
    if (out->nmi_count >= ACPI_MAX_NMIS) {
        return ACPI_ERR_CAPACITY;
    }
    out->nmis[out->nmi_count++] = (AcpiNmiInfo){rec[2], read_le16(rec + 3U), rec[5]};
    return ACPI_OK;
}

static AcpiError parse_madt_record(const uint8_t *rec, uint8_t rec_type, uint8_t rec_len,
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
        if (rec_len < 12U) {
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
    while (off < madt->len) {
        uint32_t rem = madt->len - off;
        if (rem < 2U) {
            return ACPI_ERR_TRUNCATED;
        }
        uint8_t rec_type = madt->data[off];
        uint8_t rec_len = madt->data[off + 1U];
        if (rec_len < 2U || rec_len > rem) {
            return ACPI_ERR_TRUNCATED;
        }
        AcpiError err = parse_madt_record(madt->data + off, rec_type, rec_len, out);
        if (err != ACPI_OK) {
            return err;
        }
        off += rec_len;
    }
    return ACPI_OK;
}

AcpiError acpi_parse_madt(uint64_t rsdp_phys, AcpiPhysMapFn phys_map, void *ctx,
                          AcpiMadtInfo *out) {
    if (out != NULL) {
        *out = (AcpiMadtInfo){0};
    }
    if (rsdp_phys == UINT64_C(0) || phys_map == NULL || out == NULL) {
        return ACPI_ERR_NULL;
    }
    AcpiCtx acpi = {.map = phys_map, .ctx = ctx};
    uint64_t xsdt_phys = UINT64_C(0);
    AcpiError err = parse_rsdp_xsdt(&acpi, rsdp_phys, &xsdt_phys);
    if (err != ACPI_OK) {
        return err;
    }
    AcpiTableView xsdt = {0};
    err = map_xsdt_table(&acpi, xsdt_phys, &xsdt);
    if (err != ACPI_OK) {
        return err;
    }
    AcpiTableView madt = {0};
    err = find_madt_in_xsdt(&acpi, &xsdt, &madt);
    if (err != ACPI_OK) {
        return err;
    }
    return parse_madt_records(&madt, out);
}
