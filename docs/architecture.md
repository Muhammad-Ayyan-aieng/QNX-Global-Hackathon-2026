# Architecture

## The idea in one picture

```
   UNTRUSTED                          TRUSTED (QNX 8.0)                         PHYSICAL
┌──────────────┐  proposes   ┌──────────────────────────────────┐  executes   ┌─────────┐
│  AI planner  │ ──────────► │  Interlock RT safety supervisor  │ ──────────► │  Robot  │
│  (any model) │ ◄────────── │  decides: ACCEPT / REJECT+reason │             │  (sim)  │
└──────────────┘   verdict   └──────────────────────────────────┘             └─────────┘
```

**AI may propose what a robot should do. It must never have unrestricted authority to
execute it.** Interlock RT is the only path from the AI to the robot, and it runs on a
real-time operating system, separate from the AI.

## Trust boundary

| Zone | Contains | Trusted? | Why |
|---|---|---|---|
| Host | AI planner, simulator, dashboard | ❌ No | AI output is unpredictable, and these parts can change freely |
| QNX edge | `interlock_gateway` | ❌ No | It touches the network, so it only forwards bytes and makes no decisions |
| QNX core | `interlock_validator` (M1), controller and watchdog (M2) | ✅ Yes | Small, deterministic, isolated in separate processes, never on the network |

The gateway is deliberately "dumb". It does not parse commands, so a bug in its network
handling cannot turn into a wrong safety decision.

## Current architecture (end of M1)

```
Host (WSL)                         QNX 8.0 target (QEMU + KVM)
───────────────────                ─────────────────────────────────────────────────────
interlock_client.py ─UDP:5555─►  interlock_gateway (SCHED_FIFO 30)
                                     │ name_open("interlock_validator")
                                     │ MsgSend(raw datagram)  ── blocks until reply ──┐
                                     ▼                                                │
                                  interlock_validator (SCHED_FIFO 40)                 │
                                     name_attach → /dev/name/local/interlock_validator│
                                     MsgReceive → interlock_evaluate() → MsgReply ────┘
                                     ClockCycles() around the evaluation
                  ◄─UDP reply──  gateway sends the 28-byte reply back to the sender
```

### One command, step by step

1. The host sends a 32-byte command datagram to UDP port 5555.
2. `interlock_gateway` receives it with `recvfrom()` and wraps the bytes, unchanged, in an
   `interlock_ipc_eval_t` message.
3. The gateway calls `MsgSend()`. The QNX kernel copies the message into the validator and
   blocks the gateway until the reply comes back.
4. `interlock_validator` wakes in `MsgReceive()`, reads `ClockCycles()`, runs
   `interlock_evaluate()`, and reads `ClockCycles()` again.
5. It builds a 28-byte reply (verdict, measured value, limit, time in ns, CRC) and calls
   `MsgReply()`.
6. The gateway wakes up with the reply and sends it back to the host with `sendto()`.
7. If step 3 fails because the validator is missing or dead, the gateway replies
   `REJECT_UNAVAILABLE` itself. It **fails closed**.

### Why message passing makes this simple

`MsgSend` / `MsgReceive` / `MsgReply` is QNX's native IPC. It is synchronous: the sender
waits for the answer, and the receiver handles requests in priority order. There are no shared
queues, no locks between the processes, and no polling. The kernel also lends the client's
priority to the server while it works on that client's request (priority inheritance). This
prevents priority inversion between Interlock's processes.

## Target architecture (after M2–M5)

```
Host                                QNX 8.0 target
────                                ──────────────────────────────────────────────────────
AI planner ─cmd/heartbeat─► gateway (30) ─MsgSend──► validator (40) ─approved─► controller (50)
                              │                                                  1 kHz loop
                              └─heartbeat pulse─► watchdog (60) ─enable pulse──►  │ owns state
                                                     no pulse ⇒ controller brakes  │
Simulator  ◄──────────── telemetry ───────────────────────────────────────────────┘
Dashboard  ◄── verdicts + /dev/interlock/{status,stats,limits} (resource manager)
```

| Process | Priority | Job |
|---|---|---|
| watchdog | 60 | Watches AI heartbeats and process liveness; sends enable pulses |
| controller | 50 | Owns the robot state; runs the motion loop; brakes when enable stops |
| validator | 40 | Applies the safety rules to proposed moves |
| gateway | 30 | Network edge; forwards bytes; fails closed |

Priorities go from "most important to safety" (highest) to "talks to the outside world"
(lowest).

## Deployment

| Where | What runs | How it gets there |
|---|---|---|
| WSL Ubuntu 24.04 | Build (`qcc`), host tools (Python), QEMU | Installed in [M0](milestones/M0-environment.md) |
| QNX 8.0 VM (`interlock`, 192.168.122.x) | Interlock processes in `/data/interlock` | `scripts/run_milestone1.sh` (scp + ssh) |
