#!/bin/sh
# Runs ON the QNX target: stop every SurgBot process.
# safetymon goes first so it does not restart the controller.
# The cell keeper goes after the driver, so the last word is never "clear".
# /data/surgbot/roster stays: stopping the programs lets nobody out.
# The diary only watches: one that will not die is a warning, and its boot
# file stays, since it is still running.
diary_left=0
for p in safetymon armctl telemetry vision aiload devarm cell diary vcpu_spin; do
    slay -Q -f -s SIGKILL "$p" 2>/dev/null
    i=0
    while [ -n "$(slay -p -f "$p" 2>/dev/null)" ]; do
        if [ "$i" -ge 100 ]; then
            if [ "$p" = diary ]; then
                echo "The diary will not die. Going on without it." >&2
                diary_left=1
                break
            fi
            echo "Still waiting for $p. Keeping shared memory." >&2
            exit 1
        fi
        sleep 0.05
        i=$((i + 1))
    done
done
rm -f /dev/shmem/surgbot-v5 /dev/shmem/surgbot-v4 /dev/shmem/surgbot-ai /dev/shmem/surgbot-sim
# A stopped stack is a restart for the diary: what came before is "before the restart".
if [ "$diary_left" = 0 ]; then
    rm -f /dev/shmem/surgbot-diary-boot
fi
