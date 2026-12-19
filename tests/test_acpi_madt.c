#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "acpi_madt.h"

#define RSDP_PHYS UINT64_C(0x000F0000)
#define XSDT_PHYS UINT64_C(0x00100000)
#define FACP_PHYS UINT64_C(0x00101000)
#define MADT_PHYS UINT64_C(0x00102000)
#define LAPIC32_PHYS UINT32_C(0xFEE00000)
#define LAPIC64_PHYS UINT64_C(0x00000001FEE01000)
#define IOAPIC_PHYS UINT32_C(0xFEC00000)

#define CHECK(c)                                                                                   \
    do {                                                                                           \
        if (!(c)) {                                                                                \
            (void)fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c);                     \
            exit(1);                                                                               \
        }                                                                                          \
    } while (0)

typedef struct {
    uint64_t base;
    const uint8_t *data;
    size_t len;
} PhysRegion;
typedef struct {
    _Alignas(8) uint8_t rsdp[64], xsdt[64], facp[40], madt[1024];
    struct {
        PhysRegion r[4];
        size_t n;
    } mem;
} Fixture;
typedef struct {
    uint8_t type, id;
    uint32_t arg;
} Rec;

static Fixture g_f;
static AcpiMadtInfo g_info;

static const void *fake_map(void *ctx, uint64_t phys, size_t len) {
    const Fixture *f = (const Fixture *)ctx;
    for (size_t i = 0; f != NULL && i < f->mem.n; ++i) {
        const PhysRegion *p = &f->mem.r[i];
        if (phys >= p->base && (phys - p->base) <= p->len && len <= p->len - (phys - p->base)) {
            return p->data + (phys - p->base);
        }
    }
    return NULL;
}

static AcpiError parse_g(void) {
    return acpi_parse_madt(RSDP_PHYS, fake_map, &g_f, &g_info);
}

static void put_le(uint8_t *b, size_t off, uint64_t v, size_t n) {
    for (size_t i = 0; i < n; ++i) {
        b[off + i] = (uint8_t)((v >> (i * 8U)) & 0xFFU);
    }
}

static void fill_csum(uint8_t *b, size_t len, size_t pos) {
    uint8_t s = 0;
    b[pos] = 0;
    for (size_t i = 0; i < len; ++i) {
        s = (uint8_t)(s + b[i]);
    }
    b[pos] = (uint8_t)(0U - s);
}

static void init_rsdp(uint8_t *b, uint32_t len, uint8_t rev, uint64_t xsdt) {
    (void)memset(b, 0, 64U);
    (void)memcpy(b, "RSD PTR ", 8U);
    b[15] = rev;
    if (rev >= 2U) {
        put_le(b, 20U, len, 4U);
        put_le(b, 24U, xsdt, 8U);
    }
    fill_csum(b, 20U, 8U);
    if (rev >= 2U && len >= 33U) {
        fill_csum(b, len, 32U);
    }
}

static void init_sdt(uint8_t *b, const char sig[4], uint32_t len) {
    (void)memcpy(b, sig, 4U);
    put_le(b, 4U, len, 4U);
    b[8] = 1U;
    fill_csum(b, len, 9U);
}

static void init_xsdt(uint8_t *b, const uint64_t *ptrs, size_t n) {
    (void)memset(b, 0, 64U);
    for (size_t i = 0; i < n; ++i) {
        put_le(b, 36U + i * 8U, ptrs[i], 8U);
    }
    init_sdt(b, "XSDT", (uint32_t)(36U + n * 8U));
}

static size_t put_rec(uint8_t *m, size_t o, Rec s) {
    static const uint8_t lens[5] = {8U, 12U, 10U, 0U, 6U};
    uint8_t *p = m + o;
    p[0] = s.type;
    p[1] = lens[s.type];
    if (s.type == 4U) {
        p[2] = s.id;
        put_le(p, 3U, 0x000DU, 2U);
        p[5] = (uint8_t)s.arg;
        return o + 6U;
    }
    p[2] = (s.type == 0U) ? (uint8_t)(s.id + 10U) : ((s.type == 2U) ? 0U : s.id);
    p[3] = (s.type == 0U || s.type == 2U) ? s.id : 0U;
    put_le(p, 4U, s.arg, 4U);
    if (s.type == 1U || s.type == 2U) {
        put_le(p, 8U, (s.type == 1U) ? (uint32_t)s.id * 16U : 0x0005U, (s.type == 1U) ? 4U : 2U);
    }
    return o + p[1];
}

static void setup_sample(uint32_t madt_len) {
    const uint64_t ptrs[2] = {FACP_PHYS, MADT_PHYS};
    (void)memset(g_f.facp, 0, sizeof(g_f.facp));
    init_sdt(g_f.facp, "FACP", 36U);
    init_xsdt(g_f.xsdt, ptrs, 2U);
    init_rsdp(g_f.rsdp, 36U, 2U, XSDT_PHYS);
    g_f.mem.n = 4U;
    g_f.mem.r[0] = (PhysRegion){RSDP_PHYS, g_f.rsdp, 36U};
    g_f.mem.r[1] = (PhysRegion){XSDT_PHYS, g_f.xsdt, 52U};
    g_f.mem.r[2] = (PhysRegion){FACP_PHYS, g_f.facp, 36U};
    g_f.mem.r[3] = (PhysRegion){MADT_PHYS, g_f.madt, madt_len};
}

static AcpiError run_madt(uint32_t len) {
    init_sdt(g_f.madt, "APIC", len);
    setup_sample(len);
    return parse_g();
}

static uint32_t build_madt(bool with_ovr) {
    const Rec recs[10] = {{0U, 1U, 1U}, {0U, 2U, 1U},   {0U, 3U, 1U},          {0U, 4U, 1U},
                          {0U, 5U, 0U}, {0U, 6U, 2U},   {1U, 2U, IOAPIC_PHYS}, {2U, 0U, 2U},
                          {2U, 9U, 9U}, {4U, 0xFFU, 1U}};
    size_t o = 44U;
    (void)memset(g_f.madt, 0, sizeof(g_f.madt));
    put_le(g_f.madt, 36U, LAPIC32_PHYS, 4U);
    put_le(g_f.madt, 40U, 1U, 4U);
    for (size_t i = 0; i < 10U; ++i) {
        o = put_rec(g_f.madt, o, recs[i]);
    }
    if (with_ovr) {
        put_le(g_f.madt, o, 0x0C05U, 2U); /* type 5, len 12 */
        put_le(g_f.madt, o + 4U, LAPIC64_PHYS, 8U);
        o += 12U;
    }
    put_le(g_f.madt, o, 0x0809U, 2U); /* type 9 (unknown), len 8 */
    o += 8U;
    init_sdt(g_f.madt, "APIC", (uint32_t)o);
    return (uint32_t)o;
}

static void verify_sample(uint64_t lapic) {
    const uint8_t apics[5] = {1U, 2U, 3U, 4U, 6U};
    const uint32_t fl[5] = {1U, 1U, 1U, 1U, 2U};
    CHECK(g_info.lapic_phys == lapic && g_info.madt_flags == 1U && g_info.cpu_count == 5U);
    for (size_t i = 0; i < 5U; ++i) {
        CHECK(g_info.cpus[i].apic_id == apics[i] && g_info.cpus[i].flags == fl[i]);
        CHECK(g_info.cpus[i].acpi_processor_id == (uint8_t)(apics[i] + 10U));
    }
    CHECK(g_info.ioapic_count == 1U && g_info.ioapics[0].ioapic_id == 2U);
    CHECK(g_info.ioapics[0].mmio_phys == IOAPIC_PHYS && g_info.ioapics[0].gsi_base == 32U);
    CHECK(g_info.iso_count == 2U && g_info.isos[0].irq_source == 0U && g_info.isos[0].gsi == 2U);
    CHECK(g_info.isos[1].irq_source == 9U && g_info.isos[1].gsi == 9U);
    CHECK(g_info.isos[0].bus == 0U && g_info.isos[0].flags == 0x0005U);
    CHECK(g_info.nmi_count == 1U && g_info.nmis[0].acpi_processor_uid == 0xFFU);
    CHECK(g_info.nmis[0].flags == 0x000DU && g_info.nmis[0].lint == 1U);
}

static void test_checksum_and_valid(void) {
    uint8_t b[3] = {0x01U, 0x02U, 0xFDU};
    CHECK(!acpi_checksum_valid(NULL, 10U) && !acpi_checksum_valid(b, 0U));
    CHECK(!acpi_checksum_valid(NULL, 0U) && acpi_checksum_valid(b, sizeof(b)));
    b[1] ^= 0x01U;
    CHECK(!acpi_checksum_valid(b, sizeof(b)));
    setup_sample(build_madt(false));
    CHECK((((uintptr_t)g_f.xsdt + 36U) % 8U) == 4U);
    (void)memset(&g_info, 0xA5, sizeof(g_info));
    CHECK(parse_g() == ACPI_OK);
    verify_sample(LAPIC32_PHYS);
    setup_sample(build_madt(true));
    (void)memset(&g_info, 0xA5, sizeof(g_info));
    CHECK(parse_g() == ACPI_OK);
    verify_sample(LAPIC64_PHYS);
}

static void test_null_and_sig(void) {
    uint32_t ml = build_madt(false);
    uint8_t *tbls[3] = {g_f.rsdp, g_f.xsdt, g_f.madt};
    uint32_t lens[3] = {36U, 52U, ml};
    setup_sample(ml);
    CHECK(acpi_parse_madt(0U, fake_map, &g_f, &g_info) == ACPI_ERR_NULL);
    CHECK(acpi_parse_madt(RSDP_PHYS, NULL, &g_f, &g_info) == ACPI_ERR_NULL);
    CHECK(acpi_parse_madt(RSDP_PHYS, fake_map, &g_f, NULL) == ACPI_ERR_NULL);
    for (size_t i = 0; i < 3U; ++i) {
        setup_sample(ml);
        tbls[i][0] = 'Z';
        if (i == 0U) {
            fill_csum(tbls[i], 20U, 8U);
        }
        fill_csum(tbls[i], lens[i], (i == 0U) ? 32U : 9U);
        CHECK(parse_g() == ((i == 2U) ? ACPI_ERR_NO_MADT : ACPI_ERR_BAD_SIG));
    }
}

static void test_csum_and_rev(void) {
    uint32_t ml = build_madt(false);
    setup_sample(ml);
    g_f.rsdp[10] = (uint8_t)(g_f.rsdp[10] + 1U);
    g_f.rsdp[32] = (uint8_t)(g_f.rsdp[32] - 1U);
    CHECK(!acpi_checksum_valid(g_f.rsdp, 20U) && acpi_checksum_valid(g_f.rsdp, 36U));
    CHECK(parse_g() == ACPI_ERR_BAD_CHECKSUM);
    setup_sample(ml);
    g_f.rsdp[32] ^= 1U;
    CHECK(acpi_checksum_valid(g_f.rsdp, 20U) && !acpi_checksum_valid(g_f.rsdp, 36U));
    CHECK(parse_g() == ACPI_ERR_BAD_CHECKSUM);
    setup_sample(ml);
    g_f.xsdt[36] ^= 1U;
    CHECK(parse_g() == ACPI_ERR_BAD_CHECKSUM);
    setup_sample(ml);
    g_f.madt[40] ^= 1U;
    CHECK(parse_g() == ACPI_ERR_BAD_CHECKSUM);
    for (uint8_t rev = 0; rev < 2U; ++rev) {
        init_rsdp(g_f.rsdp, 20U, rev, 0U);
        g_f.mem.r[0] = (PhysRegion){RSDP_PHYS, g_f.rsdp, 20U};
        CHECK(parse_g() == ACPI_ERR_UNSUPPORTED_REV);
    }
}

static void test_hdr_and_rec_trunc(void) {
    const uint8_t cases[][2] = {{0U, 0U},  {0U, 1U}, {0U, 10U}, {0U, 255U}, {0U, 7U},
                                {1U, 11U}, {2U, 9U}, {4U, 5U},  {5U, 11U}};
    static const uint32_t bad_rsdp[2] = {20U, 35U}, bad_xsdt[2] = {35U, 40U};
    uint32_t ml = build_madt(false);
    setup_sample(ml);
    CHECK(acpi_parse_madt(RSDP_PHYS, fake_map, NULL, &g_info) == ACPI_ERR_TRUNCATED);
    for (size_t i = 0; i < 2U; ++i) {
        init_rsdp(g_f.rsdp, bad_rsdp[i], 2U, XSDT_PHYS);
        CHECK(parse_g() == ACPI_ERR_TRUNCATED);
    }
    setup_sample(ml);
    g_f.mem.n = 1U;
    CHECK(parse_g() == ACPI_ERR_TRUNCATED);
    setup_sample(ml);
    for (size_t i = 0; i < 2U; ++i) {
        init_sdt(g_f.xsdt, "XSDT", bad_xsdt[i]);
        CHECK(parse_g() == ACPI_ERR_TRUNCATED);
    }
    CHECK(run_madt(43U) == ACPI_ERR_TRUNCATED);
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        uint32_t l = (cases[i][1] == 10U || cases[i][1] == 255U) ? 52U : 56U;
        (void)memset(g_f.madt, 0, sizeof(g_f.madt));
        g_f.madt[44] = cases[i][0];
        g_f.madt[45] = cases[i][1];
        CHECK(run_madt(l) == ACPI_ERR_TRUNCATED);
    }
}

static void test_no_madt_and_cap(void) {
    const uint64_t facp[1] = {FACP_PHYS};
    const Rec specs[4] = {{0U, 0U, 1U}, {1U, 0U, IOAPIC_PHYS}, {2U, 0U, 1U}, {4U, 0U, 1U}};
    const uint32_t lim[4] = {ACPI_MAX_CPUS, ACPI_MAX_IOAPICS, ACPI_MAX_ISOS, ACPI_MAX_NMIS};
    setup_sample(build_madt(false));
    init_xsdt(g_f.xsdt, NULL, 0U);
    CHECK(parse_g() == ACPI_ERR_NO_MADT);
    init_xsdt(g_f.xsdt, facp, 1U);
    CHECK(parse_g() == ACPI_ERR_NO_MADT);
    for (size_t k = 0; k < 4U; ++k) {
        size_t o = 44U;
        (void)memset(g_f.madt, 0, sizeof(g_f.madt));
        for (uint32_t i = 0; i <= lim[k]; ++i) {
            o = put_rec(g_f.madt, o, (Rec){specs[k].type, (uint8_t)i, specs[k].arg});
        }
        CHECK(run_madt((uint32_t)o) == ACPI_ERR_CAPACITY);
    }
}

int main(void) {
    test_checksum_and_valid();
    test_null_and_sig();
    test_csum_and_rev();
    test_hdr_and_rec_trunc();
    test_no_madt_and_cap();
    (void)printf("PASS [AC-2B.01]: test_acpi_madt\n");
    return 0;
}
