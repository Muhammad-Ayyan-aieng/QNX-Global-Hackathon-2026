# Interlock RT

**An independent real-time safety supervisor for AI-driven robotics, running on QNX 8.0.**

> Let AI think. Let Interlock verify.

AI motion planners can propose movements that are too fast, leave the safe workspace, cut
through an operator zone, arrive late, or are simply corrupted, and the AI itself can crash or
hang mid-move. Interlock RT sits between the planner and the robot on QNX 8.0. It independently
decides whether each proposed movement may execute, executes only what it approved, and
**brakes the robot to a safe stop** the moment the AI, or any part of Interlock itself, stops
behaving.

QNX Global Hackathon 2026 entry, **Robotics & Medical** category.
**Demo video (2:51):** https://youtu.be/z8XdlXNV1Dk ·
**Try it in your browser:** https://muhammad-ayyan-aieng.github.io/QNX-Global-Hackathon-2026/
(replays recorded on QNX 8.0, and the same safety rules checked against the C code; [how](site/verify/README.md))

```mermaid
flowchart LR
    subgraph HOST["Host PC: untrusted"]
        AI["AI planner<br/>local model, Claude, scripted"]
        SENSOR["Person sensor<br/>simulated safety scanner"]
        STUDIO["Interlock Studio<br/>browser view"]
    end
    subgraph QNX["QNX 8.0 target: separate processes, native message passing"]
        GW["gateway, prio 30<br/>network edge"]
        VAL["validator, prio 40<br/>every safety rule, about 1 µs"]
        CTL["controller, prio 50<br/>1 kHz loop, owns the robot,<br/>brakes on its own"]
        WD["watchdog, prio 60<br/>AI alive? validator alive?"]
        TEL["telemetry, prio 20"]
        MON["resource manager<br/>cat /dev/interlock"]
    end
    AI -- "proposed move, heartbeat (UDP)" --> GW
    SENSOR -- "where a person is (UDP)" --> GW
    GW -- "MsgSend" --> VAL
    VAL -- "EXECUTE, only if every rule passes" --> CTL
    VAL -- "heartbeat pulse" --> WD
    WD -- "ENABLE pulse every 10 ms<br/>no pulse: the robot brakes" --> CTL
    CTL -- "STATUS" --> TEL
    CTL -- "STATUS" --> MON
    TEL -- "robot state, 50 Hz" --> STUDIO
```

**The AI only proposes. QNX decides, executes only what it approved, and stops the robot when
anything (the AI, a safety process, or a person stepping in) makes a move unsafe.**

> **Status: Milestones 0–5 and 7 complete.** Six QNX processes (watchdog, controller, validator, gateway,
> telemetry, resource manager) run on QNX 8.0 (x86_64, QEMU/KVM). AI planners, including a **live
> local AI model** (Ollama `qwen2.5:3b`), drive a simulated arm through Interlock, shown live in the
> browser (Interlock Studio). Results on the target: 13/13 rule scenarios, 23/23 fail-safe checks,
> 17/17 planner-mission checks with the local AI (robot on approved segments in every telemetry frame,
> up to 9,714 per run), plus repeated fault injection, fuzzing and CPU-load experiments (M4), and
> 16/16 Studio checks (M5). Host unit tests: 102/102. Protocol v3 binds the robot to one planner
> session. **M7:** a person-detection sensor feeds speed and separation monitoring: the QNX
> controller brakes on its own when a person steps into the robot's path, 18/18 checks
> ([M7](docs/milestones/M7-person-safety.md)).

### What it does on QNX 8.0 (measured)

```
$ pidin | grep interlock
 3670037   1 ./interlock_watchdog          60f RECEIVE        1
 3670036   1 ./interlock_controller        50f RECEIVE        1
 3686422   1 ./interlock_validator         60f RECEIVE        1      (inherits client priority)
 3698711   1 ./interlock_gateway           30f REPLY          172045
 3698712   1 ./interlock_monitor           10f RECEIVE        1

AI planner killed mid-move (watchdog and controller logs):
[6836149.8 ms] FAULT HEARTBEAT_LOST: last heartbeat 75 was 202 ms ago (timeout 200 ms)
[6836149.9 ms] FAULT HEARTBEAT_LOST while moving at 0.398 m/s -> BRAKING
[6836548.5 ms] STOPPED after braking 398.6 ms over 0.0792 m at (0.000, -0.082, 0.300) -> SAFE_STOP

$ cat /dev/interlock
Interlock RT status
  mode           : SAFE_STOP
  last fault     : HEARTBEAT_LOST
  ...
```

| | Result on QNX 8.0 |
|---|---|
| Unsafe moves (too fast, too abrupt, out of workspace, path through operator zone) | Rejected with a reason, in about 0.4–1.5 µs of rule checking |
| Corrupted, malformed, replayed or late messages | Rejected (`REJECT_CRC`, `_MALFORMED`, `_SEQUENCE`, `_STALE`) |
| AI goes silent mid-move | Detected in about 200 ms; braking starts in the same millisecond; stops in v/a seconds over v²/2a metres |
| Validator process killed mid-move | Robot brakes; every command fails closed (`REJECT_UNAVAILABLE`) |
| Power-up | Starts in SAFE_STOP; needs a live AI heartbeat and an explicit RESET |
| A second program (e.g. a forgotten window) sends commands, RESETs, heartbeats | Refused (`REJECT_SESSION`); the robot still stops when the real planner goes silent |
| Planner missions (pick → inspect → pack) | Too-fast and through-the-zone moves rejected; the planner re-plans (slower, detour); in 1,222 telemetry frames the robot was never off an approved segment |
| A person steps in front of a full-speed move (M7) | The QNX controller brakes on its own **0.2–1.1 ms** after the sensor report (20/20 trials) and stops 0.18 m from the person; in all 500 telemetry frames the robot kept the 0.10 m clearance. Moves that would pass too close are refused (`REJECT_PERSON`) at their own speed, with no false stops. |
| A live local AI (Ollama, CPU) plans the mission | Its own unscripted mistakes were rejected: an invented location **inside the operator zone** (`REJECT_KEEPOUT`) and 11.5-day move durations (`REJECT_DURATION`). 0 invariant violations in 9,714 and 6,845 frames. |
| Fault injection, repeated (M4) | AI heartbeat loss ×20: detected at 201–210 ms, braking 0.0–0.1 ms later. Validator kill ×10 (two runs): braking 3.6–18.8 ms after the kill. |
| 3,000 fuzzed messages · 100 random safe moves | **0** unsafe or garbage messages accepted, 0 crashes · **0** false rejections |
| CPU hog at every QNX priority | The 1 ms control loop (priority 50) kept its timing under loads up to priority 45; load above the network stack cut off the AI → safe stop ([table](docs/milestones/M4-fault-injection-and-evidence.md)) |

Timings are observed in QEMU nested inside WSL2, not hard real-time guarantees. We measured
that environment's own jitter (worst 1 ms loop period 5.67 ms; guest clock 7–9 % off the host)
and report it openly in [testing](docs/testing.md#5-how-to-read-the-timing-numbers).

## Safety concepts and standards

Interlock RT is a software prototype, **not a certified safety system**. Its design follows
ideas from the standards that govern real machines, so a safety engineer can see what each part is
for and what a real deployment would still need:

| Standard (scope) | Concept | Where Interlock RT applies it |
|---|---|---|
| **IEC 60204-1** (electrical equipment of machines) | Stop categories; no unexpected restart | Every fault is a **category 1 stop**: the controller brakes under control along the approved path, then holds `SAFE_STOP`. It powers up in `SAFE_STOP` and moves again only after a deliberate RESET while healthy. |
| **ISO 10218-1/-2** (industrial robots and robot systems) | Protective stop; limits on speed, workspace and restricted space | Speed and acceleration derived and limited by QNX, not taken from the AI; workspace bounds; operator keep-out zone checked along the whole path. |
| **ISO/TS 15066** (collaborative robots) | Speed and separation monitoring, protective separation distance | M7: S = v·T_r + v²/2a + C; the validator refuses moves within S of a person and the controller brakes on its own in motion. The person's own speed and sensor uncertainty are not yet in S ([details](docs/safety_rules.md#speed-and-separation-rule-11b-and-the-controller-check-m7)). |
| **IEC 61508 / ISO 13849** (functional safety) | Independent safety function; de-energise to trip; diagnostics | The checker is a separate process from anything the AI runs; the robot moves only while ENABLE pulses keep arriving (a dead watchdog, validator or AI stops it); the validator fails closed. |
| **IEC 61784-3** (safety communication over an untrusted "black channel") | CRC, sequence number, timeout, timestamp, source identification | CRC-32 on every message, strictly increasing sequence numbers, a 200 ms heartbeat timeout, freshness checking without synchronised clocks, and a planner session ID. |

What a real deployment would still need: certified hardware and a safety PLC or safety-rated
controller, joint-level kinematics, authenticated messages, a certified person sensor, and a formal
risk assessment and verification.

## Documentation

Full project documentation is in [docs/](docs/README.md):
[milestones](docs/milestones/README.md) (what we did, how and why, one document per
milestone), [architecture](docs/architecture.md), [technology stack](docs/tech-stack.md),
[design decisions](docs/decisions.md), [protocol](docs/protocol.md),
[safety rules](docs/safety_rules.md), [testing](docs/testing.md) and the
[QNX 8.0 setup guide](docs/qnx_setup.md).

**New to QNX?** The [codelab](codelab/README.md) takes you from a Windows PC to a QNX 8.0 target in QEMU
running your own message-passing server, a 1 ms timer-pulse loop and a resource manager.

**Illustrated guide:** [docs/Interlock_RT_Guide.pdf](docs/Interlock_RT_Guide.pdf) (snapshot of
November 24: milestones 0–5; person safety is in [M7](docs/milestones/M7-person-safety.md)).

## Architecture

```
Host (WSL)                              QNX 8.0 target (QEMU + KVM)
──────────                              ────────────────────────────────────────────────────────────
planner ─UDP cmd/reset/status──►  gateway (30) ──MsgSend──► validator (40) ──MsgSend EXECUTE──► controller (50)
        ─UDP heartbeat 20 Hz───►    untrusted edge,           all safety rules,                owns robot state,
        ◄─────── verdict ───────    fails closed              never on the network             1 kHz timer loop,
                                                               │ pulse HEARTBEAT                brakes if ENABLE stops
                                    watchdog (60) ◄────────────┘                                     ▲
                                      every 10 ms: AI heartbeat fresh? validator alive (PING)?       │
                                      └──────────────────── pulse ENABLE / FAULT ────────────────────┘
                                    monitor (10): resource manager  →  cat /dev/interlock
                                    telemetry (20): 50 Hz robot state ──UDP──► Interlock Studio (browser)

planners (host): claude (real AI, not told the limits) · scripted (repeatable) · adversarial (random)
person sensor (host, M7): PRESENCE 20 Hz ─UDP─► gateway ─► validator ─MsgSend─► controller (checks every tick)
```

* **Separate processes, separate address spaces,** connected only by QNX native message passing
  and pulses. Every process is one `MsgReceive()` loop: no threads, locks or shared memory.
* **Safe by default.** The controller moves only while ENABLE pulses keep arriving. If anything
  fails (AI, validator, watchdog), the signal stops and the robot brakes along its approved path.
* **Independent checks.** The planner sends only a target and a duration. Interlock reads the real
  position from its own controller and *derives* peak velocity (2d/T) and acceleration (4d/T²).
* **Fail closed.** If a safety process is unreachable, nothing is approved.
* **The simulator shows only QNX's truth.** Interlock Studio draws the arm from QNX telemetry, so a
  rejected proposal is a red line the robot never follows.

## Where QNX is used (for reviewers)

| File | QNX-specific functionality |
|---|---|
| [qnx/src/interlock_controller.c](qnx/src/interlock_controller.c) | `name_attach`; 1 kHz `timer_create` + `SIGEV_PULSE` loop; ENABLE/FAULT pulses; `MsgReceive`/`MsgReply` for EXECUTE/STATUS/RESET/PRESENCE; speed and separation check on every tick (M7); loop period measured with `ClockCycles()` |
| [qnx/src/interlock_watchdog.c](qnx/src/interlock_watchdog.c) | 100 Hz timer pulse; `MsgSendPulse` ENABLE/FAULT; liveness by PING pulse (fails when a process's channel is destroyed); priority 60 |
| [qnx/src/interlock_validator.c](qnx/src/interlock_validator.c) | `MsgReceive`/`MsgReply` server and `MsgSend` client; heartbeat forwarding by pulse; `ClockCycles()` + `SYSPAGE_ENTRY(qtime)` timing |
| [qnx/src/interlock_gateway.c](qnx/src/interlock_gateway.c) | `name_open`, `MsgSend`, fail-closed reconnection, QNX `libsocket` |
| [qnx/src/interlock_monitor.c](qnx/src/interlock_monitor.c) | **Resource manager**: `resmgr_attach`, `iofunc_*`, `dispatch_*` serving read-only `/dev/interlock` |
| [qnx/src/interlock_telemetry.c](qnx/src/interlock_telemetry.c) | 50 Hz `MsgSend` STATUS to the controller; read-only UDP telemetry stream with expiring subscriptions |
| [qnx/src/interlock_qnx.c](qnx/src/interlock_qnx.c) | `SCHED_FIFO` priorities, `CLOCK_MONOTONIC`, periodic pulse timers |
| [qnx/include/interlock_ipc.h](qnx/include/interlock_ipc.h) | Message-passing contract: private `_IO_MAX+n` message types, pulse codes, priorities |
| [qnx/Makefile](qnx/Makefile) | Builds with `qcc -Vgcc_ntox86_64` / `-Vgcc_ntoaarch64le` |

## Build and run

**Tested setup:** QNX SDP 8.0, target x86_64 QEMU (built with `mkqnximage`), toolchain `qcc`
(gcc_ntox86_64, GCC 12.2.0), host Windows 11 + WSL2 Ubuntu 24.04, Python 3.12.
See [docs/qnx_setup.md](docs/qnx_setup.md) for the full environment setup.

```bash
# 1. host unit tests (plain gcc, no QNX needed)
make -C qnx test                         # 102/102

# 2. build all six QNX programs
source ~/qnx800/qnxsdp-env.sh
make -C qnx                              # -> qnx/build/x86_64/interlock_*

# 3. deploy to the QEMU target and start everything (in the right order)
bash scripts/deploy.sh <qnx-ip>

# 4. demos (each does a fresh deploy first)
bash scripts/run_milestone1.sh <qnx-ip>  # 13 rule scenarios
bash scripts/run_milestone2.sh <qnx-ip>  # fail-safe scenarios + logs + cat /dev/interlock
bash scripts/run_milestone3.sh <qnx-ip> --ollama   # planner missions + live local AI + telemetry invariant
bash scripts/run_milestone7.sh <qnx-ip>  # a person steps into the robot's path (stop Studio first)

# 5. Interlock Studio: simulator, fault-injection buttons (M4) and evidence view in the browser
~/interlock-venv/bin/python host/studio.py <qnx-ip>      # then open http://localhost:8080

# local AI planner: Ollama on Windows (ollama pull qwen2.5:3b), then in a Windows terminal:
#   python host\ollama_bridge.py        (lets WSL reach it; listens only on the WSL adapter)
# optional Claude planner: pip install -r host/requirements.txt in ~/interlock-venv,
#   then export ANTHROPIC_API_KEY=... (or `ant auth login`)

# after a Windows/WSL restart: start the QNX VM again (fixes the VM network if needed)
bash scripts/start_vm.sh

# inspect the target any time
bash scripts/qnx_status.sh <qnx-ip>      # processes, registered names, logs
ssh root@<qnx-ip> cat /dev/interlock     # live status from the resource manager
```

## License

MIT. See [LICENSE](LICENSE).

This is a software prototype demonstrating a safety-supervision architecture. It is not a
certified safety system and makes no claim of compliance with any functional-safety standard.
