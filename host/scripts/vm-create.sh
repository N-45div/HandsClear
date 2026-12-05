#!/usr/bin/env bash
# Build the QNX 8.0 x86_64 QEMU target image with mkqnximage (part of SDP 8.0).
# Run once, from WSL/Linux, as your normal user. Rebuilding wipes /data on the
# target; run deploy.sh again afterwards.
set -euo pipefail

SDP="${QNX_SDP:-$HOME/qnx800}"
VM_DIR="${QNX_VM_DIR:-$HOME/qnxvm}"
VM_MAC="${VM_MAC:-52:54:00:fb:0e:39}"
SSH_KEY="${SSH_KEY:-$HOME/.ssh/id_ed25519.pub}"

# shellcheck disable=SC1091
source "$SDP/qnxsdp-env.sh" >/dev/null
[ -f "$SSH_KEY" ] || ssh-keygen -t ed25519 -N '' -f "${SSH_KEY%.pub}"

mkdir -p "$VM_DIR/local/snippets"
cd "$VM_DIR"
# No emulated HPET: QNX then uses the local APIC timer.
echo '-machine hpet=off' > local/snippets/qemu_options.custom

mkqnximage --type=qemu --arch=x86_64 --hostname=surgbot --cpu=4 --ram=2G \
           --data-size=200 --macaddr="$VM_MAC" --ip=dhcp \
           --ssh-ident="$SSH_KEY" --build
echo "image built in $VM_DIR/output; start it with host/scripts/vm-start.sh"
