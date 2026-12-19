# Spec: Etapa 2 — Núcleo do Microkernel, Memória e SMP (Multi-Core)

- **Referências:** [RFC-001](../rfc/001-memory-and-boot.md), [Etapa 1](etapa-1-uefi-boot.md), [AGENTS.md](../../AGENTS.md), [LESSONS.md](../LESSONS.md)
- **Status:** Draft (aguardando validação das perguntas abertas antes da implementação)
- **Escopo:** Sub-etapas entregáveis **`2A`** (Diagnóstico, GDT, IDT, Exceções), **`2B`** (ACPI, APIC, Per-CPU, SMP), **`2C`** (PMM, VMM, PAT, TLB Shootdown, Slab e Guard Pages) e **`2D`** (Escalonador SMP preemptivo e estresse `-smp 4`).
- **Fora de escopo:** Syscalls/Ring 3, Capabilities, IPC, VFS/drivers de disco e userspace (Etapas 3+). Nenhum arquivo `.c` ou `.asm` faz parte desta entrega de especificação.

---

## 1. Divisão em Sub-Etapas e Fronteiras (DAG sem ciclos)

Cada sub-etapa fecha com commits atômicos (`<= 15` arquivos / `<= 500` linhas), `GATE_LEVEL=full ./scripts/verify.sh` verde (ASan/UBSan + QEMU/OVMF) e ciclo `eq-perf` travado em `perf/budget.json`.

**Regra de isolamento (`tests/test_arch_isolation.sh`):** nenhum arquivo em `kernel/src/` inclui `<stdio.h>`, `<stdlib.h>`, `<string.h>`, `<unistd.h>` ou headers de `arch/`. Todo acesso a hardware (ports, MSRs, CRs, `lgdt`/`lidt`/`ltr`, `invlpg`, `fxsave`, LAPIC MMIO, `GS_BASE`, IPIs) fica em `arch/x86_64/` atrás de contratos em `kernel/include/`.

```mermaid
flowchart TD
    HAL["kernel/include/{hal_console,hal_cpu,hal_apic,hal_mmu}.h"]
    K2A["2A: kernel/src/{kformat,kprintf,kpanic}.c"] --> HAL
    D2A["2A: kernel/src/desc_tables.c (puro)"]
    A2A["2A: arch/x86_64/{serial,gdt,idt,isr.asm,panic_arch.c}"] --> HAL
    A2A --> D2A
    P2B["2B: kernel/src/acpi_madt.c (puro)"]
    S2B["2B: kernel/include/cpu_local.h"] --> HAL
    A2B["2B: arch/x86_64/{pic8259,lapic,apic_timer,smp_boot.c,ap_trampoline.asm}"] --> HAL
    A2B --> P2B
    A2B --> S2B
    M2C["2C: kernel/src/{spinlock,pmm_buddy,vmm,slab,kstack}.c (puros)"] --> HAL
    A2C["2C: arch/x86_64/{pat,tlb_shootdown}.c"] --> HAL
    A2C --> S2B
    M2C --> S2B
    SC2D["2D: kernel/src/{sched,thread}.c (puros)"] --> M2C
    SC2D --> S2B
    A2D["2D: arch/x86_64/{context_switch.asm,fpu.c}"] --> SC2D
```

> **Limites estruturais (`AGENTS.md`):** arquivo `<= 300` linhas · função `<= 30` linhas · aninhamento `<= 3` · parâmetros `<= 4` (usar structs tipadas) · internos `static` · zero ciclos de include · C11 freestanding (`-mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel -fno-omit-frame-pointer -fsanitize=undefined`).

---

## 2. Sub-etapa 2A — Diagnóstico, GDT Final, IDT e Exceções

### 2.1 Escopo e Módulos

| Caminho | Tipo | Responsabilidade |
|---|---|---|
| `kernel/include/hal_console.h` | Contrato HAL | `HalConsoleOps` (`write_char`, `write_str`, `lock`/`unlock`), sem headers `arch/` |
| `kernel/include/kformat.h` / `kernel/src/kformat.c` | Lógica pura (host) | `kvsnprintf` / `ksnprintf` sem libc e sem alocação dinâmica |
| `kernel/include/kprintf.h` / `kernel/src/kprintf.c` | Núcleo | `kprintf` / `kprintf_set_console` (buffer estático em stack `<= 256` B) |
| `kernel/include/kpanic.h` / `kernel/src/kpanic.c` | Núcleo | `kpanic` com stack unwinding via `RBP` (limites/alinhamento/canonicidade) |
| `kernel/include/desc_tables.h` / `kernel/src/desc_tables.c` | Lógica pura (host) | Encoders/validadores de descritores GDT (8B), TSS (16B) e IDT (16B) |
| `arch/x86_64/serial.c` | HAL arch | Driver UART 16550 (`COM1 = 0x3F8`, 115200 8N1, spinlock byte/linha contra interleaving SMP) |
| `arch/x86_64/gdt.c` | HAL arch | GDT definitiva por CPU + TSS 64-bit (`IST1` dedicado) + `lgdt`/`ltr`/reload CS-DS-SS |
| `arch/x86_64/idt.c` + `arch/x86_64/isr.asm` | HAL arch | IDT 256 entradas, stubs ASM salvando `TrapFrame`, handlers `#DE`, `#DF`, `#GP`, `#PF` |

### 2.2 Contratos e Invariantes

- **`kformat` (`kvsnprintf`):** suporta `%c`, `%s` (`"(null)"` se `NULL`), `%d`/`%i`, `%u`, `%x`/`%X`, `%p` (`0x` + 16 hex), `%lu`/`%lx`/`%lld`, `%%`, largura e `0`-pad. Nunca escreve além de `size`; sempre termina com `'\0'` quando `size > 0`; retorna o número de bytes que **seriam** escritos (sem `'\0'`, estilo C99). Especificador inválido emite literal ou retorna erro documentado sem UB (`INT64_MIN` tratado sem overflow em `uint64_t`).
- **`kpanic` / stack unwind:** lê `RBP` inicial via callback HAL. Para cada frame (máximo `32`): exige `rbp != 0`, `is_canonical_addr(rbp)`, `(rbp & 0xF) == 0`, `rbp > prev_rbp` (monotonicidade estrita contra ciclos) e `rbp + 16` dentro da faixa da pilha válida (quando informada). Chama `hal_halt_all()` (CLI + stop SMP se ativo + `hlt`).
- **Layout fixo da GDT (compatível com `SYSRET` futuro):**
  - `0x00` Null · `0x08` Kernel Code (`L=1, D=0, DPL=0`) · `0x10` Kernel Data (`DPL=0`)
  - `0x18` User Data (`DPL=3`) · `0x20` User Code (`L=1, D=0, DPL=3`)
  - `0x28` TSS 64-bit (16 bytes, `type = 0x9`, `P=1`, `DPL=0`, `limit = sizeof(Tss64) - 1`).
  - `_Static_assert`: `sizeof(GdtEntry) == 8`, `sizeof(TssDescriptor) == 16`, `sizeof(IdtEntry) == 16`, `sizeof(Tss64) == 104`.
- **`TrapFrame` (ABI ASM↔C):** alinhado a 16 bytes; contém `r15..rax`, `vector`, `error_code`, `rip`, `cs`, `rflags`, `rsp`, `ss`. Stubs sem error code de hardware empurram `0` dummy.
- **Exceções obrigatórias:** `#DE` (0), `#DF` (8, **`IST1` obrigatório** com pilha dedicada de `16 KiB` em `.bss`/heap alinhada a 16B para sobreviver a kernel stack overflow), `#GP` (13), `#PF` (14, lê `CR2` e imprime flags `P/W/U/R/I` do `error_code`).

### 2.3 Critérios de Aceite — 2A

| ID | Ambiente | Critério verificável |
|---|---|---|
| **AC-2A.01** | Host (ASan/UBSan) | `kformat` cobre `%c/%s/%d/%i/%u/%x/%X/%p/%lu/%lx/%%`, `NULL`, `INT64_MIN`, `UINT64_MAX`, zero-pad, truncamento (`size=0`, `size=1`, exato) e retorno de comprimento sem overflow. |
| **AC-2A.02** | Host (ASan/UBSan) | `desc_tables` valida encoding bit-a-bit de GDT/TSS/IDT (`selector`, `base`, `limit`, `DPL`, `L`, `IST 0..7`, `type=0x9` e `0xE`/`0xF`), rejeitando `IST > 7`, `L=1 && D=1`, e `limit` inválido. |
| **AC-2A.03** | Host (ASan/UBSan) | `kpanic` unwind interrompe com segurança em `rbp == 0`, não-canônico, desalinhado, regressão (`next <= prev`), e limite `32` frames. |
| **AC-2A.04** | Gate | `tests/test_arch_isolation.sh`, `clang-format`, `clang-tidy` e `check-elf.sh` passam (`exit 0`). |
| **AC-2A.05** | QEMU/OVMF | Boot imprime banner via `COM1`/`kprintf`, carrega GDT/TSS/IDT definitivas, valida `#DE` (ou teste de exceção controlado sob `-DKERNEL_TEST_EXIT`) e `#DF` em `IST1` dedicado, e encerra com `isa-debug-exit=33`. |

---

## 3. Sub-etapa 2B — ACPI, APIC e Boot Multi-Core (SMP)

### 3.1 Escopo e Módulos

| Caminho | Tipo | Responsabilidade |
|---|---|---|
| `kernel/include/acpi_madt.h` / `kernel/src/acpi_madt.c` | Lógica pura (host) | Parser `RSDP` → `XSDT` → `MADT` (`APIC`), validação de assinatura, comprimento e checksum mod 256 |
| `kernel/include/cpu_local.h` | Contrato núcleo | Struct `CpuLocal` (alinhada a `64B`) e helpers de acesso via `hal_cpu` |
| `kernel/include/hal_apic.h` | Contrato HAL | Interface para mask PIC, LAPIC init/EOI/ICR/IPI, calibração de timer e leitura `cpu_local` |
| `arch/x86_64/pic8259.c` | HAL arch | Remapeia PIC 8259A para `0x20`/`0x28` e mascara todas as IRQs (`0xFF` em `0x21` e `0xA1`) |
| `arch/x86_64/lapic.c` + `arch/x86_64/apic_timer.c` | HAL arch | Init LAPIC BSP/AP (`SVR`, `TPR=0`, EOI), calibração do APIC Timer periódico (PIT ch2 one-shot ou ACPI PM Timer) |
| `arch/x86_64/smp_boot.c` + `arch/x86_64/ap_trampoline.asm` | HAL arch | Cópia do trampoline `< 1 MiB`, `INIT → SIPI → SIPI`, transição 16→32→64 bit, GDT/IDT/CR3/`GS_BASE` |

### 3.2 Contratos e Invariantes

- **PIC 8259A:** remapeado antes de mascarar (`0x21=0xFF`, `0xA1=0xFF`) para impedir que spurious IRQ colida com exceções 0–31.
- **Parser ACPI (`acpi_parse_madt`):**
  - Recebe callback `phys_to_ptr(ctx, phys)` (testável no host com buffers sintéticos).
  - Valida assinatura `"RSD PTR "`, `revision >= 2`, checksum de 20 bytes e checksum estendido (`length`), `"XSDT"`, `"APIC"`, `length >= header_size`, aritmética livre de overflow em `entry_offset + rec_len` e `rec_len >= 2`.
  - Extrai: `lapic_phys` (considerando Override tipo 5 se presente), lista de `lapic_ids[]` (tipo 0 com bit `Enabled` ou `OnlineCapable`), `ioapics[]` (tipo 1), `isos[]` (tipo 2) e `nmis[]` (tipo 4). Capacidade fixa configurável (`MAX_CPUS = 64`, sem truncamento silencioso: retorna `ACPI_ERR_CAPACITY`).
- **`CpuLocal` (cache-line aligned, `64B`, apontado por `MSR IA32_GS_BASE`):**
  - Offset 0: `CpuLocal *self` (leitura rápida `%gs:0`), seguido de `uint32_t cpu_id`, `uint32_t lapic_id`, `void *current_thread`, `void *idle_thread`, `uint64_t kernel_stack_top`, `uint32_t preempt_count`, `uint32_t irq_depth`, `uint64_t tick_count`, `Tss64 *tss` (ou ponteiro para `Tss64` separado em cache line própria para evitar *false sharing* entre cores).
  - `_Static_assert(_Alignof(CpuLocal) == 64, ...)` e `_Static_assert(offsetof(CpuLocal, self) == 0, ...)`.
- **Mapeamento MMIO pré-PAT (2B):** `lapic_phys` e `ioapic_phys` são mapeados como `PTE_PRESENT | PTE_RW | PTE_NX | PTE_PCD | PTE_PWT` (`UC-`/`UC`) antes da inicialização completa do `IA32_PAT` na 2C.
- **Trampoline SMP (`< 1 MiB`):**
  - Endereço físico fixo alinhado a `4 KiB` (ex. `0x8000`, validado contra `BootInfo.mmap` como `MEM_REGION_USABLE` e reservado antes do PMM).
  - Sequência Intel SDM: `INIT` (assert) → esperar `10 ms` → `SIPI` (vector `phys >> 12`) → esperar `200 us` → segundo `SIPI` se AP ainda não marcou `ready` → aguardar timeout limitado (`100 ms`).
  - AP ativa `CR4.PAE`, carrega `CR3` (PML4 kernel), `EFER.LME|EFER.NXE`, `CR0.PG|CR0.WP`, salta para 64-bit, carrega pilha própria, GDT/IDT, `IA32_GS_BASE`, habilita LAPIC e incrementa contador atômico `online_cpus`.
- **APIC Timer:** calibrado contra janela fixa (ex. `10 ms` no PIT canal 2 one-shot; ver pergunta aberta #2 sobre ACPI PM Timer) e configurado em modo periódico no vetor `0x20` (ou `0x40`, fora de `0x00..0x1F` e reservando `0xFE` para TLB shootdown e `0xFF` para spurious).

### 3.3 Critérios de Aceite — 2B

| ID | Ambiente | Critério verificável |
|---|---|---|
| **AC-2B.01** | Host (ASan/UBSan) | `acpi_parse_madt` parseia `RSDP`→`XSDT`→`MADT` válido (4 CPUs, 1 I/O APIC, ISOs, NMI, LAPIC override 64-bit), ignora CPU desabilitada, e rejeita assinatura inválida, checksum inválido, `rev < 2`, `length` truncado, `rec_len < 2`, e `ACPI_ERR_CAPACITY`. |
| **AC-2B.02** | Host (ASan/UBSan) | `_Static_assert`s de layout/alinhamento de `CpuLocal` (`64B`, `offsetof(self)==0`) e validação de range do endereço do trampoline (`< 1 MiB`, múltiplo de `4 KiB`). |
| **AC-2B.03** | Gate | `tests/test_arch_isolation.sh`, `clang-format`, `clang-tidy` e `check-elf.sh` passam (`exit 0`). |
| **AC-2B.04** | QEMU/OVMF `-smp 4` | PIC 8259A mascarado, MADT descobre 4 cores, APIC Timer dispara ticks periódicos no BSP, todos os 3 APs acordam (`ONLINE_CPUS=4`, cada um com `GS_BASE` e `cpu_id` distintos) e saem com `isa-debug-exit=33`. |

---

## 4. Sub-etapa 2C — PMM, VMM e Concorrência de Memória

### 4.1 Escopo e Módulos

| Caminho | Tipo | Responsabilidade |
|---|---|---|
| `kernel/include/spinlock.h` / `kernel/src/spinlock.c` | Lógica pura (host) | `TicketSpinlock` com `irq_save`/`irq_restore` (callback HAL em `arch/`, no-op no host), `pause`, acquire/release C11 |
| `kernel/include/pmm.h` / `kernel/src/pmm_buddy.c` | Lógica pura (host) | Buddy Allocator (ordens `0..10`, `4 KiB..4 MiB`), reserva de faixas e alocação contígua DMA |
| `kernel/include/vmm.h` / `kernel/src/vmm.c` | Lógica pura (host) | VMM 4 níveis (`AddressSpace`, `map`/`unmap`/`protect`/`query`, `NX`/`RW`/`USER`/`WB`/`WC`/`UC`), sem dependência de `boot/` |
| `kernel/include/slab.h` / `kernel/src/slab.c` | Lógica pura (host) | Slab Allocator (`16..2048` B potência de 2, freelist intrusiva) + roteamento `> 2048` B para PMM/Buddy |
| `kernel/include/kstack.h` / `kernel/src/kstack.c` | Lógica pura (host) | Alocador de pilhas de kernel em `KERNEL_HEAP_BASE+` com Guard Pages antes e depois |
| `arch/x86_64/pat.c` | HAL arch | Programa `MSR IA32_PAT` definindo entrada `WC` (`PAT4 = 0x01`), preservando `WB`/`WT`/`UC-`/`UC` |
| `arch/x86_64/tlb_shootdown.c` | HAL arch | `invlpg` local + IPI vetor `0xFE` para cores em `AddressSpace.active_cpus` com barreira de ack atômica |

### 4.2 Contratos e Invariantes

- **`TicketSpinlock`:** `{ _Atomic uint32_t next; _Atomic uint32_t serving; }` (alinhado a `64B` quando instância global/contendida). `lock_irqsave` salva `RFLAGS`, executa `cli`, faz `atomic_fetch_add_explicit(&next, 1, relaxed)` e aguarda `atomic_load_explicit(&serving, acquire) == my_ticket` emitindo `cpu_relax()` (`pause`). `unlock_irqrestore` faz `atomic_store_explicit(&serving, my_ticket + 1, release)` e restaura `IF`.
- **PMM (Buddy Allocator, ordens `0..10`):**
  - Alimentado por `BootInfo.mmap` (apenas `MEM_REGION_USABLE`); exclui explicitamente `[0, 1 MiB)` (incl. trampoline), `[kernel_phys_start, kernel_phys_end)`, `initrd`, `BootInfo`/`mmap.entries` e tabelas de página iniciais. `MEM_REGION_RECLAIMABLE` não é liberado antes do parse ACPI da 2B (ver pergunta aberta #4).
  - `pmm_alloc_pages(order)` → `phys` alinhado a `4 KiB << order` (zero se OOM). `pmm_free_pages(phys, order)` valida alinhamento, faixa, double-free e coalescência com buddy `phys ^ (4096ULL << order)`.
  - Suporte DMA: alocação contígua alinhada via `order` e opção `max_phys` (ex.: `< 4 GiB` ou `< 16 MiB` quando requerido).
- **VMM de 4 níveis & `IA32_PAT`:**
  - `VmmCacheMode`: `VMM_CACHE_WB` (`PAT=0, PCD=0, PWT=0`), `VMM_CACHE_UC` (`PAT=0, PCD=1, PWT=1`), `VMM_CACHE_WC` (`PAT=1, PCD=0, PWT=0` → `IA32_PAT` entry 4 = `0x01`).
  - Rejeita endereços não-canônicos, desalinhados a `4 KiB`, `W+X` em páginas de kernel (`vmm_map` retorna `VMM_ERR_WX`), e sobrescrita acidental de mapeamento existente sem flag explícita.
  - `vmm_unmap` só libera o frame físico **após** `tlb_shootdown` concluir em todos os cores que mantêm `active_cpu_mask` daquele `AddressSpace`.
- **Protocolo TLB Shootdown (anti-deadlock):**
  - Estado global/por-`AddressSpace` serializado por `shootdown_lock`.
  - Durante espera de `ack_count == target_count`, se o core emissor estiver com `IF=0`, ele **não** pode bloquear sem atender pedido de shootdown de outro core; portanto, o envio usa **flag atômica/queue** + `lock` adquirido com `IF=1` (ou spin com checagem de IPI pendente via helper `hal_poll_shootdown()`). Invariante: **nunca** chamar `tlb_shootdown` segurando outro spinlock de ordem superior com `IF=0`.
- **Slab Allocator (`kmalloc`/`kfree`):**
  - Classes: `16, 32, 64, 128, 256, 512, 1024, 2048` bytes (alinhamento mínimo `16B`). Alocações `> 2048` bytes arredondam para ordem Buddy e gravam metadado em tabela de página/header.
  - Cada página slab de `4 KiB` guarda header mínimo (`magic`, `class_idx`, `free_head`, `in_use`) no início da página; `kfree(ptr)` encontra o header em O(1) via `ptr & ~0xFFF`. Rejeita/detecta double-free e `ptr` inválido em debug/UBSan.
- **Guard Pages para pilhas de kernel:**
  - Cada pilha de tamanho `N * 4 KiB` (default `16 KiB` = 4 páginas) consome `(N + 2) * 4 KiB` virtuais em `KERNEL_HEAP_BASE+`: `[guard_bottom: ---] [stack: RW+NX] [guard_top: ---]`. Páginas guard permanecem estritamente **não-mapeadas** (`P=0`).

### 4.3 Critérios de Aceite — 2C

| ID | Ambiente | Critério verificável |
|---|---|---|
| **AC-2C.01** | Host (ASan/UBSan + pthreads) | `TicketSpinlock` preserva ordem FIFO e exclusão mútua sob 4–8 threads host sem race nem perda de incremento (100k+ ops/thread). |
| **AC-2C.02** | Host (ASan/UBSan) | `pmm_buddy` passa em alloc/free de ordens `0..10`, alinhamento DMA, coalescência completa até ordem máxima, regiões reservadas intactas, OOM explícito e detecção de double-free/desalinhado. |
| **AC-2C.03** | Host (ASan/UBSan) | `vmm` passa em walk 4 níveis (`NX`, `WRITABLE`, `USER`, `WB/WC/UC`), rejeição de não-canônico/`W+X`/desalinhado, unmap acionando callback `tlb_shootdown` **antes** do `free_page`. |
| **AC-2C.04** | Host (ASan/UBSan) | `slab` cobre todas as classes `16..2048` B + fallback `> 2048` B, reutilização de slots, devolução de slabs vazios, alinhamento `16B` e detecção de double-free. |
| **AC-2C.05** | Host (ASan/UBSan) | `kstack` aloca em `KERNEL_HEAP_BASE+` com exatamente uma página não-mapeada antes e uma depois de cada pilha; liberação desmapeia e devolve frames. |
| **AC-2C.06** | QEMU/OVMF `-smp 4` | `IA32_PAT` programado, `kmalloc`/`kfree` + `pmm` + TLB shootdown entre cores passam sob `-smp 4`; acesso controlado à guard page (em teste isolado) dispara `#PF` esperado; saída `isa-debug-exit=33`. |

---

## 5. Sub-etapa 2D — Escalonador SMP Preemptivo

### 5.1 Escopo e Módulos

| Caminho | Tipo | Responsabilidade |
|---|---|---|
| `kernel/include/thread.h` / `kernel/src/thread.c` | Lógica pura (host) | `ThreadControlBlock` (`TCB`), ciclo de vida (`READY`, `RUNNING`, `BLOCKED`, `DEAD`) e alocação de stack + FPU area |
| `kernel/include/sched.h` / `kernel/src/sched.c` | Lógica pura (host) | Runqueues Per-CPU multinível (Round-Robin por prioridade, bitmask O(1)), `sched_tick`, `sched_pick_next`, `sched_yield` |
| `arch/x86_64/context_switch.asm` | HAL arch | Salva/restaura GPRs callee-saved (`rbx, rbp, r12..r15`), `fxsave`/`fxrstor`, troca `rsp` e `ret` |
| `arch/x86_64/fpu.c` | HAL arch | Habilita `CR0.MP|CR0.NE` e `CR4.OSFXSR|CR4.OSXMMEXCPT`; inicializa estado `fxsave` limpo (MXCSR `0x1F80`) |
| `kernel/src/smp_stress.c` (sob `-DKERNEL_TEST_EXIT`) | Teste kernel | Harness de estresse paralelo em 4 cores com validação atômica e sinalização `isa-debug-exit=33` |

### 5.2 Contratos e Invariantes

- **`ThreadControlBlock` (`TCB`):**
  - `uint64_t tid`, `ThreadState state`, `uint8_t priority` (`0..SCHED_PRIO_LEVELS-1`, ex. `4` níveis; `0` = menor/idle separado ou maior — fixar: `0` = maior, `3` = menor, `idle` fora da runqueue normal), `uint32_t cpu_id`, `uint32_t quantum_remaining`.
  - `uint64_t saved_rsp`, `uint64_t kstack_virt`, `uint64_t kstack_pages`, `AddressSpace *aspace`.
  - `uint8_t fpu_state[512] __attribute__((aligned(16)))` (validado com `_Static_assert(_Alignof(...) >= 16)` para evitar `#GP` no `fxsave`/`fxrstor`).
  - Ponteiro intrusivo `TCB *rq_next` / `TCB *rq_prev` para enfileiramento O(1) **zero-allocation** nas runqueues.
- **Runqueues Per-CPU (`CpuRunqueue` embutida ou apontada em `CpuLocal`):**
  - **Zero lock global:** cada CPU tem seu próprio `TicketSpinlock lock` protegendo `ready_mask` (`uint32_t`) e `queues[SCHED_PRIO_LEVELS]`.
  - `sched_pick_next` encontra a fila não vazia mais alta em O(1) via `__builtin_ctz(ready_mask)`. Se `ready_mask == 0`, retorna `cpu->idle_thread`.
  - Preempção: handler do APIC Timer decrementa `quantum_remaining`; ao zerar, chama `sched_yield()` / reprograma troca de contexto **após** enviar EOI ao LAPIC (para não bloquear ticks futuros).
- **`context_switch`:**
  - `void arch_context_switch(uint64_t *prev_rsp, uint64_t next_rsp, void *prev_fpu, const void *next_fpu)` (4 parâmetros — respeita `AGENTS.md`).
  - Atualiza `tss.rsp0 = next->kstack_top` e troca `CR3` apenas se `next->aspace != prev->aspace` (evita flush TLB desnecessário entre threads do mesmo `AddressSpace`).
- **`idle` thread:** uma por núcleo, executa `sti; hlt` em loop (sempre executável, nunca inserida nas filas normais de prioridade).
- **Validação final Etapa 2 (`QEMU -smp 4`):**
  - Cria 4 threads de estresse fixadas nos 4 núcleos distintos (`cpu_id = 0, 1, 2, 3`), mais threads secundárias opcionais para provar preempção por tick em cada core.
  - Cada worker executa N iterações alocando/preenchendo/verificando/liberando blocos via `kmalloc`/`kfree` e páginas via `pmm_alloc_pages`/`pmm_free_pages`, além de incrementar contadores atômicos globais (`total_ops`) e por-CPU (`cpu_ops[cpu_id]`).
  - Barreira de conclusão verifica: todos os `cpu_ops[0..3] > 0`, `total_ops == esperado`, zero corrupção de assinatura, zero leak em PMM/slab, e encerra com marcador serial `SMP_STRESS=OK CPUS=4` + `isa-debug-exit=33`.

### 5.3 Critérios de Aceite — 2D

| ID | Ambiente | Critério verificável |
|---|---|---|
| **AC-2D.01** | Host (ASan/UBSan) | `sched_pick_next` escolhe sempre maior prioridade em O(1), faz Round-Robin justo dentro da mesma prioridade, respeita quantum, retorna `idle` quando vazia e nunca corrompe listas intrusivas. |
| **AC-2D.02** | Host (ASan/UBSan) | Criação/destruição de `TCB` valida alinhamento `16B` de `fpu_state`, estado `TCB` válido e rejeita prioridade fora de faixa. |
| **AC-2D.03** | Gate | `tests/test_arch_isolation.sh`, `clang-format`, `clang-tidy`, `check-elf.sh` e todas as seções `perf/budget.json` passam (`exit 0`). |
| **AC-2D.04** | QEMU/OVMF `-smp 4` | `SMP_STRESS=OK CPUS=4` com 4 núcleos distintos alocando/liberando memória e incrementando contadores atômicos sem corrupção, preempção ativa em todos os cores, `isa-debug-exit=33`. |

---

## 6. Plano `eq-perf` por Sub-etapa

Executado no host após `PASS` funcional de cada sub-etapa (`GATE_EXTRAS="perf" ./scripts/verify.sh`), compilado com `-O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2`, fixado em `taskset -c 0` (aquecimento + mediana `>= 7` rodadas). Em CPUs Intel híbridas, `perf stat` deve usar eventos qualificados com PMU `cpu_core` (`cpu_core/cycles/`, `cpu_core/instructions/`, `cpu_core/branches/`, `cpu_core/branch-misses/`, `cpu_core/cache-references/`, `cpu_core/cache-misses/`), com fallback automático para eventos genéricos se `cpu_core` não existir. Coleta determinista complementar via `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes`.

| Sub-etapa | Benchmarks em `perf/bench_etapa2*.c` | Seção `perf/budget.json` | Alavancas principais |
|---|---|---|---|
| **2A** | `kformat` (strings/int/hex/ptr), `desc_encode_gdt_idt` | `etapa_2a` | Zero-alloc, tabela hex lookup, conversão base 10 sem divisão excessiva |
| **2B** | `acpi_parse_madt` (4/16/64 CPUs + ISOs) | `etapa_2b` | Checksum em loop simples autovetorizável/byte-stride, passagem única sobre MADT |
| **2C** | `pmm_alloc_free` (ordens 0 e 3), `slab_alloc_free` (32/128/1024 B), `vmm_map_unmap`, `ticket_spinlock` (uncontended/contended) | `etapa_2c` | Free lists intrusivas O(1), lookup de slab via máscara `& ~0xFFF`, `64B` alignment, `pause` hint |
| **2D** | `sched_pick_next` (1/4/16 threads em múltiplas prioridades) | `etapa_2d` | Bitmask `ready_mask` + `__builtin_ctz`, `TCB` intrusivo zero-alloc, `CpuLocal` alinhado `64B` |

Orçamentos anteriores (`benchmarks` da Etapa 0 e `etapa_1`) **não** podem ser relaxados.

---

## 7. Decisões Arquiteturais (ADRs)

### ADR-201: PMM — Buddy Allocator vs. Bitmap
- **Contexto:** O microkernel precisa alocar páginas de `4 KiB` rapidamente e também blocos físicos contíguos alinhados para DMA/pilhas.
- **Opções:** (a) Bitmap (1 bit/página, busca linear/hint para blocos contíguos); (b) Buddy Allocator (ordens `0..10`, free lists por ordem).
- **Decisão:** Opção (b) — **Buddy Allocator** protegido por `TicketSpinlock` + `irq_save`.
- **Consequências (+):** O(1) amortizado em ordem 0, O(log N) para splits/coalescência, entrega natural de blocos DMA contíguos alinhados.
- **Consequências (-):** Fragmentação interna se alocações forem não-potência de 2 (mitigada pelo Slab na 2C) e ~1 byte/página extra de metadados.

### ADR-202: Estado FPU/SSE — `fxsave`/`fxrstor` Eager vs. Lazy
- **Contexto:** Threads futuras e testes de ABI precisam preservar FPU/SSE entre trocas de contexto em SMP.
- **Opções:** (a) Lazy (`CR0.TS` + `#NM` sob demanda); (b) Eager (`fxsave`/`fxrstor` em todo `context_switch`).
- **Decisão:** Opção (b) — **Eager**.
- **Consequências (+):** Elimina bugs/corridas de ownership FPU em SMP, evita migração complexa de `#NM` e mitiga side-channel tipo Lazy FP restore (CVE-2018-3665).
- **Consequências (-):** Custo fixo por `context_switch` (~dezenas de ciclos em área `512B` alinhada `16B`). Kernel permanece `-mno-sse -mno-sse2 -mno-mmx`.

### ADR-203: `CpuLocal` e Alinhamento de Cache Line (`64B`)
- **Contexto:** Em SMP com 4+ núcleos, campos quentes (`tick_count`, `current_thread`, `preempt_count`, runqueue lock) compartilhando a mesma cache line degradam severamente por *false sharing*.
- **Decisão:** Alinhar `CpuLocal` e `TicketSpinlock` globais a `64B` (`_Alignof == 64`), apontados por `MSR IA32_GS_BASE` com `self` no offset `0`.
- **Consequências:** Zero *false sharing* entre cores; acesso Per-CPU em 1 instrução (`mov rax, gs:[offset]`). Custo pequeno de padding por core (`<= 1 KiB` total em 4 cores).

### ADR-204: `TicketSpinlock` + `irq_save` + Atomics C11 Freestanding
- **Contexto:** Spinlocks test-and-set simples sofrem starvation em SMP e sem `cli` causam deadlock contra handlers de IRQ no mesmo core.
- **Decisão:** `TicketSpinlock` FIFO usando `_Atomic` (`acquire`/`release`), `pause` hint e `irq_save`/`irq_restore` via HAL.
- **Consequências:** Fairness FIFO, zero dependência de libc e testável no host com `pthread` + ASan/UBSan.

### ADR-205: Runqueues Per-CPU O(1) sem Lock Global
- **Contexto:** Um lock global de escalonador vira gargalo imediato ao escalar além de 2–4 núcleos.
- **Decisão:** Runqueue multinível com bitmask (`__builtin_ctz`) e `TicketSpinlock` local por CPU; `idle` thread dedicada por núcleo.
- **Consequências:** Escalabilidade linear no caminho crítico (`sched_pick_next` sem contenção cross-CPU). Balanceamento dinâmico (*work stealing*) fica fora desta etapa.

---

## 8. Threat Model Leve (Etapa 2)

- **Ativos:** integridade da memória física/virtual do kernel, isolamento W^X/guard pages, consistência das runqueues SMP e estabilidade de diagnósticos em `#DF`/`kpanic`.
- **Entradas não confiáveis:** tabelas ACPI vindas do firmware (`RSDP`/`XSDT`/`MADT`), parâmetros de tamanho/alinhamento em `pmm`/`vmm`/`slab`, `error_code`/`CR2` e frames de pilha corrompidos durante `#PF`/`#DF`/`kpanic`.
- **Abuso / falha prevista e mitigação:**
  - *Tabelas ACPI malformadas/truncadas:* validação de assinatura, checksum mod 256, `rev >= 2`, `rec_len >= 2`, limite de capacidade sem truncamento e aritmética livre de overflow.
  - *Kernel stack overflow silencioso:* guard pages não-mapeadas antes e depois de cada pilha (`#PF`) e pilha dedicada **`IST1`** para `#DF`.
  - *Use-after-free via TLB obsoleto em SMP:* `tlb_shootdown` via IPI aguarda ack atômico de todos os cores ativos antes de devolver o frame ao PMM.
  - *Corrupção por `W+X`, double-free ou loop no unwind:* flags estritas no VMM (`VMM_ERR_WX`), validação de estado no Buddy/Slab e monotonicidade estrita/canonicidade de `RBP` no `kpanic`.
  - *Deadlock em spinlock/IRQ ou shootdown:* `irq_save`/`irq_restore` obrigatório e ordenação explícita fora do `shootdown_lock`.

---

## 9. Perguntas Abertas (Bloqueiam apenas o ponto indicado)

1. **ACPI v1.0 (`RSDT`) [2B]:** exigir `RSDP rev >= 2` (`XSDT`) como único caminho suportado ou incluir fallback para `RSDT` (32-bit) caso algum firmware futuro entregue rev 0?
2. **Fonte de calibração do APIC Timer [2B]:** fixar PIT canal 2 one-shot (sempre presente em QEMU q35) ou adicionar fallback/preferência para ACPI PM Timer?
3. **Pilha `IST2` para `#NMI` [2A/2B]:** manter apenas `IST1` para `#DF` nesta etapa ou já reservar `IST2` para `#NMI` (útil em panic broadcast SMP)?
4. **Reclaim de `MEM_REGION_RECLAIMABLE` [2C]:** manter `RECLAIMABLE` reservada por toda a Etapa 2 (conservador) ou devolvê-la ao Buddy após o término do parse ACPI?
5. **Balanceamento SMP pós-boot [2D]:** afinidade estática/round-robin na criação de threads é suficiente para o fechamento da 2D, deixando *work stealing* para etapa futura?
