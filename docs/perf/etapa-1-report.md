# Relatório de Performance (`eq-perf`) — Etapa 1

## Ambiente e Metodologia
- **CPU:** Intel Core i5-12400F (fixado em 1 núcleo com `taskset -c 0`)
- **Compilador / Flags:** Clang (`-std=c11 -O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2`)
- **Microbenchmarks:** `perf/bench_boot.c`, aquecimento + mediana de **7 rodadas**, `CLOCK_MONOTONIC_RAW`
- **Hardware counters:** `perf stat` (`cpu_core/`, sem double-counting em PMU híbrido) em modo `--quick`
- **Simulação determinística:** `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes` em modo `--quick`

## Microbenchmarks — Antes vs. Depois

| Benchmark | Baseline (`median_ns`) | Depois (`median_ns`) | Speedup |
|---|---:|---:|---:|
| `elf_load_3seg_64k` | 9,240.112 | 3,497.285 | **2.64x** |
| `mmap_norm_64_sorted` | 223.067 | 193.783 | **1.15x** |
| `mmap_norm_128_shuffled` | 3,343.626 | 1,736.114 | **1.93x** |
| `mmap_norm_256_fragmented` | 16,704.990 | 3,965.336 | **4.21x** |
| `paging_build_64m_3seg` | 437.358 | 297.324 | **1.47x** |
| `paging_build_512m_3seg` | 1,014.447 | 483.610 | **2.10x** |

## `perf stat` (`--quick`, `cpu_core`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `cycles` | 194,944,478 | 73,709,147 | **-62.2% (2.64x menos)** |
| `instructions` | 913,056,906 | 389,631,586 | **-57.3% (2.34x menos)** |
| `IPC` | 4.684 | 5.286 | **+12.9%** |
| `branches` | 151,797,322 | 51,682,767 | **-66.0% (2.94x menos)** |
| `branch-misses` | 479,323 | 42,076 | **-91.2% (11.4x menos)** |
| `cache-references` | 7,727 | 8,552 | estável |
| `cache-misses` | 5,075 | 3,923 | **-22.7%** |

## Cachegrind Determinístico (`--quick`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `I refs` (`ir`) | 1,016,488,543 | 493,091,998 | **-51.5%** |
| `D refs` | 561,509,407 | 281,577,151 | **-49.9%** |
| `D1 misses` | 4,357,274 | 4,355,940 | estável (working set) |
| `D1 miss rate` | 0.80% | 1.50% | denominador `D refs` caiu 2x |
| `LL misses` | 6,871 | 6,885 | estável (0.00%) |
| `Branches` | 252,299,573 | 153,445,055 | **-39.2%** |
| `Mispredicts` | 3,353,888 | 3,829,776 | +14.2% (ver nota abaixo) |
| `Mispred rate` | 1.30% | 2.50% | denominador `Branches` caiu 39% |

> Nota sobre `Mispredicts` no Cachegrind vs. `branch-misses` no silício real: no modelo genérico do Cachegrind, os desvios do `heapsort` geram mais miss previsto (+14.2%) do que os laços lineares do insertion sort. Porém, no preditor real TAGE do Intel Core i5-12400F (`perf stat`), os `branch-misses` **caíram 11.4x** (`479,323` → `42,076`), o número total de instruções caiu **57.3%** e `mmap_norm_256_fragmented` ficou **4.21x** mais rápido.

## Técnicas Aplicadas
1. **`boot/src/elf_loader.c`:** `zero_mem` com alinhamento de 8 bytes + unrolling 4x (32 B/iteração via `zero_words_u64`) e `copy_mem` word-aligned (`uint64_t`) quando `dst`/`src` compartilham alinhamento relativo.
2. **`boot/src/mmap_norm.c`:** fast-path batch (`desc_count <= out->capacity`) que coleta em passagem única verificando ordenação, aplica **heapsort iterativo in-place** `O(n log n)` (zero alocação, zero recursão) apenas quando fora de ordem e executa merge/validação de overlap em passagem única `O(n)`. Quando `desc_count > out->capacity`, mantém o caminho incremental exato com **busca binária `O(log n)`** e fast-path de tail.
3. **`boot/src/paging_builder.c`:** cache de tabela folha (`pt` / `pd`) entre páginas contíguas em `map_4k_range` e `map_hhdm_2m`, eliminando chamadas repetidas a `phys_to_ptr` e lookups intermediários para cada página de `4 KiB` / `2 MiB`.
4. **Orçamentos:** seção `etapa_1` adicionada em `perf/budget.json` preservando intactos todos os orçamentos da Etapa 0.
