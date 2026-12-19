#ifndef FT_KERNEL_MEMORY_MAP_H
#define FT_KERNEL_MEMORY_MAP_H

#include <stdbool.h>
#include <stdint.h>

#define KERNEL_USER_BASE UINT64_C(0x0000000000400000)
#define KERNEL_USER_END UINT64_C(0x00007FFFFFFFFFFF)

#define KERNEL_HHDM_BASE UINT64_C(0xFFFF800000000000)
#define KERNEL_HHDM_END UINT64_C(0xFFFF8FFFFFFFFFFF)

#define KERNEL_HEAP_BASE UINT64_C(0xFFFF900000000000)
#define KERNEL_HEAP_END UINT64_C(0xFFFF9FFFFFFFFFFF)

#define KERNEL_IMAGE_BASE UINT64_C(0xFFFFFFFF80000000)
#define KERNEL_IMAGE_END UINT64_C(0xFFFFFFFFFFFFFFFF)

#define KERNEL_PAGE_SIZE UINT64_C(0x1000)

#define FT_IS_CANONICAL_CONST(addr)                                                                \
    ((((uint64_t)(addr)) >> 47U) == UINT64_C(0) || (((uint64_t)(addr)) >> 47U) == UINT64_C(0x1FFFF))

static inline bool is_canonical_addr(uint64_t addr) {
    uint64_t top = addr >> 47U;
    /* Em C11 operadores relacionais/logicos tem tipo int. */
    // NOLINTNEXTLINE(readability-implicit-bool-conversion)
    return top == UINT64_C(0) || top == UINT64_C(0x1FFFF);
}

/* Todos os limites devem ser enderecos canonicos x86-64 (48 bits). */
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_USER_BASE), "KERNEL_USER_BASE nao canonico");
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_USER_END), "KERNEL_USER_END nao canonico");
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_HHDM_BASE), "KERNEL_HHDM_BASE nao canonico");
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_HHDM_END), "KERNEL_HHDM_END nao canonico");
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_HEAP_BASE), "KERNEL_HEAP_BASE nao canonico");
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_HEAP_END), "KERNEL_HEAP_END nao canonico");
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_IMAGE_BASE), "KERNEL_IMAGE_BASE nao canonico");
_Static_assert(FT_IS_CANONICAL_CONST(KERNEL_IMAGE_END), "KERNEL_IMAGE_END nao canonico");

/* Faixas validas, estritamente ordenadas e disjuntas. */
_Static_assert(KERNEL_USER_BASE < KERNEL_USER_END, "USER range invalido");
_Static_assert(KERNEL_USER_END < KERNEL_HHDM_BASE, "USER/HHDM sobrepostos ou fora de ordem");
_Static_assert(KERNEL_HHDM_BASE < KERNEL_HHDM_END, "HHDM range invalido");
_Static_assert(KERNEL_HHDM_END < KERNEL_HEAP_BASE, "HHDM/HEAP sobrepostos ou fora de ordem");
_Static_assert(KERNEL_HEAP_BASE < KERNEL_HEAP_END, "HEAP range invalido");
_Static_assert(KERNEL_HEAP_END < KERNEL_IMAGE_BASE, "HEAP/IMAGE sobrepostos ou fora de ordem");
_Static_assert(KERNEL_IMAGE_BASE < KERNEL_IMAGE_END, "IMAGE range invalido");

/* Alinhamento a pagina de 4 KiB. */
_Static_assert((KERNEL_USER_BASE % KERNEL_PAGE_SIZE) == 0, "KERNEL_USER_BASE desalinhado");
_Static_assert((KERNEL_HHDM_BASE % KERNEL_PAGE_SIZE) == 0, "KERNEL_HHDM_BASE desalinhado");
_Static_assert((KERNEL_HEAP_BASE % KERNEL_PAGE_SIZE) == 0, "KERNEL_HEAP_BASE desalinhado");
_Static_assert((KERNEL_IMAGE_BASE % KERNEL_PAGE_SIZE) == 0, "KERNEL_IMAGE_BASE desalinhado");

#endif /* FT_KERNEL_MEMORY_MAP_H */
