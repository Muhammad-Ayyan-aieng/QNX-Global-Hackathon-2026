# QNX 8.0 development setup (Windows 11 + WSL2 + QEMU)

A log of the exact steps used for Interlock RT. It doubles as a draft of our codelab.

## Host

* Windows 11 Pro, 16 GB RAM, Intel GPU, no target hardware
* WSL2 with **Ubuntu 24.04**, where all QNX tooling and QEMU run
* Editor: Cursor (VS Code-based) connected to WSL; C language support via clangd

## Progress

- [x] Install Ubuntu 24.04 in WSL2
- [x] Install build tools and QEMU in Ubuntu
- [x] Confirm KVM acceleration (`/dev/kvm` present, user in `kvm` group)
- [x] Host unit tests pass (`make test`)
- [x] myQNX account + QNX Everywhere non-commercial license
- [x] QNX Software Center (Linux) installed inside Ubuntu
- [x] QNX SDP 8.0 installed to `~/qnx800`; `qcc` works (gcc 12.2.0, gcc_ntox86_64)
- [x] QEMU target image built with `mkqnximage` and booted (KVM accelerated)
- [x] Host ↔ QNX network reachable (ping / ssh with key)
- [x] `make` builds both binaries; deploy copies them
- [x] `interlock_client.py` reports 13/13 PASS against the target
- [ ] `pidin` screenshot for the submission

## 1. Ubuntu in WSL2

```powershell
wsl --install -d Ubuntu-24.04
```

**Gotcha we hit:** a flaky local DNS resolver made `wsl --install` fail with
`WININET_E_NAME_NOT_RESOLVED`. Workaround: download the image directly, check it against
Ubuntu's `SHA256SUMS`, then install from the file:

```powershell
curl.exe -L -o ubuntu-24.04.5-wsl-amd64.wsl https://releases.ubuntu.com/24.04.5/ubuntu-24.04.5-wsl-amd64.wsl
wsl --install --from-file ubuntu-24.04.5-wsl-amd64.wsl --name Ubuntu-24.04
```

Inside Ubuntu we pinned DNS to public resolvers (`/etc/wsl.conf`:
`[network] generateResolvConf=false`, then `/etc/resolv.conf` with `1.1.1.1` and `8.8.8.8`).

## 2. Packages

```bash
sudo apt update
sudo apt install -y build-essential make qemu-system-x86 qemu-utils bridge-utils \
  net-tools iproute2 libvirt-clients python3 python3-pip python3-venv git curl unzip \
  clangd bear openssh-client
sudo usermod -aG kvm $USER     # QEMU hardware acceleration without root
```

## 3. QNX SDP 8.0

1. Create a myQNX account and request the free non-commercial license:
   <https://qnx.software/en/developers/get-started/qnx-everywhere>
2. In the myQNX **License Manager**, use "Click to deploy to user/s" to assign the
   license to your own account. Software Center only sees deployed licenses.
3. Download the **Linux** QNX Software Center installer
   (`qnx-setup-2.0.4-202501021438-linux.run`) and install it inside Ubuntu:
   ```bash
   chmod +x qnx-setup-*.run
   ./qnx-setup-*.run -- agree-to-license-terms disable-auto-start ~/qnx
   sudo apt install -y libgtk-3-0t64 libxtst6 libxrender1 libxi6   # GUI via WSLg
   ~/qnx/qnxsoftwarecenter/qnxsoftwarecenter &
   ```
4. Log in, **Add Installation** → expand *QNX Software Development Platform 8.0* → select the
   *QNX Software Development Platform 8.0* item (not the group heading) → destination
   `~/qnx800`.
   **Gotcha:** untick **Phantom Install** on the install page. A phantom install only
   records package metadata and downloads no files.
5. About 5.7 GB is installed. Check: `source ~/qnx800/qnxsdp-env.sh && qcc -V`

## 4. QEMU target

QEMU networking uses libvirt's NAT bridge `virbr0`:

```bash
sudo apt install -y libvirt-daemon-system dnsmasq-base
sudo systemctl enable --now libvirtd
sudo virsh net-start default; sudo virsh net-autostart default
# let qemu-bridge-helper use virbr0 (QNX's own helper script does this)
TOOL_DIR=~/qnx800/host/common/mkqnximage bash ~/qnx800/host/common/mkqnximage/qemu/check-net qemu-system-x86_64
```

Build and boot the image with an SSH key for root:

```bash
ssh-keygen -t ed25519 -N "" -f ~/.ssh/id_ed25519
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/qnxvm && cd ~/qnxvm
mkqnximage --type=qemu --hostname=interlock --cpu=2 --ram=1G --ip=dhcp \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub
mkqnximage --run=-h                     # headless, runs in the background
sudo virsh net-dhcp-leases default      # shows the VM's IP (192.168.122.x)
ssh root@<ip> uname -a                  # QNX interlock 8.0.0 ... x86_64
```

**Gotcha:** QNX's sftp-server will not overwrite an existing executable in place.
Stop the program and `rm` the old binary before `scp`. `scripts/run_milestone1.sh`
does this for you.

References:
* <https://devblog.qnx.com/using-qnx-with-wsl2/>
* <https://www.qnx.com/developers/docs/8.0/com.qnx.doc.neutrino.utilities/topic/m/mkqnximage.html>
