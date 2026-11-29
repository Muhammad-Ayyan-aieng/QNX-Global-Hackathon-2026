#!/bin/bash
# M7 end to end: fresh deploy, then a person steps into the robot's path while
# every QNX telemetry frame is checked for the clearance.
#
# Stop Interlock Studio first: its simulated sensor reports "area clear" 20 times
# a second and would overwrite the check's reports.
#
# Usage (from WSL, repo root):  bash scripts/run_milestone7.sh [qnx-ip] [--trials N]
set -e
REPO="$(cd "$(dirname "$0")/.." && pwd)"
IP="${1:-$(cat "$HOME/qnxvm/ip.txt" 2>/dev/null)}"
shift || true
PY="$HOME/interlock-venv/bin/python"
[ -x "$PY" ] || PY=python3

bash "$REPO/scripts/deploy.sh" "$IP"

echo
echo "== M7 checks from host"
cd "$REPO/host" && "$PY" -B m7_check.py "$IP" "$@" || true

echo
echo "== controller log on QNX (person events)"
ssh -o BatchMode=yes -n root@"$IP" "grep -E 'PERSON|STOPPED' /data/interlock/controller.log | tail -12; echo; cat /dev/interlock"
