#!/usr/bin/env bash
# Pull the plug on the secure QNX machine while somebody is inside the cell.
#
#   SECURE=1 host/scripts/vm-create.sh      build the image, start it once
#   host/tests/pull_plug.sh                 then run this, from WSL
#
# "Pull the plug" is kill -9 on the virtual machine: no shutdown, nothing
# flushed by QNX. The host stays up, so this does not test a disk that loses
# its own cache.
#
# The action diary is checked the same way: an entry that /dev/history showed
# as saved must be there after the kill, from before the restart, and the
# entry numbers must go on one after the other.
set -u
source "${QNX_SDP:-$HOME/qnx800}/qnxsdp-env.sh" >/dev/null
VM="${QNX_VM_DIR:-$HOME/surgbot-secvm}"
MAC=52:54:00:fb:0e:40
cd "$VM" || exit 1
O=(-n -o BatchMode=yes -o StrictHostKeyChecking=no -o UserKnownHostsFile=/dev/null -o LogLevel=ERROR -o ConnectTimeout=3)
bad=0
address() { grep "$MAC" /var/lib/misc/dnsmasq-br0.leases | sort -n | tail -1 | awk '{print $3}'; }
on_qnx() { timeout 25 ssh "${O[@]}" "root@$IP" "$1"; }
say() { printf '%s' "$1" >"/dev/udp/$IP/5006"; sleep 0.8; }
expect() {
    got=$(on_qnx 'head -1 /dev/cell')
    if [ "$got" = "inside  $2" ]; then echo "ok    $1: $got"; else echo "FAIL  $1: '$got', expected '$2'"; bad=1; fi
}
hist() { on_qnx 'on -T telemetry_t cat /dev/history'; }
# Wait until the diary shows this text AND says everything shown is on the disk.
saved_entry() {
    on_qnx "i=0; while [ \$i -lt 100 ]; do case \"\$(on -T telemetry_t cat /dev/history)\" in \"history  saved\"*\"$1\"*) exit 0 ;; esac; sleep 0.1; i=\$((i + 1)); done; exit 1"
}
# After the restart: the entry is there, from an earlier boot, and the numbers go on.
survived() {
    h=$(hist)
    b=$(echo "$h" | sed -n 's/^now .* boot \([0-9]*\)$/\1/p')
    line=$(echo "$h" | grep "$1" | tail -1)
    eb=$(echo "$line" | cut -d' ' -f2)
    if [ -n "$line" ] && [ -n "$b" ] && [ "$eb" -lt "$b" ]; then
        echo "ok      the diary has '$1' from before the restart: #${line%% *}"
    else
        echo "FAIL    the diary lost '$1' (boot $b, entry: $line)"; bad=1
    fi
    if echo "$h" | sed -n 's/^\([0-9][0-9]*\) [0-9].*/\1/p' | awk 'NR > 1 && $1 != p + 1 { bad = 1 } { p = $1 } END { exit bad }'; then
        echo "ok      the entry numbers go on, none missing, none twice"
    else
        echo "FAIL    the entry numbers are not one after the other"; bad=1
    fi
}
plug() {
    for p in $(pgrep qemu-system); do
        [ "$(readlink "/proc/$p/cwd")" = "$VM" ] && kill -9 "$p"
    done
    sleep 1
    setsid nohup mkqnximage --run=-h >run.log 2>&1 </dev/null &
    for _ in $(seq 40); do
        sleep 2
        IP=$(address)
        ssh "${O[@]}" "root@$IP" true 2>/dev/null && break
    done
    sleep 4
}
IP=$(address)
on_qnx 'for n in $(head -1 /dev/cell); do case $n in inside|[0-9]) ;; *) echo override $n >/dev/cell ;; esac; done'
expect "cleared by the supervisor" 0
say "in maya 2468"
expect "maya goes in" "1 maya"
on_qnx 'slay -Q -s KILL cell; sleep 2'
expect "keeper killed, restarted by SLM" "1 maya"
# A start press while she is inside is refused, and the diary writes that down.
say "rearm"
if saved_entry "Start refused: Maya"; then echo "ok      the diary shows the refused start as saved"; else echo "FAIL    the diary does not show the refused start"; bad=1; fi
list=maya
for n in 1 2 3; do
    # One more person, and the plug goes the moment the keeper has answered.
    on_qnx "echo in p$n 1357 >/dev/cell" || { echo "FAIL  sign-in refused"; bad=1; }
    if saved_entry "P$n signed in"; then echo "ok      the diary shows P$n signed in as saved"; else echo "FAIL    the diary does not show P$n as saved"; bad=1; fi
    plug
    survived "P$n signed in"
    [ "$n" = 1 ] && survived "Start refused: Maya"
    list="$list p$n"
    expect "plug pulled right after sign-in $n" "$((n + 1)) $list"
    hold=$(on_qnx 'on -T telemetry_t cat /dev/surgarm' | grep '^hold')
    case "$hold" in *PEOPLE*REARM*) echo "ok      arm held: $hold" ;; *) echo "FAIL    $hold"; bad=1 ;; esac
done
for n in 1 2 3; do say "out p$n 1357"; done
say "out maya 1111"
expect "wrong code" "1 maya"
say "out maya 2468"
expect "her own code" 0
plug
expect "plug pulled after she left" 0

# The diary's directory cannot be made (a link to nowhere is in its place): the diary stays
# away, the list and the arm's driver start all the same and a person can go in.
on_qnx 'mv /data/history /data/history.keep && ln -s /nonexistent /data/history; sync'
plug
expect "no directory for the diary: the list is up" 0
case "$(on_qnx 'on -T telemetry_t cat /dev/surgarm' | grep '^hold')" in
    *hold*) echo "ok      the arm's driver is up" ;;
    *) echo "FAIL    the arm's driver did not start"; bad=1 ;;
esac
if on_qnx 'test -e /dev/history'; then echo "FAIL    a diary without a directory"; bad=1; else echo "ok      no diary"; fi
say "in maya 2468"
expect "she can sign in" "1 maya"
say "out maya 2468"
expect "and out" 0
on_qnx 'rm -f /data/history && mv /data/history.keep /data/history; sync'
plug
survived "P3 signed in"
expect "the diary is back, the list is empty" 0
exit $bad
