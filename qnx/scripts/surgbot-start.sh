#!/bin/sh
# Runs ON the QNX target: (re)start the whole SurgBot stack.
#   HOST_IP   address of the machine running the dashboard (default 172.31.1.1)
#   CELL_ARGS  options of the cell keeper. "-N" (default) = no camera fitted;
#              CELL_ARGS=" " = the arm also needs the camera to say "clear"
#   ARMCTL_ARGS / DEVARM_ARGS  extra arguments for those programs
#   SAFETY_ARGS  safetymon options. Default "-w 10000 -m 12": 10 ms hang
#              watchdog (the VM host can stall a few ms) and at most 12 missed
#              deadlines in any 128 ms. On real hardware use "-w 3000 -m 12".
#   VCPU_SPIN  1 = keep virtual CPUs awake (QEMU/VM targets only, see
#              vcpuspin/vcpu_spin.c). Set 0 on real hardware. Default 1.

D=/data/surgbot
B=$D/bin
L=$D/log
HOST_IP=${HOST_IP:-172.31.1.1}
VCPU_SPIN=${VCPU_SPIN:-1}
CELL_ARGS=${CELL_ARGS:--N}
SAFETY_ARGS=${SAFETY_ARGS:--w 10000 -m 12}
mkdir -p $L

"$D/surgbot-stop.sh" || exit 1

if [ "$VCPU_SPIN" = 1 ]; then
    nohup $B/vcpu_spin > $L/vcpu_spin.log 2>&1 &
fi

nohup $B/devarm $DEVARM_ARGS > $L/devarm.log 2>&1 &
i=0
while [ ! -e /dev/surgarm ] && [ $i -lt 50 ]; do
    sleep 0.1 2>/dev/null || sleep 1
    i=$((i + 1))
done
if [ ! -e /dev/surgarm ]; then
    echo "devarm failed to start:"; cat $L/devarm.log; exit 1
fi

nohup $B/cell $CELL_ARGS > $L/cell.log 2>&1 &
# A user and group of its own: it can write camera reports and nothing else.
nohup $B/vision -U 205:205 > $L/vision.log 2>&1 &
nohup $B/telemetry -H $HOST_IP > $L/telemetry.log 2>&1 &
nohup $B/aiload > $L/aiload.log 2>&1 &
nohup $B/safetymon $SAFETY_ARGS -- $B/armctl $ARMCTL_ARGS > $L/safetymon.log 2>&1 &

sleep 1
echo "SurgBot started:"
pidin -f an | grep -E "devarm|armctl|safetymon|cell|vision|telemetry|aiload|vcpu_spin"
cat /dev/cell
