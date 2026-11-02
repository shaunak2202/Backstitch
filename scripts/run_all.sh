#!/usr/bin/env bash
# Full runs for the Linux machine: SIFT1M and DEEP1M, every experiment.
#
#   scripts/run_all.sh [sift1m|deep1m|all]
#
# Prepares data, traces, ground truth and indexes first (untimed), then runs
# the experiments one at a time with nothing else on the machine. Results go
# to results/full_<dataset>_<experiment>_<run>/<timestamp>/ and plots to
# plots/full_<dataset>/. Builds with -DBGR_NATIVE=ON for the host CPU.
set -euo pipefail
cd "$(dirname "$0")/.."
which="${1:-all}"

cores=$(nproc 2>/dev/null || sysctl -n hw.physicalcpu)
phys=$(lscpu -p=Core,Socket 2>/dev/null | grep -v '^#' | sort -u | wc -l || echo "$cores")
echo "physical cores: $phys"
# The largest configuration is 8 search + 1 update + 8 workers (RQ4) = 17 threads.
if [ "$phys" -lt 17 ]; then
  echo "warning: fewer than 17 physical cores; RQ4's W8 run will refuse to start (oversubscribed)." >&2
fi
if [ "$(uname)" = "Linux" ] && [ -r /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor ]; then
  echo "cpu governor: $(cat /sys/devices/system/cpu/cpu0/cpufreq/scaling_governor) (use 'performance' for latency runs)"
fi

cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DBGR_NATIVE=ON
cmake --build build -j "$cores"
(cd build && ctest --output-on-failure -L unit)
python3 -m venv .venv && .venv/bin/pip install -q -r requirements.txt

experiments="rq1_main rq1_careful rq1_workloads rq2_debt rq3_trigger rq4_workers rq5_routing"
run_dataset() {
  local ds="$1" profile="configs/profiles/full_$1.json"
  python3 -I scripts/download_data.py "$ds"
  for e in $experiments; do
    ./build/bgr_trace --config "$profile"  # trace, ground truth and index for this profile's random churn
    .venv/bin/python -I scripts/run_experiments.py --profile "$profile" --experiment "configs/experiments/$e.json"
  done
}
case "$which" in
  sift1m) run_dataset sift1m ;;
  deep1m) run_dataset deep1m ;;
  all) run_dataset sift1m; run_dataset deep1m ;;
  *) echo "usage: $0 [sift1m|deep1m|all]" >&2; exit 2 ;;
esac
.venv/bin/python -I scripts/plot_results.py readme
