#!/usr/bin/env bash
# Performance regression check for the framer, relative to this machine.
#
# Runs BM_MessagesRangeFor and BM_ReferenceAsm (a fixed assembly loop, x86-64 only) interleaved on
# one pinned core, with the GCC and Clang Release builds, and computes messages() / reference.
# The ratio does not depend on the machine's speed, but it does depend on the CPU and the compiler
# version, so the first run on a machine records it in build/perf_baseline.json (not in git) and
# later runs fail if it grows by more than TOLERANCE. Example: 1.12 on a Ryzen 5 7600X with GCC 13
# and Clang 18 (docs/framer.md).
#
# Usage: scripts/perf_check.sh [--update]   (--update records the current ratios as the baseline)
# Env:   ITCH_FILE, CORE=2, REPS=10, TOLERANCE=0.05
set -euo pipefail

cd "$(dirname "$0")/.."
ITCH_FILE=${ITCH_FILE:-data/12302019.NASDAQ_ITCH50}
CORE=${CORE:-2}
REPS=${REPS:-10}
TOLERANCE=${TOLERANCE:-0.05}
UPDATE=0
[[ "${1:-}" == "--update" ]] && UPDATE=1
BASELINE=build/perf_baseline.json

if [[ "$(uname -m)" != "x86_64" ]]; then
    echo "perf_check: skipped, the assembly reference exists only on x86-64"
    exit 0
fi
if [[ ! -f "$ITCH_FILE" ]]; then
    echo "perf_check: $ITCH_FILE not found (set ITCH_FILE)" >&2
    exit 2
fi
export ITCH_FILE
cpu=$(grep -m1 "model name" /proc/cpuinfo | cut -d: -f2- | sed 's/^ *//')

status=0
for compiler in gcc clang; do
    preset="$compiler-release"
    cmake --preset "$preset" >/dev/null
    cmake --build --preset "$preset" --target bench_framer >/dev/null
    cxx=$(grep -m1 '^CMAKE_CXX_COMPILER:' "build/$preset/CMakeCache.txt" | cut -d= -f2-)
    key="$cpu | $("$cxx" --version | head -1)"

    json=$(taskset -c "$CORE" "build/$preset/bench/bench_framer" \
        --benchmark_filter='^(BM_MessagesRangeFor|BM_ReferenceAsm)$' \
        --benchmark_repetitions="$REPS" \
        --benchmark_enable_random_interleaving=true \
        --benchmark_report_aggregates_only=true \
        --benchmark_format=json 2>/dev/null)

    python3 -c '
import json, os, sys
key, baseline_path, tolerance, update = sys.argv[1], sys.argv[2], float(sys.argv[3]), sys.argv[4] == "1"
runs = json.load(sys.stdin)["benchmarks"]
errors = [r["error_message"] for r in runs if r.get("error_occurred")]
if errors:
    print(f"{key}\n  ERROR {errors[0]}")
    sys.exit(1)
median = {r["run_name"]: r["real_time"] for r in runs if r.get("aggregate_name") == "median"}
msgs, ref = median["BM_MessagesRangeFor"], median["BM_ReferenceAsm"]
ratio = msgs / ref
baselines = json.load(open(baseline_path)) if os.path.exists(baseline_path) else {}
line = f"{key}\n  messages() {msgs:.2f} ms, reference {ref:.2f} ms, ratio {ratio:.3f}"
if update or key not in baselines:
    baselines[key] = round(ratio, 4)
    os.makedirs(os.path.dirname(baseline_path), exist_ok=True)
    json.dump(baselines, open(baseline_path, "w"), indent=2)
    print(f"{line}: recorded as the baseline for this CPU and compiler")
    sys.exit(0)
limit = baselines[key] * (1 + tolerance)
ok = ratio <= limit
verdict = "ok" if ok else "REGRESSION"
print(f"{line}, baseline {baselines[key]:.3f}, limit {limit:.3f}: {verdict}")
sys.exit(0 if ok else 1)
' "$key" "$BASELINE" "$TOLERANCE" "$UPDATE" <<<"$json" || status=1
done
exit $status
