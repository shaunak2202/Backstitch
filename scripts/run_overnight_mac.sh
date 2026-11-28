#!/usr/bin/env bash
# Overnight RQ1 batch on the development Mac (ADR-016): full_sift1m_mac profile,
# rq1_main_eqthreads (inline, background, inline_eqthreads, lazy_only) and
# rq1_update_heavy_eqthreads (inline, background, inline_eqthreads), one after
# another under caffeinate, with a pause between runs.
#
#   nohup scripts/run_overnight_mac.sh > build/logs/overnight.log 2>&1 &
#
# Other batches pass their runs as arguments, one "experiment run" pair per
# argument, and may set STATUS to a separate status file:
#
#   STATUS=build/logs/final_status.tsv nohup scripts/run_overnight_mac.sh \
#     "rq1_main_eqrate inline" "rq2_debt B2pct" > build/logs/final.log 2>&1 &
#
# Before each timed run it waits (up to BUSY_WAIT_S) until no other process is
# above BUSY_PCT CPU; if the machine never quiets down the run goes ahead and is
# flagged busy. At the end every busy run is rerun once (new timestamped
# directory; nothing is overwritten). A failed run stops the batch.
# Per-run status: $STATUS (default build/logs/overnight_status.tsv).
set -u
ROOT="$(cd "$(dirname "$0")/.." && pwd)"
cd "$ROOT"

# Keep the Mac awake (display, idle, disk and system sleep). Closing the lid still sleeps it.
if [ -z "${BGR_CAFFEINATED:-}" ]; then
  export BGR_CAFFEINATED=1
  exec caffeinate -dims "$0" "$@"
fi

PROFILE=configs/profiles/full_sift1m_mac.json
PAUSE_S=${PAUSE_S:-120}
BUSY_PCT=${BUSY_PCT:-20}
BUSY_WAIT_S=${BUSY_WAIT_S:-600}
STATUS=${STATUS:-build/logs/overnight_status.tsv}
RUNS=(
  "rq1_main_eqthreads inline"
  "rq1_main_eqthreads background"
  "rq1_main_eqthreads inline_eqthreads"
  "rq1_main_eqthreads lazy_only"
  "rq1_update_heavy_eqthreads inline"
  "rq1_update_heavy_eqthreads background"
  "rq1_update_heavy_eqthreads inline_eqthreads"
)
[ $# -gt 0 ] && RUNS=("$@")
mkdir -p build/logs
[ -f "$STATUS" ] || printf "pass\texperiment\trun\tstart_utc\tseconds\texit\tbusy\tbusy_processes\n" > "$STATUS"

log() { echo "[overnight $(date -u +%H:%M:%SZ)] $*" >&2; }  # stderr: never captured by $(...)

# Processes above BUSY_PCT CPU, excluding this batch's own processes.
busy_list() {
  ps -Ao pid=,%cpu=,comm= | awk -v t="$BUSY_PCT" -v me="$$" '
    $2 + 0 > t && $1 != me && $3 !~ /(bgr_run|caffeinate|run_overnight_mac|run_experiments|\/ps$|^ps$)/ {
      printf "%s(%s%%) ", $3, $2 }' | sed 's#[^ ]*/##g'
}

# Wait up to BUSY_WAIT_S for a quiet machine; echo what was busy if it never quieted.
wait_quiet() {
  local waited=0 b
  b="$(busy_list)"
  while [ -n "$b" ] && [ "$waited" -lt "$BUSY_WAIT_S" ]; do
    log "busy: $b (waited ${waited}s)"
    sleep 30
    waited=$((waited + 30))
    b="$(busy_list)"
  done
  echo "$b"
}

run_one() {  # pass experiment run
  local pass=$1 exp=$2 run=$3 busy t0 rc
  busy="$(wait_quiet)"
  [ -n "$busy" ] && log "machine still busy after ${BUSY_WAIT_S}s, running anyway and flagging: $busy"
  log "start $exp/$run (pass $pass) load $(sysctl -n vm.loadavg)"
  t0=$(date +%s)
  local start_utc; start_utc=$(date -u +%Y-%m-%dT%H:%M:%SZ)
  .venv/bin/python -I scripts/run_experiments.py --profile "$PROFILE" \
    --experiment "configs/experiments/$exp.json" --only "$run"
  rc=$?
  local secs=$(( $(date +%s) - t0 ))
  printf "%s\t%s\t%s\t%s\t%s\t%s\t%s\t%s\n" "$pass" "$exp" "$run" "$start_utc" "$secs" "$rc" \
    "$([ -n "$busy" ] && echo yes || echo no)" "$busy" >> "$STATUS"
  log "end $exp/$run: exit $rc after ${secs}s"
  if [ "$rc" -ne 0 ]; then
    log "run failed; stopping the batch"
    exit "$rc"
  fi
  [ -n "$busy" ] && BUSY_RUNS+=("$exp $run")
  return 0
}

BUSY_RUNS=()
log "batch start, $(sysctl -n machdep.cpu.brand_string), $(pmset -g batt | head -1)"
first=1
for r in "${RUNS[@]}"; do
  [ $first -eq 1 ] || { log "pause ${PAUSE_S}s"; sleep "$PAUSE_S"; }
  first=0
  run_one main $r
done

if [ ${#BUSY_RUNS[@]} -gt 0 ]; then
  RERUN=("${BUSY_RUNS[@]}")
  BUSY_RUNS=()
  log "rerunning ${#RERUN[@]} busy-flagged run(s) once"
  for r in "${RERUN[@]}"; do
    log "pause ${PAUSE_S}s"; sleep "$PAUSE_S"
    run_one rerun $r
  done
fi
log "batch done"
