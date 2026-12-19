#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

KERNEL_BASE_HEX="ffffffff80000000"

if [[ $# -ne 1 ]]; then
    echo "FAIL [check-elf]: uso: $0 <caminho-para-kernel.elf>" >&2
    exit 2
fi

ELF_FILE="$1"
if [[ ! -f "${ELF_FILE}" ]]; then
    echo "FAIL [check-elf]: arquivo ELF nao encontrado: ${ELF_FILE}" >&2
    exit 2
fi

if command -v readelf >/dev/null 2>&1; then
    READELF="readelf"
elif command -v llvm-readelf >/dev/null 2>&1; then
    READELF="llvm-readelf"
else
    echo "FAIL [check-elf]: readelf ou llvm-readelf nao encontrado no PATH" >&2
    exit 2
fi

normalize_hex64() {
    local raw="${1#0x}"
    raw="${raw#0X}"
    raw="${raw,,}"
    printf '%016s' "${raw}" | tr ' ' '0'
}

check_higher_half() {
    local label="$1"
    local raw_addr="$2"
    if [[ ! "${raw_addr}" =~ ^0[xX][0-9a-fA-F]+$ ]]; then
        echo "FAIL [AC-03]: endereco invalido para ${label}: ${raw_addr}" >&2
        exit 1
    fi
    local norm
    norm="$(normalize_hex64 "${raw_addr}")"
    if [[ "${norm}" < "${KERNEL_BASE_HEX}" ]]; then
        echo "FAIL [AC-03]: ${label} (${raw_addr}) fora do higher-half (< 0x${KERNEL_BASE_HEX})" >&2
        exit 1
    fi
}

# AC-03: Entry point address >= 0xFFFFFFFF80000000
ENTRY_ADDR="$("${READELF}" -hW "${ELF_FILE}" | awk '/Entry point address:/ {print $4; exit}')"
if [[ -z "${ENTRY_ADDR}" ]]; then
    echo "FAIL [AC-03]: nao foi possivel ler Entry point address de ${ELF_FILE}" >&2
    exit 1
fi
check_higher_half "entry point" "${ENTRY_ADDR}"

# AC-02 & AC-03: PT_LOAD W^X e VirtAddr >= 0xFFFFFFFF80000000
LOAD_COUNT=0
while IFS=$'\t' read -r vaddr flags; do
    [[ -z "${vaddr}" ]] && continue
    LOAD_COUNT=$((LOAD_COUNT + 1))
    check_higher_half "PT_LOAD#${LOAD_COUNT} VirtAddr" "${vaddr}"
    if [[ "${flags}" == *W* && "${flags}" == *E* ]]; then
        echo "FAIL [AC-02]: segmento PT_LOAD#${LOAD_COUNT} (${vaddr}) viola W^X (flags=${flags})" >&2
        exit 1
    fi
done < <("${READELF}" -lW "${ELF_FILE}" | awk '
    $1 == "LOAD" {
        flags = $7
        if ($8 == "E" || $8 == "W" || $8 == "R") {
            flags = $7 $8
            if ($9 == "E") {
                flags = flags $9
            }
        }
        print $3 "\t" flags
    }
')

if [[ "${LOAD_COUNT}" -eq 0 ]]; then
    echo "FAIL [AC-02]: nenhum segmento PT_LOAD encontrado em ${ELF_FILE}" >&2
    exit 1
fi

# AC-02: Permissoes das secoes .text, .rodata, .data, .bss
check_section_flags() {
    local sec_name="$1"
    local req_flags="$2"
    local forbid_flags="$3"

    local sec_flags
    sec_flags="$("${READELF}" -SW "${ELF_FILE}" | awk -v name="${sec_name}" '
        {
            for (i = 1; i <= NF; i++) {
                if ($i == name) {
                    print $(i + 6)
                    exit
                }
            }
        }
    ')"

    if [[ -z "${sec_flags}" ]]; then
        echo "FAIL [AC-02]: secao obrigatoria ausente: ${sec_name}" >&2
        exit 1
    fi

    local i ch
    for ((i = 0; i < ${#req_flags}; i++)); do
        ch="${req_flags:i:1}"
        if [[ "${sec_flags}" != *"${ch}"* ]]; then
            echo "FAIL [AC-02]: secao ${sec_name} sem flag obrigatoria '${ch}' (flags=${sec_flags})" >&2
            exit 1
        fi
    done

    for ((i = 0; i < ${#forbid_flags}; i++)); do
        ch="${forbid_flags:i:1}"
        if [[ "${sec_flags}" == *"${ch}"* ]]; then
            echo "FAIL [AC-02]: secao ${sec_name} possui flag proibida '${ch}' (flags=${sec_flags})" >&2
            exit 1
        fi
    done
}

check_section_flags ".text" "AX" "W"
check_section_flags ".rodata" "A" "WX"
check_section_flags ".data" "AW" "X"
check_section_flags ".bss" "AW" "X"

echo "PASS [check-elf]: ${ELF_FILE} OK (entry=${ENTRY_ADDR}, PT_LOAD=${LOAD_COUNT}, W^X e higher-half validados)"
