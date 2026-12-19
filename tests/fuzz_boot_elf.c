#include <stddef.h>
#include <stdint.h>

#include "elf_loader.h"

#define FUZZ_PAGE_SIZE 4096U
#define FUZZ_POOL_PAGES 64U

typedef struct FuzzPool {
    uint8_t *buf;
    size_t used_pages;
} FuzzPool;

static _Alignas(FUZZ_PAGE_SIZE) uint8_t g_pool[FUZZ_POOL_PAGES * FUZZ_PAGE_SIZE];

static int fuzz_alloc_pages(void *ctx, size_t pages, uint64_t *out_phys) {
    FuzzPool *pool = (FuzzPool *)ctx;
    if (pages > FUZZ_POOL_PAGES || pool->used_pages > FUZZ_POOL_PAGES - pages) {
        return -1;
    }
    *out_phys = (uint64_t)(pool->used_pages * FUZZ_PAGE_SIZE);
    pool->used_pages += pages;
    return 0;
}

static void *fuzz_phys_to_ptr(void *ctx, uint64_t phys) {
    FuzzPool *pool = (FuzzPool *)ctx;
    if (phys >= (uint64_t)(FUZZ_POOL_PAGES * FUZZ_PAGE_SIZE)) {
        return NULL;
    }
    return pool->buf + phys;
}

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    FuzzPool pool = {.buf = g_pool, .used_pages = 0U};
    ElfBuffer buf = {.data = data, .size = size};
    ElfAllocOps alloc = {
        .ctx = &pool,
        .alloc_pages = fuzz_alloc_pages,
        .phys_to_ptr = fuzz_phys_to_ptr,
    };
    LoadedKernel out = {0};
    (void)elf_load_kernel(&buf, &alloc, &out);
    return 0;
}
