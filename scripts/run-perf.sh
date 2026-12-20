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

run_perf_stat() {
    local bin="$1"
    local out_csv="$2"
    local label="$3"
    if ! "${PIN_CMD[@]}" perf stat -x, \
        -e cycles,instructions,branches,branch-misses,cache-references,cache-misses \
        "$bin" --quick >/dev/null 2>"$out_csv"; then
        echo "AVISO: perf stat falhou ($label); continuando com cachegrind."
        rm -f "$out_csv"
    fi
}

echo "==> [eq-perf] compilando benchmarks (ambiente sem SSE/MMX, -O2)..."
make perf-build

echo "==> [eq-perf] executando microbenchmarks (Etapa 0 + Etapa 1 + 2A + 2B + 2C + 2D)..."
"${PIN_CMD[@]}" ./build/perf/bench_klib > "$PERF_DIR/bench.out"
"${PIN_CMD[@]}" ./build/perf/bench_boot > "$PERF_DIR/bench_boot.out"
"${PIN_CMD[@]}" ./build/perf/bench_etapa2a > "$PERF_DIR/bench_2a.out"
"${PIN_CMD[@]}" ./build/perf/bench_etapa2b > "$PERF_DIR/bench_2b.out"
"${PIN_CMD[@]}" ./build/perf/bench_etapa2c > "$PERF_DIR/bench_2c.out"
"${PIN_CMD[@]}" ./build/perf/bench_etapa2d > "$PERF_DIR/bench_2d.out"

rm -f "$PERF_DIR"/perf*.csv "$PERF_DIR"/cachegrind*.log "$PERF_DIR"/cachegrind*.out

if command -v perf >/dev/null 2>&1; then
    echo "==> [eq-perf] coletando perf stat (Etapa 0 + Etapa 1 + 2A + 2B + 2C + 2D)..."
    run_perf_stat ./build/perf/bench_klib "$PERF_DIR/perf.csv" "Etapa 0"
    run_perf_stat ./build/perf/bench_boot "$PERF_DIR/perf_boot.csv" "Etapa 1"
    run_perf_stat ./build/perf/bench_etapa2a "$PERF_DIR/perf_2a.csv" "Etapa 2A"
    run_perf_stat ./build/perf/bench_etapa2b "$PERF_DIR/perf_2b.csv" "Etapa 2B"
    run_perf_stat ./build/perf/bench_etapa2c "$PERF_DIR/perf_2c.csv" "Etapa 2C"
    run_perf_stat ./build/perf/bench_etapa2d "$PERF_DIR/perf_2d.csv" "Etapa 2D"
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
    valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes \
        --cachegrind-out-file="$PERF_DIR/cachegrind_2a.out" \
        ./build/perf/bench_etapa2a --quick >/dev/null 2>"$PERF_DIR/cachegrind_2a.log"
    valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes \
        --cachegrind-out-file="$PERF_DIR/cachegrind_2b.out" \
        ./build/perf/bench_etapa2b --quick >/dev/null 2>"$PERF_DIR/cachegrind_2b.log"
    valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes \
        --cachegrind-out-file="$PERF_DIR/cachegrind_2c.out" \
        ./build/perf/bench_etapa2c --quick >/dev/null 2>"$PERF_DIR/cachegrind_2c.log"
    valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes \
        --cachegrind-out-file="$PERF_DIR/cachegrind_2d.out" \
        ./build/perf/bench_etapa2d --quick >/dev/null 2>"$PERF_DIR/cachegrind_2d.log"
else
    echo "AVISO: valgrind ausente no host."
fi

case "${1:-}" in
    --record-snapshot)
        python3 perf/check_budget.py "$PERF_DIR/bench.out" "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" "${2:-$PERF_DIR/snapshot.json}" --record-json
        exit 0 ;;
    --record-boot-snapshot)
        python3 perf/check_budget.py "$PERF_DIR/bench_boot.out" "$PERF_DIR/perf_boot.csv" "$PERF_DIR/cachegrind_boot.log" "${2:-$PERF_DIR/boot_snapshot.json}" --record-json
        exit 0 ;;
    --record-2a-snapshot)
        python3 perf/check_budget.py "$PERF_DIR/bench_2a.out" "$PERF_DIR/perf_2a.csv" "$PERF_DIR/cachegrind_2a.log" "${2:-$PERF_DIR/2a_snapshot.json}" --record-json
        exit 0 ;;
    --record-2b-snapshot)
        python3 perf/check_budget.py "$PERF_DIR/bench_2b.out" "$PERF_DIR/perf_2b.csv" "$PERF_DIR/cachegrind_2b.log" "${2:-$PERF_DIR/2b_snapshot.json}" --record-json
        exit 0 ;;
    --record-2c-snapshot)
        python3 perf/check_budget.py "$PERF_DIR/bench_2c.out" "$PERF_DIR/perf_2c.csv" "$PERF_DIR/cachegrind_2c.log" "${2:-$PERF_DIR/2c_snapshot.json}" --record-json
        exit 0 ;;
    --record-2d-snapshot)
        python3 perf/check_budget.py "$PERF_DIR/bench_2d.out" "$PERF_DIR/perf_2d.csv" "$PERF_DIR/cachegrind_2d.log" "${2:-$PERF_DIR/2d_snapshot.json}" --record-json
        exit 0 ;;
esac

echo "--- Etapa 0 (klib / boot_info) ---"
python3 perf/check_budget.py "$PERF_DIR/bench.out" "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" "perf/budget.json" "${EXTRA_FLAGS[@]}"

echo "--- Etapa 1 (elf_loader / mmap_norm / paging_builder) ---"
python3 perf/check_budget.py "$PERF_DIR/bench_boot.out" "$PERF_DIR/perf_boot.csv" "$PERF_DIR/cachegrind_boot.log" "perf/budget.json" --section etapa_1 "${EXTRA_FLAGS[@]}"

echo "--- Etapa 2A (kformat / desc_tables) ---"
python3 perf/check_budget.py "$PERF_DIR/bench_2a.out" "$PERF_DIR/perf_2a.csv" "$PERF_DIR/cachegrind_2a.log" "perf/budget.json" --section etapa_2a "${EXTRA_FLAGS[@]}"

echo "--- Etapa 2B (acpi_madt) ---"
python3 perf/check_budget.py "$PERF_DIR/bench_2b.out" "$PERF_DIR/perf_2b.csv" "$PERF_DIR/cachegrind_2b.log" "perf/budget.json" --section etapa_2b "${EXTRA_FLAGS[@]}"

echo "--- Etapa 2C (spinlock / pmm / vmm / slab) ---"
python3 perf/check_budget.py "$PERF_DIR/bench_2c.out" "$PERF_DIR/perf_2c.csv" "$PERF_DIR/cachegrind_2c.log" "perf/budget.json" --section etapa_2c "${EXTRA_FLAGS[@]}"

echo "--- Etapa 2D (sched / thread) ---"
python3 perf/check_budget.py "$PERF_DIR/bench_2d.out" "$PERF_DIR/perf_2d.csv" "$PERF_DIR/cachegrind_2d.log" "perf/budget.json" --section etapa_2d "${EXTRA_FLAGS[@]}"
