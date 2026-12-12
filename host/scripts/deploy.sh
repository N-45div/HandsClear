#!/usr/bin/env bash
# Build SurgBot for QNX, copy it to the target and (re)start the stack.
# Run from WSL/Linux with QNX SDP 8.0 installed.
#   QNX_IP   target address        (default 172.31.1.246)
#   HOST_IP  dashboard host address (default 172.31.1.1)
#   ARCH     x86_64 | aarch64le     (default x86_64)
set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/../.." && pwd)"
QNX_IP="${QNX_IP:-172.31.1.246}"
HOST_IP="${HOST_IP:-172.31.1.1}"
ARCH="${ARCH:-x86_64}"
SDP="${QNX_SDP:-$HOME/qnx800}"
SSH_OPTS=(-o StrictHostKeyChecking=accept-new -o ConnectTimeout=10)

# shellcheck disable=SC1091
source "$SDP/qnxsdp-env.sh" >/dev/null
make -C "$ROOT/qnx" ARCH="$ARCH"

# Stop a running stack first: QNX will not overwrite a program in use.
ssh "${SSH_OPTS[@]}" "root@$QNX_IP" "mkdir -p /data/surgbot/bin /data/surgbot/log
    if [ -x /data/surgbot/surgbot-stop.sh ]; then /data/surgbot/surgbot-stop.sh; sleep 1; fi"
scp -q "${SSH_OPTS[@]}" "$ROOT/qnx/build/$ARCH/"* "root@$QNX_IP:/data/surgbot/bin/"
scp -q "${SSH_OPTS[@]}" "$ROOT"/qnx/scripts/surgbot-*.sh "root@$QNX_IP:/data/surgbot/"
ssh "${SSH_OPTS[@]}" "root@$QNX_IP" \
    "cp /data/surgbot/surgbot-supervisor.sh /data/surgbot/supervisor && chmod +x /data/surgbot/*.sh /data/surgbot/supervisor /data/surgbot/bin/* && sync && HOST_IP=$HOST_IP /data/surgbot/surgbot-start.sh"
