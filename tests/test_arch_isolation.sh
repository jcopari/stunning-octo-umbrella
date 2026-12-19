#!/usr/bin/env bash
set -euo pipefail

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
SRC_DIR="${ROOT_DIR}/kernel/src"

if [[ ! -d "${SRC_DIR}" ]]; then
    echo "FAIL [AC-08]: diretorio kernel/src nao encontrado: ${SRC_DIR}" >&2
    exit 1
fi

mapfile -t FILES < <(find "${SRC_DIR}" -type f \( -name '*.c' -o -name '*.h' \) | sort)
if [[ ${#FILES[@]} -eq 0 ]]; then
    echo "FAIL [AC-08]: nenhum arquivo fonte encontrado em ${SRC_DIR}" >&2
    exit 1
fi

FORBIDDEN_REGEX='^[[:space:]]*#[[:space:]]*include[[:space:]]*(<stdio\.h>|<stdlib\.h>|<string\.h>|<unistd\.h>|"[^"]*arch/|<arch/)'

if grep -nE "${FORBIDDEN_REGEX}" "${FILES[@]}" >&2; then
    echo "FAIL [AC-08]: kernel/src contem include proibido de libc ou arch/" >&2
    exit 1
fi

echo "PASS [AC-08]: isolamento de kernel/src validado (${#FILES[@]} arquivos verificados)"
