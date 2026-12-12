#!/bin/sh
# Target only, simulated arm: try to lose the person who is inside the cell.
# Uses its own record file, not /data/surgbot/roster.
D=/data/surgbot
B=$D/bin
A=$B/arm_test
R=$D/roster.test
cd "$D" || exit 1
if [ -e /dev/surgarm ] && ! "$A" sample >/dev/null 2>&1; then
    echo "Requires the simulator. Leaving the running driver alone." >&2
    exit 1
fi
SAFETY=${SAFETY_ARGS:--w 10000 -m 12}
nok=0
bad=0

check()    # text, then a command
{
    text=$1; shift
    if "$@"; then
        echo "ok    $text"; nok=$((nok + 1))
    else
        echo "FAIL  $text   (hold $mask, $(head -1 /dev/cell 2>/dev/null))"; bad=$((bad + 1))
    fi
}
sample()
{
    set -- $("$A" sample 2>/dev/null)
    [ "$#" = 7 ] || return 1
    mask=$1 ctl=$2 pose="$4 $5 $6 $7"
}
# Wait until the hold bits are exactly this, and stay so.
settle()
{
    i=0 n=0
    while [ $i -lt 200 ]; do
        i=$((i + 1))
        sleep 0.03
        if sample && [ "$mask" = "$1" ]; then n=$((n + 1)); else n=0; fi
        [ $n -ge 5 ] && return 0
    done
    return 1
}
cell()     { echo "$*" >/dev/cell; } 2>/dev/null
inside()   { [ "$(head -1 /dev/cell)" = "inside  $1" ]; }
start()    { "$A" press; } 2>/dev/null     # writes "rearm NUMBER" with the number the arm shows now
# Refused, still held, and because of the people (or the bits in $1).
no_start() { ! start && sample && [ $((mask & 8)) = 8 ] && "$A" refused "${1:-16}"; }
no()       { ! "$@"; }
moves()    { sample; a=$pose; sleep 0.4; sample && [ "$mask" = 0 ] && [ "$a" != "$pose" ]; }
still()    { sample; [ "$pose" = "$frozen" ]; }
people_held() { sample && [ $((mask & PEOPLE)) = $PEOPLE ]; }
go()       { start && moves; }
bg()       { nohup "$@" </dev/null >>log/celltest.log 2>&1 & }
gone()     { i=0; while [ -e "$1" ] && [ $i -lt 100 ]; do sleep 0.02; i=$((i + 1)); done; [ ! -e "$1" ]; }
die()      { slay -Q -f -s SIGKILL "$1"; }
stack()    { CELL_ARGS="-N -f $R" SAFETY_ARGS="$SAFETY" DEVARM_ARGS= \
             ARMCTL_ARGS="-C 130,-50,130,50,40,90" ./surgbot-start.sh >/dev/null 2>&1; }

PEOPLE=16 CELL=48 REARM=8

echo "== nobody knows who is inside"
rm -f $R $R.2 $R.new
stack
check "no record: unknown is inside"               inside "1 unknown"
check "held for people and start button"           settle $((PEOPLE + REARM))
check "start is refused"                           no_start
no cell out unknown 0000
check "nobody can sign unknown out"                inside "1 unknown"
cell in tom 0000; cell out tom 0000
check "nor by coming and going"                    inside "1 unknown"
check "root overrides"                             cell override unknown
check "clear, and it still waits for start"        settle $REARM
check "start: the arm works by itself"             go

echo "== one person goes in, then everything dies"
check "maya signs in"                              cell in maya 2468
check "the arm stops"                              settle $((PEOPLE + REARM))
sample; frozen=$pose
check "start is refused"                           no_start
cell out maya 1111
check "wrong code does not let her out"            inside "1 maya"
# Another person's right code in between must not reset the count.
cell in tom 0000; cell out maya 1112; cell out tom 0000; cell out maya 1113
cell out maya 2468
check "after 3 wrong codes even the right one waits" inside "1 maya"

die armctl
check "controller killed: still inside, held"      settle $((PEOPLE + REARM))
check "  start is refused"                         no_start

die cell; gone /dev/cell
check "cell keeper killed: driver holds by itself" settle $((CELL + REARM))
check "  start is refused"                         no_start
bg $B/cell -N -f $R; sleep 0.5
check "  restarted: it remembers maya"             inside "1 maya"
check "  start is refused"                         no_start

die devarm; gone /dev/surgarm
bg $B/devarm
check "arm driver killed and restarted: held"      settle $((PEOPLE + REARM))
check "  start is refused"                         no_start

check "the arm never moved in all this"            still

# The simulated arm's position lives in memory that a full stop clears, so
# compare from the first sample after it.
./surgbot-stop.sh; stack
sample; frozen=$pose
check "whole stack restarted: maya is still inside" inside "1 maya"
check "  held"                                     settle $((PEOPLE + REARM))
check "  start is refused"                         no_start
check "  no movement"                              still

echo "== she comes out"
check "her own code"                               cell out maya 2468
check "clear, and it still waits for start"        settle $REARM
check "  no movement"                              still
check "start: it works again"                      go

echo "== keeper killed with nobody inside"
die cell; gone /dev/cell
check "the arm stops"                              settle $((CELL + REARM))
bg $B/cell -N -f $R
check "keeper back: clear, waits for start"        settle $REARM
check "start: it works again"                      go

echo "== keeper hangs: alive, but silent"
slay -Q -f -s SIGSTOP cell
check "the arm stops"                              settle $((CELL + REARM))
slay -Q -f -s SIGCONT cell
check "keeper back: clear, waits for start"        settle $REARM
check "start: it works again"                      go

echo "== the record cannot be written"
mkdir $R.new
no cell in ravi 1357
check "ravi is told it went wrong, and is inside"  inside "1 ravi"
check "held"                                       settle $((PEOPLE + REARM))
cell out ravi 1357
check "he cannot leave what is not written down"   inside "1 ravi"
rmdir $R.new
sleep 1.5
die cell; gone /dev/cell
$B/cell -N -f /data/surgbot/no-such-dir/roster 2>/dev/null
check "a keeper that cannot write does not start"  no test -e /dev/cell
bg $B/cell -N -f $R; sleep 0.5
check "disk back: written after all"               inside "1 ravi"
mkdir $R.new
cell out ravi 1357; cell in lena 8642
die cell; gone /dev/cell; rmdir $R.new
bg $B/cell -N -f $R; sleep 0.5
check "killed before it could write: ravi and unknown" inside "2 ravi unknown"
cell override unknown; cell out ravi 1357

echo "== the new record takes its name, then the directory cannot be synced"
# A keeper with its own user in a directory it may write and search but not
# read: the rename works and the sync of the directory does not.
S=$D/celltest-dir
rm -rf $S; mkdir $S; chown 204:204 $S
die cell; gone /dev/cell
bg $B/cell -N -f $S/roster -U 204:204; sleep 0.5
cell override unknown
cell in sam 1470
check "sam is inside, written"                     inside "1 sam"
chmod 300 $S
cell out sam 1470
check "he stays inside: the record may not say he left" inside "1 sam"
check "  held for the people"                      people_held
die cell; gone /dev/cell; chmod 700 $S
bg $B/cell -N -f $S/roster -U 204:204; sleep 0.5
check "restarted: sam is still on the list, exactly" inside "1 sam"
die cell; gone /dev/cell; rm -rf $S
bg $B/cell -N -f $R; sleep 0.5
cell override unknown

echo "== a sign-out that cannot start must leave the record alone"
# Nothing is replaced, so nothing may be "put back": the good record stays.
cell in maya 2468; cell in ravi 1357
check "two inside, written"                        inside "2 maya ravi"
mkdir $R.new
cell out ravi 1357
check "ravi stays inside"                          inside "2 maya ravi"
check "  the record is still reported as written"  grep -q "record  written" /dev/cell
die cell; gone /dev/cell; rmdir $R.new
bg $B/cell -N -f $R; sleep 0.5
check "restarted: both are still there, no unknown" inside "2 maya ravi"

echo "== two copies of the record"
# One copy older than the other: a person too many is safe, one too few is not.
cell out ravi 1357
check "ravi out, both copies say so"               inside "1 maya"
cp $R $R.a
die cell; gone /dev/cell
cp $R.a $R.2
bg $B/cell -N -f $R; sleep 0.5
check "copies that agree"                          inside "1 maya"
cell in vera 8642
die cell; gone /dev/cell
cp $R.a $R.2
bg $B/cell -N -f $R; sleep 0.5
check "copies that differ: everybody on either"    inside "2 maya vera"
cell out vera 8642
rm -f $R.a
die cell; gone /dev/cell; rm -f $R
bg $B/cell -N -f $R; sleep 0.5
check "only the second copy is left: its names and unknown" inside "2 maya unknown"
cell out maya 2468; cell override unknown

echo "== a visit ends only by its own id"
cell in vera 8642 0a1b2c3d
check "vera is in, with her id"                    grep -q "visits  0a1b2c3d" /dev/cell
cell out vera 8642 ffffffff
check "another id does not end the visit"          inside "1 vera"
cell out vera 8642 0a1b2c3d
check "her own id does"                            inside "0"
cell in vera 8642 0a1b2c3d
cell out vera 8642 0a1b2c3d; cell in vera 8642 11112222
cell out vera 8642 0a1b2c3d
check "the old id cannot end the next visit"       inside "1 vera"
cell out vera 8642
check "without an id, name and code are enough"    inside "0"
cell in vera 8642 0A1B2C3D
check "a malformed id is refused"                  inside "0"

echo "== carrying a block when the controller dies"
check "start"                                      go
i=0
while sample && [ $i -lt 400 ]; do
    case "${pose##* }" in 1|0.99*) break ;; esac       # closed: it may print 0.9999998
    sleep 0.02; i=$((i + 1))
done
sleep 1
die armctl
check "held, new controller"                       settle $REARM
start; i=0; open=0
while [ $i -lt 25 ]; do sample; case "${pose##* }" in 1|0.99*) ;; *) open=1 ;; esac; sleep 0.02; i=$((i + 1)); done
check "it does not let go of the block"            [ $open = 0 ]

echo "== camera"
die cell; gone /dev/cell
bg $B/cell -f $R
CAMERA=32
check "fitted but silent: held"                    settle $((CAMERA + REARM))
check "  start is refused"                         no_start $CAMERA
"$A" cam clear 1500 & feed=$!
sleep 0.5
check "clear: only its own veto goes"              settle $REARM
check "  start: the arm works"                     start
wait $feed
check "silent again: held"                         settle $((CAMERA + REARM))
check "nobody on the list"                         inside "0"
"$A" cam blind 600
check "blind puts nobody on the list"              inside "0"
"$A" cam hand 600
check "a hand: somebody unknown is inside"         inside "1 unknown"
"$A" cam clear 3000 & feed=$!
sleep 0.5
check "clear takes nobody off"                     settle $((PEOPLE + REARM))
check "  start is refused"                         no_start
wait $feed
die cell; gone /dev/cell
bg $B/cell -N -f $R; sleep 0.5
cell override unknown

echo "== a hand through vision, to a keeper that has just restarted"
# vision holds a handle to the keeper's camera path, which is stale after a restart.
# The hand must get through anyway, and a "clear" right behind it must not undo it.
die cell; gone /dev/cell
bg $B/cell -f $R; sleep 0.5
bg $B/vision -L 5107; vp=$!; sleep 0.5
V="$B/vision_send 5107"
$V clear; sleep 0.3
die cell; gone /dev/cell
bg $B/cell -f $R; sleep 0.5
$V hand clear; sleep 0.1
check "hand, then clear: the hand stands"          grep -q "camera  hand" /dev/cell
kill $vp
die cell; gone /dev/cell
bg $B/cell -N -f $R; sleep 0.5
cell override unknown

echo "== damaged record"
cell in ravi 1357
die cell; gone /dev/cell
dd if=/dev/zero of=$R bs=1 count=1 seek=17 conv=notrunc 2>/dev/null
dd if=/dev/zero of=$R.2 bs=1 count=1 seek=17 conv=notrunc 2>/dev/null
bg $B/cell -N -f $R; sleep 0.5
check "unknown is inside"                          inside "1 unknown"
check "start is refused"                           no_start

rm -f $R $R.2 $R.new $R.a
./surgbot-stop.sh
echo
echo "$nok ok, $bad FAIL"
[ $bad = 0 ]
