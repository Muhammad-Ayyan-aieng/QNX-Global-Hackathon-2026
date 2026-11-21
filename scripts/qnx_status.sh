#!/bin/bash
# Show Interlock RT state on the QNX target: processes, registered names, logs.
# Usage (from WSL): bash scripts/qnx_status.sh [qnx-ip]
IP="${1:-$(cat "$HOME/qnxvm/ip.txt" 2>/dev/null)}"
timeout 30 ssh -o BatchMode=yes -o ConnectTimeout=10 root@"$IP" '
echo "--- processes"
pidin | grep -E "  pid|interlock"
echo "--- registered names (/dev/name/local)"
ls /dev/name/local/ 2>&1
echo "--- /data/interlock/validator.log"
cat /data/interlock/validator.log 2>&1
echo "--- /data/interlock/gateway.log"
cat /data/interlock/gateway.log 2>&1
' < /dev/null
