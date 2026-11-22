# Technology stack

Each row says what we use, where, and **why**. Versions are the ones we actually ran.

## On the QNX target (trusted, safety-critical)

| Technology | Version | Used for | Why this and not something else |
|---|---|---|---|
| **QNX OS 8.0** | 8.0.0 (kernel build 2024/12/01), x86_64 | Runs the Interlock processes | Microkernel with process isolation, priority scheduling and native message passing. It is built for systems where timing and safety matter, and it is the hackathon platform. |
| **C (gnu11)** | GCC 12.2.0 via `qcc` | All target code | QNX's native API language; predictable timing and memory with no garbage collector; small and easy to review |
| **QNX message passing** | `MsgSend`, `MsgReceive`, `MsgReply`, `MsgError` | Gateway ↔ validator | Synchronous and priority-inheriting, with nothing shared between processes. This is QNX's core IPC. |
| **QNX name service** | `name_attach`, `name_open` | Finding the validator | Lookup by name, plus a disconnect notice when the other side goes away |
| **QNX pulses** | `MsgSendPulse`; TICK, ENABLE, FAULT, HEARTBEAT, PING; `_PULSE_CODE_DISCONNECT` | Notifications, heartbeats, enable signal, liveness | Small, non-blocking, cannot deadlock the sender. A failed pulse to a dead process is an instant liveness signal. |
| **QNX timers** | `timer_create` + `SIGEV_PULSE` | 1 kHz controller loop, 100 Hz watchdog | Periodic events arrive as pulses in the same `MsgReceive` loop: no threads, no signal handlers |
| **QNX resource manager** | `resmgr_attach`, `iofunc_*`, `dispatch_*` | `/dev/interlock` live status | The QNX way to expose a service as a file; `cat` works with no extra tools |
| **POSIX real-time scheduling** | `SCHED_FIFO`, `pthread_setschedparam` | Process priorities | Deterministic: the highest-priority ready thread always runs |
| **QNX cycle counter** | `ClockCycles()`, `SYSPAGE_ENTRY(qtime)->cycles_per_sec` | Timing every decision | High resolution and cheap enough to call around every decision |
| **QNX sockets** | `libsocket`, `io-sock` | UDP to the host | Standard BSD sockets on QNX's network stack |

## Build and development

| Technology | Version | Used for | Why |
|---|---|---|---|
| **QNX SDP 8.0** | Installed by Software Center 2.0.4 | Compiler, headers, libraries, image tools | The official SDK, free for non-commercial use through QNX Everywhere |
| **qcc** | `gcc_ntox86_64` (also `gcc_ntoaarch64le`) | Cross-compiling for QNX | QNX's compiler driver. `make ARCH=aarch64` also targets a Raspberry Pi. |
| **GNU Make** | 4.x | Build, test, deploy | Simple, standard and readable by judges |
| **gcc (host)** | 13.3.0 | Unit-testing the rules on Linux | The rules are plain C, so they test without QNX |
| **mkqnximage** | SDP 8.0 | Building the QNX VM image | QNX's official, reproducible image builder |
| **QEMU + KVM** | QEMU 8.2.2 | Running QNX 8.0 without hardware | Allowed by the rules; KVM makes it near-native speed |
| **libvirt (`virbr0`)** | Ubuntu 24.04 package | Host ↔ VM network | The bridge mkqnximage's QEMU script expects; gives the VM a reachable IP |
| **WSL2 + Ubuntu 24.04** | 24.04.5 | The Linux host on Windows | mkqnximage supports QEMU on Linux hosts only |
| **OpenSSH** | Ubuntu + QNX sshd | Deploy and remote control | Key-based login set up by `mkqnximage --ssh-ident` |
| **Cursor + clangd** | — | Editing, navigation | Our editor. QNX headers are wired in with `make clangd`. |
| **Git + GitHub** | — | Version control | Required for submission. `.gitattributes` forces LF endings so scripts work on Linux and QNX. |

## On the host (untrusted by design)

| Technology | Used for | Why |
|---|---|---|
| **Python 3.12** | Protocol library (`interlock_proto.py`), test clients (M1–M2), planners, mission runner, Studio (M3) | Fast to build. `struct` and `zlib` match our C structs and CRC byte for byte. |
| **Anthropic Python SDK** (2.12, venv `~/interlock-venv`) | Claude planner: `claude-opus-5-5`, structured JSON output, server-side refusal fallback | Official SDK; the only third-party dependency, needed only for the Claude planner mode |
| **`http.server` + Server-Sent Events** | Studio web server streaming telemetry and decisions to the browser | Standard library, nothing to install; one-way push is all a viewer needs |
| **HTML5 canvas** (one self-contained page) | Top-down robot cell, arm, operator zone, accepted and rejected proposals | No build step or external libraries; works offline in any browser |
| **UDP** | Commands and replies | One datagram is one command. A late command is useless, so we never wait for retransmission. |

## Deliberately *not* used

| Not used | Why not |
|---|---|
| ROS 2 | Large dependency for a prototype; our point is the minimal trusted core on QNX |
| JSON on the wire to QNX | Variable size and harder to parse safely. Fixed binary records are easy to validate completely. |
| TCP for commands | Retransmission delays stale commands. We prefer to drop them and let freshness rules decide. |
| A GPU or a local large model | Not needed. The AI is outside the trusted boundary and can run anywhere. |
| C++ on the target | Not needed at this size; C keeps the trusted code small and easy to review |
