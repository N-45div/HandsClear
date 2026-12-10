#!/bin/sh
# Runs ON the QNX target: capture a kernel event trace of the running stack
# with tracelogger (every QNX 8.0 kernel is instrumented, nothing to rebuild).
#   surgbot-trace.sh [seconds]    default 2
#   TRACE_FILE   where to write   default /dev/shmem/surgbot.kev (RAM, so the
#                                 capture itself does no disk I/O)
#   TRACE_ARGS   extra tracelogger options, e.g. "-F1" to leave out the
#                kernel-call class and get a smaller file
#
# Open the .kev file in the System Profiler (Momentics IDE), or print it on
# the host with traceprinter: host/scripts/trace.sh does both steps.
# What to look for:
#   - thread "control-1khz" of armctl becoming RUNNING once per period, taking
#     the CPU from an "ai-worker-N" thread of aiload each time
#   - devarm's "resmgr" thread running at armctl's priority while it serves it
#   - SurgBot's own events (user events, the same text as in slog2info), for
#     example a FAULT from safetymon right after the controller disappears
S=${1:-2}
F=${TRACE_FILE:-/dev/shmem/surgbot.kev}

rm -f "$F"
echo "tracing for $S s into $F ..."
tracelogger -s "$S" -f "$F" $TRACE_ARGS || exit 1
ls -l "$F"
