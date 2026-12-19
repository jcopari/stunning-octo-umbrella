#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

GATE_LEVEL="${GATE_LEVEL:-fast}"
GATE_EXTRAS="${GATE_EXTRAS:-}"
echo "==> ft_kernel verify (GATE_LEVEL=${GATE_LEVEL}, GATE_EXTRAS=${GATE_EXTRAS:-none})"

echo "[1/6] Verificando formatacao (clang-format)..."
mapfile -t FMT_FILES < <(find arch kernel boot userspace tests perf -type f \( -name '*.c' -o -name '*.h' \) 2>/dev/null | sort)
if [ "${#FMT_FILES[@]}" -eq 0 ]; then
    echo "ERRO: nenhum arquivo C/H encontrado em arch/ kernel/ boot/ userspace/ tests/."
    exit 1
fi
clang-format --dry-run --Werror "${FMT_FILES[@]}"

echo "[2/6] Compilando kernel, BOOTX64.EFI e imagens ESP..."
if [ ! -f Makefile ]; then
    echo "ERRO: Makefile ausente."
    exit 1
fi
make kernel boot esp esp-test

echo "[3/6] Verificando contratos ELF, PE/COFF e imagem FAT32..."
if [ -x scripts/check-elf.sh ]; then
    ./scripts/check-elf.sh build/kernel.elf
else
    echo "ERRO: scripts/check-elf.sh ausente ou nao executavel."
    exit 1
fi
if [ -x scripts/check-pe.sh ]; then
    ./scripts/check-pe.sh build/BOOTX64.EFI
else
    echo "ERRO: scripts/check-pe.sh ausente ou nao executavel."
    exit 1
fi
ESP_LIST="$(mdir -i build/esp.img ::/EFI/BOOT ::/)"
for required in "BOOTX64" "KERNEL" "INITRD"; do
    if ! grep -qi "${required}" <<<"${ESP_LIST}"; then
        echo "ERRO: arquivo obrigatorio ausente em build/esp.img: ${required}" >&2
        exit 1
    fi
done
echo "PASS [AC-1.08]: build/esp.img contem BOOTX64.EFI, kernel.elf e initrd.tar"

echo "[4/6] Rodando testes unitarios no host (make test-host)..."
make test-host

if [ "$GATE_LEVEL" = "full" ]; then
    echo "[5/6] Analise estatica (clang-tidy)..."
    mapfile -t ARCH_KERNEL_TIDY < <(find arch kernel -type f -name '*.c' 2>/dev/null | sort)
    if [ "${#ARCH_KERNEL_TIDY[@]}" -gt 0 ]; then
        clang-tidy "${ARCH_KERNEL_TIDY[@]}" -- -std=c11 -ffreestanding -nostdlib -Ikernel/include -Iarch/x86_64/include
    fi
    BOOT_TIDY=(
        boot/src/elf_loader.c
        boot/src/mmap_norm.c
        boot/src/paging_builder.c
        boot/src/efi_fs.c
        boot/src/efi_gop.c
        boot/src/efi_pe.c
        boot/src/efi_mem.c
        boot/src/efi_main.c
    )
    clang-tidy "${BOOT_TIDY[@]}" -- -std=c11 -ffreestanding -nostdlib -Iboot/include -Ikernel/include

    echo "[6/6] Teste de boot real QEMU/OVMF..."
    if command -v qemu-system-x86_64 >/dev/null 2>&1; then
        ./scripts/run-qemu-test.sh
    else
        echo "ERRO: qemu-system-x86_64 ausente no host." >&2
        exit 1
    fi
else
    echo "[5/6] Pulando clang-tidy (use GATE_LEVEL=full)."
    echo "[6/6] Pulando boot QEMU/OVMF (use GATE_LEVEL=full)."
fi

if [[ " ${GATE_EXTRAS} " == *" perf "* ]]; then
    echo "[extra:perf] Executando suite eq-perf..."
    ./scripts/run-perf.sh
fi

echo "==> verify OK (GATE_LEVEL=${GATE_LEVEL})"
