#!/bin/sh
# Runs ON the QNX target: what is SurgBot doing right now, using only the
# tools that ship with QNX.
#   surgbot-status.sh [lines]     lines of system log to show (default 25)
N=${1:-25}
PROCS="devarm armctl safetymon telemetry aiload diary"

echo "== cat /dev/surgarm   (the arm driver, a resource manager)"
cat /dev/surgarm 2>/dev/null || echo "(devarm is not running)"

echo
echo "== pidin   pid tid process thread priority state blocked-on"
for p in $PROCS; do
    pidin -p $p -F "%a %b %12N %14h %p %J %B" 2>/dev/null | grep -v "pid tid"
done

echo
echo "== slog2info   last $N SurgBot events, all processes in time order"
slog2info -b devarm,armctl,safetymon,telemetry,aiload 2>/dev/null | tail -n "$N"
