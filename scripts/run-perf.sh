#!/usr/bin/env bash
set -euo pipefail
export LC_ALL=C

ROOT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
cd "$ROOT_DIR"

PERF_DIR="build/perf"
mkdir -p "$PERF_DIR"

echo "==> [eq-perf] compilando benchmark (ambiente sem SSE/MMX, -O2)..."
make perf-build

echo "==> [eq-perf] executando microbenchmarks (taskset -c 0)..."
taskset -c 0 ./build/perf/bench_klib > "$PERF_DIR/bench.out"

rm -f "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" "$PERF_DIR/cachegrind.out"

if command -v perf >/dev/null 2>&1; then
    echo "==> [eq-perf] coletando perf stat..."
    if ! taskset -c 0 perf stat -x, \
        -e cycles,instructions,branches,branch-misses,cache-references,cache-misses \
        ./build/perf/bench_klib --quick >/dev/null 2>"$PERF_DIR/perf.csv"; then
        echo "AVISO: perf stat falhou (verifique perf_event_paranoid); continuando com cachegrind."
        rm -f "$PERF_DIR/perf.csv"
    fi
else
    echo "AVISO: perf ausente no host."
fi

if command -v valgrind >/dev/null 2>&1; then
    echo "==> [eq-perf] coletando cachegrind (--cache-sim=yes --branch-sim=yes)..."
    valgrind --tool=cachegrind --cache-sim=yes --branch-sim=yes \
        --cachegrind-out-file="$PERF_DIR/cachegrind.out" \
        ./build/perf/bench_klib --quick >/dev/null 2>"$PERF_DIR/cachegrind.log"
else
    echo "AVISO: valgrind ausente no host."
fi

if [ "${1:-}" = "--record-snapshot" ]; then
    python3 perf/check_budget.py \
        "$PERF_DIR/bench.out" "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" \
        "${2:-$PERF_DIR/snapshot.json}" --record-json
else
    python3 perf/check_budget.py \
        "$PERF_DIR/bench.out" "$PERF_DIR/perf.csv" "$PERF_DIR/cachegrind.log" \
        "perf/budget.json"
fi
