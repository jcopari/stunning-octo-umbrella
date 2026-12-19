#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

if [[ $# -ne 1 ]]; then
    echo "FAIL [check-pe]: uso: $0 <caminho-para-BOOTX64.EFI>" >&2
    exit 2
fi

PE_FILE="$1"
if [[ ! -f "${PE_FILE}" ]]; then
    echo "FAIL [check-pe]: arquivo PE/COFF nao encontrado: ${PE_FILE}" >&2
    exit 2
fi

if ! command -v llvm-readobj >/dev/null 2>&1; then
    echo "FAIL [check-pe]: llvm-readobj nao encontrado no PATH" >&2
    exit 2
fi

HEADERS="$(llvm-readobj --file-headers "${PE_FILE}")"

MACHINE="$(awk -F':' '/^[[:space:]]*Machine:/ { gsub(/^[[:space:]]+|[[:space:]]+$/, "", $2); print $2; exit }' <<<"${HEADERS}")"
SUBSYSTEM="$(awk -F':' '/^[[:space:]]*Subsystem:/ { gsub(/^[[:space:]]+|[[:space:]]+$/, "", $2); print $2; exit }' <<<"${HEADERS}")"

if [[ "${MACHINE}" != "IMAGE_FILE_MACHINE_AMD64"* ]]; then
    echo "FAIL [AC-1.01]: Machine invalida em ${PE_FILE}: '${MACHINE}' (esperado IMAGE_FILE_MACHINE_AMD64)" >&2
    exit 1
fi

if [[ "${SUBSYSTEM}" != "IMAGE_SUBSYSTEM_EFI_APPLICATION"* ]]; then
    echo "FAIL [AC-1.01]: Subsystem invalido em ${PE_FILE}: '${SUBSYSTEM}' (esperado IMAGE_SUBSYSTEM_EFI_APPLICATION)" >&2
    exit 1
fi

echo "PASS [check-pe]: ${PE_FILE} OK (Machine=${MACHINE}, Subsystem=${SUBSYSTEM})"
