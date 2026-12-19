#ifndef FT_KERNEL_ACPI_MADT_H
#define FT_KERNEL_ACPI_MADT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ACPI_MAX_CPUS 64U
#define ACPI_MAX_IOAPICS 8U
#define ACPI_MAX_ISOS 24U
#define ACPI_MAX_NMIS 16U

typedef enum AcpiError {
    ACPI_OK = 0,
    ACPI_ERR_NULL = 1,
    ACPI_ERR_BAD_SIG = 2,
    ACPI_ERR_BAD_CHECKSUM = 3,
    ACPI_ERR_UNSUPPORTED_REV = 4,
    ACPI_ERR_TRUNCATED = 5,
    ACPI_ERR_NO_MADT = 6,
    ACPI_ERR_CAPACITY = 7,
} AcpiError;

typedef const void *(*AcpiPhysMapFn)(void *ctx, uint64_t phys, size_t len);

typedef struct AcpiCpuInfo {
    uint8_t acpi_processor_id;
    uint8_t apic_id;
    uint32_t flags;
} AcpiCpuInfo;

typedef struct AcpiIoApicInfo {
    uint8_t ioapic_id;
    uint32_t mmio_phys;
    uint32_t gsi_base;
} AcpiIoApicInfo;

typedef struct AcpiIsoInfo {
    uint8_t bus;
    uint8_t irq_source;
    uint32_t gsi;
    uint16_t flags;
} AcpiIsoInfo;

typedef struct AcpiNmiInfo {
    uint8_t acpi_processor_uid;
    uint16_t flags;
    uint8_t lint;
} AcpiNmiInfo;

typedef struct AcpiMadtInfo {
    uint64_t lapic_phys;
    uint32_t madt_flags;
    uint32_t cpu_count;
    AcpiCpuInfo cpus[ACPI_MAX_CPUS];
    uint32_t ioapic_count;
    AcpiIoApicInfo ioapics[ACPI_MAX_IOAPICS];
    uint32_t iso_count;
    AcpiIsoInfo isos[ACPI_MAX_ISOS];
    uint32_t nmi_count;
    AcpiNmiInfo nmis[ACPI_MAX_NMIS];
} AcpiMadtInfo;

bool acpi_checksum_valid(const uint8_t *data, size_t len);
AcpiError acpi_parse_madt(uint64_t rsdp_phys, AcpiPhysMapFn phys_map, void *ctx, AcpiMadtInfo *out);

#endif /* FT_KERNEL_ACPI_MADT_H */
