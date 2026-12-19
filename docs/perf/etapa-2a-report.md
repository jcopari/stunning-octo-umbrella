# Relatório de Performance (`eq-perf`) — Sub-etapa 2A

## Ambiente e Metodologia
- **CPU:** Intel Core i5-12400F (fixado em 1 núcleo com `taskset -c 0`)
- **Compilador / Flags:** Clang (`-std=c11 -O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2`)
- **Microbenchmarks:** `perf/bench_etapa2a.c`, aquecimento + mediana de **7 rodadas**, `CLOCK_MONOTONIC_RAW`
- **Hardware counters:** `perf stat` (`cpu_core/`, sem double-counting em PMU híbrido) em modo `--quick`
- **Simulação determinística:** `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes` em modo `--quick`
- **Snapshots:** `build/perf/2a_baseline.json` vs. `build/perf/2a_after.json`

## Microbenchmarks — Antes vs. Depois

| Benchmark | Baseline (`median_ns`) | Depois (`median_ns`) | Speedup |
|---|---:|---:|---:|
| `kformat_str_int` | 86.874 | 66.752 | **1.30x** |
| `kformat_hex_ptr_64` | 147.879 | 73.986 | **2.00x** |
| `desc_encode_gdt_idt` | 542.021 | 570.434 | ~0.95x (estável dentro de jitter) |

## `perf stat` (`--quick`, `cpu_core`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `cycles` | 158,171,191 | 92,462,746 | **-41.5% (1.71x menos)** |
| `instructions` | 643,013,935 | 505,134,393 | **-21.4%** |
| `IPC` | 4.065 | 5.463 | **+34.4%** |
| `branches` | 149,655,283 | 89,385,427 | **-40.3%** |
| `branch-misses` | 55,965 | 21,042 | **-62.4% (2.66x menos)** |
| `cache-references` | 6,999 | 7,063 | +0.9% (estável) |
| `cache-misses` | 1,577 | 2,361 | +49.7% (volume baixo ~2k eventos) |

## Cachegrind Determinístico (`--quick`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `I refs` (`ir`) | 644,983,110 | 507,104,068 | **-21.4%** |
| `D refs` | 199,370,547 | 134,074,768 | **-32.8%** |
| `D1 misses` | 1,735 | 1,739 | estável (0.00%) |
| `LL misses` | 3,035 | 3,050 | estável (0.00%) |
| `Branches` | 112,805,416 | 70,146,828 | **-37.8%** |
| `Mispredicts` | 5,504,207 | 4,318,693 | **-21.5%** |
| `Mispred rate` | 4.90% | 6.20% | denominador `Branches` caiu 37.8% |

## Técnicas Aplicadas
1. **`FmtOut.cap` pré-computado (`kernel/src/kformat.c`):** substitui `size` e checagens repetidas `buf != NULL && size > 0 && pos < size - 1` por uma única comparação `out->pos < out->cap` com `FT_LIKELY`.
2. **Emissão em bloco (`out_write_bytes` / `out_repeat`):** literais do formato, strings, padding e dígitos formatados são escritos em bloco em vez de chamar `out_putc` por caractere.
3. **Eliminação de `div r64` dinâmico:**
   - `format_hex_fwd`: shifts/máscaras (`& 0xF`, `>>= 4`) com tabelas `g_hex_lower`/`g_hex_upper` (zero divisões).
   - `format_dec_fwd`: divisor constante `100U` + tabela de 2 dígitos `g_dec_pairs` (`00..99`), permitindo ao compilador substituir divisão por multiplicação mágica.
   - `out_pointer`: monta `"0x"` + 16 nibbles em buffer fixo `tmp[18]` e emite de uma vez (zero divisão, zero branch por dígito).
4. **Decomposição limpa sem avisos `clang-tidy`:** loop principal extraído para `run_format_loop` (arquivo com 290 linhas, zero `NOLINT`).
5. **Branch hints (`kernel/src/desc_tables.c`):** `FT_UNLIKELY` em todas as validações de erro de `desc_encode_gdt`, `desc_encode_tss` e `desc_encode_idt`.
6. **Orçamentos:** seção `etapa_2a` adicionada em `perf/budget.json` sem relaxar Etapa 0 nem Etapa 1 (`kformat_str_int <= 80.0 ns`, `kformat_hex_ptr_64 <= 90.0 ns`, `desc_encode_gdt_idt <= 720.0 ns`, `ir <= 547M`, `mispredicts <= 4.68M`, `branch_mispredict_rate <= 6.8%`, `d1_miss_rate <= 0.2%`, `ll_miss_rate <= 0.1%`).
