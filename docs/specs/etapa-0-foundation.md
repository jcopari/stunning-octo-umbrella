# Spec: Etapa 0 — Fundação de Engenharia, Sanitizers e Contrato de Boot

- **Referência:** [RFC-001](../rfc/001-memory-and-boot.md)
- **Status:** Draft (pronta para implementação após revisão)
- **Escopo:** Contrato formal, layout ELF, runtime UBSan mínimo, `klib` freestanding, entry mínima `kmain`, harness QEMU/OVMF + GDB.
- **Fora de escopo:** Bootloader UEFI completo (`boot/`), PMM/VMM dinâmico, GDT/IDT/APIC, SMP, drivers e userspace.

---

## 1. Módulos, Arquivos e Fronteiras

Dependências seguem direção única (sem ciclos): `arch/x86_64` → `kernel/include` ← `kernel/src`. `kernel/src` **não** inclui headers de hardware fora de `arch/`.

| Caminho | Responsabilidade | Pode depender de |
|---|---|---|
| `kernel/include/memory_map.h` | Constantes do mapa virtual 48-bit, validação canônica e `_Static_assert` | `<stdint.h>` |
| `kernel/include/boot_info.h` | Tipos e invariantes de `BootInfo`, `MemoryRegion`, `FramebufferInfo`, `InitrdInfo` | `<stddef.h>`, `<stdint.h>`, `<stdbool.h>` |
| `kernel/include/klib.h` | Contrato de `memcpy`, `memset`, `memmove`, `memcmp`, `strlen` | `<stddef.h>`, `<stdint.h>` |
| `kernel/include/ubsan.h` | Contrato do runtime mínimo UBSan e callback de falha (`UbsanPanicFn`) | `<stddef.h>`, `<stdint.h>` |
| `kernel/include/kernel.h` | Assinatura pública de `kmain(const BootInfo *info)` e códigos de status de boot | `boot_info.h` |
| `kernel/src/klib.c` | Implementação freestanding pura de `klib` | `klib.h` |
| `kernel/src/ubsan.c` | Handlers `__ubsan_handle_*` mínimos (sem I/O direto) | `ubsan.h`, `klib.h` (opcional) |
| `kernel/src/kmain.c` | Validação do contrato `BootInfo` e ponto de entrada lógico do núcleo | `kernel.h`, `boot_info.h`, `memory_map.h`, `ubsan.h` |
| `arch/x86_64/include/arch_halt.h` | Declaração mínima de halt/saída serial/debug-exit para `entry` | `<stdint.h>` |
| `arch/x86_64/linker.ld` | Layout higher-half (`0xFFFFFFFF80000000`) com segmentos `PT_LOAD` W^X | — |
| `arch/x86_64/entry.asm` | Stub `_start` (NASM): desabilita interrupções, configura stack `.bss`, chama `kmain(rdi)` | `linker.ld` |
| `Makefile` | Targets `kernel`, `test-host`, `clean`, `qemu` | `clang`, `ld.lld`, `nasm` |
| `scripts/check-elf.sh` | Validador estático de segmentos ELF (`R-X`, `R--`, `RW-`, sem `W+X`, entry higher-half) | `readelf` / `llvm-readelf` |
| `scripts/run-qemu-test.sh` | Harness QEMU + OVMF + serial + `isa-debug-exit` (`iobase=0xf4,iosize=0x04`) | `qemu-system-x86_64`, OVMF |
| `.gdbinit` | Configuração GDB para debug de `build/kernel.elf` via stub QEMU (`target remote :1234`) | `gdb` |
| `tests/` | Testes unitários de host para `klib`, validação de `BootInfo`, invariantes `memory_map` e UBSan | `kernel/include/*`, `kernel/src/*` |

> **Nota sobre limites de estrutura (`AGENTS.md`):** funções ≤ 30 linhas, arquivos ≤ 300 linhas, aninhamento ≤ 3, parâmetros ≤ 4. O runtime UBSan (`kernel/src/ubsan.c`) deve manter cada handler curto (≤ 15 linhas) delegando a um helper `static` único de reporte.

---

## 2. Contratos de Interface e Invariantes

### 2.1 `kernel/include/memory_map.h`

```c
#define KERNEL_USER_BASE      UINT64_C(0x0000000000400000)
#define KERNEL_USER_END       UINT64_C(0x00007FFFFFFFFFFF)

#define KERNEL_HHDM_BASE      UINT64_C(0xFFFF800000000000)
#define KERNEL_HHDM_END       UINT64_C(0xFFFF8FFFFFFFFFFF)

#define KERNEL_HEAP_BASE      UINT64_C(0xFFFF900000000000)
#define KERNEL_HEAP_END       UINT64_C(0xFFFF9FFFFFFFFFFF)

#define KERNEL_IMAGE_BASE     UINT64_C(0xFFFFFFFF80000000)
#define KERNEL_IMAGE_END      UINT64_C(0xFFFFFFFFFFFFFFFF)

#define KERNEL_PAGE_SIZE      UINT64_C(0x1000)
```

Invariantes obrigatórios em tempo de compilação (`_Static_assert`):
- Macro/função `inline` `is_canonical_addr(uint64_t addr)`: verifica se os bits `[63:47]` são todos `0` ou todos `1`.
- Todos os limites `USER`, `HHDM`, `HEAP` e `IMAGE` são canônicos, com `BASE < END`.
- Faixas estritamente ordenadas e disjuntas: `USER_END < HHDM_BASE`, `HHDM_END < HEAP_BASE`, `HEAP_END < IMAGE_BASE`.
- `KERNEL_USER_BASE`, `KERNEL_HHDM_BASE`, `KERNEL_HEAP_BASE` e `KERNEL_IMAGE_BASE` alinhados a `KERNEL_PAGE_SIZE` (`0x1000`).

### 2.2 `kernel/include/boot_info.h`

```c
#define FT_BOOT_INFO_MAGIC    UINT64_C(0x46545F4B45524E30) /* "FT_KERN0" */
#define FT_BOOT_INFO_VERSION  UINT32_C(1)

typedef enum MemoryRegionKind {
    MEM_REGION_RESERVED = 0,
    MEM_REGION_USABLE = 1,
    MEM_REGION_RECLAIMABLE = 2,
    MEM_REGION_MMIO = 3,
    MEM_REGION_KERNEL_AND_MODULES = 4,
    MEM_REGION_FRAMEBUFFER = 5,
} MemoryRegionKind;

typedef struct MemoryRegion {
    uint64_t phys_base;
    uint64_t length;
    MemoryRegionKind kind;
    uint32_t reserved;
} MemoryRegion;

typedef struct MemoryMap {
    const MemoryRegion *entries;
    uint64_t count;
} MemoryMap;

typedef enum PixelFormat {
    PIXEL_FORMAT_UNKNOWN = 0,
    PIXEL_FORMAT_RGBX8888 = 1,
    PIXEL_FORMAT_BGRX8888 = 2,
} PixelFormat;

typedef struct FramebufferInfo {
    uint64_t phys_base;
    uint32_t width;
    uint32_t height;
    uint32_t pitch;
    uint32_t bpp;
    PixelFormat format;
} FramebufferInfo;

typedef struct InitrdInfo {
    uint64_t phys_base;
    uint64_t size;
} InitrdInfo;

typedef struct BootInfo {
    uint64_t magic;
    uint32_t version;
    uint32_t struct_size;
    uint64_t hhdm_offset;
    uint64_t rsdp_phys;
    MemoryMap mmap;
    FramebufferInfo framebuffer;
    InitrdInfo initrd;
} BootInfo;
```

Invariantes (`_Static_assert`):
- `_Static_assert(sizeof(MemoryRegion) == 24, "MemoryRegion ABI");`
- `_Static_assert(_Alignof(BootInfo) <= 8, "BootInfo alignment");`
- Campos `reserved` sempre zerados pelo produtor (`boot/`).
- Função pura de validação declarada em `boot_info.h`:
  ```c
  typedef enum BootInfoError {
      BOOT_INFO_OK = 0,
      BOOT_INFO_ERR_NULL = 1,
      BOOT_INFO_ERR_ALIGNMENT = 2,
      BOOT_INFO_ERR_MAGIC = 3,
      BOOT_INFO_ERR_VERSION = 4,
      BOOT_INFO_ERR_SIZE = 5,
      BOOT_INFO_ERR_HHDM = 6,
      BOOT_INFO_ERR_MMAP = 7,
  } BootInfoError;

  BootInfoError boot_info_validate(const BootInfo *info);
  ```

### 2.3 `kernel/include/klib.h`

```c
void *memcpy(void *restrict dst, const void *restrict src, size_t n);
void *memset(void *dst, int value, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *lhs, const void *rhs, size_t n);
size_t strlen(const char *str);
```

Invariantes:
- `memmove` deve tratar corretamente regiões sobrepostas (`dst < src`, `dst > src`, `dst == src`, `n == 0`).
- `memcpy`, `memset`, `memmove` retornam `dst`.
- `memcmp` compara bytes como `unsigned char`.
- `strlen` conta bytes até o terminador `'\0'` (não incluído).
- Nenhuma função aloca memória ou depende de headers da libc além de `<stddef.h>`/`<stdint.h>`.

### 2.4 `kernel/include/ubsan.h`

Estruturas de metadados compatíveis com Clang UBSan freestanding:
- `typedef struct UbsanSourceLocation { const char *filename; uint32_t line; uint32_t column; } UbsanSourceLocation;`
- `typedef struct UbsanTypeDescriptor { uint16_t kind; uint16_t info; char name[1]; } UbsanTypeDescriptor;`
- `typedef struct UbsanEvent { const char *kind; const UbsanSourceLocation *loc; } UbsanEvent;`
- `typedef void (*UbsanPanicFn)(const UbsanEvent *event);`
- `void ubsan_set_handler(UbsanPanicFn handler);`

Símbolos mínimos obrigatórios em `kernel/src/ubsan.c` (exportados com linkage externo para satisfazer `-fsanitize=undefined`):
- `__ubsan_handle_type_mismatch_v1`
- `__ubsan_handle_add_overflow`
- `__ubsan_handle_sub_overflow`
- `__ubsan_handle_mul_overflow`
- `__ubsan_handle_negate_overflow`
- `__ubsan_handle_divrem_overflow`
- `__ubsan_handle_shift_out_of_bounds`
- `__ubsan_handle_out_of_bounds`
- `__ubsan_handle_pointer_overflow`
- `__ubsan_handle_builtin_unreachable`
- `__ubsan_handle_load_invalid_value`
- `__ubsan_handle_nonnull_arg`

> Se algum símbolo adicional de UBSan for emitido pelo Clang durante `make kernel`, ele deve ser adicionado em `ubsan.c` seguindo o mesmo padrão de delegação ao helper `static`.

### 2.5 `kernel/include/kernel.h`

```c
BootInfoError kmain(const BootInfo *info);
```

- `kmain` recebe `const BootInfo *info` em `rdi`.
- Retorna `BootInfoError` (ou `BOOT_INFO_OK` após inicializar o estágio mínimo de boot). Na Etapa 0, `entry.asm` trata retorno `!= 0` com halt/debug-exit de falha e retorno `== 0` com sinal de boot OK em modo teste (ou loop `cli; hlt`).

---

## 3. Critérios de Aceite (Testáveis)

| ID | Critério | Como verificar |
|---|---|---|
| **AC-01** | `build/kernel.elf` compila com Clang + LLD usando `-std=c11 -ffreestanding -nostdlib -Wall -Wextra -Werror -mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel -fno-omit-frame-pointer -fsanitize=undefined` sem warnings nem erros. | `make kernel` (exit 0) |
| **AC-02** | Permissões ELF W^X estritas: `.text` é `R-X`, `.rodata` é `R--`, `.data` e `.bss` são `RW-`. Nenhum segmento `PT_LOAD` possui `PF_W \| PF_X`. | `./scripts/check-elf.sh build/kernel.elf` (exit 0) |
| **AC-03** | Endereço de entrada `_start` e todos os símbolos `PT_LOAD` residem em `>= 0xFFFFFFFF80000000`. | `./scripts/check-elf.sh build/kernel.elf` (exit 0) |
| **AC-04** | Constantes de `memory_map.h` passam em todos os `_Static_assert` de faixa canônica, ordenação disjunta e alinhamento de `4 KiB`. | Compilação em `make kernel` e `make test-host` |
| **AC-05** | `boot_info_validate` aceita um `BootInfo` válido e rejeita cada erro (`NULL`, desalinhado, magic inválido, version inválida, `struct_size` divergente, `hhdm_offset` inválido/não-canônico, `mmap.count > 0 && mmap.entries == NULL`). | `make test-host` |
| **AC-06** | `klib` (`memcpy`, `memset`, `memmove`, `memcmp`, `strlen`) passa em testes unitários no host cobrindo `n == 0`, sobreposição forward/backward em `memmove`, bytes `> 0x7F` em `memcmp` e strings vazias/normais em `strlen`. | `make test-host` |
| **AC-07** | Runtime UBSan fornece todos os handlers `__ubsan_handle_*` referenciados por `build/kernel.elf` e, no host, um teste comprova que o callback registrado via `ubsan_set_handler` é invocado ao disparar um handler. | `make kernel` (link sem símbolos indefinidos) + `make test-host` |
| **AC-08** | `kernel/src/` não contém includes de hardware nem dependência de `libc` (apenas headers freestanding `<stddef.h>`, `<stdint.h>`, `<stdbool.h>` e `kernel/include/*`). | `clang-tidy` / revisão + `make kernel` |
| **AC-09** | Harness `scripts/run-qemu-test.sh` existe, é executável e configura OVMF, saída serial (`-serial stdio` ou arquivo) e `-device isa-debug-exit,iobase=0xf4,iosize=0x04`; `.gdbinit` existe e aponta para `build/kernel.elf` e `:1234`. | Verificação estática em `scripts/verify.sh` |
| **AC-10** | Formatação e análise estática passam sem erros (`clang-format --dry-run --Werror`, `clang-tidy` com `WarningsAsErrors: '*'`). | `GATE_LEVEL=full ./scripts/verify.sh` (exit 0) |
| **AC-11** | *(Pendente de ambiente — não bloqueia validação estática)* Quando `qemu-system-x86_64` e OVMF estiverem instalados no host, `scripts/run-qemu-test.sh` deve bootar o kernel, capturar saída serial e sair via `isa-debug-exit` com código de sucesso. | `GATE_LEVEL=full ./scripts/verify.sh` em host com QEMU/OVMF |

---

## 4. Threat Model Leve e Invariantes de Falha

- **Ativos:** integridade do mapa virtual do kernel, invariantes W^X das seções ELF, confiabilidade do `BootInfo` vindo do estágio UEFI.
- **Entradas não confiáveis / corrompidas:** ponteiro `BootInfo *` nulo, desalinhado, com `magic`/`version`/`struct_size` adulterados, `hhdm_offset` não-canônico ou `mmap.entries == NULL` com `count > 0`.
- **Falhas previstas e mitigação:**
  - *Endereço não-canônico:* rejeitado em compile-time (`_Static_assert`) para constantes e em runtime (`is_canonical_addr`) em `boot_info_validate`.
  - *`BootInfo` inválido ou skew de ABI:* `kmain` retorna `BootInfoError != BOOT_INFO_OK` antes de desreferenciar qualquer subestrutura.
  - *Sobreposição em `memmove`:* implementação escolhe direção de cópia conforme `dst < src` vs `dst > src` para evitar corrupção silenciosa.
  - *Execução de dados / escrita em código:* mitigada por segmentos `PT_LOAD` separados (`R-X`, `R--`, `RW-`) verificados no gate por `scripts/check-elf.sh`.
  - *Comportamento indefinido (UB) em Ring 0:* capturado por `-fsanitize=undefined` + handlers mínimos em `ubsan.c`, que invocam o callback de panic/halt sem continuar execução corrompida.

---

## 5. Perguntas Abertas

1. **[Não bloqueia Etapa 0 — bloqueia Etapa 1/Bootloader]** Qual firmware/OVMF path será padronizado no ambiente de CI/host (`OVMF_CODE.fd` / `OVMF_VARS.fd`) quando `qemu-system-x86_64` for instalado?
2. **[Não bloqueia Etapa 0]** Em `entry.asm`, a saída de teste via porta `0xf4` (`isa-debug-exit`) deve ser condicionada a uma flag de build (ex.: `-DKERNEL_TEST_EXIT`) para não ficar ativa em builds de produção?
