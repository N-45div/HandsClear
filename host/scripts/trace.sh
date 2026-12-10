#!/usr/bin/env bash
# Capture a QNX kernel event trace of the running SurgBot stack, copy it to
# this machine and print SurgBot's own events from it.
# Run from WSL/Linux with QNX SDP 8.0 installed, after deploy.sh.
#   host/scripts/trace.sh [seconds]      default 2
#   QNX_IP     target address             (default 172.31.1.246)
#   TRACE_DIR  where the files go here    (default ./trace, git-ignored)
#
# Result: $TRACE_DIR/surgbot.kev  open it in the Momentics System Profiler
#         $TRACE_DIR/surgbot.txt  the same trace as text (traceprinter)
#
# Tip: press a fault button on the dashboard (crash, hang) while it captures.
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
SECS="${1:-2}"
QNX_IP="${QNX_IP:-172.31.1.246}"
SDP="${QNX_SDP:-$HOME/qnx800}"
OUT="${TRACE_DIR:-$ROOT/trace}"
SSH_OPTS=(-o StrictHostKeyChecking=accept-new -o ConnectTimeout=10)

# shellcheck disable=SC1091
source "$SDP/qnxsdp-env.sh" >/dev/null
mkdir -p "$OUT"

ssh "${SSH_OPTS[@]}" "root@$QNX_IP" "/data/surgbot/surgbot-trace.sh $SECS"
scp -q "${SSH_OPTS[@]}" "root@$QNX_IP:/dev/shmem/surgbot.kev" "$OUT/surgbot.kev"
ssh "${SSH_OPTS[@]}" "root@$QNX_IP" "rm -f /dev/shmem/surgbot.kev"

traceprinter -f "$OUT/surgbot.kev" -o "$OUT/surgbot.txt"
echo "trace:  $OUT/surgbot.kev"
echo "text:   $OUT/surgbot.txt ($(wc -l < "$OUT/surgbot.txt") events)"
echo "SurgBot events in the trace (user events):"
grep USREVENT "$OUT/surgbot.txt" || echo "  (none in this capture: nothing was logged while it ran)"
