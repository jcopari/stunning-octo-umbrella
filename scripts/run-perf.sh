#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

PERF_DIR="build/perf"
mkdir -p "$PERF_DIR"

PIN_CMD=(taskset -c 0)
if ! "${PIN_CMD[@]}" true >/dev/null 2>&1; then
    PIN_CMD=()
fi

EXTRA_FLAGS=()
if [ "${PERF_DETERMINISTIC_ONLY:-0}" = "1" ]; then
    EXTRA_FLAGS+=(--deterministic-only)
fi

echo "==> [eq-perf] compilando benchmarks (ambiente sem SSE/MMX, -O2)..."
make perf-build

echo "==> [eq-perf] executando microbenchmarks Etapa 0 + Etapa 1..."
"${PIN_CMD[@]}" ./build/perf/bench_klib > "$PERF_DIR/bench.out"
"${PIN_CMD[@]}" ./build/perf/bench_boot > "$PERF_DIR/bench_boot.out"

rm -f "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" "$PERF_DIR/cachegrind.out"
rm -f "$PERF_DIR/perf_boot.csv" "$PERF_DIR/cachegrind_boot.log" "$PERF_DIR/cachegrind_boot.out"

if command -v perf >/dev/null 2>&1; then
    echo "==> [eq-perf] coletando perf stat (Etapa 0 + Etapa 1)..."
    if ! "${PIN_CMD[@]}" perf stat -x, \
        -e cycles,instructions,branches,branch-misses,cache-references,cache-misses \
        ./build/perf/bench_klib --quick >/dev/null 2>"$PERF_DIR/perf.csv"; then
        echo "AVISO: perf stat falhou (Etapa 0); continuando com cachegrind."
        rm -f "$PERF_DIR/perf.csv"
    fi
    if ! "${PIN_CMD[@]}" perf stat -x, \
        -e cycles,instructions,branches,branch-misses,cache-references,cache-misses \
        ./build/perf/bench_boot --quick >/dev/null 2>"$PERF_DIR/perf_boot.csv"; then
        echo "AVISO: perf stat falhou (Etapa 1); continuando com cachegrind."
        rm -f "$PERF_DIR/perf_boot.csv"
    fi
else
    echo "AVISO: perf ausente no host."
fi

if command -v valgrind >/dev/null 2>&1; then
    echo "==> [eq-perf] coletando cachegrind (--cache-sim=yes --branch-sim=yes)..."
    valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes \
        --cachegrind-out-file="$PERF_DIR/cachegrind.out" \
        ./build/perf/bench_klib --quick >/dev/null 2>"$PERF_DIR/cachegrind.log"
    valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes \
        --cachegrind-out-file="$PERF_DIR/cachegrind_boot.out" \
        ./build/perf/bench_boot --quick >/dev/null 2>"$PERF_DIR/cachegrind_boot.log"
else
    echo "AVISO: valgrind ausente no host."
fi

if [ "${1:-}" = "--record-snapshot" ]; then
    python3 perf/check_budget.py \
        "$PERF_DIR/bench.out" "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" \
        "${2:-$PERF_DIR/snapshot.json}" --record-json
    exit 0
fi

if [ "${1:-}" = "--record-boot-snapshot" ]; then
    python3 perf/check_budget.py \
        "$PERF_DIR/bench_boot.out" "$PERF_DIR/perf_boot.csv" "$PERF_DIR/cachegrind_boot.log" \
        "${2:-$PERF_DIR/boot_snapshot.json}" --record-json
    exit 0
fi

echo "--- Etapa 0 (klib / boot_info) ---"
python3 perf/check_budget.py \
    "$PERF_DIR/bench.out" "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" \
    "perf/budget.json" "${EXTRA_FLAGS[@]}"

echo "--- Etapa 1 (elf_loader / mmap_norm / paging_builder) ---"
python3 perf/check_budget.py \
    "$PERF_DIR/bench_boot.out" "$PERF_DIR/perf_boot.csv" "$PERF_DIR/cachegrind_boot.log" \
    "perf/budget.json" --section etapa_1 "${EXTRA_FLAGS[@]}"
