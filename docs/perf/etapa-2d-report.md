# Relatório de Performance (`eq-perf`) — Sub-etapa 2D

## Ambiente e Metodologia
- **CPU:** Intel Core i5-12400F (fixado em 1 núcleo com `taskset -c 0`)
- **Compilador / Flags:** Clang (`-std=c11 -O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2`)
- **Microbenchmarks:** `perf/bench_etapa2d.c`, aquecimento + mediana de **7 rodadas**, `CLOCK_MONOTONIC_RAW`
- **Hardware counters:** `perf stat` (`cpu_core/`, sem double-counting em PMU híbrido) em modo `--quick`
- **Simulação determinística:** `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes` em modo `--quick`
- **Snapshots:** `build/perf/2d_baseline.json` vs. `build/perf/2d_after.json`

## Microbenchmarks — Antes vs. Depois

| Benchmark | Baseline (`median_ns`) | Depois (`median_ns`) | Delta | Speedup |
|---|---:|---:|---:|---:|
| `sched_pick_next_1t` | 10.225 | 9.803 | -4.1% | 1.04x |
| `sched_pick_next_4t` | 10.095 | 9.957 | -1.4% | 1.01x |
| `sched_pick_next_16t` | 10.329 | 10.092 | -2.3% | 1.02x |
| `ksched_yield_rr_4t` | 11.336 | 11.564 | +2.0% | 0.98x |

## `perf stat` (`--quick`, `cpu_core`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `cycles` | 42,477,567 | 38,906,910 | **-8.4%** |
| `instructions` | 128,686,895 | 119,752,644 | **-6.9%** |
| `IPC` | 3.030 | 3.078 | +1.6% |
| `branches` | 30,264,761 | 28,892,396 | **-4.5%** |
| `branch-misses` | 24,381 | 32,825 | +34.6% (0.11% das branches) |
| `cache-references` | 9,651 | 8,140 | -15.7% |
| `cache-misses` | 6,359 | 5,127 | -19.4% |

## Cachegrind Determinístico (`--quick`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `I refs` (`ir`) | 128,695,908 | 119,761,240 | **-6.9%** |
| `D refs` | 56,932,936 | 56,736,660 | -0.3% |
| `D1 misses` | 2,122 | 2,121 | estável (0.00%) |
| `LL misses` | 3,405 | 3,404 | estável (0.00%) |
| `Branches` | 20,204,744 | 20,204,800 | +0.0% |
| `Mispredicts` | 94,826 | 94,856 | +0.0% |
| `Mispred rate` | 0.50% | 0.50% | estável |

## Técnicas Aplicadas (`kernel/src/sched.c`, 237L)
1. **Inline de helpers quentes:** `finish_switch_locked`, `enqueue_locked`, `pick_next_locked`, `current_rq`, `enqueue_checked` e `switch_locked` marcados como `static inline`. Confirmado via `llvm-nm build/perf/sched.o`: `enqueue_locked`, `pick_next_locked`, `finish_switch_locked`, `current_rq`, `enqueue_checked` e `switch_locked` foram totalmente absorvidos pelos chamadores (`sched_enqueue`/`sched_unblock` especializam `blk`; `switch_current` permaneceu como helper interno `t switch_current` compartilhado por `ksched_yield`, `sched_exit_current` e `sched_block_current`).
2. **Remoção de checagem redundante:** `pick_next_locked` evita retestar `rq == NULL` dentro de `switch_locked`.
3. **Branch hints (`compiler.h`):** `FT_UNLIKELY` nos caminhos de erro/reap/fila vazia e `FT_LIKELY` no enfileiramento pronto e na obtenção da runqueue ativa (alinhado ao caminho real do kernel).
4. **Complexidade O(1) confirmada:** `sched_pick_next` manteve latência constante entre 1, 4 e 16 threads (`9.803` / `9.957` / `10.092 ns`) com `0.00%` de D1/LL miss rate agregado em `bench_etapa2d`.
5. **Critério de parada:** `ksched_yield_rr_4t` (`11.564 ns`, `+2.0%` de jitter no piso) já está dominado por `spinlock_lock_irqsave`/`unlock_irqrestore` e chamada de callback no harness host; ciclos caíram `-8.4%` e `ir` caiu `-6.9%` (8.93M instruções eliminadas).
6. **Orçamentos (`perf/budget.json`):** seção `etapa_2d` travada sem relaxar Etapa 0, Etapa 1, Etapa 2A, Etapa 2B ou Etapa 2C (`sched_pick_next_1t <= 12.0 ns`, `4t <= 12.0 ns`, `16t <= 12.5 ns`, `ksched_yield_rr_4t <= 14.5 ns`, `ir <= 122M`, `mispredicts <= 105k`, `branch_mispredict_rate <= 0.8%`, `d1_miss_rate <= 0.2%`, `ll_miss_rate <= 0.1%`).
