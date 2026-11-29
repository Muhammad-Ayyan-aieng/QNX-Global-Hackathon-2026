# Architecture

## The idea in one picture

```
   UNTRUSTED                          TRUSTED (QNX 8.0)                         PHYSICAL
┌──────────────┐  proposes   ┌──────────────────────────────────┐  executes   ┌─────────┐
│  AI planner  │ ──────────► │  Interlock RT safety supervisor  │ ──────────► │  Robot  │
│  (any model) │ ◄────────── │  decides, executes, and stops    │             │  (sim)  │
└──────────────┘   verdict   └──────────────────────────────────┘             └─────────┘
```

**AI may propose what a robot should do. It must never have unrestricted authority to
execute it.** Interlock RT is the only path from the AI to the robot. It runs on a real-time
operating system, separate from the AI, and the robot is **safe by default**: it moves only
while Interlock keeps actively allowing it to.

## Trust boundary

| Zone | Contains | Trusted? | Why |
|---|---|---|---|
| Host | AI planner, simulator, dashboard | ❌ No | AI output is unpredictable, and these parts change freely |
| QNX edge | `interlock_gateway` | ❌ No | It touches the network, so it only forwards bytes and decides nothing |
| QNX core | validator, controller, watchdog | ✅ Yes | Small, deterministic, isolated processes, never on the network |
| QNX diagnostics | `interlock_monitor` (`/dev/interlock`) | read-only | Can observe, cannot change anything |

## Current architecture (QNX side, since M2)

```
Host (WSL)                              QNX 8.0 target (QEMU + KVM)
──────────                              ────────────────────────────────────────────────────────────────
planner ─UDP:5555 cmd/reset/status─►  gateway (30) ──MsgSend EVALUATE──► validator (40)
        ─UDP:5555 heartbeat 20 Hz──►    forwards bytes,                    checks rules (ClockCycles timed)
        ◄────────── 32-byte reply ───   fails closed                        │ MsgSend STATUS / EXECUTE / RESET
                                                                            ▼
                                        watchdog (60) ◄─pulse HEARTBEAT─  controller (50)
                                          100 Hz timer                      1 kHz timer, owns robot state,
                                          PING validator ─────────────►     executes moves, brakes if ENABLE stops
                                          pulse ENABLE / FAULT ──────────►  ▲
                                                                            │ MsgSend STATUS
                                        monitor (10): resmgr /dev/interlock ┘     $ cat /dev/interlock
```

| Process | Priority | Job | Talks via |
|---|---|---|---|
| `interlock_watchdog` | 60 | Every 10 ms: heartbeat fresh? validator alive? → ENABLE, or FAULT and silence | timer pulse, `MsgSendPulse` |
| `interlock_controller` | 50 | Owns position and speed; 1 kHz motion loop; executes moves; brakes on fault | timer pulse, `MsgReceive`/`MsgReply` |
| `interlock_validator` | 40 | Applies the rules to every message; asks the controller to act | `MsgReceive`, `MsgSend`, `MsgSendPulse` |
| `interlock_gateway` | 30 | UDP ↔ QNX message passing; fails closed | sockets, `MsgSend` |
| `interlock_telemetry` | 20 | 50 Hz read-only robot state stream to subscribers (UDP 5556), since M3 | `MsgSend`, sockets |
| `interlock_monitor` | 10 | Resource manager: `/dev/interlock` live status, read-only | `resmgr_attach`, `MsgSend` |

Priorities go from "closest to safety" (highest) to "talks to the outside world" and
"diagnostics" (lowest).

### One move, step by step

1. The planner sends a 40-byte COMMAND to UDP port 5555.
2. The gateway wraps the bytes, unchanged, and calls `MsgSend()` to the validator. The kernel
   blocks the gateway until the reply comes back.
3. The validator asks the controller for its STATUS (`MsgSend`) to get the **real** position.
4. It runs the rules (size, CRC, values, sequence, freshness, duration, workspace, keep-out path,
   velocity, acceleration), timed with `ClockCycles()`.
5. If they all pass, it sends EXECUTE to the controller. The controller refuses if it is braking,
   stopped, without a fresh ENABLE, or busy.
6. The validator replies with the verdict plus the controller's mode and fault. The gateway sends
   it back over UDP.
7. The controller moves the robot along the triangular profile, one 1 ms tick at a time.

### What happens when something fails

| Failure | Who notices | How fast (measured) | Result |
|---|---|---|---|
| AI planner stops (crash, hang, network loss) | Watchdog: heartbeat older than 200 ms | 202–206 ms after the last heartbeat | FAULT pulse → controller brakes in the same ms → SAFE_STOP |
| Validator crashes or is killed | Watchdog: PING pulse fails (channel destroyed) | ≤ one 10 ms check | Controller brakes; gateway answers `REJECT_UNAVAILABLE` |
| Watchdog crashes or is starved | Controller: no ENABLE for 30 ms | 30 ms | Controller brakes on its own (dead-man) |
| Controller crashes | Validator: `MsgSend` fails | Next message | Every command rejected (`REJECT_UNAVAILABLE`); with no controller, nothing drives motion |
| Late or replayed message | Validator rules | Per message | `REJECT_STALE` / `REJECT_SEQUENCE` |
| A second program sends commands, RESETs or heartbeats (e.g. a forgotten Studio window) | Validator: session check (protocol v3) | Per message | `REJECT_SESSION`; its heartbeats do not count, so the robot still stops when the real planner goes silent |
| A person steps into the robot's path (M7) | Controller: remaining path checked against the person's separation zone every 1 ms tick | 0.2–1.1 ms after the sensor report reaches the controller | Fault `PERSON_IN_PATH` → brakes along the approved path → SAFE_STOP at least 0.10 m from the person |
| Power-up | — | — | Starts in SAFE_STOP; needs heartbeats + RESET |

### Why QNX message passing makes this simple

`MsgSend` / `MsgReceive` / `MsgReply` is QNX's native IPC: synchronous, copy-based and
priority-aware. Pulses add small non-blocking notifications, and timers deliver pulses too. So
**every process is one `MsgReceive()` loop**: no threads, no locks, no shared memory, no signal
handlers. When a process dies, the kernel destroys its channel, which the others notice the
next time they talk to it. That is the liveness check.

**Priority inheritance:** a QNX server handles each message at the priority of whoever sent it.
That avoids priority inversion, and it also means the validator runs at 30 when checking a
gateway request and at 60 when receiving a watchdog PING. This is why `pidin` can show it at 60.
M4 measures whether fixed server priorities (`_NTO_CHF_FIXED_PRIORITY`) behave better under load.

## The host side (M3)

```
Task text ─► planner (claude / scripted / adversarial) ─commands+heartbeats─► Interlock RT on QNX
                ▲                                                                   │
                └────────── verdict + reason → re-plan ◄────────────────────────────┤
                                                                                    │ telemetry 50 Hz
   browser ◄── Server-Sent Events ── studio.py (mission runner + web server) ◄──────┘
   (draws only what QNX reports)
```

Everything on the host is **untrusted by design**: the planner only proposes, the mission runner only
forwards proposals and waits for telemetry to confirm what happened, and the simulator only draws
telemetry. If the host misbehaves, the worst outcome is a rejected proposal. M3's checks confirmed
that over 1,222 telemetry frames, including during two host-side bugs.

## Person safety (M7)

```
person sensor (host, 20 Hz) ─PRESENCE (UDP)─► gateway ─► validator ─MsgSend─► controller
                                               CRC, own sequence,     owns the person zone,
                                               freshness, shape       checks the remaining path
                                                                      every 1 ms tick
```

The sensor models a safety laser scanner: it is independent of the AI and has no planner session.
The validator refuses moves whose path would pass within the separation distance S(v) of the
person at the move's own peak speed (`REJECT_PERSON`); the controller brakes on its own if a person
steps in during a move (`PERSON_IN_PATH`). The sensor can only add protection: the fixed operator
zone is always enforced, and a silent sensor never clears a person. Details:
[M7](milestones/M7-person-safety.md), [safety rules](safety_rules.md#speed-and-separation-rule-11b-and-the-controller-check-m7).

## Beyond this prototype

Authenticated planner and sensor messages, a certified person sensor with the person's approach
speed in S, joint-level kinematics, and real-hardware timing (for example a Raspberry Pi with
QNX 8.0). See the limitations in each [milestone](milestones/README.md).

## Deployment

| Where | What runs | How it gets there |
|---|---|---|
| WSL Ubuntu 24.04 | Build (`qcc`), host tools (Python, venv `~/interlock-venv` for the Claude SDK), Studio on port 8080, QEMU | Installed in [M0](milestones/M0-environment.md) and M3 |
| QNX 8.0 VM (`interlock`, 192.168.122.x) | 6 Interlock processes in `/data/interlock`, logs next to them | `scripts/deploy.sh` (build, stop, scp, start in order) |
| Windows browser | Studio page at `http://localhost:8080` | WSL2 forwards localhost |
