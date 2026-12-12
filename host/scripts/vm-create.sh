#!/usr/bin/env bash
# Build the QNX 8.0 x86_64 QEMU target image with mkqnximage (part of SDP 8.0).
# Run once, from WSL/Linux, as your normal user. Rebuilding wipes /data on the
# target; run deploy.sh again afterwards.
#
#   SECURE=1  build the product image instead (docs/security-policy.md): the
#             SurgBot programs are in the boot image, SLM starts them at boot,
#             and the security policy in qnx/image is enforced. It is a
#             separate VM: directory ~/surgbot-secvm, its own MAC address.
#             Nothing changes for the default image.
#   SECPOL    with SECURE=1: "secure" (default) enforces the policy; "open"
#             builds the same image in the SDP's learning mode, which enforces
#             nothing and writes the rules the system needs to
#             /dev/secpolgenerate/policy (how qnx/image/platform.policy was
#             made, and how to remake it for other hardware).
set -euo pipefail

SDP="${QNX_SDP:-$HOME/qnx800}"
SSH_KEY="${SSH_KEY:-$HOME/.ssh/id_ed25519.pub}"
if [ "${SECURE:-0}" = 1 ]; then
    VM_DIR="${QNX_VM_DIR:-$HOME/surgbot-secvm}"
    VM_MAC="${VM_MAC:-52:54:00:fb:0e:40}"
else
    VM_DIR="${QNX_VM_DIR:-$HOME/qnxvm}"
    VM_MAC="${VM_MAC:-52:54:00:fb:0e:39}"
fi

# shellcheck disable=SC1091
source "$SDP/qnxsdp-env.sh" >/dev/null
[ -f "$SSH_KEY" ] || ssh-keygen -t ed25519 -N '' -f "${SSH_KEY%.pub}"

REPO="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
mkdir -p "$VM_DIR/local/snippets"
cd "$VM_DIR"

if [ "${SECURE:-0}" = 1 ]; then
    IMG="$REPO/qnx/image"
    SECPOL="${SECPOL:-secure}"

    # The programs, the access probe and the check go into the boot image
    # (qnx/image/snippets/ifs_files.surgbot takes them from local/surgbot).
    make -C "$REPO/qnx" ARCH=x86_64
    mkdir -p local/surgbot
    for p in devarm safetymon armctl cell diary vision telemetry aiload vcpu_spin; do
        cp "$REPO/qnx/build/x86_64/$p" local/surgbot/
    done
    qcc -Vgcc_ntox86_64 -O2 -Wall -Wextra -std=gnu11 -o local/surgbot/sbprobe \
        "$IMG/sbprobe.c" -lsecpol -lsocket
    cp "$IMG/check.sh" local/surgbot/check.sh
    cp "$REPO/qnx/scripts/surgbot-supervisor.sh" local/surgbot/supervisor

    # The policy is two files: the base system (generated) and SurgBot (ours).
    # In learning mode it is the starting point: the generated file then
    # lists only what is missing from it.
    cat "$IMG/platform.policy" "$IMG/surgbot.policy" > local/surgbot.policy
    POLICY="$VM_DIR/local/surgbot.policy"

    # No remote debug agent on this image: build mkqnximage's own SLM
    # configuration without its qconn component (a local copy of that file
    # in the VM directory takes precedence; it is not kept in this repository).
    sed '/<SLM:component name="qconn">/,/<\/SLM:component>/d' \
        "$QNX_HOST/../../common/mkqnximage/snippets/slm.builtin" > local/snippets/slm.builtin

    # Root is the only login (SSH key), no USB, /data cannot hold programs.
    mkqnximage --type=qemu --arch=x86_64 --hostname=surgbot-sec --cpu="${VM_CPUS:-2}" --ram="${VM_RAM:-1G}" \
               --macaddr="$VM_MAC" --ip=dhcp --ssh-ident="$SSH_KEY" \
               --users=root --usb=no --secure-data=noexec \
               --slm=yes --secpol="$SECPOL" --policy="$POLICY" \
               --extra-dirs="$IMG" --build
    echo "secure image ($SECPOL) built in $VM_DIR/output. Start it with"
    echo "  (cd $VM_DIR && setsid nohup mkqnximage --run=-h >run.log 2>&1 </dev/null &)"
    echo "its address is the newest lease of $VM_MAC in /var/lib/misc/dnsmasq-br0.leases;"
    echo "then: ssh root@<address> /proc/boot/surgbot-check.sh"
    exit 0
fi

# No emulated HPET: QNX then uses the local APIC timer.
echo '-machine hpet=off' > local/snippets/qemu_options.custom

mkqnximage --type=qemu --arch=x86_64 --hostname=surgbot --cpu=4 --ram=2G \
           --data-size=200 --macaddr="$VM_MAC" --ip=dhcp \
           --ssh-ident="$SSH_KEY" --build
echo "image built in $VM_DIR/output; start it with host/scripts/vm-start.sh"
