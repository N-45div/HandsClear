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
start()    { echo rearm >/dev/surgarm; } 2>/dev/null
no_start() { ! start && sample && [ $((mask & 8)) = 8 ]; }
no()       { ! "$@"; }
moves()    { sample; a=$pose; sleep 0.4; sample && [ "$mask" = 0 ] && [ "$a" != "$pose" ]; }
still()    { sample; [ "$pose" = "$frozen" ]; }
go()       { start && moves; }
bg()       { nohup "$@" </dev/null >>log/celltest.log 2>&1 & }
gone()     { i=0; while [ -e "$1" ] && [ $i -lt 100 ]; do sleep 0.02; i=$((i + 1)); done; [ ! -e "$1" ]; }
die()      { slay -Q -f -s SIGKILL "$1"; }
stack()    { CELL_ARGS="-N -f $R" SAFETY_ARGS="$SAFETY" DEVARM_ARGS= \
             ARMCTL_ARGS="-C 130,-50,130,50,40,90" ./surgbot-start.sh >/dev/null 2>&1; }

PEOPLE=16 CELL=48 REARM=8

echo "== nobody knows who is inside"
rm -f $R
stack
check "no record: unknown is inside"               inside "1 unknown"
check "held for people and start button"           settle $((PEOPLE + REARM))
check "start is refused"                           no_start
check "nobody can sign unknown out"                no cell out unknown 0000
check "root overrides"                             cell override unknown
check "clear, and it still waits for start"        settle $REARM
check "start: the arm works by itself"             go

echo "== one person goes in, then everything dies"
check "maya signs in"                              cell in maya 2468
check "the arm stops"                              settle $((PEOPLE + REARM))
sample; frozen=$pose
check "start is refused"                           no_start
check "wrong code does not let her out"            no cell out maya 1111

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

echo "== damaged record"
cell in ravi 1357
die cell; gone /dev/cell
echo garbage >$R
bg $B/cell -N -f $R; sleep 0.5
check "unknown is inside"                          inside "1 unknown"
check "start is refused"                           no_start

rm -f $R $R.new
./surgbot-stop.sh
echo
echo "$nok ok, $bad FAIL"
[ $bad = 0 ]
