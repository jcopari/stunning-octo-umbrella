# Relatório de Performance (`eq-perf`) — Sub-etapa 2B

## Ambiente e Metodologia
- **CPU:** Intel Core i5-12400F (fixado em 1 núcleo com `taskset -c 0`)
- **Compilador / Flags:** Clang (`-std=c11 -O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2`)
- **Microbenchmarks:** `perf/bench_etapa2b.c`, aquecimento + mediana de **7 rodadas**, `CLOCK_MONOTONIC_RAW`
- **Hardware counters:** `perf stat` (`cpu_core/`, sem double-counting em PMU híbrido) em modo `--quick`
- **Simulação determinística:** `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes` em modo `--quick`
- **Snapshots:** `build/perf/2b_baseline.json` vs. `build/perf/2b_after.json`

## Microbenchmarks — Antes vs. Depois

| Benchmark | Baseline (`median_ns`) | Depois (`median_ns`) | Speedup |
|---|---:|---:|---:|
| `acpi_parse_madt_4cpu` | 58.088 | 46.105 | **1.26x** |
| `acpi_parse_madt_16cpu` | 120.017 | 97.742 | **1.23x** |
| `acpi_parse_madt_64cpu` | 347.271 | 237.839 | **1.46x** |

## `perf stat` (`--quick`, `cpu_core`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `cycles` | 127,660,772 | 94,077,332 | **-26.3% (1.36x menos)** |
| `instructions` | 453,592,466 | 451,492,191 | **-0.5%** |
| `IPC` | 3.553 | 4.799 | **+35.1%** |
| `branches` | 98,982,815 | 91,422,573 | **-7.6%** |
| `branch-misses` | 73,407 | 130,175 | +77.3% (0.14% das branches) |
| `cache-references` | 7,048 | 6,727 | **-4.6%** |
| `cache-misses` | 715 | 700 | **-2.1%** |

## Cachegrind Determinístico (`--quick`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `I refs` (`ir`) | 453,601,572 | 451,501,454 | **-0.5%** |
| `D refs` | 191,646,513 | 189,931,475 | **-0.9%** |
| `D1 misses` | 1,744 | 1,743 | estável (0.00%) |
| `LL misses` | 3,018 | 3,025 | estável (0.00%) |
| `Branches` | 82,632,553 | 74,722,421 | **-9.6%** |
| `Mispredicts` | 2,348,822 | 2,558,745 | +8.9% |
| `Mispred rate` | 2.80% | 3.40% | tradeoff do unroll 4x |

## Experimentos e Tradeoff de Checksum
Comparando variantes de `acpi_checksum_valid` sob `-mno-sse -mno-sse2`:
- **`uint8_t` simples (1 acumulador):** reduziu `ir` (430.3M) e `mispredicts` (1.82M), mas manteve cadeia serial de dependência de 1 ciclo/byte (`55.4 / 122.8 / 332.6 ns`, `IPC 3.546`).
- **`uint32_t` simples:** permitiu unroll 8x pelo Clang (`44.8 / 105.1 / 267.5 ns`, `IPC 5.089`), porém gerou `movzbl` + `addl` por byte, elevando `ir` para `512.2M` (+12.9%).
- **`uint8_t s[4]` (escolhido):** quebrou a cadeia serial em 4 acumuladores independentes usando `addb` direto da memória, atingindo o menor tempo real em CPU (`46.1 / 97.7 / 237.8 ns`, **-26.3% ciclos**, **IPC 4.799**) mantendo `ir` (`451.5M`), `d_refs` (`189.9M`) e `branches` (`74.7M`) abaixo do baseline. O aumento de `mispredicts` no Cachegrind (`+8.9%`) e `branch-misses` (`0.14%` das branches) vem dos branches de cauda/unroll 4x no simulador.

## Técnicas Aplicadas
1. **Inicialização escalar (`reset_madt_info`):** zera apenas `lapic_phys`, `madt_flags` e os 4 contadores em vez de fazer `memset` de ~1 KiB da struct `AcpiMadtInfo` inteira a cada chamada.
2. **Comparação inteira de assinaturas:** `read_le64` (`"RSD PTR "`) e `read_le32` (`"XSDT"`, `"APIC"`) substituem o loop byte-a-byte `sig_matches` (sem UB de alinhamento).
3. **Checksum 4-way `uint8_t s[4]`:** 4 acumuladores independentes reduzem latência em 18.6–31.5% (speedup combinado de 1.23x–1.46x) nos casos de 4/16/64 CPUs sem `movzbl`.
4. **Reuso de mapeamento RSDP v2:** evita a 3ª chamada a `phys_map` no caso comum `rsdp_len == 36`.
5. **Deduplicação e branch hints:** `map_checked_sdt` + `FT_LIKELY`/`FT_UNLIKELY` em todos os caminhos de erro (`kernel/src/acpi_madt.c` com 297 linhas, zero `NOLINT`).
6. **Orçamentos:** seção `etapa_2b` adicionada em `perf/budget.json` sem relaxar Etapa 0, Etapa 1 ou Etapa 2A (`acpi_parse_madt_4cpu <= 55.0 ns`, `16cpu <= 115.0 ns`, `64cpu <= 285.0 ns`, `ir <= 453M`, `mispredicts <= 2.8M`, `branch_mispredict_rate <= 3.8%`, `d1_miss_rate <= 0.2%`, `ll_miss_rate <= 0.1%`).
