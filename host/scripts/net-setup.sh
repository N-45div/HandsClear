#!/usr/bin/env bash
# Create the host-only network the QNX QEMU target lives on. Run as root
# (from Windows: wsl -u root bash host/scripts/net-setup.sh). Nothing here
# survives a WSL restart, so run it again after one.
#
#   br0           172.31.1.1/24 on the host (the dashboard listens here)
#   QNX target    172.31.1.246, pinned to the VM's MAC address
#
# dnsmasq runs with --port=0 (DHCP only) because WSL's own DNS already owns
# port 53.
set -euo pipefail

VM_MAC="${VM_MAC:-52:54:00:fb:0e:39}"
VM_IP="${VM_IP:-172.31.1.246}"
LEASES=/var/lib/misc/dnsmasq-br0.leases

if [ "$EUID" -ne 0 ]; then
    echo "run as root: sudo $0" >&2
    exit 1
fi

helper=/usr/lib/qemu/qemu-bridge-helper
[ -u "$helper" ] || chmod u+s "$helper"
mkdir -p /etc/qemu
grep -qs '^allow br0' /etc/qemu/bridge.conf || echo 'allow br0' >> /etc/qemu/bridge.conf

if ! ip link show br0 >/dev/null 2>&1; then
    ip link add br0 type bridge
fi
ip addr replace 172.31.1.1/24 dev br0
ip link set br0 up

# Restart dnsmasq so the fixed address always applies.
pkill -f 'dnsmasq --interface=br0' 2>/dev/null || true
sleep 0.2
mkdir -p "$(dirname "$LEASES")"
: > "$LEASES"
dnsmasq --interface=br0 --bind-interfaces --except-interface=lo --port=0 \
        --dhcp-range=172.31.1.2,172.31.1.254 \
        --dhcp-host="$VM_MAC,$VM_IP" \
        --dhcp-leasefile="$LEASES"

echo "br0 up at 172.31.1.1, QNX target will get $VM_IP"
