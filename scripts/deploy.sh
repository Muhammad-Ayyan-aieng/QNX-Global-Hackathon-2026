#!/bin/bash
# Build Interlock RT for QNX, copy it to the target and (re)start all processes.
#
# Usage (from WSL):  bash scripts/deploy.sh [qnx-ip]
# Start order matters: the controller and watchdog exist before anything sends
# them messages; the gateway (network edge) comes last.
set -e

REPO="$(cd "$(dirname "$0")/.." && pwd)"
IP="${1:-$(cat "$HOME/qnxvm/ip.txt" 2>/dev/null)}"
[ -n "$IP" ] || { echo "usage: $0 <qnx-ip>"; exit 1; }
DEST=/data/interlock
PROGRAMS="interlock_controller interlock_watchdog interlock_validator interlock_gateway interlock_monitor interlock_telemetry interlock_ctl interlock_load"
# Extra options for the validator, e.g. VALIDATOR_OPTS=-W for a cold-start measurement.
VALIDATOR_OPTS="${VALIDATOR_OPTS:-}"
SSH="ssh -o BatchMode=yes -o ConnectTimeout=10 root@$IP"

source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null 2>&1

echo "== build (qcc, QNX 8.0, x86_64)"
make -C "$REPO/qnx" all 2>&1 | grep -v -i "clock skew\|modification time\|Entering\|Leaving" || true

echo "== stop previous run and remove old binaries"
# A running executable cannot be replaced, and QNX's sftp-server will not
# overwrite an existing executable in place, so stop and delete first.
$SSH -n "slay -f $PROGRAMS >/dev/null 2>&1; sleep 1; mkdir -p $DEST; cd $DEST && rm -f $PROGRAMS *.log"

echo "== deploy to $IP:$DEST"
scp -q -o BatchMode=yes $(for p in $PROGRAMS; do echo "$REPO/qnx/build/x86_64/$p"; done) root@"$IP":$DEST/

echo "== start on QNX"
# Background processes keep the ssh channel open, so bound this call with timeout;
# they keep running on the target after ssh exits.
timeout 8 $SSH -n "cd $DEST
      ./interlock_controller > controller.log 2>&1 < /dev/null &
      ./interlock_watchdog   > watchdog.log   2>&1 < /dev/null &
      sleep 0.5
      ./interlock_validator $VALIDATOR_OPTS > validator.log  2>&1 < /dev/null &
      sleep 0.5
      ./interlock_gateway    > gateway.log    2>&1 < /dev/null &
      ./interlock_monitor    > monitor.log    2>&1 < /dev/null &
      ./interlock_telemetry  > telemetry.log  2>&1 < /dev/null &
      sleep 1" || true

$SSH -n 'echo "uname: $(uname -a)"; pidin | grep -E "  pid|interlock"'
