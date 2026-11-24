#!/bin/bash
# Start the QNX 8.0 QEMU target (after a Windows/WSL restart) and record its IP.
#
# Usage (from WSL):  bash scripts/start_vm.sh
# The image itself is built once with mkqnximage; see docs/qnx_setup.md.
source "$HOME/qnx800/qnxsdp-env.sh" >/dev/null 2>&1
cd "$HOME/qnxvm" || { echo "no ~/qnxvm - build the image first (docs/qnx_setup.md)"; exit 1; }

# libvirt's "default" network provides the virbr0 bridge AND the DHCP server that
# gives the VM its address. After a WSL restart a stale virbr0 can exist without
# the network being active ("Network is already in use by interface virbr0"):
# then stop the VM, remove the stale bridge and start the network properly.
if ! sudo virsh net-list --name | grep -qx default; then
  if ip link show virbr0 >/dev/null 2>&1; then
    echo "stale virbr0 without libvirt network: recreating it"
    mkqnximage --stop >/dev/null 2>&1 || true
    pkill -f 'qemu-system-x86_64.*disk-qemu' 2>/dev/null || true
    sleep 1
    sudo ip link delete virbr0
  fi
  sudo virsh net-start default || { echo "could not start libvirt network 'default'"; exit 1; }
fi

if pgrep -f 'qemu-system-x86_64.*disk-qemu' >/dev/null; then
  echo "QNX VM already running"
else
  # Detached so this script does not stay attached to QEMU.
  setsid nohup mkqnximage --run=-h --noprompt > "$HOME/qnxvm/run.log" 2>&1 < /dev/null &
  echo "QNX VM starting..."
fi

MAC=$(grep -oP "^OPT_MACADDR='\K[^']+" "$HOME/qnxvm/local/options" | head -1)
for i in $(seq 1 60); do   # up to ~3 min: booting is slower when the host CPU is busy
  IP=$(sudo virsh net-dhcp-leases default 2>/dev/null | awk -v mac="$MAC" '$0 ~ mac {split($5,a,"/"); ip=a[1]} END {print ip}')
  # A VM that has been running for hours keeps its address even when libvirt has
  # forgotten the lease: then find it in the ARP table, or reuse the saved IP.
  if [ -z "$IP" ]; then
    IP=$(ip neigh show dev virbr0 | awk -v mac="$MAC" 'tolower($3) == tolower(mac) {print $1; exit}')
  fi
  if [ -z "$IP" ] && [ -s "$HOME/qnxvm/ip.txt" ]; then
    IP=$(cat "$HOME/qnxvm/ip.txt")
  fi
  if [ -n "$IP" ] && nc -z -w 2 "$IP" 22 2>/dev/null; then
    echo "$IP" > "$HOME/qnxvm/ip.txt"
    ssh-keygen -R "$IP" >/dev/null 2>&1 || true
    ssh -o StrictHostKeyChecking=accept-new -o BatchMode=yes -o ConnectTimeout=10 -n root@"$IP" 'uname -a'
    echo "QNX VM IP: $IP (saved to ~/qnxvm/ip.txt)"
    exit 0
  fi
  sleep 3
done
echo "QNX VM did not come up; see ~/qnxvm/run.log"
exit 1
