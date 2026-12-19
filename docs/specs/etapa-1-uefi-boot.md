# Spec: Etapa 1 — Bootloader UEFI Nativo (`BOOTX64.EFI`)

- **Referências:** [RFC-001](../rfc/001-memory-and-boot.md), [Etapa 0](etapa-0-foundation.md), [AGENTS.md](../../AGENTS.md), [LESSONS.md](../LESSONS.md)
- **Status:** Approved (decisões fechadas e QEMU 11.1.4 + OVMF verificados no host)
- **Escopo:** Aplicação PE/COFF UEFI (`BOOTX64.EFI`), carga ELF64 W^X, normalização de mapa de memória, paginação 4 níveis (`PML4` + HHDM), handover (`ExitBootServices` + `CR3`/`EFER.NXE`/`CR0.WP`), itens herdados da Etapa 0 (`linker.ld`, `arch_halt.h`, `esp.img`, QEMU/OVMF) e plano `eq-perf`.
- **Fora de escopo:** PMM/VMM dinâmico do kernel, GDT/IDT/APIC, SMP, drivers de hardware e userspace (Etapas 2+).

---

## 1. Módulos, Fronteiras e Dependências (DAG sem ciclos)

A lógica pura de `boot/` é isolada da cola UEFI via interfaces/alocadores injetados, permitindo testes unitários no host com ASan/UBSan e benchmarks `eq-perf`. `boot/` reutiliza `kernel/include/boot_info.h` e `kernel/include/memory_map.h` como fonte única de ABI (zero duplicação).

```mermaid
flowchart TD
    EFI_MAIN["boot/src/efi_main.c"] --> UEFI_H["boot/include/uefi.h"]
    EFI_MAIN --> EFI_FS["boot/src/efi_fs.c"]
    EFI_MAIN --> EFI_GOP["boot/src/efi_gop.c"]
    EFI_MAIN --> ELF["boot/src/elf_loader.c"]
    EFI_MAIN --> MMAP["boot/src/mmap_norm.c"]
    EFI_MAIN --> PAGING["boot/src/paging_builder.c"]
    EFI_MAIN --> HANDOVER["boot/src/handover.asm"]
    EFI_FS --> UEFI_H
    EFI_GOP --> UEFI_H
    EFI_GOP --> BOOT_INFO["kernel/include/boot_info.h"]
    ELF --> MEM_MAP["kernel/include/memory_map.h"]
    MMAP --> BOOT_INFO
    PAGING --> MEM_MAP
    PAGING --> ELF
```

| Caminho | Tipo | Responsabilidade | Dependências permitidas |
|---|---|---|---|
| `boot/include/uefi.h` | Contrato UEFI | Tipos/GUIDs mínimos (`EFI_SYSTEM_TABLE`, `EFI_BOOT_SERVICES`, `SimpleFS`, `File`, `LoadedImage`, `GOP`, ACPI 2.0) | `<stddef.h>`, `<stdint.h>`, `<stdbool.h>` |
| `boot/include/elf_loader.h` | Contrato puro | Estruturas ELF64 (`Ehdr`, `Phdr`), `LoadedSegment`, `LoadedKernel`, `ElfLoadError` | `<stddef.h>`, `<stdint.h>`, `memory_map.h` |
| `boot/src/elf_loader.c` | Lógica pura (host) | Validação ELF64, alocação contígua via callback, cópia `PT_LOAD`, zero `.bss`, W^X | `elf_loader.h`, callback de cópia/zero ou `klib.h` |
| `boot/include/mmap_norm.h` | Contrato puro | `MmapDescInput`, `MmapNormResult`, `MmapNormError`, códigos de `EFI_MEMORY_TYPE` usados | `<stddef.h>`, `<stdint.h>`, `boot_info.h` |
| `boot/src/mmap_norm.c` | Lógica pura (host) | Mapeamento de tipo, filtro de tamanho zero, ordenação e fusão de regiões adjacentes | `mmap_norm.h` |
| `boot/include/paging_builder.h` | Contrato puro | Flags PTE/PDE (`PTE_PRESENT`, `PTE_RW`, `PTE_PS`, `PTE_NX`), `PageAllocOps`, `PagingRequest`, `PagingError` | `<stddef.h>`, `<stdint.h>`, `memory_map.h`, `elf_loader.h` |
| `boot/src/paging_builder.c` | Lógica pura (host) | Construção de `PML4` (identity de transição, HHDM 2 MiB, kernel 4 KiB W^X) | `paging_builder.h` |
| `boot/include/efi_fs.h` / `boot/src/efi_fs.c` | Cola UEFI | Abrir volume FAT32 de boot, obter tamanho via `EFI_FILE_INFO`, ler arquivo em `AllocatePages()` | `uefi.h` |
| `boot/include/efi_gop.h` / `boot/src/efi_gop.c` | Cola UEFI | Consultar GOP → `FramebufferInfo` e localizar RSDP ACPI 2.0 na `ConfigurationTable` | `uefi.h`, `boot_info.h` |
| `boot/src/efi_main.c` | Cola UEFI | Orquestrar coleta, carga ELF, paginação, `GetMemoryMap`/`ExitBootServices` (retry) e chamar `handover` | Todos `boot/include/*`, `boot_info.h`, `memory_map.h` |
| `boot/src/handover.asm` | NASM (`win64`) | `cli`, `EFER.NXE=1`, `CR0.WP=1`, troca `CR3`, pilha, `rdi = boot_info_hhdm`, `jmp entry_virt` | ABI definida em `boot/include/handover.h` |
| `boot/include/handover.h` | Contrato ABI | Struct `HandoverParams` e assinatura `void __attribute__((noreturn)) boot_handover(const HandoverParams *p)` | `<stdint.h>` |
| `arch/x86_64/linker.ld` | Alteração (Etapa 0) | Seção `.text.boot` no início de `.text` e símbolos de fronteira (`__kernel_start`..`__kernel_end`) | — |
| `arch/x86_64/include/arch_halt.h` | Novo (Etapa 0) | `arch_halt_forever`, `arch_debug_exit` (`-DKERNEL_TEST_EXIT`), leitores `CR0`/`CR3`/`EFER` para validação | `<stdint.h>` |
| `arch/x86_64/entry.asm` | Alteração (Etapa 0) | Colocar `_start` em `.text.boot`; sob `-DKERNEL_TEST_EXIT` validar CPU/estado e emitir `isa-debug-exit` | `linker.ld`, `arch_halt.h` (porta `0xf4`) |
| `scripts/run-qemu-test.sh` | Alteração (Etapa 0) | Autodetecção `OVMF_CODE` (Arch/CachyOS e Debian/Ubuntu), boot de `build/esp.img`, `timeout` | `qemu-system-x86_64`, OVMF |
| `scripts/verify.sh` | Alteração | `BOOTX64.EFI` + `check-pe` + símbolos ELF + `esp.img` + QEMU em `GATE_LEVEL=full` + `-Iboot/include` no `clang-tidy` | `llvm-readobj`, `readelf`, `mtools` |
| `tests/test_boot_*.c` | Testes host | Testes unitários ASan/UBSan de `elf_loader`, `mmap_norm` e `paging_builder` + integração `BootInfo` | `boot/include/*`, `boot/src/{elf_loader,mmap_norm,paging_builder}.c` |

> **Limites estruturais (`AGENTS.md`):** arquivo `<= 300` linhas · função `<= 30` linhas · aninhamento `<= 3` · parâmetros `<= 4` (usar structs tipadas abaixo) · internos `static` · zero ciclos de include.

---

## 2. Compilação e ABI (`BOOTX64.EFI` e Kernel)

### 2.1 Build PE/COFF de `BOOTX64.EFI`
- Compilador C: `clang --target=x86_64-unknown-windows -std=c11 -O2 -ffreestanding -fno-builtin -fno-strict-aliasing -fno-stack-protector -mno-red-zone -mno-stack-arg-probe -Wall -Wextra -Werror -Iboot/include -Ikernel/include`
- Assembler: `nasm -f win64 boot/src/handover.asm -o build/boot/handover.obj`
- Linker: `lld-link /subsystem:efi_application /entry:efi_main /nodefaultlib /out:build/BOOTX64.EFI <objs>`
- Observações de toolchain:
  - `-fno-stack-protector` evita `__stack_chk_fail` (ver [LESSONS.md](../LESSONS.md)).
  - `-mno-stack-arg-probe` evita emissão de `___chkstk_ms` pelo target Windows do Clang.
  - Objetos UEFI (`build/boot/*.obj`, COFF64) são compilados separadamente dos objetos do kernel (ELF64). Se `klib.c` for reutilizado no boot, compilar uma cópia própria em `build/boot/klib.obj`.
  - Fronteira de ABI: `efi_main` e ponteiros UEFI usam MS x64 ABI (padrão de `--target=x86_64-unknown-windows`). O kernel `_start`/`kmain` usa System V AMD64 ABI (`rdi = const BootInfo *info`). `handover.asm` faz a ponte explícita (`rcx = const HandoverParams *` → `rdi = params->boot_info_virt`).

### 2.2 Imagem FAT32 (`build/esp.img`)
- Gerada automaticamente pelo target `make esp` (ferramentas verificadas no host: `mkfs.fat`, `mmd`, `mcopy`):
  1. Criar arquivo raw de 64 MiB (`truncate -s 64M build/esp.img`).
  2. `mkfs.fat -F 32 build/esp.img`.
  3. `mmd -i build/esp.img ::/EFI ::/EFI/BOOT`.
  4. `mcopy -i build/esp.img build/BOOTX64.EFI ::/EFI/BOOT/BOOTX64.EFI`.
  5. `mcopy -i build/esp.img build/kernel.elf ::/kernel.elf`.
  6. `mcopy -i build/esp.img build/initrd.tar ::/initrd.tar` (se ausente, gerar um arquivo ustar mínimo determinista em `build/initrd.tar`).

---

## 3. Contratos e Invariantes

### 3.1 `boot/include/uefi.h`
Define estritamente o necessário (sem gnu-efi/edk2):
- Tipos base: `BOOLEAN`, `INTN`, `UINTN`, `UINT8`..`UINT64`, `CHAR16`, `VOID`, `EFI_STATUS`, `EFI_HANDLE`, `EFI_PHYSICAL_ADDRESS`, `EFI_VIRTUAL_ADDRESS`, `EFI_GUID`, `EFI_TABLE_HEADER`.
- Códigos de status: `EFI_SUCCESS (0)`, `EFI_INVALID_PARAMETER`, `EFI_UNSUPPORTED`, `EFI_BUFFER_TOO_SMALL`, `EFI_NOT_FOUND`, `EFI_OUT_OF_RESOURCES`, `EFI_LOAD_ERROR`, `EFI_DEVICE_ERROR`.
- `EFI_MEMORY_TYPE` (0..14): `EfiReservedMemoryType`, `EfiLoaderCode`, `EfiLoaderData`, `EfiBootServicesCode`, `EfiBootServicesData`, `EfiRuntimeServicesCode`, `EfiRuntimeServicesData`, `EfiConventionalMemory`, `EfiUnusableMemory`, `EfiACPIReclaimMemory`, `EfiACPIMemoryNVS`, `EfiMemoryMappedIO`, `EfiMemoryMappedIOPortSpace`, `EfiPalCode`, `EfiPersistentMemory`.
- `EFI_ALLOCATE_TYPE`: `AllocateAnyPages`, `AllocateMaxAddress`, `AllocateAddress`.
- Tabelas/Protocolos com padding explícito (`VOID *pad_*` documentado) preservando offsets exatos da especificação UEFI 2.x x64:
  - `EFI_MEMORY_DESCRIPTOR`, `EFI_CONFIGURATION_TABLE`, `EFI_SYSTEM_TABLE`
  - `EFI_BOOT_SERVICES`: `AllocatePages`, `FreePages`, `GetMemoryMap`, `AllocatePool`, `FreePool`, `HandleProtocol`, `ExitBootServices`, `LocateProtocol`
  - `EFI_LOADED_IMAGE_PROTOCOL` (`DeviceHandle`)
  - `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL` (`OpenVolume`)
  - `EFI_FILE_PROTOCOL` (`Open`, `Close`, `Read`, `GetInfo`) + `EFI_FILE_INFO`
  - `EFI_GRAPHICS_OUTPUT_PROTOCOL` (`Mode` → `FrameBufferBase`, `FrameBufferSize`, `Info` → `HorizontalResolution`, `VerticalResolution`, `PixelFormat`, `PixelsPerScanLine`)
- GUIDs (`static const EFI_GUID`):
  - `EFI_ACPI_20_TABLE_GUID`: `{0x8868e871, 0xe4f1, 0x11d3, {0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81}}`
  - `EFI_GRAPHICS_OUTPUT_PROTOCOL_GUID`: `{0x9042a9de, 0x23dc, 0x4a38, {0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a}}`
  - `EFI_SIMPLE_FILE_SYSTEM_PROTOCOL_GUID`: `{0x964e5b22, 0x6459, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}}`
  - `EFI_LOADED_IMAGE_PROTOCOL_GUID`: `{0x5b1b31a1, 0x9562, 0x11d2, {0x8e, 0x3f, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}}`
  - `EFI_FILE_INFO_GUID`: `{0x09576e92, 0x6d3f, 0x11d2, {0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b}}`
- `_Static_assert` obrigatórios para `sizeof(EFI_GUID) == 16`, `sizeof(EFI_TABLE_HEADER) == 24` e alinhamento de structs de ABI.

### 3.2 `boot/include/elf_loader.h`
```c
#define ELF_MAX_LOAD_SEGMENTS 16U

#define ELF_PF_X UINT32_C(0x1)
#define ELF_PF_W UINT32_C(0x2)
#define ELF_PF_R UINT32_C(0x4)

typedef enum ElfLoadError {
    ELF_LOAD_OK = 0,
    ELF_LOAD_ERR_NULL = 1,
    ELF_LOAD_ERR_TRUNCATED = 2,
    ELF_LOAD_ERR_MAGIC = 3,
    ELF_LOAD_ERR_FORMAT = 4,     /* != ELF64/LE/EV_CURRENT/ET_EXEC/EM_X86_64 */
    ELF_LOAD_ERR_PHDR_BOUNDS = 5,
    ELF_LOAD_ERR_WX_VIOLATION = 6,
    ELF_LOAD_ERR_VADDR_RANGE = 7, /* < KERNEL_IMAGE_BASE ou nao-canonico */
    ELF_LOAD_ERR_OVERFLOW = 8,
    ELF_LOAD_ERR_SEGMENT_COUNT = 9,
    ELF_LOAD_ERR_ALLOC = 10,
} ElfLoadError;

typedef struct ElfBuffer {
    const uint8_t *data;
    size_t size;
} ElfBuffer;

typedef struct LoadedSegment {
    uint64_t virt_start; /* alinhado a KERNEL_PAGE_SIZE */
    uint64_t phys_start; /* alinhado a KERNEL_PAGE_SIZE */
    uint64_t page_count;
    uint32_t flags;      /* PF_R, PF_W, PF_X (nunca W|X) */
    uint32_t reserved;
} LoadedSegment;

typedef struct LoadedKernel {
    uint64_t entry_virt;
    uint64_t virt_base;
    uint64_t phys_base;
    uint64_t total_pages;
    size_t segment_count;
    LoadedSegment segments[ELF_MAX_LOAD_SEGMENTS];
} LoadedKernel;

typedef struct ElfAllocOps {
    void *ctx;
    int (*alloc_pages)(void *ctx, size_t pages, uint64_t *out_phys);
    void *(*phys_to_ptr)(void *ctx, uint64_t phys);
} ElfAllocOps;

ElfLoadError elf_load_kernel(const ElfBuffer *buf,
                             const ElfAllocOps *alloc,
                             LoadedKernel *out);
```
Regras e invariantes:
- Rejeita `p_filesz > p_memsz`, `p_offset + p_filesz > buf->size` (checado com subtração segura contra overflow) e qualquer segmento `PT_LOAD` com `p_flags & (PF_W | PF_X) == (PF_W | PF_X)`.
- Rejeita `p_vaddr < KERNEL_IMAGE_BASE`, endereço não-canônico ou `p_vaddr + p_memsz` com overflow.
- Aloca frames físicos contíguos suficientes para `[align_down(min_vaddr, 4K), align_up(max_vaddr, 4K))`.
- Copia `p_filesz` bytes e zera todo o restante da faixa alocada (inclui `.bss` e padding até fronteira de página).
- Preenche `out->segments[]` com alinhamento de `4 KiB`; `out->entry_virt` deve cair dentro de um segmento `PT_LOAD` com `PF_X`.
- Se duas seções `PT_LOAD` adjacentes compartilharem a mesma página de 4 KiB, retornar `ELF_LOAD_ERR_VADDR_RANGE` (garante W^X por página).

### 3.3 `boot/include/mmap_norm.h`
```c
typedef enum MmapNormError {
    MMAP_NORM_OK = 0,
    MMAP_NORM_ERR_NULL = 1,
    MMAP_NORM_ERR_DESC_SIZE = 2, /* desc_size < sizeof(EfiMemoryDescLite) */
    MMAP_NORM_ERR_ALIGNMENT = 3, /* phys_base nao multiplo de 4K */
    MMAP_NORM_ERR_OVERFLOW = 4,  /* num_pages * 4096 ou phys_base + len */
    MMAP_NORM_ERR_CAPACITY = 5,  /* sem truncamento silencioso */
    MMAP_NORM_ERR_OVERLAP = 6,   /* regioes sobrepostas com tipos distintos */
} MmapNormError;

typedef struct MmapRawInput {
    const uint8_t *buf;
    size_t buf_size;
    size_t desc_size;
} MmapRawInput;

typedef struct MmapOutBuffer {
    MemoryRegion *entries;
    size_t capacity;
    size_t count;
    uint64_t max_ram_end; /* maior phys_base+length de regioes RAM/reclaim/kernel */
} MmapOutBuffer;

MemoryRegionKind mmap_kind_from_efi(uint32_t efi_type);
MmapNormError mmap_normalize(const MmapRawInput *in, MmapOutBuffer *out);
```
Regras de conversão `EFI_MEMORY_TYPE → MemoryRegionKind`:
- `EfiConventionalMemory (7)` → `MEM_REGION_USABLE`
- `EfiLoaderCode (1)`, `EfiLoaderData (2)` → `MEM_REGION_KERNEL_AND_MODULES`
- `EfiBootServicesCode (3)`, `EfiBootServicesData (4)`, `EfiACPIReclaimMemory (9)` → `MEM_REGION_RECLAIMABLE`
- `EfiMemoryMappedIO (11)`, `EfiMemoryMappedIOPortSpace (12)` → `MEM_REGION_MMIO`
- Demais (`0, 5, 6, 8, 10, 13, 14` e desconhecidos) → `MEM_REGION_RESERVED`

Invariantes de `mmap_normalize`:
- Descarta entradas com `number_of_pages == 0`.
- Valida `phys_base % KERNEL_PAGE_SIZE == 0` e overflow em `number_of_pages * KERNEL_PAGE_SIZE` e `phys_base + length`.
- Ordena por `phys_base` crescente (in-place, zero alocação — ex.: insertion sort).
- Funde entradas adjacentes (`prev.phys_base + prev.length == cur.phys_base`) **somente** se `prev.kind == cur.kind`.
- Mantém `reserved == 0` em toda `MemoryRegion` emitida.
- Nunca trunca silenciosamente: se `count == capacity` e surgir nova região não fundível, retorna `MMAP_NORM_ERR_CAPACITY`.
- Regiões sobrepostas com tipos distintos (ou mesmo tipo após ordenação se `cur.phys_base < prev.phys_base + prev.length` com `cur.kind != prev.kind`) retornam `MMAP_NORM_ERR_OVERLAP` (fail-fast).
- Calcula `out->max_ram_end` considerando `USABLE`, `RECLAIMABLE`, `KERNEL_AND_MODULES` e `RESERVED` de RAM física (excluindo `MMIO` alto), para dimensionar o HHDM.

### 3.4 `boot/include/paging_builder.h`
```c
#define PTE_PRESENT UINT64_C(1)
#define PTE_RW      (UINT64_C(1) << 1)
#define PTE_PS      (UINT64_C(1) << 7)   /* 2 MiB huge page em PDE */
#define PTE_NX      (UINT64_C(1) << 63)
#define PTE_ADDR_MASK UINT64_C(0x000FFFFFFFFFF000)

typedef enum PagingError {
    PAGING_OK = 0,
    PAGING_ERR_NULL = 1,
    PAGING_ERR_ALLOC = 2,
    PAGING_ERR_NON_CANONICAL = 3,
    PAGING_ERR_ALIGNMENT = 4,
    PAGING_ERR_WX_VIOLATION = 5,
    PAGING_ERR_HHDM_LIMIT = 6,
    PAGING_ERR_OVERFLOW = 7,
} PagingError;

typedef struct PhysRange {
    uint64_t phys_start; /* alinhado a 4 KiB */
    uint64_t length;     /* multiplo de 4 KiB */
    bool writable;
    bool executable;
} PhysRange;

typedef struct PageAllocOps {
    void *ctx;
    int (*alloc_zeroed_page)(void *ctx, uint64_t *out_phys);
    void *(*phys_to_ptr)(void *ctx, uint64_t phys);
} PageAllocOps;

typedef struct PagingRequest {
    const LoadedKernel *kernel;
    uint64_t hhdm_size;              /* alinhado a 2 MiB */
    const PhysRange *identity_ranges;
    size_t identity_count;
} PagingRequest;

PagingError paging_build_pml4(const PagingRequest *req,
                              const PageAllocOps *alloc,
                              uint64_t *out_pml4_phys);
```
Regras e invariantes:
- Aloca `PML4` zerada (512 entradas) via `alloc_zeroed_page`.
- **Identity map de transição:** mapeia `identity_ranges[]` (código/dados do bootloader + pilha de transição + `BootInfo` antes do salto) em 4 KiB. Não mapeia `0x0` salvo se explicitamente listado.
- **HHDM (`KERNEL_HHDM_BASE`):** mapeia `[KERNEL_HHDM_BASE, KERNEL_HHDM_BASE + hhdm_size)` → `[0, hhdm_size)` usando páginas de **2 MiB** (`PTE_PRESENT | PTE_RW | PTE_PS | PTE_NX`). Exige `hhdm_size <= (KERNEL_HHDM_END - KERNEL_HHDM_BASE + 1)` e `hhdm_size` múltiplo de `2 MiB`.
- **Kernel Higher-Half:** mapeia cada `req->kernel->segments[i]` com páginas de **4 KiB**:
  - `PF_R | PF_X` → `PTE_PRESENT` (`RW=0, NX=0`)
  - `PF_R` → `PTE_PRESENT | PTE_NX` (`RW=0, NX=1`)
  - `PF_R | PF_W` → `PTE_PRESENT | PTE_RW | PTE_NX` (`RW=1, NX=1`)
  - `PF_W | PF_X` → `PAGING_ERR_WX_VIOLATION`
- Entradas intermediárias (`PML4E`, `PDPTE`, `PDE`) recebem `PTE_PRESENT | PTE_RW` (sem `NX` global), para que a restrição real seja determinada pela folha (garante W^X por segmento sem mascarar `.text`).
- Todas as `BootInfo` e `BootInfo.mmap.entries` entregues ao kernel usam endereços virtuais HHDM (`KERNEL_HHDM_BASE + phys`).

### 3.5 `boot/include/handover.h` e `ExitBootServices`
```c
typedef struct HandoverParams {
    uint64_t pml4_phys;
    uint64_t entry_virt;
    uint64_t boot_info_virt;
    uint64_t stack_top_virt;
} HandoverParams;

_Static_assert(sizeof(HandoverParams) == 32, "HandoverParams ABI");

void __attribute__((noreturn)) boot_handover(const HandoverParams *params);
```
Sequência crítica em `efi_main.c` (zero chamadas `Allocate*`/`Print` entre `GetMemoryMap` e `ExitBootServices`):
1. Verificar `CPUID.80000001H:EDX[20] == 1` (suporte a `NX`); se ausente, abortar com mensagem UEFI antes de sair dos Boot Services.
2. Abrir volume boot, carregar `kernel.elf` e `initrd.tar` (se presente), consultar GOP e localizar RSDP ACPI 2.0.
3. Invocar `elf_load_kernel`, pré-alocar buffers para `BootInfo`, `MemoryRegion[]` (capacidade ex.: `512` entradas) e mapa UEFI bruto (`map_size + 4 * desc_size`).
4. Invocar `paging_build_pml4` incluindo `identity_ranges` (imagem UEFI, pilha, `BootInfo`/tabelas temporárias). Note: nenhuma página deve ser alocada depois daqui sem estar coberta pelo identity map!
5. Loop de retry (máximo `8` tentativas):
   - Chamar `GetMemoryMap(&map_size, map_buf, &map_key, &desc_size, &desc_version)`.
   - Normalizar via `mmap_normalize` no buffer pré-alocado (`BootInfo.mmap` via endereço HHDM).
   - Chamar `ExitBootServices(image_handle, map_key)`.
   - Se `EFI_INVALID_PARAMETER`, repetir; qualquer outro erro diferente de `EFI_SUCCESS` aborta explicitamente.
6. Preencher `BootInfo` (`magic = FT_BOOT_INFO_MAGIC`, `version = FT_BOOT_INFO_VERSION`, `struct_size = sizeof(BootInfo)`, `hhdm_offset = KERNEL_HHDM_BASE`, `rsdp_phys`, `framebuffer`, `initrd`, `mmap` com ponteiro HHDM).
7. Chamar `boot_handover(&params)` (`cli`, `EFER.NXE=1`, `CR0.WP=1`, `mov cr3`, troca `rsp`, `rdi = boot_info_virt`, `jmp entry_virt`).

### 3.6 Itens Herdados da Etapa 0
- **`arch/x86_64/linker.ld`:**
  - `.text` inicia com `*(.text.boot)` antes de `*(.text .text.*)`.
  - Símbolos exportados: `__kernel_start`, `__text_start`, `__text_end`, `__rodata_start`, `__rodata_end`, `__data_start`, `__data_end`, `__bss_start`, `__bss_end`, `__kernel_end` (cada fronteira de seção alinhada a `4 KiB`; `__kernel_start == 0xFFFFFFFF80000000`).
  - Mantém `PHDRS`: `text FLAGS(5)`, `rodata FLAGS(4)`, `data FLAGS(6)`.
- **`arch/x86_64/include/arch_halt.h`:**
  - `arch_halt_forever(void)` (`__attribute__((noreturn))`, `cli; hlt`).
  - `arch_debug_exit(uint32_t code)`: escreve `code` na porta I/O `0xf4` **somente** se `-DKERNEL_TEST_EXIT` estiver definido; caso contrário é no-op inline.
  - `arch_read_cr0(void)`, `arch_read_cr3(void)`, `arch_read_efer(void)` para o check de boot no modo teste.
  - Preserva isolamento da Etapa 0: `kernel/src/` **não** inclui `arch/x86_64/include/arch_halt.h` (`tests/test_arch_isolation.sh`). A verificação `CR0.WP`/`EFER.NXE`/`CR3` e chamada de `isa-debug-exit` (`val=0x10` → exit code `33` em sucesso, `val=0x11` → `35` em falha) ocorrem em `arch/x86_64/` (`entry.asm` ou `arch/x86_64/boot_check.c` sob `-DKERNEL_TEST_EXIT`).
- **`scripts/run-qemu-test.sh`:**
  - Ordem de autodetecção `OVMF_CODE`: `${OVMF_CODE}` → `/usr/share/edk2/x64/OVMF_CODE.4m.fd` → `/usr/share/edk2/x64/OVMF_CODE.fd` → `/usr/share/edk2-ovmf/x64/OVMF_CODE.fd` → `/usr/share/OVMF/OVMF_CODE_4M.fd` → `/usr/share/OVMF/OVMF_CODE.fd`.
  - Executa `timeout "${QEMU_TIMEOUT:-30}" qemu-system-x86_64 ... -drive format=raw,file="${ESP_IMG}",snapshot=on`.
  - Exit code `33` (`val=0x10`) = `PASS`; qualquer outro código (incluindo `124` de timeout) = `FAIL`.

---

## 4. Casos de Borda e Erros

- `kernel.elf` ausente, truncado, não-ELF64, big-endian, `ET_DYN` (esperado `ET_EXEC`) ou segmento `W+X` → `BOOTX64.EFI` imprime erro e retorna status UEFI sem chamar `ExitBootServices`.
- `kernel.elf` com `p_filesz > p_memsz` ou overflow em `p_offset + p_filesz` / `p_vaddr + p_memsz` → rejeitado antes de qualquer alocação/escrita.
- `GetMemoryMap()` devolve `EFI_BUFFER_TOO_SMALL` ou `ExitBootServices()` devolve `EFI_INVALID_PARAMETER` → retry com `map_key` atualizado até limite de `8` tentativas; estouro aborta explicitamente.
- GOP ausente (headless) ou `PixelBitMask` → `FramebufferInfo` com `format = PIXEL_FORMAT_UNKNOWN` e dimensões reais (ou zeros se ausente).
- RSDP ACPI 2.0 ausente → `rsdp_phys = 0`.
- `initrd.tar` ausente → `initrd = {0, 0}` (pendente de confirmação na pergunta aberta #1).
- CPU sem bit `NX` (`CPUID.80000001H:EDX[20] == 0`) → aborto limpo antes de ativar `EFER.NXE`.

---

## 5. Critérios de Aceite (Testáveis)

| ID | Critério | Verificação |
|---|---|---|
| **AC-1.01** | `build/BOOTX64.EFI` compila com Clang (`--target=x86_64-unknown-windows -mno-red-zone -fno-stack-protector -mno-stack-arg-probe`) + `lld-link` (`/subsystem:efi_application /entry:efi_main`) sem warnings. | `make boot` + `llvm-readobj --file-headers build/BOOTX64.EFI` (COFF AMD64, Subsystem `IMAGE_SUBSYSTEM_EFI_APPLICATION`) |
| **AC-1.02** | `boot/src/elf_loader.c` passa em testes unitários host (ASan/UBSan): ELF64 válido, zero `.bss`, magia/classe/endian/tipo/máquina inválidos, `PF_W\|PF_X` rejeitado, `vaddr < KERNEL_IMAGE_BASE`, overflow `p_offset+p_filesz`, `p_filesz > p_memsz`, falha de alocador. | `make test-host` |
| **AC-1.03** | `boot/src/mmap_norm.c` passa em testes unitários host: entrada vazia, desordenada→ordenada, fusão de adjacentes de mesmo tipo, não-fusão de tipos distintos, filtro de tamanho zero, overflow e `MMAP_NORM_ERR_CAPACITY` (sem truncamento), mapeamento `EFI_MEMORY_TYPE` correto. | `make test-host` |
| **AC-1.04** | `boot/src/paging_builder.c` passa em testes unitários host: walk 4 níveis confirma identity map de transição, HHDM `0xFFFF800000000000` com `PTE_PS\|PTE_RW\|PTE_NX`, `.text` (`R-X`), `.rodata` (`R--`), `.data`/`.bss` (`RW-`), rejeição de `W+X`, não-canônico e falha de alocador. | `make test-host` |
| **AC-1.05** | `BootInfo` produzido pelo fluxo integrado no host (com `hhdm_offset = KERNEL_HHDM_BASE` e `reserved == 0`) é aceito por `boot_info_validate() == BOOT_INFO_OK`. | `make test-host` |
| **AC-1.06** | `build/kernel.elf` possui `.text.boot` no início de `.text` (`_start == 0xFFFFFFFF80000000`) e exporta `__kernel_start`, `__text_start`, `__text_end`, `__rodata_start`, `__rodata_end`, `__data_start`, `__data_end`, `__bss_start`, `__bss_end`, `__kernel_end` ordenados e alinhados a `4 KiB`, preservando W^X. | `scripts/check-elf.sh build/kernel.elf` (exit 0) |
| **AC-1.07** | `arch/x86_64/include/arch_halt.h` existe e condiciona acesso à porta `0xf4` a `#ifdef KERNEL_TEST_EXIT`; `kernel/src/` permanece sem includes de `arch/` ou libc. | `tests/test_arch_isolation.sh` + compilação com e sem `-DKERNEL_TEST_EXIT` |
| **AC-1.08** | `build/esp.img` é gerado automaticamente como imagem FAT32 contendo `/EFI/BOOT/BOOTX64.EFI`, `/kernel.elf` e `/initrd.tar`. | `make esp` + `mdir -i build/esp.img ::/EFI/BOOT ::/` |
| **AC-1.09** | `clang-format --dry-run --Werror` e `clang-tidy` (`WarningsAsErrors: '*'`) passam incluindo `boot/`. | `GATE_LEVEL=full ./scripts/verify.sh` (exit 0) |
| **AC-1.10** | Boot real QEMU/OVMF executa `BOOTX64.EFI` → `kernel.elf`, confirma via serial `CR3` (PML4 != 0 e alinhado), `EFER.NXE=1`, `CR0.WP=1`, `BOOT_INFO=OK` e encerra via `isa-debug-exit` com exit code `33`. | `GATE_LEVEL=full ./scripts/verify.sh` |
| **AC-1.11** | Ciclo `eq-perf` da Etapa 1 executado, baseline e pós-otimização registrados em `docs/perf/etapa-1-report.md` e orçamento travado em `perf/budget.json`. | `GATE_EXTRAS="perf" ./scripts/verify.sh` (exit 0) |

---

## 6. Plano `eq-perf` da Etapa 1

Executado no host após `PASS` funcional (`GATE_EXTRAS="perf" ./scripts/verify.sh`), compilado com `-O2 -fno-builtin -fno-strict-aliasing -mno-mmx -mno-sse -mno-sse2` e fixado em `taskset -c 0` (aquecimento + mediana `>= 7` rodadas):

1. **Benchmarks (`perf/bench_boot.c`):**
   - `elf_load_3seg_64k`: carga de ELF64 sintético (`.text`/`.rodata`/`.data`/`.bss`) com alocador bump em memória.
   - `mmap_norm_64_sorted`: 64 descritores UEFI pré-ordenados com adjacências fundíveis.
   - `mmap_norm_128_shuffled`: 128 descritores embaralhados com múltiplos tipos.
   - `mmap_norm_256_fragmented`: pior caso realista (256 descritores, alta fragmentação).
   - `paging_build_64m_3seg` e `paging_build_512m_3seg`: construção completa de `PML4` (identity + HHDM + 3 segmentos W^X).
2. **Coleta determinista:**
   - `perf stat`: `cycles`, `instructions`, `branches`, `branch-misses`, `cache-references`, `cache-misses`.
   - `valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes`: `Ir`, taxa `D1`/`LL` miss e `branch mispredicts`.
3. **Alavancas de otimização previstas:**
   - HHDM em páginas de **2 MiB** (`PTE_PS`) em vez de 4 KiB (reduz ~512x entradas/alocações de PT).
   - Insertion sort com fast-path para mapa já ordenado + fusão em passagem única em `mmap_norm`.
   - Limpeza `uint64_t` (word-sized) ao zerar tabelas/BSS e alocador bump contíguo para localidade espacial em L1/D1.
4. **Travamento de orçamento:** adicionar seção `etapa_1` (e novas chaves em `benchmarks`) em `perf/budget.json` sem relaxar os orçamentos existentes da Etapa 0.

---

## 7. Decisões Arquiteturais (ADRs)

### ADR-101: Headers UEFI próprios mínimos (`boot/include/uefi.h`)
- **Contexto:** Precisamos gerar `BOOTX64.EFI` com Clang + `lld-link` sem dependências externas pesadas.
- **Opções:** (a) Importar `gnu-efi`/`edk2`; (b) Headers mínimos próprios cobrindo apenas structs/GUIDs utilizados.
- **Decisão:** Opção (b).
- **Consequências:** Build rápido, reprodutível e auditável; exige cuidado com offsets exatos e `_Static_assert` para ABI MS x64.

### ADR-102: Lógica pura desacoplada com alocadores injetados
- **Contexto:** Testar parser ELF, normalização de mmap e page tables somente dentro do QEMU torna depuração lenta e opaca.
- **Decisão:** Isolar `elf_loader.c`, `mmap_norm.c` e `paging_builder.c` atrás de callbacks (`alloc_pages`, `phys_to_ptr`), compiláveis tanto em PE/COFF quanto no host com ASan/UBSan e `cachegrind`.
- **Consequências:** Cobertura unitária/perf rápida no host; cola UEFI mínima e trivial em `efi_*.c`.

### ADR-103: HHDM em páginas de 2 MiB + kernel em páginas de 4 KiB
- **Contexto:** Mapear 128 MiB–4 GiB de RAM com páginas de 4 KiB gasta centenas de frames de PT só no boot.
- **Decisão:** HHDM usa `PTE_PS` (2 MiB, `RW+NX`); segmentos `PT_LOAD` do kernel usam 4 KiB para W^X exato.
- **Consequências:** Reduz drasticamente memória/latência/cache misses de boot mantendo proteção estrita nas seções do kernel.

### ADR-104: `isa-debug-exit` atrás de `-DKERNEL_TEST_EXIT` em `arch/x86_64/`
- **Contexto:** O teste dinâmico no QEMU precisa sinalizar sucesso/falha sem poluir builds de produção nem quebrar o isolamento de `kernel/src/`.
- **Decisão:** Manter acesso à porta `0xf4` e leitura de `CR0`/`CR3`/`EFER` em `arch/x86_64/` protegidos por `#ifdef KERNEL_TEST_EXIT`.
- **Consequências:** Builds de produção sem porta de saída de teste; `tests/test_arch_isolation.sh` permanece verde.

---

## 8. Threat Model Leve (Etapa 1)

- **Ativos:** integridade da imagem `kernel.elf` carregada, invariantes W^X na `PML4` inicial, integridade de `BootInfo`/`mmap` entregues ao kernel, controle de execução em `BOOTX64.EFI`.
- **Entradas não confiáveis:** arquivos `kernel.elf` e `initrd.tar` em FAT32 (sem assinatura nesta etapa), descritores `EFI_MEMORY_DESCRIPTOR` do firmware (potencialmente desordenados, fragmentados ou com `desc_size` variável), metadados GOP/RSDP.
- **Abuso / falha prevista e mitigação:**
  - *Overflow em cabeçalhos ELF64 ou `W+X`:* checagem com aritmética livre de overflow (`p_filesz > p_memsz`, limites do buffer), rejeição de `PF_W | PF_X` e `vaddr < KERNEL_IMAGE_BASE`.
  - *Truncamento silencioso ou overflow no mapa de memória:* `mmap_normalize` valida alinhamento `4 KiB`, overflow de `num_pages * 4096` e falha explicitamente com `MMAP_NORM_ERR_CAPACITY`.
  - *Escrita em `.text`/`.rodata` ou execução em `.data`/`.bss`/HHDM:* `EFER.NXE=1` + `CR0.WP=1` ativados antes do `jmp _start`, e flags 4 KiB estritas por segmento.
  - *Corrupção por `MapKey` obsoleto em `ExitBootServices`:* zero alocações entre `GetMemoryMap` e `ExitBootServices` + loop de retry limitado (`8`).
  - *Porta de saída de teste exposta em produção:* `isa-debug-exit` (`0xf4`) compilado apenas sob `-DKERNEL_TEST_EXIT`.

---

## 9. Decisões Resolvidas

1. `initrd.tar` ausente (`EFI_NOT_FOUND`): prosseguir com `initrd = {0, 0}` (alinhado ao RFC-001).
2. Capacidade máxima pré-alocada de `BootInfo.mmap`: `512` `MemoryRegion` (~12 KiB).
3. Regiões sobrepostas com tipos distintos no mapa UEFI: abortar com erro explícito (`MMAP_NORM_ERR_OVERLAP = 6`).
4. GOP `PixelBitMask`: manter `PIXEL_FORMAT_UNKNOWN` nesta etapa.
5. Ambiente verificado: QEMU **11.1.4** e `edk2-ovmf` instalados em `/usr/share/edk2/x64/OVMF_CODE.4m.fd` (e `OVMF_VARS.4m.fd`).
