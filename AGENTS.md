# Regras do Projeto: ft_kernel

Microkernel x86-64 moderno orientado a Capabilities, SMP, UEFI nativo e User-Space Paging, escrito em **C11 freestanding** + **NASM**. Complementa a constituição global `eng-quality`.

## Arquitetura e Fronteiras
- `arch/x86_64/`: HAL específica da arquitetura (ABI, I/O ports, GDT/IDT, paginação, `linker.ld`, entry asm).
- `kernel/include/`: contratos públicos do núcleo (`boot_info.h`, `klib.h`, etc.). Sem lógica de I/O.
- `kernel/src/`: núcleo independente de arquitetura. Não incluir headers de hardware fora de `arch/`.
- `boot/`: bootloader UEFI (`BOOTX64.EFI`). Comunica-se com o kernel **somente** via `BootInfo`.
- `userspace/`: servidores e apps em Ring 3 (comunicação via syscalls/IPC/capabilities).
- `tests/`: testes unitários de host (lógica pura) e verificadores de contrato ELF/layout.
- `scripts/`: gate determinista (`verify.sh`) e automações de execução QEMU.
- `docs/rfc/`: decisões arquiteturais; `docs/specs/`: contratos e critérios de aceite por etapa.

## Regras de C11 Freestanding
- Padrão `-std=c11 -ffreestanding -nostdlib -Wall -Wextra -Werror`.
- Flags obrigatórias de kernel: `-mno-red-zone -mno-mmx -mno-sse -mno-sse2 -mcmodel=kernel -fno-omit-frame-pointer -fsanitize=undefined`.
- Sem alocação oculta e sem dependência de libc no código de `kernel/` e `arch/`.
- Tipos de largura fixa (`stdint.h`), `size_t`, `bool`; valide alinhamentos e tamanhos com `_Static_assert`.
- Ponteiros não devem ter casts mágicos sem comentário curto explicando a invariante de hardware.

## Limites de Estrutura (alerta; exceção só com justificativa no código)
- Função <= 30 linhas · arquivo <= 300 linhas · aninhamento <= 3 · parâmetros <= 4 (senão, struct tipada).
- Baixo acoplamento: headers mínimos, zero ciclos de include, internos `static`.
- Mudança mínima: não altere testes/contrato ao implementar; devolva ao orquestrador se algo estiver errado.

## Gate Determinista
- Loop de dev: `GATE_LEVEL=fast ./scripts/verify.sh`
- Antes de entrega/PASS: `GATE_LEVEL=full ./scripts/verify.sh`
- Nunca declare "pronto" sem exit code `0` do gate.

## Performance (eq-perf em toda etapa)
- Toda etapa, após `PASS` funcional, executa ciclo `eq-perf`: **medir baseline → otimizar (cache, branch prediction, alinhamento, zero-allocation) → remedir e provar ganho → travar orçamento em `perf/budget.json`**.
- Ferramentas deterministas no host: microbenchmarks com `taskset -c 0` (aquecimento + mediana >= 7 rodadas), `perf stat` (`cycles`, `instructions`, `branches`, `branch-misses`, `cache-references`, `cache-misses`) e `valgrind --tool=cachegrind --branch-sim=yes` (D1/LL cache misses e branch mispredictions determinísticos).
- Integrado ao gate via `GATE_EXTRAS="perf" ./scripts/verify.sh`.

## Git (Commits Atômicos)
- Seguir Conventional Commits, branches curtas (`feat/<slug>`, `perf/<slug>`, `fix/<slug>`), `scripts/verify.sh` verde antes de commitar, `<= 15` arquivos / `<= 500` linhas por commit, nunca `--no-verify`.
