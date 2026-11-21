#!/bin/bash
# Milestone 1 end-to-end run:
#   build for QNX -> copy to the QEMU target -> start validator + gateway ->
#   show them in pidin -> send the scripted scenarios from the host -> print target logs.
#
# Usage (from WSL, repo root):  bash scripts/run_milestone1.sh [qnx-ip]
set -e

REPO="$(cd "$(dirname "$0")/.." && pwd)"
IP="${1:-$(cat "$HOME/qnxvm/ip.txt" 2>/dev/null)}"
[ -n "$IP" ] || { echo "usage: $0 <qnx-ip>"; exit 1; }
DEST=/data/interlock
SSH="ssh -o BatchMode=yes -o ConnectTimeout=10 root@$IP"

source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null 2>&1

echo "== build (qcc, QNX 8.0, x86_64)"
make -C "$REPO/qnx" all 2>&1 | grep -v -i "clock skew\|modification time" || true

echo "== stop previous run and remove old binaries"
# A running executable cannot be replaced, and QNX's sftp-server will not
# overwrite an existing executable in place, so stop and delete first.
$SSH -n "slay -f interlock_gateway interlock_validator >/dev/null 2>&1; sleep 1;
         mkdir -p $DEST; rm -f $DEST/interlock_validator $DEST/interlock_gateway"

echo "== deploy to $IP:$DEST"
scp -q -o BatchMode=yes "$REPO/qnx/build/x86_64/interlock_validator" \
    "$REPO/qnx/build/x86_64/interlock_gateway" root@"$IP":$DEST/

echo "== start on QNX"
# Background processes keep the ssh channel open, so bound this call with timeout;
# they keep running on the target after ssh exits.
timeout 6 $SSH -n "cd $DEST
      ./interlock_validator > validator.log 2>&1 < /dev/null &
      sleep 1
      ./interlock_gateway > gateway.log 2>&1 < /dev/null &
      sleep 1" || true
$SSH -n 'echo "uname: $(uname -a)"; pidin | grep -E "  pid|interlock"'

echo
echo "== send scenarios from host"
python3 -B "$REPO/host/interlock_client.py" "$IP" || true

echo
echo "== validator log on QNX"
$SSH -n "cat $DEST/validator.log"
echo "== gateway log on QNX"
$SSH -n "cat $DEST/gateway.log"
