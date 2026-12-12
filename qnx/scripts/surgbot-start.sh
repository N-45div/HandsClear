#!/bin/sh
# Runs ON the QNX target: (re)start the whole SurgBot stack.
#   HOST_IP   address of the machine running the dashboard (default 172.31.1.1)
#   CELL_ARGS  options of the cell keeper. "-N" (sim default) = no camera fitted;
#              CELL_ARGS=" " = the arm also needs the camera to say "clear"
#   ARMCTL_ARGS  the job. Simulated arm, default: carry a block (-C). " " = the
#              arm follows a simulated hand instead. A serial arm only runs a
#              checked cycle: the one of arm.conf, or yours if it has -C and passes -K
#   ARMCTL_ARGS / DEVARM_ARGS / TELEMETRY_ARGS  extra arguments for those programs
#   SAFETY_ARGS  safetymon options. Default "-w 10000 -m 12": 10 ms hang
#              watchdog (the VM host can stall a few ms) and at most 12 missed
#              deadlines in any 128 ms. On real hardware use "-w 3000 -m 12".
#   DIARY_ARGS  options of the action diary ("-d dir -B name": where it writes, and
#              the name that tells a restart of the machine from one of the program)
#   VCPU_SPIN  1 = keep virtual CPUs awake (QEMU/VM targets only, see
#              vcpuspin/vcpu_spin.c). Set 0 on real hardware. Default 1.

D=/data/surgbot
B=$D/bin
L=$D/log
HOST_IP=${HOST_IP:-172.31.1.1}
VCPU_SPIN=${VCPU_SPIN:-1}
# Only an explicitly selected serial arm uses the bench calibration.
# Require camera reports on serial unless a test supplies its own cell options.
case " $DEVARM_ARGS " in
    *" -s "*)
        CELL_ARGS=${CELL_ARGS:-" "}
        if [ ! -f "$D/arm.conf" ]; then
            echo "A serial arm needs $D/arm.conf with the numbers of the arm. Nothing started." >&2
            echo "Copy qnx/scripts/arm.conf there after you edited it: docs/first-run.md" >&2
            exit 1
        fi
        # Nothing from outside may stand in for a number of arm.conf.
        unset SB_LINKS SB_LIMITS SB_INVERT SB_Q90 INVERT Q90 GRIP POINTS PICK CARRY SPEED
        . "$D/arm.conf" || exit 1
        for name in SB_LINKS SB_LIMITS INVERT Q90 GRIP POINTS PICK CARRY SPEED; do
            eval "value=\$$name"
            case "$value" in
                ""|*[!0-9.,-]*)
                    echo "arm.conf: $name is missing or is not numbers separated by commas (it is '$value'). Nothing started." >&2
                    exit 1 ;;
            esac
        done
        export SB_LINKS SB_LIMITS
        export SB_INVERT=$INVERT SB_Q90=$Q90      # armctl checks the way from the rest pose
        DEVARM_ARGS="$DEVARM_ARGS -i $INVERT -o $Q90 -g $GRIP"
        if [ -z "$ARMCTL_ARGS" ]; then
            ARMCTL_ARGS="-C $POINTS,$PICK,$CARRY -V $SPEED"
        else
            case " $ARMCTL_ARGS " in
                *" -C "*) ;;       # checked below with -K, like the one of arm.conf
                *) echo "ARMCTL_ARGS has no -C ('$ARMCTL_ARGS'). A serial arm runs only the checked cycle of arm.conf. Nothing started." >&2
                   exit 1 ;;
            esac
        fi ;;
    *)  # Simulated arm: carry a block between two places, no camera.
        CELL_ARGS=${CELL_ARGS:--N}
        ARMCTL_ARGS=${ARMCTL_ARGS:--C 130,-50,130,50,40,90} ;;
esac
SAFETY_ARGS=${SAFETY_ARGS:--w 10000 -m 12}
mkdir -p $L

"$D/surgbot-stop.sh" || exit 1

case " $ARMCTL_ARGS " in
    *" -C "*) "$B/armctl" -K $ARMCTL_ARGS || exit 1 ;;
esac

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
# The action diary only watches and writes things down: nothing waits for it.
nohup $B/diary $DIARY_ARGS > $L/diary.log 2>&1 &
# A user and group of its own: it can write camera reports and nothing else.
nohup $B/vision -U 205:205 > $L/vision.log 2>&1 &
nohup $B/telemetry -H $HOST_IP $TELEMETRY_ARGS > $L/telemetry.log 2>&1 &
nohup $B/aiload > $L/aiload.log 2>&1 &
nohup $B/safetymon $SAFETY_ARGS -- $B/armctl $ARMCTL_ARGS > $L/safetymon.log 2>&1 &

sleep 1
echo "SurgBot started:"
pidin -f an | grep -E "devarm|armctl|safetymon|cell|vision|telemetry|aiload|vcpu_spin|diary"
cat /dev/cell
