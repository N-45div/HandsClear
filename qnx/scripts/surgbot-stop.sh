#!/bin/sh
# Runs ON the QNX target: stop every SurgBot process.
# safetymon goes first so it does not restart the controller.
for p in safetymon armctl telemetry aiload devarm vcpu_spin; do
    slay -Q -f $p 2>/dev/null
done
rm -f /dev/shmem/surgbot
exit 0
