#!/bin/sh
# Target only, simulated arm: does the action diary remember what happened, and
# only that? Uses its own files (/data/diary-test) and its own roster file; the
# real history in /data/history is not touched.
D=/data/surgbot
B=$D/bin
A=$B/arm_test
R=$D/roster.test
H=/data/diary-test
BOOT=/diary-test-boot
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
        echo "FAIL  $text   (hold $mask)"; bad=$((bad + 1))
        tail -6 /dev/history 2>/dev/null | sed 's/^/        /'
    fi
}
sample()
{
    set -- $("$A" sample 2>/dev/null)
    [ "$#" = 7 ] || return 1
    mask=$1 ctl=$2 pose="$4 $5 $6 $7"
}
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
start()    { "$A" press; } 2>/dev/null
moves()    { sample; a=$pose; sleep 0.4; sample && [ "$mask" = 0 ] && [ "$a" != "$pose" ]; }
go()       { start && moves; }
no()       { ! "$@"; }
bg()       { nohup "$@" </dev/null >>log/diarytest.log 2>&1 & }
gone()     { i=0; while [ -e "$1" ] && [ $i -lt 100 ]; do sleep 0.02; i=$((i + 1)); done; [ ! -e "$1" ]; }
die()      { slay -Q -f -s SIGKILL "$1"; }
stack()    { CELL_ARGS="-N -f $R" SAFETY_ARGS="$SAFETY" DEVARM_ARGS= DIARY_ARGS="-d $H -B $BOOT" \
             ARMCTL_ARGS="-C 130,-50,130,50,40,90" ./surgbot-start.sh >/dev/null 2>&1; }
diary()    { bg $B/diary -d $H -B $BOOT; i=0; while [ ! -e /dev/history ] && [ $i -lt 100 ]; do sleep 0.05; i=$((i + 1)); done; }

# Is this text in the history, and is the history on the disk?
seen()     { i=0; while [ $i -lt 120 ]; do
                 case "$(cat /dev/history)" in "history  saved"*"$1"*) return 0 ;; esac
                 sleep 0.05; i=$((i + 1)); done; return 1; }
says()     { grep -q "$1" /dev/history; }
count()    { grep -c "$1" /dev/history; }
last()     { tail -1 /dev/history; }
# The entry numbers are 1, 2, 3 ... with nothing missing and nothing twice.
numbers()  { sed -n 's/^\([0-9][0-9]*\) [0-9].*/\1/p' /dev/history | awk 'NR > 1 && $1 != p + 1 { bad = 1 } { p = $1 } END { exit bad }'; }
boot()     { sed -n 's/^now .* boot \([0-9]*\)$/\1/p' /dev/history; }
newest()   { sed -n 's/^\([0-9][0-9]*\) [0-9].*/\1/p' /dev/history | tail -1; }

echo "== the diary starts, and says what it saw"
./surgbot-stop.sh; rm -rf $H $R $R.new; rm -f /dev/shmem$BOOT
real=$(cksum /data/history/* 2>/dev/null)
stack
check "it shows its history"                       seen "People list started"
check "the arm driver's start is in it"            says "Arm driver started"
check "it is a file on the disk, two in turn"      test -f $H/history.a
cell override unknown 2>/dev/null
cell in maya 2468
check "maya signs in"                              seen "Maya signed in"
check "  and the arm was held for somebody"        says "Arm held: .*on the list"

echo "== a start while she is inside"
start; start
check "two refusals are two entries"               seen "Start refused: Maya is on the list"
check "  two"                                      [ "$(count 'Start refused: Maya')" = 2 ]
cell out maya 2468
check "she signs out"                              seen "Maya signed out"
check "the arm waits for a start"                  seen "Nothing holds the arm now but the start button"
check "start is accepted"                          go
check "  and the diary says so"                    seen "Start accepted"

echo "== signed in while the arm works, and out again in the same breath"
cell in tom 1357; cell out tom 1357
check "both are there"                             seen "Tom signed out"
check "  signed in first"                          sh -c "grep -n 'Tom signed' /dev/history | head -1 | grep -q 'signed in'"
check "the numbers are one after the other"        numbers

echo "== the controller is killed"
go >/dev/null; sleep 0.3
i=0; while [ $i -lt 30 ]; do sample; [ "$mask" = 0 ] && break; sleep 0.1; i=$((i + 1)); done
sample; [ "$mask" = 0 ] || go
die armctl
check "the history says the connection was lost"   seen "Controller connection lost"
check "  and that the arm was held"                says "Arm held: .*Gripper commanded"
check "  with no claim about carrying or dying"    no sh -c "grep -qiE 'carr|died|crash|killed' /dev/history"
settle 8

echo "== the diary is killed"
n0=$(newest)
die diary; gone /dev/history
cell in lena 8642
sleep 0.3
check "the arm is held by her, with no diary"      settle 24
check "  and starting is refused"                  no start
diary
check "the diary is back and has her"              seen "Lena signed in"
check "  the refusal from the time it was gone"    seen "Start refused: Lena"
check "  the numbers go on, none twice"            numbers
check "  Lena signed in once"                      [ "$(count 'Lena signed in')" = 1 ]
check "  and it is the same restart of the machine" [ "$(boot)" = 1 ]
cell out lena 8642

echo "== the diary is gone or stuck while the arm works: the arm does not notice"
check "start: the arm works"                       go
die diary; gone /dev/history
check "the diary is dead: it still works"          moves
diary
slay -Q -f -s SIGSTOP diary
check "the diary is stopped: it still works"       moves
slay -Q -f -s SIGCONT diary
check "  and the diary comes back and listens"     seen "Start accepted"

echo "== more happens while the diary is away than a ring can hold"
die diary; gone /dev/history
i=0; while [ $i -lt 40 ]; do cell in zed 1470; cell out zed 1470; i=$((i + 1)); done
diary
check "it says some events were missed"            seen "Some events from the people list were missed"
check "  the newest sign-out is there"             seen "Zed signed out"
check "  the numbers go on, none twice"            numbers
check "  nobody is held for him"                   settle 8

echo "== the history cannot be written to"
no sh -c "echo 'tom signed in' > /dev/history" 2>/dev/null
check "a write is refused"                         no sh -c "echo x > /dev/history"
check "  nothing was added"                        no says "^x"

echo "== the history cannot be written"
mkdir $H/history.a.new $H/history.b.new
cell in ravi 1357
sleep 1.5
check "it says it is not saved"                    sh -c "head -1 /dev/history | grep -q 'NOT SAVED'"
check "  and still shows him"                      says "Ravi signed in"
check "  the arm is still held for him"            settle 24
rmdir $H/history.a.new $H/history.b.new
sleep 2
check "it can be written again: saved"             seen "Ravi signed in"
cell out ravi 1357

echo "== a file is damaged: the other one counts"
sleep 1
n1=$(newest)
die diary; gone /dev/history
# The newer of the two gets one flipped byte.
if [ $H/history.a -nt $H/history.b ]; then F=$H/history.a; else F=$H/history.b; fi
printf 'Z' | dd of=$F bs=1 seek=210 conv=notrunc 2>/dev/null
diary
check "the diary starts again"                     seen "History program started"
check "  and says some entries are missing"        says "The saved history was damaged"
check "  with the entries of the older copy"       says "Ravi signed in"

echo "== the whole stack restarts, as after a reboot"
cell in kim 2468
check "kim is in"                                  seen "Kim signed in"
b0=$(boot)
./surgbot-stop.sh; rm -f /dev/shmem$BOOT
stack
check "a new start of the machine"                 [ "$(boot)" = $((b0 + 1)) ]
check "  kim is still on the list"                 seen "Kim is on the saved list"
check "  and her sign-in is before the restart"   sh -c "grep 'Kim signed in' /dev/history | grep -q '^[0-9]* $b0 '"
check "  the numbers go on"                        numbers
check "  the arm waits"                            settle 24
check "  a start is refused"                       no start
check "  with her name"                            seen "Start refused: Kim is on the list"

echo "== the real history was not touched"
check "no file in /data/history changed"           [ "$(cksum /data/history/* 2>/dev/null)" = "$real" ]

cell out kim 2468

echo "== a diary that will not die does not hold up the stop"
# A slay that cannot kill the diary: the stop goes on without it, and leaves its boot file.
SLAY=$(command -v slay)
mkdir -p log/shim
printf '#!/bin/sh\ncase "$*" in *diary*) case "$*" in *-p*) echo 1 ;; esac; exit 0 ;; esac\nexec %s "$@"\n' "$SLAY" > log/shim/slay
chmod +x log/shim/slay
: > /dev/shmem/surgbot-diary-boot
PATH=$D/log/shim:$PATH ./surgbot-stop.sh 2>log/stop.err; rc=$?
check "the stop ends well"                         [ $rc = 0 ]
check "  with a warning about the diary"           grep -q "will not die" log/stop.err
check "  the keeper and the driver are gone"       no sh -c '[ -n "$(slay -p -f cell)$(slay -p -f devarm)" ]'
check "  the diary's boot file is kept"            test -e /dev/shmem/surgbot-diary-boot
rm -f /dev/shmem/surgbot-diary-boot log/shim/slay; rmdir log/shim
die diary
rm -rf $H $R $R.new
./surgbot-stop.sh
echo
echo "$nok ok, $bad FAIL"
[ $bad = 0 ]
