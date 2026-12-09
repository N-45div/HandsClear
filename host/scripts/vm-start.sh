#!/usr/bin/env bash
# Boot the QNX QEMU target headless (KVM) and wait until SSH answers.
# Run net-setup.sh (as root) first.
#
#   ARM_SERIAL  what to connect to the target's second serial port (COM2,
#               /dev/ser2 on QNX), where devarm -s talks to the arm board:
#                 /dev/ttyACM0            the ESP32 passed into WSL (usbipd)
#                 /dev/pts/N              the simulated board (fw_sim --pty)
#                 tcp:127.0.0.1:7000,server,nowait   bridge from Windows
#               Unset: no arm board, devarm uses its simulator.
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
    # mkqnximage's runimage appends local/qemu-options at boot (no rebuild).
    if [ -n "${ARM_SERIAL:-}" ]; then
        echo "-serial $ARM_SERIAL" > local/qemu-options
        echo "arm board on the target's second serial port: $ARM_SERIAL"
    else
        rm -f local/qemu-options
    fi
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
