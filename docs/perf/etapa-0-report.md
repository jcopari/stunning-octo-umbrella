# Relatório de Performance (`eq-perf`) — Etapa 0

## Ambiente e Metodologia
- **CPU:** Intel Core i5-12400F (fixado em 1 núcleo com `taskset -c 0`)
- **Compilador / Linker:** Clang + LLD (`-std=c11 -O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2`)
- **Microbenchmarks:** `perf/bench_klib.c`, aquecimento + mediana de **7 rodadas**, `CLOCK_MONOTONIC_RAW`, barreira de compilador contra DCE
- **Hardware counters:** `perf stat` (`cycles`, `instructions`, `branches`, `branch-misses`, `cache-references`, `cache-misses`) em modo `--quick` (filtrando `cpu_core/` em PMU híbrido Intel para evitar double-counting com `cpu_atom/`)
- **Simulação determinística:** `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes` em modo `--quick`

> Notas de medição:
> 1. Antes do baseline oficial, corrigimos três artefatos no harness: (a) `-fno-builtin` em `PERF_HARNESS_CFLAGS` (impedir `movaps` XMM em `memcpy`); (b) separação de `g_cmp_a`/`g_cmp_b` (garantir pior caso em `memcmp_4k`); (c) `--cache-sim=yes` explícito no Valgrind 3.25.1.
> 2. O `eq-reviewer` identificou double-counting no parser inicial de `perf stat` em PMU híbrido (`cpu_atom/cycles/u` e `cpu_atom/branches/u` listados antes de `cpu_core/...` com valores espelhados). O `perf/check_budget.py` foi corrigido para priorizar `cpu_core/` independentemente da ordem. Os valores de `cycles`, `branches` e `IPC` do baseline abaixo já refletem a divisão correta por 2 (removendo a duplicação `cpu_atom`).
> 3. Os valores "Depois" abaixo vêm da rodada verificada de `GATE_LEVEL=full GATE_EXTRAS="perf" ./scripts/verify.sh` após todas as correções.

## Microbenchmarks — Antes vs. Depois

| Benchmark | Baseline (`median_ns`) | Depois (`median_ns`) | Speedup | Baseline (`GiB/s`) | Depois (`GiB/s`) |
|---|---:|---:|---:|---:|---:|
| `memcpy_64b` | 9.766 | 3.278 | **2.98x** | 6.1034 | 18.1838 |
| `memcpy_4k` | 527.425 | 72.273 | **7.30x** | 7.2327 | 52.7820 |
| `memcpy_256k` | 46058.135 | 6242.435 | **7.38x** | 5.3007 | 39.1098 |
| `memcpy_unaligned_4k` | 526.759 | 130.214 | **4.05x** | 7.2418 | 29.2956 |
| `memset_4k` | 523.785 | 69.118 | **7.58x** | 7.2829 | 55.1914 |
| `memmove_fwd_4k` | 528.392 | 71.626 | **7.38x** | 7.2194 | 53.2589 |
| `memmove_bwd_4k` | 528.832 | 67.330 | **7.85x** | 7.2134 | 56.6571 |
| `memcmp_4k` | 1060.790 | 97.247 | **10.91x** | 3.5961 | 39.2270 |
| `strlen_64b` | 26.749 | 3.797 | **7.04x** | 2.2283 | 15.6973 |
| `strlen_4k` | 1056.362 | 186.541 | **5.66x** | 3.6112 | 20.4496 |
| `boot_info_validate_ok` | 1.642 | 1.637 | ~1.00x | — | — |

## `perf stat` (`--quick`, `cpu_core`) — Antes vs. Depois

| Métrica | Baseline (sem duplicação) | Depois | Delta |
|---|---:|---:|---:|
| `cycles` | 182,115,449 | 31,812,976 | **-82.5% (5.72x menos)** |
| `instructions` | 827,579,753 | 171,889,295 | **-79.2% (4.81x menos)** |
| `IPC` | 4.544 | 5.403 | **+18.9%** |
| `branches` | 148,884,619 | 26,364,041 | **-82.3% (5.65x menos)** |
| `branch-misses` | 192,632 | 19,941 | **-89.6% (9.66x menos)** |
| `cache-references` | 56,030 | 9,675 | **-82.7%** |
| `cache-misses` | 9,052 | 5,610 | **-38.0%** |

## Cachegrind Determinístico (`--quick`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `I refs` (`ir`) | 827,587,979 | 171,888,969 | **-79.2%** |
| `D refs` | 451,425,916 | 64,833,079 | **-85.6%** |
| `D1 misses` | 1,165,901 | 1,166,043 | estável (misses compulsórios) |
| `D1 miss rate` | 0.30% | 1.80% | denominador `D refs` caiu 7x |
| `LL misses` | 11,360 | 11,376 | estável (0.00%) |
| `Branches` | 146,811,718 | 23,967,396 | **-83.7%** |
| `Mispredicts` | 333,668 | 193,625 | **-42.0%** |
| `Mispred rate` | 0.20% | 0.80% | denominador `Branches` caiu 6.1x |

## Técnicas Aplicadas
1. **Build do kernel (`Makefile`):** habilitado `KERNEL_OPT ?= -O2`, `-fno-builtin` e `-fno-strict-aliasing`, preservando todas as flags obrigatórias de `AC-01`.
2. **Acesso alinhado a 8 bytes + unrolling 4x (`kernel/src/klib.c`):** `copy_aligned_u64` e `fill_aligned_u64` alinham prólogo até fronteira de 8 bytes e processam 32 bytes/iteração (meia cache line).
3. **Cópia desalinhada segura (`copy_unaligned_u64`):** alinha `dst` a 8 bytes, faz leituras alinhadas em `src` combinando words com `>>`/`<<` usando aritmética de ponteiro (`in - shift`, sem `int-to-ptr`); as leituras permanecem dentro da mesma word alinhada a 8 bytes (nunca cruzam página de 4 KiB) e `(n - 1) >> 3` evita abrir a word seguinte quando `n` é múltiplo exato de 8.
4. **`memmove` otimizado:** reutiliza `copy_forward` quando não há overlap destrutivo e `copy_backward_u64` quando as caudas têm alinhamento relativo igual.
5. **`memcmp` e `strlen` com `__builtin_ctzll` / SWAR:** guarda `_Static_assert` de little-endian; `memcmp` compara `uint64_t` e encontra o primeiro byte divergente via XOR + `ctzll`; `strlen` usa varredura SWAR alinhada em 8 bytes (testada com bytes `0x80..0xFF`).
6. **Branch prediction (`kernel/include/compiler.h`, `kernel/src/boot_info.c`):** macros `FT_LIKELY`/`FT_UNLIKELY` (`__builtin_expect`) nos ramos de erro de `boot_info_validate` e caminhos raros de `klib`.

## Verificação de Corretude
- `tests/test_klib_alignment.c` adicionado ao `make test-host` cobrindo offsets `0..7` em `src`/`dst`, sentinelas fora de `[0, n)`, buffers de `4096 B`, overlap forward/backward, `memcmp` com offsets iguais e diferentes + divergência no último byte, e bytes `0x80..0xFF` em `strlen` SWAR (sob `-fsanitize=undefined`).
- `perf/check_budget.py` falha explicitamente se qualquer métrica exigida em `perf/budget.json` estiver ausente no `cachegrind`.
