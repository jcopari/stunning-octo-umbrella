# ft_kernel

A minimalist, capability-oriented **x86-64 microkernel** written from scratch in **C11 freestanding** and **NASM** — engineered with strict architectural isolation, deterministic quality gates, and continuous performance budgets.

![Architecture](https://img.shields.io/badge/arch-x86--64-blue)
![Language](https://img.shields.io/badge/language-C11%20freestanding%20%2B%20NASM-informational)
![Boot](https://img.shields.io/badge/boot-UEFI%20native%20(BOOTX64.EFI)-success)
![SMP](https://img.shields.io/badge/SMP-multi--core%20(tested%20%2Dsmp%204)-brightgreen)
![Quality](https://img.shields.io/badge/quality-ASan%20%7C%20UBSan%20%7C%20clang--tidy%20%7C%20Cachegrind-orange)

---

## Why This Project?

**ft_kernel** is an exercise in systems engineering discipline: building an operating system kernel not as a single monolithic script, but as a modular, testable, and measurable codebase where **tools decide quality, not narrative**.

- **For engineers:** Clean HAL isolation (`kernel/src/` compiles and runs unit tests on the host with zero libc and zero `arch/` headers), freestanding UBSan runtime, ticket spinlocks with `irq_save`/`irq_restore`, epoch-based TLB shootdown, Buddy PMM, 4-level VMM with W^X and `IA32_PAT`, O(1) Slab allocator, guarded kernel stacks, eager FPU (`fxsave64`/`fxrstor64`), and O(1) per-CPU runqueues.
- **For recruiters & technical leads:** Demonstrates low-level hardware mastery (UEFI, ACPI, APIC, SMP boot, virtual memory, concurrency) paired with modern production practices: spec-driven development, atomic Conventional Commits, automated CI/CD (GitHub Actions, CodeQL, security audits, libFuzzer), static analysis (`clang-tidy`, `clang-format`), and regression-locked performance benchmarking.

---

## Current Status & Roadmap

| Stage | Scope | Status |
|---|---|---|
| **Stage 0** | Build toolchain, freestanding `klib`, `BootInfo` contract, UBSan runtime, quality gates & `eq-perf` baseline | Done |
| **Stage 1** | Native UEFI bootloader (`BOOTX64.EFI`), ELF64 loader, memory map normalizer, 4-level higher-half paging builder, GOP handover | Done |
| **Stage 2A** | `COM1` serial console, zero-alloc `kformat`/`kprintf`, `kpanic` stack unwinding, final GDT/TSS (`IST1`/`IST2`), IDT & CPU exceptions (`#DE`, `#NMI`, `#DF`, `#GP`, `#PF`) | Done |
| **Stage 2B** | Pure ACPI `RSDP`→`XSDT`→`MADT` parser, 64B-aligned `CpuLocal` (`IA32_GS_BASE`), PIC 8259A masking, LAPIC, PIT ch2 APIC Timer calibration, SMP AP trampoline (`INIT→SIPI→SIPI`, tested `-smp 4`) | Done |
| **Stage 2C** | `TicketSpinlock` (FIFO, `irq_save`), Buddy PMM (orders `0..10`, DMA, reclaim), 4-level VMM (`NX`, `W^X`, `WB`/`WC`/`UC` via `IA32_PAT`), epoch TLB shootdown IPI (`0xFE`), Slab allocator (`16..2048 B`), guarded kernel stacks (`#PF` guard pages) | Done |
| **Stage 2D** | `ThreadControlBlock` lifecycle, O(1) per-CPU priority/round-robin scheduler (`__builtin_ctz` bitmask, zero global lock), eager FPU (`fxsave64`/`fxrstor64`), `x86-64` context switch, parallel `-smp 4` stress suite | Done |
| **Stage 3+** | Ring 3 / `SYSCALL`, Capabilities, IPC, User-Space Paging, drivers & servers | Planned |

All completed stages are verified end-to-end on **QEMU/OVMF (`-smp 4`)**:

```text
ft_kernel: COM1/GDT/TSS/IDT ready
ft_kernel: SMP ready (madt_cpus=4 online_cpus=4)
ft_kernel: PMM/VMM/Slab/Kstack ready (free_pages=30027)
BOOT_CHECK ... EFER.NXE=1 CR0.WP=1 ... ONLINE_CPUS=4 GS_DISTINCT=OK PAT=OK PMM=OK SLAB=OK TLB_SD=OK GUARD_PF=OK FPU=OK
SMP_STRESS=OK CPUS=4 OPS=512 CORRUPT=0 FPU_ERR=0 LEAKS=ZERO
PASS [AC-2D.04]: QEMU/OVMF OK (isa-debug-exit=33, 2A+2B+2C+2D, SMP=4, ...)
```

---

## Architecture

```text
.
├── arch/x86_64/       # Hardware Abstraction Layer (GDT/IDT/ISR, LAPIC, SMP trampoline, PAT, TLB shootdown, FPU, context_switch.asm)
├── boot/              # Native UEFI bootloader (BOOTX64.EFI) — communicates with kernel only via BootInfo
├── kernel/
│   ├── include/       # Public contracts & _Static_assert layout invariants (zero arch/ headers)
│   └── src/           # Pure, architecture-independent microkernel core (klib, kformat, acpi_madt, spinlock, pmm, vmm, slab, kstack, thread, sched)
├── userspace/         # Future Ring 3 servers & apps
├── tests/             # 21 host unit tests (ASan + UBSan), libFuzzer targets & arch isolation check
├── perf/              # Microbenchmarks, budget.json & regression checker
├── scripts/           # verify.sh gate, run-qemu-test.sh, run-perf.sh, check-elf.sh, check-pe.sh
└── docs/              # RFCs, specs, LESSONS.md & eq-perf before/after reports
```

**Design rules enforced by CI & tooling:**
- `-std=c11 -ffreestanding -nostdlib -Wall -Wextra -Werror -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel -fno-omit-frame-pointer -fsanitize=undefined`
- `kernel/src/` never includes libc or `arch/` headers (enforced by `tests/test_arch_isolation.sh`).
- Strict structural limits: `<= 300` lines/file, `<= 30` lines/function, nesting `<= 3`, `<= 4` parameters.
- Production binaries (`build/kernel.elf`) contain zero test harnesses or debug-exit code (`KERNEL_TEST_EXIT` is isolated to `build/kernel-test.elf`).

---

## Measured Performance (`eq-perf`)

Every stage goes through a **baseline → optimize → re-measure → lock budget** cycle using `taskset -c 0` (warmup + median of 7 runs), hardware counters (`perf stat` on `cpu_core`), and deterministic `valgrind --tool=cachegrind --branch-sim=yes`. Budgets in [`perf/budget.json`](perf/budget.json) are locked and never relaxed for later stages.

| Stage | Subsystem | Key Result (Before → After) |
|---|---|---|
| **Stage 0** | `klib` / `boot_info` | `2.98x–10.91x` speedup, cycles `-82.5%`, IPC `5.403` |
| **Stage 1** | `elf_loader` / `mmap_norm` / `paging_builder` | `1.15x–4.21x` speedup, cycles `-62.2%`, IPC `5.286` |
| **Stage 2A** | `kformat` / `desc_tables` | `1.30x–2.00x` speedup, cycles `-41.5%`, IPC `5.463` |
| **Stage 2B** | `acpi_madt` (XSDT/MADT parser) | `1.23x–1.46x` speedup, cycles `-26.3%`, IPC `4.799` |
| **Stage 2C** | `spinlock` / `pmm` / `vmm` / `slab` | `vmm_map_unmap_4k` `1.32x` (`-24.1%`), `0` `div`/`idiv` in `slab.o`, `ir` `-7.1%`, `branch-misses` `-39.5%` |
| **Stage 2D** | `sched` / `thread` (O(1) runqueues) | `9.8–10.5 ns` flat across `1/4/16` threads, cycles `-8.4%`, `ir` `-6.9%`, `0.00%` D1/LL miss rate |

Full reports are available in [`docs/perf/`](docs/perf/).

---

## Quick Start

### Prerequisites (Linux / x86-64)
`clang`, `lld`, `lld-link`, `nasm`, `qemu-system-x86_64`, `edk2-ovmf` (`OVMF_CODE.4m.fd`), `mtools`, `dosfstools`, `clang-format`, `clang-tidy`, `python3`, `valgrind`, and `perf`.

### Running the Gates

```bash
# Fast development loop (format + build + ELF/PE/ESP checks + 21 host unit tests)
GATE_LEVEL=fast ./scripts/verify.sh

# Full deterministic gate (+ clang-tidy + QEMU/OVMF -smp 4 boot & stress suite)
GATE_LEVEL=full ./scripts/verify.sh

# Full gate + performance benchmarks & budget verification (all 6 stages)
GATE_LEVEL=full GATE_EXTRAS=perf ./scripts/verify.sh

# Deterministic-only perf check (Cachegrind, no wall-clock noise)
PERF_DETERMINISTIC_ONLY=1 ./scripts/run-perf.sh
```

---

## Documentation

- [Project Rules & Engineering Standards (`AGENTS.md`)](AGENTS.md)
- [Engineering Lessons Learned (`docs/LESSONS.md`)](docs/LESSONS.md)
- [RFC-001: Memory & Boot Architecture](docs/rfc/001-memory-and-boot.md)
- [Stage 1 Spec: UEFI Bootloader](docs/specs/etapa-1-uefi-boot.md)
- [Stage 2 Spec: Kernel Core, Memory & SMP](docs/specs/etapa-2-core-smp.md)
- [Security Policy (`SECURITY.md`)](SECURITY.md)

---

## CI & Security

GitHub Actions workflows in [`.github/workflows/`](.github/workflows/) run build/test verification (`ci.yml`), CodeQL static analysis (`codeql.yml`), and security auditing (`security-audit.yml`). Fuzzing targets for untrusted bootloader inputs (`elf_loader`, `mmap_norm`) are available via `make fuzz`.

---

## License

To be defined.
