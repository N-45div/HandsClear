#!/usr/bin/env bash
# Boot the QNX QEMU target headless (KVM) and wait until SSH answers.
# Run net-setup.sh (as root) first.
set -euo pipefail

SDP="${QNX_SDP:-$HOME/qnx800}"
VM_DIR="${QNX_VM_DIR:-$HOME/qnxvm}"
QNX_IP="${QNX_IP:-172.31.1.246}"

if ! ip link show br0 >/dev/null 2>&1; then
    echo "br0 is missing: run  sudo host/scripts/net-setup.sh  first" >&2
    exit 1
fi

cd "$VM_DIR"
if [ -f output/qemu.pid ] && kill -0 "$(cat output/qemu.pid)" 2>/dev/null; then
    echo "VM already running (pid $(cat output/qemu.pid))"
else
    # shellcheck disable=SC1091
    source "$SDP/qnxsdp-env.sh" >/dev/null
    mkqnximage --run=-h
fi

printf 'waiting for %s ' "$QNX_IP"
for _ in $(seq 1 60); do
    if ssh -o StrictHostKeyChecking=accept-new -o ConnectTimeout=2 -o BatchMode=yes \
           "root@$QNX_IP" true 2>/dev/null; then
        echo "up"
        ssh "root@$QNX_IP" uname -a
        exit 0
    fi
    printf '.'
    sleep 2
done
echo " no answer; boot log: $VM_DIR/output/qemu.out" >&2
exit 1
