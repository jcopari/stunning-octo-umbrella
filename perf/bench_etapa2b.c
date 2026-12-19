#define _GNU_SOURCE

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "acpi_madt.h"

#define BENCH_RUNS 7
#define BENCH_RSDP_PHYS UINT64_C(0x1000)
#define BENCH_XSDT_PHYS UINT64_C(0x2000)
#define BENCH_MADT_PHYS UINT64_C(0x3000)
#define BENCH_MADT_CAP 1024U

typedef struct {
    uint8_t rsdp[36];
    uint8_t xsdt[44];
    uint8_t madt[BENCH_MADT_CAP];
    size_t madt_len;
} AcpiFixture;

typedef struct {
    uint32_t cpus;
    uint32_t ioapics;
    uint32_t isos;
    uint32_t nmis;
    bool override_lapic;
} AcpiTopo;

typedef struct {
    const char *name;
    size_t iters;
    const AcpiFixture *fix;
    uint32_t expected_cpus;
} BenchCase2B;

static volatile uint64_t g_sink;
static AcpiFixture g_fix_4;
static AcpiFixture g_fix_16;
static AcpiFixture g_fix_64;
static AcpiMadtInfo g_info;

static void write_le16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)(v & 0xFFU);
    p[1] = (uint8_t)((v >> 8U) & 0xFFU);
}

static void write_le32(uint8_t *p, uint32_t v) {
    for (size_t i = 0U; i < 4U; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xFFU);
    }
}

static void write_le64(uint8_t *p, uint64_t v) {
    for (size_t i = 0U; i < 8U; ++i) {
        p[i] = (uint8_t)((v >> (i * 8U)) & 0xFFU);
    }
}

static void fill_checksum(uint8_t *tbl, size_t len, size_t off) {
    tbl[off] = 0U;
    uint8_t sum = 0U;
    for (size_t i = 0U; i < len; ++i) {
        sum = (uint8_t)(sum + tbl[i]);
    }
    tbl[off] = (uint8_t)(0U - sum);
}

static size_t append_lapics(uint8_t *buf, size_t off, uint32_t count) {
    for (uint32_t i = 0U; i < count; ++i) {
        buf[off] = 0U;
        buf[off + 1U] = 8U;
        buf[off + 2U] = (uint8_t)i;
        buf[off + 3U] = (uint8_t)i;
        write_le32(buf + off + 4U, 1U);
        off += 8U;
    }
    return off;
}

static size_t append_ioapics(uint8_t *buf, size_t off, uint32_t count) {
    for (uint32_t i = 0U; i < count; ++i) {
        buf[off] = 1U;
        buf[off + 1U] = 12U;
        buf[off + 2U] = (uint8_t)i;
        write_le32(buf + off + 4U, UINT32_C(0xFEC00000) + (i * UINT32_C(0x1000)));
        write_le32(buf + off + 8U, i * 24U);
        off += 12U;
    }
    return off;
}

static size_t append_isos(uint8_t *buf, size_t off, uint32_t count) {
    for (uint32_t i = 0U; i < count; ++i) {
        buf[off] = 2U;
        buf[off + 1U] = 10U;
        buf[off + 2U] = 0U;
        buf[off + 3U] = (uint8_t)i;
        write_le32(buf + off + 4U, (i == 0U) ? 2U : i);
        write_le16(buf + off + 8U, 0U);
        off += 10U;
    }
    return off;
}

static size_t append_nmis_and_override(uint8_t *buf, size_t off, const AcpiTopo *t) {
    for (uint32_t i = 0U; i < t->nmis; ++i) {
        buf[off] = 4U;
        buf[off + 1U] = 6U;
        buf[off + 2U] = (uint8_t)((i == 0U) ? 0xFFU : i);
        write_le16(buf + off + 3U, 0x0005U);
        buf[off + 5U] = 1U;
        off += 6U;
    }
    if (t->override_lapic) {
        buf[off] = 5U;
        buf[off + 1U] = 12U;
        write_le64(buf + off + 4U, UINT64_C(0x00000001FEE00000));
        off += 12U;
    }
    return off;
}

static void build_fixture(AcpiFixture *fix, const AcpiTopo *t) {
    (void)memset(fix, 0, sizeof(*fix));
    (void)memcpy(fix->madt, "APIC", 4U);
    write_le32(fix->madt + 36U, UINT32_C(0xFEE00000));
    write_le32(fix->madt + 40U, 1U);
    size_t off = append_lapics(fix->madt, 44U, t->cpus);
    off = append_ioapics(fix->madt, off, t->ioapics);
    off = append_isos(fix->madt, off, t->isos);
    off = append_nmis_and_override(fix->madt, off, t);
    if (off > sizeof(fix->madt)) {
        fprintf(stderr, "MADT fixture overflow: %zu\n", off);
        exit(1);
    }
    fix->madt_len = off;
    write_le32(fix->madt + 4U, (uint32_t)off);
    fill_checksum(fix->madt, off, 9U);

    (void)memcpy(fix->xsdt, "XSDT", 4U);
    write_le32(fix->xsdt + 4U, (uint32_t)sizeof(fix->xsdt));
    write_le64(fix->xsdt + 36U, BENCH_MADT_PHYS);
    fill_checksum(fix->xsdt, sizeof(fix->xsdt), 9U);

    (void)memcpy(fix->rsdp, "RSD PTR ", 8U);
    fix->rsdp[15] = 2U;
    write_le32(fix->rsdp + 20U, (uint32_t)sizeof(fix->rsdp));
    write_le64(fix->rsdp + 24U, BENCH_XSDT_PHYS);
    fill_checksum(fix->rsdp, 20U, 8U);
    fill_checksum(fix->rsdp, sizeof(fix->rsdp), 32U);
}

static const void *bench_phys_map(void *ctx, uint64_t phys, size_t len) {
    const AcpiFixture *fix = (const AcpiFixture *)ctx;
    if (phys == BENCH_RSDP_PHYS && len <= sizeof(fix->rsdp)) {
        return fix->rsdp;
    }
    if (phys == BENCH_XSDT_PHYS && len <= sizeof(fix->xsdt)) {
        return fix->xsdt;
    }
    if (phys == BENCH_MADT_PHYS && len <= fix->madt_len) {
        return fix->madt;
    }
    return NULL;
}

static uint64_t now_ns(void) {
    struct timespec ts;
    (void)clock_gettime(CLOCK_MONOTONIC_RAW, &ts);
    return ((uint64_t)ts.tv_sec * 1000000000ULL) + (uint64_t)ts.tv_nsec;
}

static int cmp_double(const void *a, const void *b) {
    double da = *(const double *)a;
    double db = *(const double *)b;
    return (da > db) - (da < db);
}

static void run_parse_iters(const BenchCase2B *bc, size_t iters) {
    uint64_t acc = 0U;
    for (size_t i = 0U; i < iters; ++i) {
        AcpiError err = acpi_parse_madt(BENCH_RSDP_PHYS, bench_phys_map, (void *)bc->fix, &g_info);
        if (err != ACPI_OK || g_info.cpu_count != bc->expected_cpus) {
            fprintf(stderr, "%s failed: err=%d cpus=%u\n", bc->name, (int)err, g_info.cpu_count);
            exit(1);
        }
        acc += g_info.lapic_phys + g_info.cpu_count + g_info.ioapic_count;
    }
    g_sink = acc;
}

static void run_case(const BenchCase2B *bc, int quick) {
    size_t iters = quick ? (bc->iters / 10U) : bc->iters;
    if (iters < 1U) {
        iters = 1U;
    }
    run_parse_iters(bc, quick ? 1U : (iters / 4U + 1U));
    double samples[BENCH_RUNS];
    for (int r = 0; r < BENCH_RUNS; ++r) {
        uint64_t t0 = now_ns();
        run_parse_iters(bc, iters);
        uint64_t t1 = now_ns();
        samples[r] = (double)(t1 - t0) / (double)iters;
    }
    qsort(samples, BENCH_RUNS, sizeof(double), cmp_double);
    printf("BENCH %s median_ns=%.3f gib_s=0.0000\n", bc->name, samples[BENCH_RUNS / 2]);
}

int main(int argc, char **argv) {
    int quick = (argc > 1 && strcmp(argv[1], "--quick") == 0);
    static const AcpiTopo t4 = {4U, 1U, 4U, 1U, false};
    static const AcpiTopo t16 = {16U, 2U, 8U, 2U, true};
    static const AcpiTopo t64 = {64U, 4U, 16U, 4U, true};
    build_fixture(&g_fix_4, &t4);
    build_fixture(&g_fix_16, &t16);
    build_fixture(&g_fix_64, &t64);

    static const BenchCase2B cases[] = {
        {"acpi_parse_madt_4cpu", 200000U, &g_fix_4, 4U},
        {"acpi_parse_madt_16cpu", 100000U, &g_fix_16, 16U},
        {"acpi_parse_madt_64cpu", 50000U, &g_fix_64, 64U},
    };
    for (size_t i = 0U; i < sizeof(cases) / sizeof(cases[0]); ++i) {
        run_case(&cases[i], quick);
    }
    return 0;
}
