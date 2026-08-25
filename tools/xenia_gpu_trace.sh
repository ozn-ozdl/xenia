#!/usr/bin/env bash
# Record a Metal System Trace of xenia_canary for GPU-work analysis.
#
# This captures the per-encoder GPU timeline (Metal System Trace template) that
# tools/xenia_gpu_flame.py turns into an HTML flame graph.
#
# Two modes:
#
#   Launch mode (default):  launches the game and records from app start.
#     tools/xenia_gpu_trace.sh [DURATION_S] [OUT.trace] [-- xenia args...]
#
#   Attach mode (recommended for gameplay): attaches to an already-running
#     game (boot it yourself first, drive into the scene you want to profile,
#     then attach). A game crash during the capture can't corrupt the trace -
#     finalization is driven by the time limit, not by app exit.
#     tools/xenia_gpu_trace.sh --attach [DURATION_S] [OUT.trace]
#
# Examples:
#   tools/xenia_gpu_trace.sh --attach 30 /tmp/forza_flame.trace
#   tools/xenia_gpu_trace.sh 20 /tmp/forza_control.trace -- \
#       --vulkan_direct_texture_load_storage_image=false
#
# Notes:
#   - Requires Xcode / Command Line Tools (xctrace + the Instruments "Metal
#     System Trace" template).
#   - Space: ~175 MB/s of intermediate data while recording, ~20 MB/s final
#     .trace. The script refuses to start if the drive can't hold it.
#   - Launch mode: xctrace stops capturing at the time limit but waits for
#     the game to exit; the script TERMs the game it launched so the trace
#     finalizes. If the game crashes on its own during a launch-mode capture,
#     the resulting .trace can be unreadable - use attach mode instead.

set -euo pipefail
cd "$(dirname "$0")/.."

GAME_PATH="${GAME_PATH:-../forzaHorizon.iso}"
DURATION="${1:-60}"
OUT="${2:-/tmp/xenia_gpu_$(date +%Y%m%d_%H%M%S).trace}"
TEMPLATE="${TEMPLATE:-Metal System Trace}"

if [ "$1" = "--attach" ]; then
  ATTACH=1
  DURATION="${2:-30}"
  OUT="${3:-/tmp/xenia_gpu_$(date +%Y%m%d_%H%M%S).trace}"
  shift 3 2>/dev/null || true
else
  ATTACH=0
  shift 2 2>/dev/null || true
fi

# Remaining arguments after positionals - split on a literal "--" if present.
XTRA_ARGS=()
if [ "$#" -gt 0 ]; then
  if [ "$1" = "--" ]; then shift; fi
  XTRA_ARGS=("$@")
fi

if ! command -v xctrace >/dev/null 2>&1; then
  echo "xctrace not found - install Xcode / Command Line Tools" >&2
  exit 1
fi

# Metal System Trace records a kernel trace into a temp instruments*.ktrace
# file; interrupted captures leave it behind (several GB each). Remember the
# current set so we can clean up exactly the ones this run creates.
KTTRACE_GLOB="/private/var/folders/j1/*/T/instruments*.ktrace"
KTTRACE_BEFORE=$(ls -la $KTTRACE_GLOB 2>/dev/null || true | awk '{print $5, $9}')
cleanup_ktraces() {
  ls -la $KTTRACE_GLOB 2>/dev/null || true | awk '{print $5, $9}' | while read -r sz path; do
    case "$KTTRACE_BEFORE" in
      *"$path"*) ;;  # existed before this run - leave it
      *) rm -f "$path" 2>/dev/null ;;  # created by this run
    esac
  done
}
trap cleanup_ktraces EXIT

# Disk-space guard: a busy game captures at roughly 300-350 MB/s of
# intermediate data (kernel trace) and the finalize needs several GB more to
# write the .trace - under-estimating this twice filled the drive. Require
# ~350 MB/s of intermediate plus final .trace plus 3 GB headroom.
FREE_KB=$(df -k /System/Volumes/Data 2>/dev/null | awk 'NR==2{print $4}')
NEED_MB=$((DURATION * 350 + 3072 + 2048))
if [ -z "$FREE_KB" ] || [ "$FREE_KB" -lt 1048576 ]; then
  echo "WARNING: fewer than 1 GB free on the data volume."
fi
if [ -z "$FREE_KB" ] || [ "$FREE_KB" -lt $((NEED_MB * 1024)) ]; then
  echo "ERROR: not enough free space for a ${DURATION}s capture"
  echo "       (need ~$((NEED_MB / 1024)) GB intermediate + 2 GB headroom)."
  echo "       Free some space first, or shorten the capture, e.g.:"
  echo "       $0 --attach 10"
  exit 1
fi

XCTRACE_ARGS=(--template "$TEMPLATE" --time-limit "${DURATION}s"
              --output "$OUT")

if [ "$ATTACH" -eq 1 ]; then
  XENIA_PID=$(pgrep -x xenia_canary | head -1 || true)
  if [ -z "$XENIA_PID" ]; then
    echo "ERROR: no running xenia_canary found to attach to." >&2
    echo "       Start the game first (with --vulkan_native_metal_presentation=true),"
    echo "       get into the scene you want to profile, then re-run." >&2
    exit 1
  fi
  echo "Recording ${DURATION}s of the running game (pid $XENIA_PID) -> $OUT"
  echo "  (finalizes automatically at the time limit; the game keeps running.)"
  echo "  $(echo $FREE_KB | awk '{printf "%.1f", $1/1024/1024}') GB free - needs ~$((NEED_MB / 1024)) GB."
  xctrace record "${XCTRACE_ARGS[@]}" --attach "$XENIA_PID"
else
  echo "Recording ${DURATION}s of Metal System Trace -> $OUT"
  echo "  xenia args: ${XTRA_ARGS[*]:-}"
  echo "  (game boot takes ~15-20s, so ${DURATION}s includes boot + gameplay;"
  echo "   if the game crashes during capture the trace may be unreadable -"
  echo "   use --attach instead. Needs ~$((NEED_MB / 1024)) GB.)"
  (xctrace record "${XCTRACE_ARGS[@]}" \
    --launch -- ./build/bin/macOS/Release/xenia_canary "$GAME_PATH" \
    --vulkan_native_metal_presentation=true \
    ${XTRA_ARGS[@]+\"${XTRA_ARGS[@]}\"} > "$OUT.record.log" 2>&1) &
  XCTRACE_PID=$!

  sleep "$((DURATION + 5))"
  # xctrace record stops capturing at the time limit but does NOT exit while
  # the launched game is still running - TERM the game we launched so xctrace
  # finalizes on app exit.
  if kill -0 "$XCTRACE_PID" 2>/dev/null; then
    echo "Time limit reached - closing the game so the trace finalizes..."
    pkill -TERM -f "xenia_canary .*$GAME_PATH" 2>/dev/null || true
  fi
  for _ in $(seq 1 60); do
    kill -0 "$XCTRACE_PID" 2>/dev/null || break
    sleep 5
  done
  if kill -0 "$XCTRACE_PID" 2>/dev/null; then
    echo "Trace still finalizing - sending SIGINT..."
    kill -INT "$XCTRACE_PID" 2>/dev/null || true
    for _ in $(seq 1 36); do
      kill -0 "$XCTRACE_PID" 2>/dev/null || break
      sleep 5
    done
  fi
  wait "$XCTRACE_PID" 2>/dev/null || true
fi

echo
echo "Recorded: $OUT"
echo "Next: tools/xenia_gpu_flame.py $OUT"