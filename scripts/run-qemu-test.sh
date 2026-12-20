#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
ESP_IMG="${ESP_IMG:-${ROOT_DIR}/build/esp-test.img}"
QEMU_TIMEOUT="${QEMU_TIMEOUT:-30}"

detect_ovmf() {
    local candidates=(
        "${OVMF_CODE:-}"
        "/usr/share/edk2/x64/OVMF_CODE.4m.fd"
        "/usr/share/edk2/x64/OVMF_CODE.fd"
        "/usr/share/edk2-ovmf/x64/OVMF_CODE.fd"
        "/usr/share/OVMF/OVMF_CODE_4M.fd"
        "/usr/share/OVMF/OVMF_CODE.fd"
    )
    local path
    for path in "${candidates[@]}"; do
        if [[ -n "${path}" && -f "${path}" ]]; then
            echo "${path}"
            return 0
        fi
    done
    return 1
}

find_ovmf_vars() {
    local code_path="$1"
    local dir
    dir="$(dirname "${code_path}")"
    local base
    base="$(basename "${code_path}")"
    local vars_name="${base/_CODE/_VARS}"
    if [[ "${vars_name}" != "${base}" && -f "${dir}/${vars_name}" ]]; then
        echo "${dir}/${vars_name}"
        return 0
    fi
    return 1
}

if ! command -v qemu-system-x86_64 >/dev/null 2>&1; then
    echo "FAIL [run-qemu-test]: qemu-system-x86_64 nao encontrado no PATH." >&2
    exit 1
fi

OVMF_FOUND="$(detect_ovmf || true)"
if [[ -z "${OVMF_FOUND}" ]]; then
    echo "FAIL [run-qemu-test]: nenhum firmware OVMF_CODE encontrado." >&2
    exit 1
fi

if [[ ! -f "${ESP_IMG}" ]]; then
    echo "FAIL [run-qemu-test]: imagem ESP nao encontrada: ${ESP_IMG}" >&2
    exit 1
fi

SERIAL_LOG="$(mktemp)"
TMP_VARS=""
cleanup() {
    rm -f "${SERIAL_LOG}"
    if [[ -n "${TMP_VARS}" ]]; then
        rm -f "${TMP_VARS}"
    fi
}
trap cleanup EXIT

QEMU_ARGS=(
    -machine q35
    -cpu qemu64
    -smp "${QEMU_SMP:-4}"
    -m 128M
    -drive "if=pflash,format=raw,readonly=on,file=${OVMF_FOUND}"
)

OVMF_VARS_SRC="$(find_ovmf_vars "${OVMF_FOUND}" || true)"
if [[ -n "${OVMF_VARS_SRC}" ]]; then
    TMP_VARS="$(mktemp)"
    cp "${OVMF_VARS_SRC}" "${TMP_VARS}"
    QEMU_ARGS+=(-drive "if=pflash,format=raw,file=${TMP_VARS}")
fi

QEMU_ARGS+=(
    -drive "format=raw,file=${ESP_IMG},snapshot=on"
    -serial stdio
    -display none
    -no-reboot
    -device "isa-debug-exit,iobase=0xf4,iosize=0x04"
)

if [[ "${QEMU_GDB:-0}" == "1" ]]; then
    QEMU_ARGS+=(-s -S)
fi

echo "==> Iniciando QEMU com OVMF (${OVMF_FOUND}) e ${ESP_IMG}"
set +e
timeout "${QEMU_TIMEOUT}" qemu-system-x86_64 "${QEMU_ARGS[@]}" "$@" < /dev/null >"${SERIAL_LOG}" 2>&1
EXIT_CODE=$?
set -e

cat "${SERIAL_LOG}"

# isa-debug-exit retorna (val << 1) | 1; val=0x10 -> exit code 33.
if [[ "${EXIT_CODE}" -ne 33 ]]; then
    echo "FAIL [AC-1.10]: QEMU encerrou com codigo inesperado: ${EXIT_CODE}" >&2
    exit "${EXIT_CODE}"
fi

for token in "BOOT_CHECK" "EFER.NXE=1" "CR0.WP=1" "BOOT_INFO=OK" "GDT=OK" "IDT=OK" "DE=OK" "DF_IST1=OK" "PIC_MASKED=OK" "MADT_CPUS=4" "APIC_TIMER=OK" "ONLINE_CPUS=4" "GS_DISTINCT=OK" "PAT=OK" "PMM=OK" "SLAB=OK" "TLB_SD=OK" "GUARD_PF=OK" "FPU=OK" "SMP_STRESS=OK CPUS=4"; do
    if ! grep -q "${token}" "${SERIAL_LOG}"; then
        echo "FAIL [AC-2D.04]: marcador serial obrigatorio ausente: ${token}" >&2
        exit 1
    fi
done

echo "PASS [AC-2D.04]: QEMU/OVMF OK (isa-debug-exit=33, 2A+2B+2C+2D, SMP=4, PAT=OK, PMM=OK, SLAB=OK, TLB_SD=OK, GUARD_PF=OK, FPU=OK, SMP_STRESS=OK)"
