#!/usr/bin/env bash
# Pull the plug on the secure QNX machine while somebody is inside the cell.
#
#   SECURE=1 host/scripts/vm-create.sh      build the image, start it once
#   host/tests/pull_plug.sh                 then run this, from WSL
#
# "Pull the plug" is kill -9 on the virtual machine: no shutdown, nothing
# flushed by QNX. The host stays up, so this does not test a disk that loses
# its own cache.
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
list=maya
for n in 1 2 3; do
    # One more person, and the plug goes the moment the keeper has answered.
    on_qnx "echo in p$n 1357 >/dev/cell" || { echo "FAIL  sign-in refused"; bad=1; }
    plug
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
exit $bad
