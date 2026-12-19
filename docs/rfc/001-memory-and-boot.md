# RFC-001: Mapa de Memória Virtual, Permissões ELF e Contrato de Boot (`BootInfo`)

- **Status:** Draft (aguardando revisão / implementação da Etapa 0)
- **Escopo:** x86-64 (paginação de 4 níveis, 48-bit canonical)
- **Aplica-se a:** `arch/x86_64/`, `kernel/`, `boot/`

---

## 1. Contexto e Objetivo

O `ft_kernel` é um microkernel x86-64 em **C11 freestanding** + **NASM** (Clang + LLD), com boot UEFI nativo (`BOOTX64.EFI`). Antes de implementar PMM, VMM, GDT/IDT ou drivers, é necessário congelar:

1. O layout de endereçamento virtual canônico de 4 níveis (PML4).
2. As permissões estritas das seções/segmentos ELF do kernel (W^X).
3. O contrato de handover imutável entre bootloader e kernel (`BootInfo`).
4. As invariantes mínimas de segurança e depuração (UBSan freestanding + harness QEMU/OVMF).

---

## 2. Mapa de Endereçamento Virtual (4 níveis, 48-bit canonical)

Endereços virtuais válidos em modo longo de 48 bits devem estender o bit 47 (`0x0000_0000_0000_0000`–`0x0000_7FFF_FFFF_FFFF` e `0xFFFF_8000_0000_0000`–`0xFFFF_FFFF_FFFF_FFFF`). O intervalo intermediário é **não-canônico** e dispara `#GP(0)` na CPU.

| Faixa Virtual (inclusiva) | Tamanho | Proprietário | Permissões típicas |
|---|---|---|---|
| `0x0000000000000000` – `0x00000000003FFFFF` | 4 MiB | Guard / Null trap (não mapeado) | `---` |
| `0x0000000000400000` – `0x00007FFFFFFFFFFF` | ~128 TiB | User Space (Ring 3) | `U/S=1` conforme VMA |
| `0x0000800000000000` – `0xFFFF7FFFFFFFFFFF` | — | **Buraco não-canônico** | Inválido (`#GP`) |
| `0xFFFF800000000000` – `0xFFFF8FFFFFFFFFFF` | 1 TiB | HHDM (Higher-Half Direct Map da RAM física) | `RW-`, `NX` (supervisor) |
| `0xFFFF900000000000` – `0xFFFF9FFFFFFFFFFF` | 1 TiB | Heap dinâmico e pilhas de kernel (com guard pages) | `RW-`, `NX` (guard: `---`) |
| `0xFFFFFFFF80000000` – `0xFFFFFFFFFFFFFFFF` | 2 GiB | Binário do `ft_kernel` (`.text`, `.rodata`, `.data`, `.bss`) | Por seção (W^X) |

### Invariantes de Mapeamento
- **HHDM offset fixo:** `KERNEL_HHDM_BASE = 0xFFFF800000000000` (deve coincidir com `BootInfo.hhdm_offset` na Etapa 0/1).
- **Zero mapeamento em `0x0`:** a faixa abaixo de `0x400000` permanece não mapeada para capturar desreferência nula em Ring 0 e Ring 3.
- **Guard pages obrigatórias:** cada pilha de kernel alocada em `KERNEL_HEAP_BASE`+ possui pelo menos uma página de `4 KiB` não mapeada na base.
- **Modelo de código:** o kernel é compilado com `-mcmodel=kernel`, exigindo que todos os símbolos estáticos residam nos 2 GiB superiores (`0xFFFFFFFF80000000`–`0xFFFFFFFFFFFFFFFF`).

---

## 3. Permissões ELF e Layout do Linker (W^X)

O linker script `arch/x86_64/linker.ld` deve separar os segmentos `PT_LOAD` com alinhamento de página (`0x1000`) para garantir W^X estrito:

| Segmento / Seção | Alinhamento | Flags ELF | Flags de Página |
|---|---|---|---|
| `.text` (inclui `.text.boot`) | `4 KiB` | `PF_R \| PF_X` (`R-X`) | Present, RO, Exec |
| `.rodata` | `4 KiB` | `PF_R` (`R--`) | Present, RO, NX |
| `.data` | `4 KiB` | `PF_R \| PF_W` (`RW-`) | Present, RW, NX |
| `.bss` (inclui pilha inicial `.bss.stack`) | `4 KiB` | `PF_R \| PF_W` (`RW-`) | Present, RW, NX |

### Invariantes ELF
- Nenhum segmento `PT_LOAD` pode ter simultaneamente `PF_W` e `PF_X` (`W+X` proibido).
- `.text` não pode ser gravável; `.rodata` não pode ser gravável nem executável; `.data`/`.bss` não podem ser executáveis.
- Ponto de entrada (`ENTRY(_start)`) reside em `.text.boot` dentro da janela `0xFFFFFFFF80000000+`.
- Símbolos de fronteira exportados pelo linker: `__kernel_start`, `__text_start`, `__text_end`, `__rodata_start`, `__rodata_end`, `__data_start`, `__data_end`, `__bss_start`, `__bss_end`, `__kernel_end`.

---

## 4. Contrato de Handover `BootInfo`

O bootloader UEFI (`boot/`) comunica-se com o kernel **exclusivamente** por meio de uma estrutura `BootInfo` imutável passada como argumento `const BootInfo *info` em `kmain` (System V AMD64 ABI: registrador `rdi`).

### Requisitos do Contrato
- **Identificação e versionamento:** `magic` (valor fixo `FT_BOOT_INFO_MAGIC`) e `version` (`FT_BOOT_INFO_VERSION = 1`). Qualquer divergência deve abortar a inicialização de forma explícita.
- **Integridade básica:** `struct_size` igual a `sizeof(BootInfo)` para detectar skew de ABI entre `boot/` e `kernel/`.
- **HHDM:** `hhdm_offset` informando a base do Higher-Half Direct Map usada no handover.
- **Mapa de memória normalizado:** ponteiro + contagem para um array de descritores `MemoryRegion` (endereço físico base, tamanho em bytes, tipo normalizado), desacoplado de `EFI_MEMORY_DESCRIPTOR`.
- **ACPI:** endereço físico do `RSDP` (`rsdp_phys`, `0` se ausente).
- **Framebuffer GOP:** `FramebufferInfo` contendo endereço físico, largura, altura, pitch (bytes por linha), bits por pixel e ordem de máscara/formato de pixel.
- **Initrd:** `InitrdInfo` contendo endereço físico base e tamanho em bytes (`0` se ausente).
- **Imutabilidade:** o kernel trata `*info` e os arrays apontados por ele como somente leitura (`const`).

### Validação no Entry (`kmain`)
Antes de usar qualquer campo, `kmain` deve validar:
1. `info != NULL` e alinhamento mínimo de `8` bytes.
2. `info->magic == FT_BOOT_INFO_MAGIC`.
3. `info->version == FT_BOOT_INFO_VERSION`.
4. `info->struct_size == sizeof(BootInfo)`.
5. `info->hhdm_offset` canônico e `>= KERNEL_HHDM_BASE`.
6. Se `info->mmap.count > 0`, então `info->mmap.entries != NULL`.

---

## 5. Decisão Arquitetural (ADR)

### ADR-001: Layout Higher-Half com `HHDM` + `-mcmodel=kernel` + `BootInfo` normalizado
- **Contexto:** Precisamos mapear toda a RAM física, manter espaço para heap/guard pages, suportar binário kernel acima de `-2 GiB` e evitar acoplar o núcleo a tipos UEFI.
- **Opções:** (a) Identity map permanente + tipos UEFI no kernel; (b) Higher-Half (`HHDM` em `0xFFFF800000000000`, kernel em `0xFFFFFFFF80000000`) + `BootInfo` normalizado.
- **Decisão:** Opção (b).
- **Consequências (+):** Isola Ring 0/Ring 3, permite acesso O(1) a tabelas de página via HHDM, habilita `-mcmodel=kernel` e mantém `kernel/src/` independente de UEFI.
- **Consequências (-):** Exige que o bootloader configure tabelas de página higher-half e normalize `EFI_MEMORY_DESCRIPTOR` antes do salto para `_start`.

### ADR-002: UBSan Freestanding com Handlers Mínimos
- **Contexto:** Compilar com `-fsanitize=undefined` captura UB em tempo de execução, mas em ambiente freestanding não há `libubsan`.
- **Decisão:** Implementar apenas o conjunto mínimo de símbolos `__ubsan_handle_*` em `kernel/src/ubsan.c` (ou par header/source), delegando o panic/log a um callback desacoplado de hardware.
- **Consequências:** Zero dependência de libc/runtime externo; qualquer UB aciona falha determinista (diagnóstico serial + halt/exit QEMU em teste).

---

## 6. Consequências e Segurança (Invariantes)

- Toda tentativa de escrita em `.text`/`.rodata` ou execução em `.data`/`.bss` falha no hardware assim que a paginação do kernel aplicar as flags ELF.
- Endereços não-canônicos nunca são aceitos em constantes ou interfaces de mapeamento (`_Static_assert` em compile-time).
- O kernel é compilado com `-mno-red-zone -mno-mmx -mno-sse -mno-sse2 -fno-omit-frame-pointer` para segurança de interrupção e stack unwind confiável no GDB.
