#!/bin/sh
# check.sh - on the secure image, show what the operating system grants and
# refuses. Run on the target as root:   /proc/boot/surgbot-check.sh
#
# Every access line is one run of the same program (sbprobe.c), as root
# (user id 0), under a security type chosen with "on -T type". sbprobe prints
# the user id and type it really has and the answer it got, and that text is
# what is judged, so a line cannot pass because the type switch failed.
# Root passes every file permission check, so where root is refused it is the
# policy that refused. The lines marked "control" are the same accesses under
# a type that the policy allows: they must be granted, otherwise a refusal
# would prove nothing.
#
#   -n   also try the safety monitor's name. Not done by default: the monitor
#        takes any connection that ends, even a refused attempt, for a
#        controller that died, and holds the arm for a moment (see
#        docs/security-policy.md, "Not covered").
#
# Exit status 0 only if every line is ok.

P=/proc/boot/sbprobe
ARM=/dev/surgarm
NAME=surgbot_safety
SHM=/surgbot-v5
AI_SHM=/surgbot-ai
SIM_SHM=/surgbot-sim
DOOR=/dev/cell
CAM=/dev/cell-camera
KEEP=/dev/surgarm-cell
HIST=/dev/history
LOGDIR=/data/history
ROSTER=/data/cell/roster
nok=0
nfail=0

ok()   { echo "ok    $1"; nok=$((nok + 1)); }
fail() { echo "FAIL  $1"; nfail=$((nfail + 1)); }

# granted TYPE TEXT OP TARGET / refused TYPE TEXT OP TARGET
# TYPE:USER does it as that user instead of root: for the cell keeper's paths
# the type opens the channel and the user decides which path.
probe() {
    want=$1; type=$2; text=$3; op=$4; target=$5
    uid=0
    case "$type" in *:*) uid=${type#*:}; type=${type%%:*} ;; esac
    if [ "$type" = self ]; then
        out=$($P "$op" "$target" 2>&1)
        type=$(echo "$out" | sed -n 's/.*type \([a-z_0-9]*\):.*/\1/p')
    else
        out=$(on -T "$type" -u "$uid:$uid" $P "$op" "$target" 2>&1)
    fi
    case "$out" in
    "uid $uid, type $type: $op $target: $want"*) ok "$text" ;;
    *) fail "$text   (expected: $want)" ;;
    esac
    echo "          $out"
}
granted() { probe granted "$@"; }
refused() { probe REFUSED "$@"; }

echo "== 1. Is a policy being enforced?"
if [ -e /dev/secpolgenerate ]; then
    fail "learning mode (secpolgenerate is running): nothing is enforced on this image"
elif [ ! -e /proc/boot/secpol.bin ]; then
    fail "no security policy in the boot image"
else
    ok "policy /proc/boot/secpol.bin loaded at boot, no policy generator running"
fi

echo
echo "== 2. The real stack: running, each program under its own type and user"
running() {
    got=$(pidin -p "$1" -f _W 2>/dev/null | grep -v euid | head -1 | sed 's/  */ /g; s/^ //; s/ $//')
    if [ "$got" = "$2 $3" ]; then
        ok "$1: type $2, user $3"
    else
        fail "$1: expected type $2 user $3, found '${got:-not running}'"
    fi
}
running devarm    devarm_t    200
running safetymon safetymon_t 201
running armctl    armctl_t    201
running telemetry telemetry_t 201
running cell      cell_t      204
running vision    vision_t    205
running diary     diary_t     206
running aiload    aiload_t    203

# The driver's own status text, read under a type that may talk to it.
pid() { pidin -p "$1" -f a 2>/dev/null | grep -v pid | head -1 | sed 's/ //g'; }
st=$(on -T telemetry_t cat $ARM 2>&1)
case "$st" in
*"controller   pid $(pid armctl)"*"safety lease pid $(pid safetymon)"*"cell keeper  pid $(pid cell)"*)
    ok "the driver hears the controller, the safety monitor and the cell keeper, each in its own role" ;;
*)  fail "the driver does not hear all three" ;;
esac
echo "$st" | sed -n '1,6p' | sed 's/^/          /'

echo
echo "== 3. Control: root under the types that need these is granted"
granted safetymon_t "safetymon_t opens $ARM for writing"          open-w $ARM
granted armctl_t    "armctl_t opens $ARM for writing"             open-w $ARM
granted telemetry_t "telemetry_t opens $ARM for writing"          open-w $ARM
granted telemetry_t "telemetry_t opens $ARM for reading"          open-r $ARM
granted devarm_t    "devarm_t attaches $ARM (behind the real driver)" attach $ARM
granted armctl_t:201 "armctl writes the control shared memory $SHM" shm    $SHM
granted aiload_t:203 "aiload reads the control shared memory $SHM"  shm-r  $SHM
granted aiload_t:203 "aiload writes its own shared memory $AI_SHM"  shm    $AI_SHM
granted telemetry_t:201 "telemetry reads the AI shared memory $AI_SHM" shm-r $AI_SHM
granted devarm_t:200 "devarm opens its simulated plant $SIM_SHM"    shm    $SIM_SHM
granted cell_t:204  "the cell keeper opens its own way in, $KEEP" open-w $KEEP
granted telemetry_t:201 "telemetry passes sign-ins to $DOOR"      open-w $DOOR
granted vision_t:205 "the camera AI writes reports to $CAM"       open-w $CAM
granted diary_t:206 "the diary reads the driver, $ARM, as its own user"  open-r $ARM
granted diary_t:206 "the diary reads the keeper, $DOOR, as its own user" open-r $DOOR
granted diary_t     "diary_t attaches $HIST (behind the real diary)"     attach $HIST
granted telemetry_t:201 "telemetry reads the history, $HIST"        open-r $HIST
granted self        "root, the operator here, reads the history"    open-r $HIST
granted vision_t    "vision_t opens a UDP socket"                 socket udp
granted self        "root, the supervisor here, opens $DOOR"      open-w $DOOR
granted telemetry_t "telemetry_t opens a UDP socket"              socket udp
granted safetymon_t "safetymon_t takes priority 70"               prio   70
granted safetymon_t "safetymon_t starts a program"                spawn  /proc/boot/sleep

echo
echo "== 4. Root under an AI type is refused the arm, the network, a high priority, a child"
for t in aiload_t vision_t; do
    refused $t "$t opens $ARM for reading"           open-r $ARM
    refused $t "$t opens $ARM for writing"           open-w $ARM
    refused $t "$t opens $KEEP"                      open-w $KEEP
    refused $t "$t attaches $ARM itself"             attach $ARM
    refused $t "$t takes priority 70 (the monitor's)" prio  70
    refused $t "$t starts a program"                 spawn  /proc/boot/sleep
done
refused aiload_t "aiload_t opens a UDP socket"       socket udp
refused aiload_t "aiload_t opens $DOOR"              open-w $DOOR
refused aiload_t:203 "aiload opens the control shared memory $SHM for writing" shm $SHM
refused aiload_t:203 "aiload opens the simulated plant $SIM_SHM" shm-r $SIM_SHM
refused telemetry_t:201 "telemetry opens the AI shared memory $AI_SHM for writing" shm $AI_SHM
refused telemetry_t:201 "telemetry opens the simulated plant $SIM_SHM" shm-r $SIM_SHM
refused vision_t:205 "the camera AI opens the list of people, $DOOR, for writing" open-w $DOOR
refused vision_t:205 "the camera AI opens it for reading" open-r $DOOR
refused vision_t:205 "the camera AI opens the controller's shared memory $SHM" shm-r $SHM
refused vision_t:205 "the camera AI opens the AI shared memory $AI_SHM" shm-r $AI_SHM
refused vision_t:205 "the camera AI opens the simulated plant $SIM_SHM" shm-r $SIM_SHM
refused vision_t "vision_t attaches $CAM itself"     attach $CAM

echo
echo "== 4b. The history: who can add to it, who can read the saved log"
# The AI types and the controller have no way to the diary: not to read it, not to write it.
for t in aiload_t vision_t armctl_t; do
    refused $t "$t opens $HIST for reading"          open-r $HIST
    refused $t "$t opens $HIST for writing"          open-w $HIST
    refused $t "$t opens the saved log"              open-r $LOGDIR/history.a
done
refused armctl_t:201 "armctl_t opens the saved log as the control user" open-r $LOGDIR/history.a
refused telemetry_t:201 "telemetry opens $HIST for writing"                open-w $HIST
refused telemetry_t:201 "telemetry opens the saved log"                    open-r $LOGDIR/history.a
refused telemetry_t "telemetry_t attaches $HIST (only the diary may)"      attach $HIST
refused cell_t:204  "the cell keeper opens $HIST for writing"              open-w $HIST
refused cell_t:204  "the cell keeper opens the saved log"                  open-r $LOGDIR/history.a
# The diary itself reads, and cannot move, hold or release the arm, or speak for the cell.
refused diary_t:206 "the diary opens the driver, $ARM, for writing"        open-w $ARM
refused diary_t:206 "the diary opens the keeper, $DOOR, for writing"       open-w $DOOR
refused diary_t:206 "the diary opens $KEEP"                                open-w $KEEP
refused diary_t:206 "the diary opens the people record"                    open-r $ROSTER
refused diary_t:206 "the diary opens $HIST for writing"                    open-w $HIST
refused diary_t     "diary_t attaches $ARM"                                attach $ARM
refused diary_t     "diary_t attaches $DOOR"                               attach $DOOR
refused diary_t     "diary_t starts a program"                             spawn /proc/boot/sleep
refused diary_t     "diary_t opens a UDP socket"                           socket udp
# Not even root can write an entry: a write is refused by the diary itself.
if (echo x > $HIST) 2>/dev/null; then fail "root writes to $HIST"; else ok "root writing to $HIST is refused"; fi
# The diary's own directory belongs to user 206 alone.
mode=$(ls -ld $LOGDIR 2>/dev/null | cut -c1-10)
own=$(ls -ldn $LOGDIR 2>/dev/null | sed 's/  */ /g' | cut -d' ' -f3)
if [ "$mode" = "drwx------" ] && [ "$own" = 206 ]; then ok "$LOGDIR is mode 700 and user 206's"; else fail "$LOGDIR: $mode user $own"; fi
st=$(on -T telemetry_t cat $HIST 2>&1)
case "$st" in
"history  saved"*|"history  saving"*) ok "the diary answers, and says whether it is saved" ;;
*) fail "the diary does not answer: $st" ;;
esac
echo "$st" | sed -n '1,3p' | sed 's/^/          /'

echo
echo "== 5. Others that have no business with the arm"
refused vcpu_spin_t "vcpu_spin_t opens $ARM for writing"                    open-w $ARM
refused telemetry_t "telemetry_t attaches $ARM (only the driver may)"       attach $ARM
refused devarm_t    "devarm_t attaches a path that is not its own (${ARM}2)"  attach ${ARM}2
refused self        "this root shell, with its own type, opens $ARM for writing" open-w $ARM
refused telemetry_t:201 "telemetry speaks for the cell on $KEEP"              open-w $KEEP
refused armctl_t:201 "the controller speaks for the cell on $KEEP"            open-w $KEEP
refused cell_t:204  "the cell keeper opens $ARM itself"                       open-w $ARM

echo
echo "== 6. Known gap, shown here and not counted (docs/security-policy.md)"
# Priorities up to 63 need no privilege on QNX: this policy does not keep an
# AI process below the controller (60). The monitor (70) stays above it.
out=$(on -T aiload_t $P prio 63 2>&1)
case "$out" in
*granted*) echo "gap   aiload_t may take priority 63, above the controller's 60" ;;
*)         echo "      aiload_t is refused priority 63: this gap is closed on this image" ;;
esac
echo "          $out"

if [ "$1" = -n ]; then
    echo
    echo "== 7. The safety monitor's name (each line makes the monitor hold the arm once)"
    granted armctl_t  "control: armctl_t connects to the safety monitor" name $NAME
    refused aiload_t  "aiload_t connects to the safety monitor"          name $NAME
    refused vision_t  "vision_t connects to the safety monitor"          name $NAME
fi

echo
echo "$nok ok, $nfail FAIL"
[ $nfail -eq 0 ]
