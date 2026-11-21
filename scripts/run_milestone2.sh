#!/bin/bash
# Fail-safe scenarios end to end: fresh deploy (so the robot starts in its
# safe state), run host/fault_demo.py, then print the controller and watchdog
# logs from QNX.
#
# Usage (from WSL, repo root):  bash scripts/run_milestone2.sh [qnx-ip]
set -e
REPO="$(cd "$(dirname "$0")/.." && pwd)"
IP="${1:-$(cat "$HOME/qnxvm/ip.txt" 2>/dev/null)}"
SSH="ssh -o BatchMode=yes -n root@$IP"

bash "$REPO/scripts/deploy.sh" "$IP"

echo
echo "== fail-safe scenarios from host"
python3 -B "$REPO/host/fault_demo.py" "$IP" || true

echo
echo "== watchdog log on QNX"
$SSH "cat /data/interlock/watchdog.log"
echo "== controller log on QNX"
$SSH "cat /data/interlock/controller.log"
echo "== cat /dev/interlock  (resource manager)"
$SSH "ls -l /dev/interlock; cat /dev/interlock"
