#!/bin/bash
# One command to get everything ready for a demo or the video recording.
#
#   bash scripts/demo_prep.sh            (from WSL, repo root)
#
# 1. checks the CPU is quiet (busy host = jittery VM = robot keeps stopping itself)
# 2. starts the QNX VM if needed (scripts/start_vm.sh)
# 3. builds and deploys Interlock RT, fresh (robot starts in SAFE_STOP)
# 4. starts Interlock Studio on http://localhost:8090
# For the local-AI planner, also run on Windows:  python host\ollama_bridge.py
REPO="$(cd "$(dirname "$0")/.." && pwd)"

load=$(cut -d' ' -f1 /proc/loadavg)
if awk "BEGIN{exit !($load > 4)}"; then
  echo "WARNING: CPU load is $load. Close heavy jobs first, or the QNX VM will be starved"
  echo "         and the robot will keep stopping itself (that is the fail-safe working)."
fi

bash "$REPO/scripts/start_vm.sh" || exit 1
IP=$(cat "$HOME/qnxvm/ip.txt")

echo "== deploying Interlock RT to $IP"
bash "$REPO/scripts/deploy.sh" "$IP" | tail -8

if pgrep -f 'studio.py' >/dev/null; then
  echo "== Studio already running"
else
  PY="$HOME/interlock-venv/bin/python"; [ -x "$PY" ] || PY=python3
  # Whole subshell redirected, so nothing keeps this script's output pipe open.
  ( cd "$REPO/host" && exec setsid nohup "$PY" -B -u studio.py "$IP" --port 8090 ) > /tmp/studio.log 2>&1 < /dev/null &
  for i in $(seq 1 20); do curl -s -m 2 localhost:8090/api/state >/dev/null && break; sleep 1; done
  head -4 /tmp/studio.log
fi
echo
echo "Ready: open http://localhost:8090 in the Windows browser (8080 is often taken by other dev servers)."
echo "Terminal shots for the video:  ssh root@$IP 'pidin | grep interlock; cat /dev/interlock'"
