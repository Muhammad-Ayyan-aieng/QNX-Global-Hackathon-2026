# M0: Environment and toolchain

**Status:** ✅ Done, November 21, 2026
**Exact commands:** [QNX setup guide](../qnx_setup.md)

## 1. Summary

We turned an ordinary Windows laptop with no target hardware into a complete QNX 8.0
development setup. It has the official QNX compiler (`qcc`), a QNX 8.0 virtual machine
running in QEMU with hardware acceleration, a private network between the two, and SSH-key
login into QNX. Every later milestone depends on this.

## 2. Goals and acceptance criteria

| Criterion | Result |
|---|---|
| QNX SDP 8.0 installed under a valid license | ✅ QNX Everywhere non-commercial license, SDP 8.0 in `~/qnx800` (about 5.7 GB) |
| `qcc` can build QNX x86_64 programs | ✅ `gcc_ntox86_64` target, GCC 12.2.0 |
| A QNX 8.0 target boots | ✅ `QNX interlock 8.0.0 ... x86_64` in QEMU |
| The target runs with hardware acceleration | ✅ KVM (`--enable-kvm --cpu host`) |
| The host can reach the target over the network | ✅ `192.168.122.x` on the libvirt `virbr0` bridge |
| Programs can be copied and run without typing passwords | ✅ SSH key login as `root` |

## 3. What we built

```
Windows 11 laptop (16 GB RAM, Intel GPU, no target hardware)
└── WSL2: Ubuntu 24.04 (Linux, where all QNX work happens)
    ├── QNX Software Center 2.0.4    (QNX's installer and license manager)
    ├── QNX SDP 8.0  ~/qnx800        (qcc compiler, QNX headers and libraries, mkqnximage)
    ├── libvirt network virbr0       (private network 192.168.122.0/24 with DHCP)
    └── QEMU + KVM
        └── QNX 8.0 virtual machine "interlock"   (2 CPUs, 1 GB RAM, SSH)
```

The editor is **Cursor**, connected to WSL, with **clangd** for C code navigation.

## 4. How we built it

1. **Ubuntu 24.04 in WSL2.** We installed Ubuntu from a downloaded image file and checked
   its SHA-256 against Ubuntu's official `SHA256SUMS` before installing it.
2. **Linux packages.** Compiler and `make`, QEMU, bridge tools, Python, clangd and SSH.
   We added our user to the `kvm` group so QEMU can use hardware acceleration.
3. **QNX license.** We created a myQNX account, requested the free QNX Everywhere
   non-commercial license, and **deployed it to our own user** in the myQNX License
   Manager.
4. **QNX Software Center.** We installed the Linux version inside Ubuntu and ran its window
   on the Windows desktop through WSLg (the graphics support built into WSL).
5. **QNX SDP 8.0.** We installed it from Software Center into `~/qnx800`.
6. **Network.** We installed libvirt for the `virbr0` NAT bridge, then ran QNX's own
   `check-net` script so QEMU is allowed to attach to it.
7. **QNX target image.** We generated an SSH key and built the image with
   `mkqnximage --type=qemu --hostname=interlock --cpu=2 --ram=1G --ip=dhcp --ssh-ident=<key>`.
   We boot it with `mkqnximage --run=-h`.

## 5. Technology used and why

| Technology | What it does here | Why we chose it |
|---|---|---|
| **QNX SDP 8.0** (QNX Everywhere) | Compiler, headers, libraries and image tools for QNX 8.0 | Required by the hackathon. It is the same SDP used commercially, not a teaching edition. |
| **WSL2 + Ubuntu 24.04** | Linux environment on Windows | QNX's `mkqnximage` supports QEMU only on Linux hosts. WSL2 gives us Linux without dual-booting. |
| **QEMU** | Runs the QNX 8.0 target as a virtual machine | Allowed by the hackathon, needs no hardware, and is QNX's own default `mkqnximage` target type. |
| **KVM** | Hardware virtualization for QEMU | Without it QEMU emulates the CPU in software, which is much slower and makes timing numbers meaningless. |
| **libvirt `virbr0`** | Private NAT network with DHCP | `mkqnximage`'s QEMU script attaches to a bridge, and `virbr0` is the setup its script prefers. The host gets a real IP to talk to, which we need for UDP. |
| **SSH key login** | Passwordless deploy and control | The QNX image disables SSH password login. `--ssh-ident` is QNX's documented way to authorize a key. |
| **Cursor + clangd** | Editing and C code navigation | Cursor is the editor we already use. The QNX Toolkit extension only installs from Microsoft's VS Code marketplace, so we build from the terminal instead, which is also easier for judges to reproduce. |
| **mkqnximage** | Builds the bootable QNX disk image | QNX's official tool. It produces a reproducible image from a short list of options. |

Alternatives we considered are in [Design decisions](../decisions.md#environment).

## 6. Problems we hit and how we solved them

| Problem | Cause | Fix |
|---|---|---|
| `wsl --install` failed with `WININET_E_NAME_NOT_RESOLVED` | The local network's DNS server returned wrong or empty answers for many domains | Downloaded the Ubuntu image directly, checked its SHA-256, installed with `wsl --install --from-file`. Pointed Ubuntu's DNS at 1.1.1.1 and 8.8.8.8. |
| QNX website pages would not open | Same DNS problem on Windows | Changed the Wi-Fi DNS to public resolvers |
| QNX Everywhere page stayed blank | A browser extension blocked the site's `cookie-consent.js` (`ERR_BLOCKED_BY_CLIENT`) | Used a browser window without extensions |
| Clocks disagreed by 2 hours, and `make` warned about clock skew | Windows showed the right local time under the wrong time-zone setting (GMT instead of UTC+2) | Set the correct time zone. A wrong clock can also break license activation. |
| Software Center would not let us click **Next** | The product group heading was selected, not the product | Expanded the group and selected the *QNX Software Development Platform 8.0* item |
| SDP "installed" but `~/qnx800` was empty | **Phantom Install** was ticked, which installs package metadata only | Unticked Phantom Install and installed again |
| QEMU could not attach to the network | `qemu-bridge-helper` was not setuid and `virbr0` was not allowed | Ran QNX's `check-net` script, which fixes both |
| Could not log into the QNX VM | The image's `sshd` has `PasswordAuthentication no` | Rebuilt the image with `--ssh-ident=~/.ssh/id_ed25519.pub` |

## 7. Results

* `qcc -V` lists `gcc_ntox86_64` (default) and `gcc_ntoaarch64le`, GCC 12.2.0.
* The target reports `QNX interlock 8.0.0 2024/12/01 x86pc x86_64`, 2 CPUs, about 877 MB free
  of 1023 MB, 21 processes at boot.
* Host-to-target round-trip ping is under 1 ms.
* Rebuilding the target image and booting it to a working SSH login took about a minute
  in our setup (not formally timed).

## 8. Limitations and open items

* The VM stops when WSL shuts down, for example after a Windows restart. Restart it with
  `cd ~/qnxvm && mkqnximage --run=-h`. The IP may change, and the scripts read it from
  `~/qnxvm/ip.txt`.
* The VM is reachable from inside WSL, not directly from Windows. The host tools therefore run
  in WSL.
* QEMU timing is good for comparisons but is not hard real-time evidence. Running on a
  Raspberry Pi 5 would strengthen M4 if one becomes available.

## 9. Next

[M1](M1-safety-core.md) uses this environment to build, deploy and run the first Interlock RT
processes on QNX.
