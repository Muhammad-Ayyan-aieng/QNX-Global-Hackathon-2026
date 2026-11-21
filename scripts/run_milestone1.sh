#!/bin/bash
# Rule scenarios end to end: deploy everything to QNX, run the 13 scripted
# scenarios from the host, print the validator log.
#
# Usage (from WSL, repo root):  bash scripts/run_milestone1.sh [qnx-ip]
set -e
REPO="$(cd "$(dirname "$0")/.." && pwd)"
IP="${1:-$(cat "$HOME/qnxvm/ip.txt" 2>/dev/null)}"

bash "$REPO/scripts/deploy.sh" "$IP"

echo
echo "== rule scenarios from host"
python3 -B "$REPO/host/interlock_client.py" "$IP" || true

echo
echo "== validator log on QNX"
ssh -o BatchMode=yes -n root@"$IP" "cat /data/interlock/validator.log"
