#include "arch_halt.h"
#include "arch_init.h"
#include "memory_map.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define MMU_PAGE_SIZE UINT64_C(0x1000)
#define MMU_PAGE_MASK (MMU_PAGE_SIZE - UINT64_C(1))
#define MMU_PT_INDEX_MASK UINT64_C(0x1FF)

#define MMU_PTE_PRESENT (UINT64_C(1) << 0U)
#define MMU_PTE_RW (UINT64_C(1) << 1U)
#define MMU_PTE_PWT (UINT64_C(1) << 3U)
#define MMU_PTE_PCD (UINT64_C(1) << 4U)
#define MMU_PTE_PS (UINT64_C(1) << 7U)
#define MMU_PTE_NX (UINT64_C(1) << 63U)
#define MMU_PTE_ADDR_MASK UINT64_C(0x000FFFFFFFFFF000)
#define MMU_MAX_PHYS_ADDR UINT64_C(0x000FFFFFFFFFFFFF)
#define MMU_PTE_2M_MASK UINT64_C(0x000FFFFFFFE00000)
#define MMU_PTE_1G_MASK UINT64_C(0x000FFFFFC0000000)
#define MMU_OFF_2M_MASK UINT64_C(0x001FFFFF)
#define MMU_OFF_1G_MASK UINT64_C(0x3FFFFFFF)

#define MMU_MMIO_BASE UINT64_C(0xFFFFA00000000000)
#define MMU_MMIO_SLOTS 256U
#define MMU_ACPI_BASE UINT64_C(0xFFFFA00000100000)
#define MMU_ACPI_SLOTS 64U
#define MMU_PT_POOL_PAGES 16U

static uint64_t g_hhdm_offset = UINT64_C(0);
static uint8_t g_pt_pool[MMU_PT_POOL_PAGES][4096] __attribute__((aligned(4096)));
static uint32_t g_pt_pool_used = 0U;

static uint64_t g_mmio_phys[MMU_MMIO_SLOTS];
static uint32_t g_mmio_used = 0U;

static uint64_t g_acpi_phys[MMU_ACPI_SLOTS];
static uint32_t g_acpi_used = 0U;

static uint64_t *phys_to_table(uint64_t phys) {
    /* Invariante x86-64: tabelas de pagina estao mapeadas via HHDM em g_hhdm_offset + phys. */
    return (uint64_t *)(uintptr_t)(g_hhdm_offset + phys); // NOLINT(performance-no-int-to-ptr)
}

static void zero_page(uint8_t *page) {
    for (size_t i = 0U; i < 4096U; ++i) {
        page[i] = 0U;
    }
}

void arch_early_mmu_init(uint64_t hhdm_offset) {
    g_hhdm_offset = hhdm_offset;
    g_pt_pool_used = 0U;
    g_mmio_used = 0U;
    g_acpi_used = 0U;
}

uint64_t arch_early_mmu_hhdm_offset(void) {
    return g_hhdm_offset;
}

bool arch_early_mmu_virt_to_phys(uint64_t virt, uint64_t *out_phys) {
    if (g_hhdm_offset == UINT64_C(0) || out_phys == NULL) {
        return false;
    }
    static const uint8_t shifts[4] = {39U, 30U, 21U, 12U};
    uint64_t table_phys = arch_read_cr3() & MMU_PTE_ADDR_MASK;
    for (uint32_t lvl = 0U; lvl < 4U; ++lvl) {
        uint64_t idx = (virt >> shifts[lvl]) & MMU_PT_INDEX_MASK;
        uint64_t entry = phys_to_table(table_phys)[idx];
        if ((entry & MMU_PTE_PRESENT) == UINT64_C(0)) {
            return false;
        }
        if (lvl == 1U && (entry & MMU_PTE_PS) != UINT64_C(0)) {
            *out_phys = (entry & MMU_PTE_1G_MASK) | (virt & MMU_OFF_1G_MASK);
            return true;
        }
        if (lvl == 2U && (entry & MMU_PTE_PS) != UINT64_C(0)) {
            *out_phys = (entry & MMU_PTE_2M_MASK) | (virt & MMU_OFF_2M_MASK);
            return true;
        }
        table_phys = entry & MMU_PTE_ADDR_MASK;
    }
    *out_phys = table_phys | (virt & MMU_PAGE_MASK);
    return true;
}

static bool alloc_pt_page(uint64_t *out_phys) {
    if (g_pt_pool_used >= MMU_PT_POOL_PAGES) {
        return false;
    }
    uint8_t *page = g_pt_pool[g_pt_pool_used++];
    zero_page(page);
    /* Nao assume virt - KERNEL_IMAGE_BASE == phys; resolve pela PML4 ativa. */
    return arch_early_mmu_virt_to_phys((uint64_t)(uintptr_t)page, out_phys);
}

static uint64_t *step_or_alloc_table(uint64_t *parent, uint64_t idx) {
    uint64_t entry = parent[idx];
    if ((entry & MMU_PTE_PRESENT) == UINT64_C(0)) {
        uint64_t next_phys = UINT64_C(0);
        if (!alloc_pt_page(&next_phys)) {
            return NULL;
        }
        parent[idx] = (next_phys & MMU_PTE_ADDR_MASK) | MMU_PTE_PRESENT | MMU_PTE_RW;
        return phys_to_table(next_phys);
    }
    if ((entry & MMU_PTE_PS) != UINT64_C(0)) {
        return NULL;
    }
    return phys_to_table(entry & MMU_PTE_ADDR_MASK);
}

bool arch_early_mmu_map_4k(uint64_t virt, uint64_t phys, uint64_t flags) {
    if (g_hhdm_offset == UINT64_C(0) || !is_canonical_addr(virt) ||
        (virt & MMU_PAGE_MASK) != UINT64_C(0) || (phys & MMU_PAGE_MASK) != UINT64_C(0) ||
        phys > MMU_MAX_PHYS_ADDR) {
        return false;
    }
    static const uint8_t shifts[3] = {39U, 30U, 21U};
    uint64_t *table = phys_to_table(arch_read_cr3() & MMU_PTE_ADDR_MASK);
    for (uint32_t lvl = 0U; lvl < 3U; ++lvl) {
        table = step_or_alloc_table(table, (virt >> shifts[lvl]) & MMU_PT_INDEX_MASK);
        if (table == NULL) {
            return false;
        }
    }
    uint64_t pt_idx = (virt >> 12U) & MMU_PT_INDEX_MASK;
    table[pt_idx] = (phys & MMU_PTE_ADDR_MASK) | flags;
    arch_invlpg(virt);
    return true;
}

void arch_early_mmu_unmap_4k(uint64_t virt) {
    if (g_hhdm_offset == UINT64_C(0) || (virt & MMU_PAGE_MASK) != UINT64_C(0)) {
        return;
    }
    static const uint8_t shifts[3] = {39U, 30U, 21U};
    uint64_t *table = phys_to_table(arch_read_cr3() & MMU_PTE_ADDR_MASK);
    for (uint32_t lvl = 0U; lvl < 3U; ++lvl) {
        uint64_t entry = table[(virt >> shifts[lvl]) & MMU_PT_INDEX_MASK];
        if ((entry & MMU_PTE_PRESENT) == UINT64_C(0) || (entry & MMU_PTE_PS) != UINT64_C(0)) {
            return;
        }
        table = phys_to_table(entry & MMU_PTE_ADDR_MASK);
    }
    table[(virt >> 12U) & MMU_PT_INDEX_MASK] = UINT64_C(0);
    arch_invlpg(virt);
}

void *arch_early_mmu_map_mmio(uint64_t phys) {
    if (g_hhdm_offset == UINT64_C(0) || phys == UINT64_C(0) || phys > MMU_MAX_PHYS_ADDR) {
        return NULL;
    }
    uint64_t page_phys = phys & MMU_PTE_ADDR_MASK;
    uint64_t page_off = phys & MMU_PAGE_MASK;
    for (uint32_t i = 0U; i < g_mmio_used; ++i) {
        if (g_mmio_phys[i] == page_phys) {
            uint64_t va = MMU_MMIO_BASE + ((uint64_t)i * MMU_PAGE_SIZE) + page_off;
            /* Invariante: slot MMIO mapeado em VA dedicado como UC+NX+RW. */
            return (void *)(uintptr_t)va; // NOLINT(performance-no-int-to-ptr)
        }
    }
    if (g_mmio_used >= MMU_MMIO_SLOTS) {
        return NULL;
    }
    uint64_t slot_va = MMU_MMIO_BASE + ((uint64_t)g_mmio_used * MMU_PAGE_SIZE);
    uint64_t uc_flags = MMU_PTE_PRESENT | MMU_PTE_RW | MMU_PTE_NX | MMU_PTE_PCD | MMU_PTE_PWT;
    if (!arch_early_mmu_map_4k(slot_va, page_phys, uc_flags)) {
        return NULL;
    }
    g_mmio_phys[g_mmio_used++] = page_phys;
    /* Invariante: slot MMIO recem-mapeado na janela dedicada UC+NX+RW. */
    return (void *)(uintptr_t)(slot_va + page_off); // NOLINT(performance-no-int-to-ptr)
}

static bool range_mapped_in_hhdm(uint64_t first_page, uint64_t page_count) {
    for (uint64_t i = UINT64_C(0); i < page_count; ++i) {
        uint64_t phys = first_page + (i * MMU_PAGE_SIZE);
        uint64_t mapped = UINT64_C(0);
        if (!arch_early_mmu_virt_to_phys(g_hhdm_offset + phys, &mapped) || mapped != phys) {
            return false;
        }
    }
    return true;
}

static bool find_cached_acpi_run(uint64_t first_page, uint32_t page_count, uint32_t *out_slot) {
    if (page_count > g_acpi_used) {
        return false;
    }
    for (uint32_t start = 0U; start <= (g_acpi_used - page_count); ++start) {
        bool match = true;
        for (uint32_t k = 0U; k < page_count; ++k) {
            if (g_acpi_phys[start + k] != (first_page + ((uint64_t)k * MMU_PAGE_SIZE))) {
                match = false;
                break;
            }
        }
        if (match) {
            *out_slot = start;
            return true;
        }
    }
    return false;
}

static bool map_acpi_scratch_run(uint64_t first_page, uint32_t page_count, uint32_t *out_slot) {
    if (find_cached_acpi_run(first_page, page_count, out_slot)) {
        return true;
    }
    if ((MMU_ACPI_SLOTS - g_acpi_used) < page_count) {
        return false;
    }
    uint32_t base_slot = g_acpi_used;
    uint64_t ro_nx = MMU_PTE_PRESENT | MMU_PTE_NX;
    for (uint32_t k = 0U; k < page_count; ++k) {
        uint64_t pp = first_page + ((uint64_t)k * MMU_PAGE_SIZE);
        uint64_t va = MMU_ACPI_BASE + ((uint64_t)(base_slot + k) * MMU_PAGE_SIZE);
        if (!arch_early_mmu_map_4k(va, pp, ro_nx)) {
            return false;
        }
        g_acpi_phys[base_slot + k] = pp;
    }
    g_acpi_used += page_count;
    *out_slot = base_slot;
    return true;
}

static bool acpi_range_valid(uint64_t phys, size_t len, uint64_t *out_last_byte) {
    if (g_hhdm_offset == UINT64_C(0) || len == 0U || phys > MMU_MAX_PHYS_ADDR) {
        return false;
    }
    uint64_t span = (uint64_t)len - UINT64_C(1);
    if (span > (MMU_MAX_PHYS_ADDR - phys)) {
        return false;
    }
    uint64_t last_byte = phys + span;
    if (g_hhdm_offset > (UINT64_MAX - last_byte)) {
        return false;
    }
    if (!is_canonical_addr(g_hhdm_offset + phys) || !is_canonical_addr(g_hhdm_offset + last_byte)) {
        return false;
    }
    *out_last_byte = last_byte;
    return true;
}

const void *arch_early_mmu_acpi_map(void *ctx, uint64_t phys, size_t len) {
    (void)ctx;
    uint64_t last_byte = UINT64_C(0);
    if (!acpi_range_valid(phys, len, &last_byte)) {
        return NULL;
    }
    uint64_t first_page = phys & MMU_PTE_ADDR_MASK;
    uint64_t page_off = phys & MMU_PAGE_MASK;
    uint64_t page_count64 = (((last_byte & MMU_PTE_ADDR_MASK) - first_page) / MMU_PAGE_SIZE) + 1U;
    if (range_mapped_in_hhdm(first_page, page_count64)) {
        /* Invariante: intervalo ACPI ja presente no HHDM. */
        return (const void *)(uintptr_t)(g_hhdm_offset + phys); // NOLINT(performance-no-int-to-ptr)
    }
    uint32_t base_slot = 0U;
    if (page_count64 > MMU_ACPI_SLOTS ||
        !map_acpi_scratch_run(first_page, (uint32_t)page_count64, &base_slot)) {
        return NULL;
    }
    uint64_t result_va = MMU_ACPI_BASE + ((uint64_t)base_slot * MMU_PAGE_SIZE) + page_off;
    /* Invariante: janela scratch ACPI mapeada como RO+NX. */
    return (const void *)(uintptr_t)result_va; // NOLINT(performance-no-int-to-ptr)
}
