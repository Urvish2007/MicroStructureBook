#!/usr/bin/env bash
# Builds (if needed) and runs every benchmark in benchmarks/, writing all
# output into one consolidated, timestamped results file so a full run
# can be diffed against a previous one after making a change.
#
# Usage:
#   ./scripts/run_benchmarks.sh [build_dir]
#
# Defaults to a "build" directory at the repo root. Pass LB_TRACK_ALLOCATIONS=ON
# to also get the allocation-free spot checks printed alongside the timing
# numbers (bench_orderbook prints one automatically when built this way):
#   cmake -S . -B build -DLB_TRACK_ALLOCATIONS=ON && ./scripts/run_benchmarks.sh
set -euo pipefail

REPO_ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
BUILD_DIR="${1:-$REPO_ROOT/build}"
RESULTS_FILE="$REPO_ROOT/benchmark_results_$(date +%Y%m%d_%H%M%S).txt"

if [ ! -d "$BUILD_DIR" ]; then
    echo "Configuring in $BUILD_DIR ..."
    cmake -S "$REPO_ROOT" -B "$BUILD_DIR" -DCMAKE_BUILD_TYPE=Release -DLB_BUILD_TESTS=OFF
fi

echo "Building benchmarks ..."
cmake --build "$BUILD_DIR" --target \
    bench_allocator bench_ring_buffer bench_orderbook bench_context_switch \
    bench_page_fault bench_io_blocking -j"$(nproc)"

{
    echo "LatencyBook benchmark run: $(date -u +%Y-%m-%dT%H:%M:%SZ)"
    echo "Host: $(uname -a)"
    echo "CPUs: $(nproc)"
    echo "========================================================"

    for bench in bench_allocator bench_ring_buffer bench_orderbook \
                 bench_context_switch bench_page_fault bench_io_blocking; do
        BIN="$BUILD_DIR/benchmarks/$bench"
        if [ -x "$BIN" ]; then
            echo
            echo "--- $bench ---"
            "$BIN" --benchmark_min_time=0.5s 2>&1 || echo "($bench does not take --benchmark_min_time; re-run plain)"
        else
            echo "SKIPPED: $BIN not found (build failed?)"
        fi
    done
} | tee "$RESULTS_FILE"

echo
echo "Results written to $RESULTS_FILE"
