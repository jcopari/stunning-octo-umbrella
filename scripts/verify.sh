#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

GATE_LEVEL="${GATE_LEVEL:-fast}"
GATE_EXTRAS="${GATE_EXTRAS:-}"
echo "==> ft_kernel verify (GATE_LEVEL=${GATE_LEVEL}, GATE_EXTRAS=${GATE_EXTRAS:-none})"

echo "[1/5] Verificando formatacao (clang-format)..."
mapfile -t FMT_FILES < <(find arch kernel boot userspace tests perf -type f \( -name '*.c' -o -name '*.h' \) 2>/dev/null | sort)
if [ "${#FMT_FILES[@]}" -eq 0 ]; then
    echo "ERRO: nenhum arquivo C/H encontrado em arch/ kernel/ boot/ userspace/ tests/."
    exit 1
fi
clang-format --dry-run --Werror "${FMT_FILES[@]}"

echo "[2/5] Compilando kernel freestanding (make kernel)..."
if [ ! -f Makefile ]; then
    echo "ERRO: Makefile ausente."
    exit 1
fi
make kernel

echo "[3/5] Verificando contrato de secoes ELF..."
if [ -x scripts/check-elf.sh ]; then
    ./scripts/check-elf.sh build/kernel.elf
else
    echo "ERRO: scripts/check-elf.sh ausente ou nao executavel."
    exit 1
fi

echo "[4/5] Rodando testes unitarios no host (make test-host)..."
make test-host

if [ "$GATE_LEVEL" = "full" ]; then
    echo "[5/5] Analise estatica (clang-tidy) + check QEMU..."
    mapfile -t TIDY_FILES < <(find arch kernel boot -type f -name '*.c' 2>/dev/null | sort)
    if [ "${#TIDY_FILES[@]}" -gt 0 ]; then
        clang-tidy "${TIDY_FILES[@]}" -- -std=c11 -ffreestanding -nostdlib -Ikernel/include -Iarch/x86_64/include
    fi

    if command -v qemu-system-x86_64 >/dev/null 2>&1; then
        if [ -x scripts/run-qemu-test.sh ]; then
            ./scripts/run-qemu-test.sh
        else
            echo "AVISO: scripts/run-qemu-test.sh nao encontrado (pulando boot QEMU)."
        fi
    else
        echo "AVISO: qemu-system-x86_64 ausente no host (teste de boot QEMU pendente)."
    fi
else
    echo "[5/5] Pulando etapa full (use GATE_LEVEL=full para clang-tidy + QEMU)."
fi

if [[ " ${GATE_EXTRAS} " == *" perf "* ]]; then
    echo "[extra:perf] Executando suite eq-perf..."
    ./scripts/run-perf.sh
fi

echo "==> verify OK (GATE_LEVEL=${GATE_LEVEL})"
