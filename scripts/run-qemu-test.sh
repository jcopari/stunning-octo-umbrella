#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
KERNEL_ELF="${ROOT_DIR}/build/kernel.elf"
OVMF_CODE="${OVMF_CODE:-/usr/share/OVMF/OVMF_CODE.fd}"

if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
    echo "FAIL [run-qemu-test]: qemu-system-x86_64 nao encontrado no PATH." >&2
    exit 1
fi

if [[ ! -f "${OVMF_CODE}" ]]; then
    echo "FAIL [run-qemu-test]: OVMF_CODE nao encontrado em ${OVMF_CODE}." >&2
    exit 1
fi

if [[ ! -f "${KERNEL_ELF}" ]]; then
    echo "FAIL [run-qemu-test]: kernel ELF nao encontrado: ${KERNEL_ELF}" >&2
    exit 1
fi

QEMU_ARGS=(
    -machine q35
    -cpu qemu64
    -m 128M
    -drive "if=pflash,format=raw,readonly=on,file=${OVMF_CODE}"
    -serial stdio
    -display none
    -no-reboot
    -no-shutdown
    -device "isa-debug-exit,iobase=0xf4,iosize=0x04"
)

if [[ "${QEMU_GDB:-0}" == "1" ]]; then
    QEMU_ARGS+=(-s -S)
fi

echo "==> Iniciando QEMU com OVMF (${OVMF_CODE})"
set +e
qemu-system-x86_64 "${QEMU_ARGS[@]}" "$@"
EXIT_CODE=$?
set -e

# isa-debug-exit retorna (val << 1) | 1; val=0x10 -> exit code 33.
if [[ "${EXIT_CODE}" -eq 33 ]]; then
    echo "PASS [AC-11]: QEMU encerrou com status de sucesso (isa-debug-exit=33)"
    exit 0
fi

echo "FAIL [AC-11]: QEMU encerrou com codigo inesperado: ${EXIT_CODE}" >&2
exit "${EXIT_CODE}"
