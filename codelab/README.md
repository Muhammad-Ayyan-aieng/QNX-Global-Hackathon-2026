# QNX 8.0 on Windows: from zero to real-time message passing

**A hands-on codelab.** You start with a Windows PC and no QNX experience. You finish with a QNX 8.0
target running in QEMU, and four small programs you wrote and ran on it, each teaching one thing that
makes QNX different:

| You build | You learn |
|---|---|
| `counter_server` + `counter_client` | **Native message passing** (`MsgSend` / `MsgReceive` / `MsgReply`), finding a server by name, and **priority inheritance**, seen live |
| `ticker` + `spin` | **Timer pulses** for a 1 ms real-time loop, measuring it with `ClockCycles()`, and how **FIFO priorities** protect it from load, or don't |
| `hello_resmgr` | A **resource manager**: your own file `/dev/codelab` that `cat` and `echo` talk to |

Every command and every output in this codelab was run on QNX SDP 8.0 (x86_64 QEMU target) on a
Windows 11 laptop in November 2026. Your numbers will differ a little; the patterns will not.

**Time:** about 2–3 hours, most of it downloads. **Cost:** free (QNX Everywhere non-commercial license).
**PDF version** (with the full source code in an appendix): [QNX8_Codelab.pdf](QNX8_Codelab.pdf).

---

## Contents

1. [What you need](#1-what-you-need) · 5 min
2. [Ubuntu in WSL2](#2-ubuntu-in-wsl2) · 15 min
3. [Host packages and KVM](#3-host-packages-and-kvm) · 10 min
4. [QNX license and SDP 8.0](#4-qnx-license-and-sdp-80) · 45 min
5. [Build and boot a QNX 8.0 target in QEMU](#5-build-and-boot-a-qnx-80-target-in-qemu) · 20 min
6. [Your first QNX program](#6-your-first-qnx-program) · 10 min
7. [Message passing: a server and a client](#7-message-passing-a-server-and-a-client) · 25 min
8. [A real-time loop: timer pulses and priorities](#8-a-real-time-loop-timer-pulses-and-priorities) · 25 min
9. [A resource manager: your own /dev file](#9-a-resource-manager-your-own-dev-file) · 20 min
10. [Troubleshooting](#10-troubleshooting)
11. [Where to go next](#11-where-to-go-next)

---

## 1. What you need

* Windows 10 (22H2) or 11, **16 GB RAM** recommended, ~15 GB free disk.
* **Virtualization enabled** in the BIOS/UEFI (Task Manager → Performance → CPU → "Virtualization: Enabled").
* A free **myQNX account** (step 4).
* Basic C and a terminal. No QNX knowledge needed.

The setup: Windows runs **WSL2** (a real Linux kernel). Inside it, **Ubuntu** runs the QNX
development tools and **QEMU**, which boots a real **QNX 8.0** image. Your programs are
cross-compiled in Ubuntu and copied to QNX over SSH.

```
Windows 11 ──► WSL2: Ubuntu 24.04 ──► QEMU (KVM) ──► QNX 8.0 target
                 qcc, make, ssh          virbr0 bridge     your programs
```

---

## 2. Ubuntu in WSL2

In **PowerShell (as Administrator)**:

```powershell
wsl --install -d Ubuntu-24.04
```

Reboot if asked, open **Ubuntu** from the Start menu, and create your Linux user.

> **If the install fails with `WININET_E_NAME_NOT_RESOLVED`**, your DNS is unreliable (we hit
> this on a phone hotspot). Download the image yourself, verify it, and install from the file:
> ```powershell
> curl.exe -L -o ubuntu.wsl https://releases.ubuntu.com/24.04.5/ubuntu-24.04.5-wsl-amd64.wsl
> # compare with https://releases.ubuntu.com/24.04.5/SHA256SUMS
> Get-FileHash ubuntu.wsl -Algorithm SHA256
> wsl --install --from-file ubuntu.wsl --name Ubuntu-24.04
> ```
> Inside Ubuntu you can pin DNS: put `[network]` / `generateResolvConf=false` in `/etc/wsl.conf`,
> then write `nameserver 1.1.1.1` into `/etc/resolv.conf`, and run `wsl --shutdown` in PowerShell.

**Checkpoint:** `uname -r` in Ubuntu prints a kernel ending in `microsoft-standard-WSL2`.

---

## 3. Host packages and KVM

In Ubuntu:

```bash
sudo apt update
sudo apt install -y build-essential make git curl unzip openssh-client \
     qemu-system-x86 qemu-utils bridge-utils iproute2 \
     libvirt-daemon-system libvirt-clients dnsmasq-base
sudo usermod -aG kvm,libvirt $USER
```

Close Ubuntu, run `wsl --shutdown` in PowerShell, and reopen it (so the group change applies).

**Checkpoint:** `ls -l /dev/kvm` exists and `id` lists `kvm`. With KVM, QEMU runs QNX at near-native
speed; without it, everything is 10–50× slower.

---

## 4. QNX license and SDP 8.0

1. Go to **QNX Everywhere** (<https://qnx.software/en/developers/get-started/qnx-everywhere>),
   create a myQNX account and request the **free non-commercial license**.
   > If the site shows a blank page, an ad blocker is blocking it (`ERR_BLOCKED_BY_CLIENT`); use a
   > private window without extensions.
2. In myQNX → **License Manager**, click **"Click to deploy to user/s"** and deploy the license to
   **your own account**. *QNX Software Center only sees deployed licenses.* This step is easy to miss.
3. Download the **Linux** QNX Software Center installer (`qnx-setup-…-linux.run`) and install it
   **inside Ubuntu** (copy it from your Windows Downloads folder, which is `/mnt/c/Users/<you>/Downloads`):
   ```bash
   cp /mnt/c/Users/<your-windows-user>/Downloads/qnx-setup-*-linux.run ~/
   chmod +x ~/qnx-setup-*-linux.run
   ~/qnx-setup-*-linux.run -- agree-to-license-terms disable-auto-start ~/qnx
   sudo apt install -y libgtk-3-0t64 libxtst6 libxrender1 libxi6     # the GUI runs via WSLg
   ~/qnx/qnxsoftwarecenter/qnxsoftwarecenter &
   ```
4. Log in, choose **Add Installation**, expand *QNX Software Development Platform 8.0* and select the
   **item** *QNX Software Development Platform 8.0* (not the group heading above it; otherwise
   "Next" stays disabled). Set the destination to `~/qnx800`.
5. On the last page, **untick "Phantom Install"**. A phantom install only records package
   metadata and downloads nothing; you would end up with an empty SDP. Install (about 5.7 GB).

**Checkpoint:**

```bash
source ~/qnx800/qnxsdp-env.sh
qcc -V
```
```
cc: targets available in /home/you/qnx800/host/linux/x86_64/etc/qcc:
	12.2.0,gcc_ntoaarch64le_cxx
	12.2.0,gcc_ntoaarch64le_gpp
	12.2.0,gcc_ntoaarch64le
	12.2.0,gcc_ntox86_64_gpp
	12.2.0,gcc_ntox86_64	(default)
```

You will `source ~/qnx800/qnxsdp-env.sh` in every new terminal (or add it to `~/.bashrc`).

---

## 5. Build and boot a QNX 8.0 target in QEMU

### 5.1 Networking

The QNX VM joins libvirt's NAT bridge `virbr0` (network 192.168.122.0/24) and gets an address by DHCP:

```bash
sudo systemctl enable --now libvirtd
sudo virsh net-start default; sudo virsh net-autostart default
# allow QEMU's bridge helper to use virbr0 (QNX ships a script for this)
TOOL_DIR=~/qnx800/host/common/mkqnximage \
  bash ~/qnx800/host/common/mkqnximage/qemu/check-net qemu-system-x86_64
```

### 5.2 The image

`mkqnximage` builds a bootable QNX image. The image disables password logins for root, so give it
your SSH public key:

```bash
[ -f ~/.ssh/id_ed25519 ] || ssh-keygen -t ed25519 -N "" -f ~/.ssh/id_ed25519
source ~/qnx800/qnxsdp-env.sh
mkdir -p ~/qnxvm && cd ~/qnxvm
mkqnximage --type=qemu --hostname=codelab --cpu=2 --ram=1G --ip=dhcp \
           --ssh-ident=$HOME/.ssh/id_ed25519.pub
```

### 5.3 Boot it and log in

```bash
cd ~/qnxvm
setsid nohup mkqnximage --run=-h > run.log 2>&1 < /dev/null &    # headless, in the background
sleep 20
sudo virsh net-dhcp-leases default                               # shows 192.168.122.x
ssh root@192.168.122.x uname -a
```
```
QNX codelab 8.0.0 2024/12/01-16:49:11EST x86pc x86_64
```

Save the address for later: `export QNX=192.168.122.x`.

> **After a Windows restart**, start the VM again with the same `mkqnximage --run=-h` line. If
> `virsh net-start default` complains *"Network is already in use by interface virbr0"*, a stale
> bridge survived: `sudo ip link delete virbr0` and start the network again. If the VM runs but
> `net-dhcp-leases` is empty, libvirt forgot the lease while the VM kept its address; find it with
> `ip neigh show dev virbr0`.

**Checkpoint:** `ssh root@$QNX pidin | head` lists QNX processes (`procnto`, `io-sock`, `sshd`…).

---

## 6. Your first QNX program

Get the codelab sources (this folder of the repository):

```bash
git clone https://github.com/Muhammad-Ayyan-aieng/QNX-Global-Hackathon-2026.git
cd QNX-Global-Hackathon-2026/codelab
```

[`src/hello.c`](src/hello.c) is ordinary POSIX C: QNX is a POSIX operating system, so most portable
code just compiles. The [`Makefile`](Makefile) uses QNX's compiler driver **`qcc`** with
`-Vgcc_ntox86_64` (GCC 12 targeting QNX on x86_64):

```bash
source ~/qnx800/qnxsdp-env.sh
make                      # builds all six programs into build/
make deploy TARGET=$QNX   # copies them to /data/codelab on the target
ssh root@$QNX /data/codelab/hello
```
```
Hello from QNX 8.0.0 on x86pc (pid 109281307)
```

> **Two deploy gotchas the Makefile handles for you:**
> * Replacing an executable on QNX over SFTP can leave the old binary in place (we hit this
>   with programs that were running), so `make deploy` stops the programs (`slay`) and deletes
>   the old binaries first. Then you always run what you just built.
> * Its `ssh` uses `-n`. Without it, `ssh` reads your terminal's (or your script's) standard input,
>   and a script that calls `make deploy` silently loses the rest of its own lines. We lost an hour to this.

To build for a 64-bit ARM board (e.g. a Raspberry Pi 4 running QNX) instead:
`make VARIANT=gcc_ntoaarch64le`.

---

## 7. Message passing: a server and a client

This is the heart of QNX. On most systems, programs talk through sockets, pipes or shared memory.
On QNX, the **kernel itself copies a message from one process to another** and the sender waits
for the answer, like a function call between processes:

```
client                         kernel                         server
MsgSend(coid, msg, reply) ──► copies msg ─────────────────► MsgReceive(chid) returns
  (client is now blocked)                                    ... work ...
                          ◄── copies reply ◄──────────────── MsgReply(rcvid, reply)
MsgSend returns
```

Even QNX's file systems, network stack and drivers are servers like this. `open()`, `read()` and
`write()` are just messages (you'll use that in step 9).

### 7.1 The protocol

[`src/codelab.h`](src/codelab.h) is all the two programs share: a **name** and two **structs**.

```c
#define COUNTER_NAME "codelab_counter"
#define MSG_ADD (_IO_MAX + 1)          /* above all standard I/O message types */

typedef struct { uint16_t type; uint16_t pad; int32_t amount; } add_msg_t;
typedef struct { int64_t total; int32_t server_prio; int32_t pad; } add_reply_t;
```

### 7.2 The server

[`src/counter_server.c`](src/counter_server.c), the important part:

```c
name_attach_t *att = name_attach(NULL, COUNTER_NAME, 0);   /* create a channel + publish a name */

for (;;) {
    int rcvid = MsgReceive(att->chid, &msg, sizeof(msg), NULL);  /* block until a message */

    if (rcvid == 0) {                       /* 0 = a pulse (one-way notification) */
        if (msg.pulse.code == _PULSE_CODE_DISCONNECT)   /* a client went away */
            ConnectDetach(msg.pulse.scoid);
        continue;
    }
    if (msg.type == _IO_CONNECT) {          /* name_open() says hello first */
        MsgReply(rcvid, EOK, NULL, 0);
        continue;
    }
    if (msg.type == MSG_ADD) {
        total += msg.add.amount;
        add_reply_t reply = { .total = total, .server_prio = current_priority() };
        MsgReply(rcvid, EOK, &reply, sizeof(reply));   /* unblocks the client */
        continue;
    }
    MsgError(rcvid, ENOSYS);                /* anything else: refuse */
}
```

Notice what is **not** there: no socket, no `bind`, no `select`, no mutex, no thread pool. One
blocking call receives, one call replies.

### 7.3 The client

[`src/counter_client.c`](src/counter_client.c) sets its own real-time priority, finds the server by
name and sends, timing each round trip with the CPU cycle counter:

```c
set_fifo_priority(prio);                         /* SCHED_FIFO at the given priority */
int coid = name_open(COUNTER_NAME, 0);           /* connect by name */
uint64_t t0 = ClockCycles();
MsgSend(coid, &msg, sizeof(msg), &reply, sizeof(reply));   /* send + wait for the reply */
uint64_t t1 = ClockCycles();                     /* cycles; SYSPAGE_ENTRY(qtime)->cycles_per_sec */
```

### 7.4 Run it

```bash
ssh root@$QNX
cd /data/codelab
./counter_server &
./counter_client 10 3
./counter_client 35 3
```
```
server: listening as /dev/name/local/codelab_counter (pid 109289499)
client (prio 10): add 1 -> total 1 | server ran at prio 10 | round trip 8.1 us
client (prio 10): add 2 -> total 3 | server ran at prio 10 | round trip 3.3 us
client (prio 10): add 3 -> total 6 | server ran at prio 10 | round trip 2.8 us
client (prio 35): add 1 -> total 7 | server ran at prio 35 | round trip 6.0 us
client (prio 35): add 2 -> total 9 | server ran at prio 35 | round trip 2.6 us
client (prio 35): add 3 -> total 12 | server ran at prio 35 | round trip 2.3 us
```

Three things to notice:

1. **It's fast**: a full send–receive–reply round trip between two processes takes **2–3 µs** once
   warm (the first message is slower: caches, page mappings).
2. **The server keeps state** (the total) across clients.
3. **The server ran at the client's priority.** We never changed the server's priority; QNX did.
   This is **priority inheritance**: a server works at the priority of the client it is serving, so a
   high-priority client is never stuck behind a low-priority one (no *priority inversion*). `pidin`
   shows it too:
   ```bash
   pidin -p counter_server -f anp
   ```
   ```
        pid name                  prio
   109289499 ./counter_server      35r
   ```
   (`r` means round-robin scheduling, the default; `f` would mean FIFO.)

### 7.5 When the server dies

```bash
slay counter_server
./counter_client 10 1; echo "exit code $?"
```
```
client: name_open (is counter_server running?): No such file or directory
exit code 1
```

If the server dies *while* a client is connected, the client's next `MsgSend()` fails at once with
an error instead of hanging. A careful client treats that as "stop and fail safe", not "retry
forever". And when a client dies, the server gets a `_PULSE_CODE_DISCONNECT` pulse. **QNX tells
each side when the other one disappears**, which is the foundation of watchdogs on QNX.

**Checkpoint:** you saw the server's priority follow the client's.

---

## 8. A real-time loop: timer pulses and priorities

Every controller (a motor, a robot joint, an infusion pump) is a loop that must run every *N* ms,
on time. On QNX you build it from three pieces:

* a **channel** to receive on,
* a **timer** that sends a **pulse** (a tiny message that never blocks the sender) every period,
* a thread at a fixed **FIFO priority** that waits for the pulse and does the work.

[`src/ticker.c`](src/ticker.c):

```c
set_fifo_priority(prio);

int chid = ChannelCreate(0);
int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

struct sigevent ev;
SIGEV_PULSE_INIT(&ev, coid, prio, PULSE_TICK, 0);     /* "on expiry, send this pulse" */

timer_t timer;
timer_create(CLOCK_MONOTONIC, &ev, &timer);
struct itimerspec its = { .it_value = {0, period_ns}, .it_interval = {0, period_ns} };
timer_settime(timer, 0, &its, NULL);

for (;;) {
    MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL);   /* sleep until the next tick */
    uint64_t now = ClockCycles();                        /* measure the real period */
    /* ... do the periodic work here ... */
}
```

It records every period and prints a histogram in multiples of the period.

### 8.1 On an idle system

```bash
./ticker 30 1000 3          # priority 30, 1000 us period, 3 seconds
```
```
ticker: prio 30, period 1000 us, 3 s ...
periods: 3000  mean 1007.6 us  min 4.8 us  max 3610.8 us
  < 0.9    x period:     356
  0.9-1.1  x period:    2235
  1.1-1.5  x period:     384
  1.5-2    x period:      22
  2-5      x period:       3
  > 5      x period:       0
```

The mean is right on 1 ms. The spread around it (and the 3.6 ms worst case) is **the virtual
machine**: Windows decides when QEMU's threads run, and QNX can only be as punctual as the virtual
CPU it is given. A late tick is followed by an early one (that is the "< 0.9" bucket), so the loop
catches up instead of drifting. On real hardware the spread is far tighter.

### 8.2 Add load *below* the loop

[`src/spin.c`](src/spin.c) starts busy threads at a chosen FIFO priority. Start the ticker first,
then 2 hog threads at **priority 20** (one per CPU, below the ticker's 30):

```bash
./ticker 30 1000 4 &  sleep 0.5;  ./spin 20 2 2;  wait
```
```
ticker: prio 30, period 1000 us, 4 s ...
spin: 2 threads at prio 20 for 2 s
spin: done
periods: 4000  mean 1007.3 us  min 339.0 us  max 3839.6 us
  < 0.9    x period:     244
  0.9-1.1  x period:    3464
  1.1-1.5  x period:     263
  1.5-2    x period:      20
  2-5      x period:       9
  > 5      x period:       0
```

**No change.** Both CPUs were 100 % busy for two seconds, and the loop didn't notice: whenever its
timer fires, QNX preempts the lower-priority hog immediately.

### 8.3 Add load *above* the loop

Same thing with the hog at **priority 40**:

```bash
./ticker 30 1000 4 &  sleep 0.5;  ./spin 40 2 2;  wait
```
```
ticker: prio 30, period 1000 us, 4 s ...
spin: 2 threads at prio 40 for 2 s
spin: done
periods: 4000  mean 1007.5 us  min 0.2 us  max 1670631.6 us
  < 0.9    x period:    1923
  0.9-1.1  x period:    1786
  1.1-1.5  x period:     273
  1.5-2    x period:      14
  2-5      x period:       3
  > 5      x period:       1
```

The loop got **no CPU at all for 1.67 seconds**: FIFO scheduling does exactly what it promises, and
the higher priority always wins. Then the ~1,900 timer pulses that queued up meanwhile were delivered
back to back (the "< 0.9" bucket). **Lesson: on QNX, timing is a design decision.** Give the work
that must be on time the highest priority, and keep everything else (logging, networking,
user interfaces) below it.

> **Gotcha we walked into:** our first try was `./spin 40 2 4 & ./ticker 30 1000 3`, and the
> ticker looked perfect. Why? The *shell* starting the ticker runs at priority 10, so the hog
> starved the shell too, and the ticker only started after the hog had finished. Start the
> program you want to observe **first**. (For the same reason your SSH session freezes while a
> hog above ~10 runs on every CPU; it comes back by itself.)

**Checkpoint:** you saw a loop survive load below it and starve under load above it.

---

## 9. A resource manager: your own /dev file

On QNX, a "device" is just a process that registered a path name. When anyone opens that path, the
kernel sends that process messages: `_IO_CONNECT`, `_IO_READ`, `_IO_WRITE`… A program that
answers them is a **resource manager**. Serial drivers, file systems and the network stack are
all built this way, and you can build one in ~60 lines.

[`src/hello_resmgr.c`](src/hello_resmgr.c) serves `/dev/codelab`: reading returns a counter as
text, writing a number adds it. The setup:

```c
dispatch_t *dpp = dispatch_create();

iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
io_funcs.read  = io_read;                   /* our handlers; everything else uses defaults */
io_funcs.write = io_write;
iofunc_attr_init(&attr, S_IFREG | 0666, NULL, NULL);    /* a regular file, read/write */

resmgr_attach(dpp, &rattr, "/dev/codelab", _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr);

for (;;) {                                  /* the same receive loop as step 7, wrapped */
    ctp = dispatch_block(ctp);
    dispatch_handler(ctp);
}
```

The write handler, the interesting part:

```c
static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);      /* permissions, open mode */
    if (status != EOK) return status;

    char buf[64];
    size_t n = msg->i.nbytes < sizeof(buf) - 1 ? msg->i.nbytes : sizeof(buf) - 1;
    resmgr_msgget(ctp, buf, n, sizeof(msg->i));    /* the data follows the header */
    buf[n] = '\0';
    counter += strtol(buf, NULL, 10);

    _IO_SET_WRITE_NBYTES(ctp, msg->i.nbytes);      /* "I took all your bytes" */
    return EOK;
}
```

> Two details that trip people up: `RESMGR_HANDLE_T` and `RESMGR_OCB_T` must be **defined before**
> including `<sys/iofunc.h>` (see the top of the file), and `io_read` replies with `MsgReply()`
> itself and returns `_RESMGR_NOREPLY`, so the text on its stack is still valid when the reply is copied.

Run it with ordinary shell tools, which have no idea they're talking to your process:

```bash
./hello_resmgr &
ls -l /dev/codelab
cat /dev/codelab
echo 5 > /dev/codelab
echo 10 > /dev/codelab
cat /dev/codelab
```
```
hello_resmgr: serving /dev/codelab (pid 109584411)
-rw-rw-rw-  1 root root 0 2026-11-22 09:19 /dev/codelab
counter = 0 (read #1, served by pid 109584411)
counter = 15 (read #2, served by pid 109584411)
```

`slay hello_resmgr` and the file disappears with the process.

**Checkpoint:** `echo` and `cat` talked to *your* code through the file system.

---

## 10. Troubleshooting

| Symptom | Cause | Fix |
|---|---|---|
| `wsl --install` fails, `WININET_E_NAME_NOT_RESOLVED` | DNS problems | Install from the downloaded file (step 2) |
| QNX website blank | Browser extension blocks it | Private window without extensions |
| Software Center shows no SDP / no license | License not deployed to your user | myQNX License Manager → "Click to deploy to user/s" |
| "Next" disabled in Add Installation | The group heading is selected | Select the *item* under it |
| `~/qnx800` almost empty after install | "Phantom Install" was ticked | Reinstall with it unticked |
| `qcc: command not found` | Environment not loaded | `source ~/qnx800/qnxsdp-env.sh` |
| QEMU: `access denied by acl file` / bridge helper error | Bridge helper not allowed on virbr0 | Run QNX's `check-net` script (step 5.1) |
| `Network is already in use by interface virbr0` | Stale bridge after a WSL restart | `sudo ip link delete virbr0`, then `sudo virsh net-start default` |
| VM running but no DHCP lease shown | libvirt forgot the lease | `ip neigh show dev virbr0` |
| `Permission denied (publickey)` | Image built without your key | Rebuild with `--ssh-ident=$HOME/.ssh/id_ed25519.pub` |
| Target still runs the old version after a copy | Binary was not replaced | `slay` the program and `rm` it first (`make deploy` does) |
| A script stops after `make deploy` | `ssh` without `-n` ate its stdin | Use `ssh -n` |
| SSH freezes for a few seconds | A CPU hog above sshd's priority on every core | Wait; it returns when the hog ends |
| `resmgr_attach` fails with a permission error | Not running as root | Run it as root on the target (as in this codelab) |

---

## 11. Where to go next

* **Interlock RT**, the project this codelab came from (in the parent folder of this repository),
  uses exactly these building blocks for a safety supervisor for AI-driven robots: a 1 kHz control
  loop on timer pulses at priority 50, a watchdog at 60 that uses disconnect notifications and
  pulses, validators talking by `MsgSend`, and a resource manager at `/dev/interlock`.
* QNX documentation: *Getting Started with the QNX OS* (message passing, pulses, resource managers),
  and the `mkqnximage` reference.
* Try these extensions:
  1. Make `counter_client` time 10,000 messages and print a latency histogram.
  2. Run `ticker` at priority 30 and `counter_client 35` in a loop, and see whether message traffic disturbs it.
  3. Add `io_stat` or a `devctl()` command to `hello_resmgr`.

### Clean up

```bash
ssh root@$QNX 'slay -f counter_server hello_resmgr; rm -rf /data/codelab'
cd ~/qnxvm && mkqnximage --stop        # shut the VM down
```

---

*Written for the QNX Global Hackathon 2026 (Best Codelab / Tutorial). Code: MIT license.
Tested with QNX SDP 8.0 (qcc, gcc_ntox86_64 12.2.0) on an x86_64 QEMU target built with
mkqnximage, Windows 11 + WSL2 Ubuntu 24.04, November 2026.*
