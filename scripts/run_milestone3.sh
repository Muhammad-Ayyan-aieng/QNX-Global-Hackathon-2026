#!/bin/bash
# M3 end to end: fresh deploy, then planners drive the robot through Interlock
# while every QNX telemetry frame is checked against the approved segments.
#
# Usage (from WSL, repo root):  bash scripts/run_milestone3.sh [qnx-ip] [--claude]
set -e
REPO="$(cd "$(dirname "$0")/.." && pwd)"
IP="${1:-$(cat "$HOME/qnxvm/ip.txt" 2>/dev/null)}"
shift || true
PY="$HOME/interlock-venv/bin/python"
[ -x "$PY" ] || PY=python3

bash "$REPO/scripts/deploy.sh" "$IP"

echo
echo "== M3 checks from host"
cd "$REPO/host" && "$PY" -B m3_check.py "$IP" "$@" || true

echo
echo "== telemetry log on QNX"
ssh -o BatchMode=yes -n root@"$IP" "cat /data/interlock/telemetry.log; echo; cat /dev/interlock"
