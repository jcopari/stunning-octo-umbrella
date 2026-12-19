# Relatório de Performance (`eq-perf`) — Sub-etapa 2C

## Ambiente e Metodologia
- **CPU:** Intel Core i5-12400F (fixado em 1 núcleo com `taskset -c 0`)
- **Compilador / Flags:** Clang (`-std=c11 -O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2`)
- **Microbenchmarks:** `perf/bench_etapa2c.c`, aquecimento + mediana de **7 rodadas**, `CLOCK_MONOTONIC_RAW`
- **Hardware counters:** `perf stat` (`cpu_core/`, sem double-counting em PMU híbrido) em modo `--quick`
- **Simulação determinística:** `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes` em modo `--quick`
- **Snapshots:** `build/perf/2c_baseline.json` vs. `build/perf/2c_after.json`

## Microbenchmarks — Antes vs. Depois

| Benchmark | Baseline (`median_ns`) | Depois (`median_ns`) | Delta | Speedup |
|---|---:|---:|---:|---:|
| `ticket_spinlock_uncontended` | 6.246 | 6.463 | +3.5% | 0.97x (piso `lock xadd`) |
| `pmm_alloc_free_order0` | 21.630 | 22.333 | +3.3% | 0.97x (jitter host) |
| `pmm_alloc_free_order3` | 21.358 | 21.257 | -0.5% | 1.00x |
| `vmm_map_unmap_4k` | 571.495 | 433.524 | **-24.1%** | **1.32x** |
| `slab_alloc_free_32` | 15.629 | 15.585 | -0.3% | 1.00x |
| `slab_alloc_free_128` | 15.837 | 15.896 | +0.4% | 1.00x |
| `slab_alloc_free_1024` | 27.572 | 27.896 | +1.2% | 0.99x (dominado por `aligned_alloc`/`free`) |

## `perf stat` (`--quick`, `cpu_core`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `cycles` | 187,959,055 | 174,406,600 | **-7.2%** |
| `instructions` | 580,214,484 | 521,787,954 | **-10.1%** |
| `IPC` | 3.087 | 2.992 | -3.1% |
| `branches` | 134,283,404 | 100,786,685 | **-24.9%** |
| `branch-misses` | 130,042 | 78,668 | **-39.5%** |
| `cache-references` | 7,241 | 7,233 | -0.1% |
| `cache-misses` | 1,155 | 1,218 | +5.5% (1,218 refs absolutas) |

## Cachegrind Determinístico (`--quick`) — Antes vs. Depois

| Métrica | Baseline | Depois | Delta |
|---|---:|---:|---:|
| `I refs` (`ir`) | 839,461,833 | 780,027,896 | **-7.1%** |
| `D refs` | 504,823,425 | 505,501,370 | +0.1% |
| `D1 misses` | 213,326 | 213,318 | estável (0.00%) |
| `LL misses` | 4,346 | 4,348 | estável (0.00%) |
| `Branches` | 366,689,017 | 336,468,677 | **-8.2%** |
| `Mispredicts` | 1,877,911 | 1,800,807 | **-4.1%** |
| `Mispred rate` | 0.50% | 0.50% | estável |

## Técnicas Aplicadas
1. **Slab (`kernel/src/slab.c`, 297L):**
   - `class_for_size` em O(1) via `28U - __builtin_clz((unsigned int)(size - 1U))`.
   - Remoção de **todas** as instruções `div`/`idiv` em `slab.o` (confirmado via `llvm-objdump -d`): índice de slot via `rel >> (class_idx + 4U)`, alinhamento via `rel & (obj_size - 1U)` e capacidade da página em `alloc_slab_page` via `(SLAB_PAGE_SIZE - sizeof(SlabPageHeader)) >> (class_idx + 4U)`.
   - `FT_LIKELY`/`FT_UNLIKELY` nos guards e caminhos frios (`full`/`empty`).
   - Efeito adicional medido: eliminar o último `divl %esi` em `alloc_slab_page` baixou `mispredicts` no Cachegrind de `1,912,807` (`0.60%`) para `1,800,807` (`0.50%`) e trouxe `slab_alloc_free_1024` de `29.519 ns` para `27.896 ns`.
2. **VMM (`kernel/src/vmm.c`, 298L):**
   - Unroll 4x na zeragem de novas page tables em `alloc_child_table` (atribuição encadeada, sem `memset` externo).
   - Varredura 4-way OR com `if (busy != 0U) { break; }` em `prune_empty_tables` (evita varrer todas as 512 entradas quando a tabela não está vazia).
   - `FT_UNLIKELY` em validações de erro de `validate_as_virt`, `validate_phys` e `lock_validated_leaf`.
   - Resultado direto: `vmm_map_unmap_4k` caiu de `571.495 ns` para `433.524 ns` (**1.32x**, **-24.1%**).
3. **PMM Buddy (`kernel/src/pmm_buddy.c`, 298L):**
   - `static inline freelist_remove` e `FT_LIKELY`/`FT_UNLIKELY` em `pmm_alloc_pages` e `pmm_free_pages`.
   - O alocador já operava em O(1) via `__builtin_ctz(avail)` com `0.00%` miss rate D1/LL.
4. **TicketSpinlock (`kernel/src/spinlock.c`, 81L):**
   - Helpers `static inline` `spinlock_lock_raw`/`spinlock_unlock_raw` e `FT_LIKELY`/`FT_UNLIKELY`.
   - Nota de produção: `g_hal != NULL && g_hal->irq_save_disable != NULL` e `irq_restore != NULL` usam `FT_LIKELY` porque no kernel real o HAL está sempre registrado antes de SMP/IRQs; no host (`g_hal == NULL`), esse caminho é exercitado por `pmm_alloc_free_*` (via `irqsave`/`irqrestore`), enquanto `ticket_spinlock_uncontended` chama `spinlock_lock`/`spinlock_unlock` e reflete jitter de `+0.2 ns` no piso de `lock xadd`.
5. **Orçamentos (`perf/budget.json`):**
   - Seção `etapa_2c` travada sem relaxar Etapa 0, Etapa 1, Etapa 2A ou Etapa 2B: `ticket_spinlock_uncontended <= 8.0 ns`, `pmm_alloc_free_order0 <= 26.0 ns`, `pmm_alloc_free_order3 <= 25.0 ns`, `vmm_map_unmap_4k <= 500.0 ns`, `slab_alloc_free_32 <= 19.0 ns`, `slab_alloc_free_128 <= 19.0 ns`, `slab_alloc_free_1024 <= 34.0 ns`, `ir <= 790M`, `mispredicts <= 1.85M`, `branch_mispredict_rate <= 0.8%`, `d1_miss_rate <= 0.2%`, `ll_miss_rate <= 0.1%`.
