#include <stddef.h>
#include <stdint.h>

#include "mmap_norm.h"

#define FUZZ_MMAP_CAP 64U

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size);

int LLVMFuzzerTestOneInput(const uint8_t *data, size_t size) {
    if (size < 1U) {
        return 0;
    }
    size_t desc_size = (size_t)data[0];
    MemoryRegion out_buf[FUZZ_MMAP_CAP];
    MmapRawInput in = {
        .buf = data + 1U,
        .buf_size = size - 1U,
        .desc_size = desc_size,
    };
    MmapOutBuffer out = {
        .entries = out_buf,
        .capacity = FUZZ_MMAP_CAP,
        .count = 0U,
        .max_ram_end = 0U,
    };
    (void)mmap_normalize(&in, &out);
    return 0;
}
