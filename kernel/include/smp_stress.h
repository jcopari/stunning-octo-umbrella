#ifndef FT_KERNEL_SMP_STRESS_H
#define FT_KERNEL_SMP_STRESS_H

#include <stdbool.h>
#include <stdint.h>

#include "cpu_local.h"
#include "ksched.h"
#include "pmm.h"
#include "slab.h"
#include "thread.h"
#include "vmm.h"

typedef struct SmpStressConfig {
    Scheduler *sched;
    const ThreadAllocOps *alloc_ops;
    PmmAllocator *pmm;
    SlabAllocator *slab;
    AddressSpace *aspace;
    uint32_t (*current_cpu_id)(void *ctx);
    void (*idle_wait)(void *ctx);
    bool (*fpu_probe)(void *ctx, uint64_t seed);
    void *ctx;
    uint32_t expected_cpus;
} SmpStressConfig;

typedef struct SmpStressResult {
    bool ok;
    uint32_t cpus_participated;
    uint64_t total_ops;
    uint64_t expected_ops;
    uint64_t corruptions;
    uint64_t fpu_errors;
    bool leaks_zero;
    uint64_t cpu_ops[KERNEL_MAX_CPUS];
    uint64_t cpu_switches[KERNEL_MAX_CPUS];
} SmpStressResult;

bool smp_stress_run(const SmpStressConfig *cfg, SmpStressResult *out);

#endif /* FT_KERNEL_SMP_STRESS_H */