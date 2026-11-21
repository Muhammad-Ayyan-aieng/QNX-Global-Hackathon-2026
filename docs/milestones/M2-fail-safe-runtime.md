# M2: Fail-safe runtime

**Status:** ✅ Done, November 21, 2026
**Run it:** `bash scripts/run_milestone2.sh` from WSL (fresh deploy + fail-safe scenarios + logs)

## 1. Summary

M1 decides whether a move is safe. M2 makes sure **the robot stays safe when something fails**.
Interlock RT now owns the robot's motion on QNX, and the robot is **safe by default**. It
starts stopped, moves only while a watchdog keeps sending an "enable" signal, and brakes along
its approved path the moment that signal stops. On QNX 8.0 in QEMU, losing the AI's heartbeat
was detected in about 200 ms, and braking began in the same millisecond. Killing the
validator process mid-move made the robot brake and stop as well. All 18 fail-safe checks
passed.

## 2. Goals and acceptance criteria

| Criterion | Result on QNX 8.0 |
|---|---|
| A silent AI planner is detected within a fixed timeout | ✅ 202–206 ms after the last heartbeat (timeout 200 ms, checked every 10 ms) |
| A move in progress is stopped safely | ✅ Brakes at 1 m/s² along the approved path. Measured stop from 0.398 m/s: 398.6 ms over 0.0792 m (theory: 0.398 s, 0.0792 m). |
| A crashed or killed validator leads to the safe state, not unchecked motion | ✅ Controller braked within the same ms as the watchdog's detection; gateway answers `REJECT_UNAVAILABLE` |
| A stale command is rejected | ✅ A command sent 300 ms "ago" → `REJECT_STALE` |
| The robot is safe after power-up | ✅ Starts in `SAFE_STOP`; moves and RESET are refused until heartbeats arrive |
| Leaving the safe state needs an explicit reset while healthy | ✅ RESET refused while the AI is silent, accepted after heartbeats resume |
| A new move cannot interrupt a running one | ✅ `REJECT_BUSY` |
| State is readable on QNX without special tools | ✅ `cat /dev/interlock` (resource manager) |

## 3. What we built

```
Host                                QNX 8.0 target
────                                ──────────────────────────────────────────────────────────
planner ──UDP cmd/reset/status──► gateway (30) ─MsgSend─► validator (40) ─MsgSend EXECUTE──► controller (50)
        ──UDP heartbeat 20 Hz───►   (forwards)  ─MsgSend─►   │ checks rules                  owns robot state
                                                             │ pulse HEARTBEAT               1 kHz timer loop
                                                             ▼                               brakes if ENABLE stops
                                    watchdog (60) ◄──────────┘                                    ▲
                                       │ every 10 ms: heartbeat fresh? validator alive (PING)?   │
                                       └────────────── pulse ENABLE (or FAULT) ──────────────────┘
                                    monitor (10): resource manager /dev/interlock ── MsgSend STATUS ─► controller
```

| Process | Priority | New in M2 | Job |
|---|---|---|---|
| [interlock_watchdog](../../qnx/src/interlock_watchdog.c) | 60 | ✅ | Every 10 ms: is the AI heartbeat fresh, and is the validator alive? If yes, send ENABLE; if not, send FAULT once and withhold ENABLE. |
| [interlock_controller](../../qnx/src/interlock_controller.c) | 50 | ✅ | Owns position and speed. Runs the motion model at 1 kHz, executes approved moves, and brakes if ENABLE stops for 30 ms or a FAULT arrives. |
| [interlock_validator](../../qnx/src/interlock_validator.c) | 40 | changed | Gets the real position from the controller, checks rules, asks the controller to execute or reset, forwards heartbeats |
| [interlock_gateway](../../qnx/src/interlock_gateway.c) | 30 | — | Unchanged network edge; still fails closed |
| [interlock_monitor](../../qnx/src/interlock_monitor.c) | 10 | ✅ | Resource manager: `cat /dev/interlock` shows live status |

New pure-C modules, unit-tested on the host like the rules:

| Module | Job |
|---|---|
| [interlock_motion.c](../../qnx/src/interlock_motion.c) | Triangular-profile motion and braking along the approved segment |
| [interlock_freshness.c](../../qnx/src/interlock_freshness.c) | Lateness detection without synchronised clocks, tolerant of clock drift |

## 4. How we built it

### 4.1 Safe by default: the enable signal

The controller moves **only while ENABLE pulses keep arriving**. The watchdog sends one every
10 ms while all is well. If none arrives for 30 ms, the controller brakes on its own. A crashed
watchdog, a starved watchdog and a deliberate fault therefore all end the same way: the robot
stops. As a fast path, the watchdog also sends one FAULT pulse with the reason, so braking
starts immediately rather than 30 ms later.

```
            RESET (only while healthy)
 SAFE_STOP ─────────────────────────────► NORMAL ── move done ──┐
    ▲   ▲                                   │  ▲                 │
    │   └──── fault while idle ─────────────┤  └─────────────────┘
    │                                       │ fault while moving
    └──────── stopped ◄──── BRAKING ◄───────┘   (no ENABLE for 30 ms, or FAULT pulse)
```

The controller starts in `SAFE_STOP` after power-up.

### 4.2 One loop, no locks: timer pulses

`timer_create()` with a `SIGEV_PULSE` event delivers a TICK pulse every 1 ms to the
controller's own channel, and every 10 ms to the watchdog's. Timer ticks, ENABLE/FAULT
pulses and EXECUTE/STATUS/RESET messages all arrive through the **same `MsgReceive()` loop**,
handled one at a time. There are no threads, no locks and no signal handlers. Each tick
measures the real elapsed time with `ClockCycles()` and integrates the motion over it.

### 4.3 Braking that stays on the approved path

Braking decelerates at the configured maximum (1 m/s²) **along the same straight segment** the
validator approved, and is clamped to the segment's end. A braking robot therefore never
enters space that was not checked, including the keep-out zone. Unit tests check the
stopping time (v/a), the stopping distance (v²/2a), and that braking never overshoots.

### 4.4 Liveness without extra plumbing

* **AI alive?** The planner sends a heartbeat datagram every 50 ms. The gateway forwards it
  like any other message, and the validator checks it (CRC, sequence number, freshness) and
  forwards valid ones to the watchdog as a pulse. A forged or replayed heartbeat cannot keep a
  dead planner "alive".
* **Validator alive?** Every 10 ms the watchdog sends the validator a PING pulse. When a QNX
  process dies, its channel is destroyed, so sending to it fails. Detection therefore takes at
  most one 10 ms check, with no polling of process lists.

### 4.5 Freshness without synchronised clocks, and the clock-drift surprise

Each message carries the sender's clock (`sent_us`). Interlock cannot compare clocks it does not
share, but it can compare **deliveries with each other**. `local_now − sent_us` is "clock offset +
delay", so how much *later* a message arrives than the best recent delivery is its lateness.

Our first version assumed the offset is constant. Testing on QNX proved that wrong: **the QNX VM's
clock and the host's clock ran 7–9 % apart**, because QEMU runs inside WSL2, which is itself a
virtual machine. Lateness grew by about 90 ms per second, and after about a second every message
looked stale. We measured it, then redesigned the estimator:

* Fit a **least-squares line** (offset + drift rate) through the on-time messages of the last
  2 s, and measure lateness against that line.
* **Record only on-time messages**, so a late message cannot skew the reference.
* **Let history expire after 2 s**, so the estimator recovers by itself.

On QNX after the fix, on-time heartbeats show ≤ 22 ms of lateness while the fit warms up, then
under 1 ms. A message 300 ms late is still rejected. Unit tests cover +9 % and −9 % drift.

### 4.6 `/dev/interlock`: a resource manager

`interlock_monitor` registers `/dev/interlock` in QNX's pathname space with `resmgr_attach()`.
Each `read()` gets a fresh `STATUS` from the controller (`MsgSend`) and returns text, so `cat`,
`less` and scripts all work. The file is `0444` (read-only), so nothing can change safety
limits through it. It runs at priority 10, so diagnostics never compete with safety work.

### 4.7 Protocol v2

Every message now carries `sent_us`. There are new HEARTBEAT, RESET and STATUS messages
(24 bytes), and every reply includes the controller's mode and last fault. v1 messages are
refused. Details: [Protocol](../protocol.md).

## 5. Technology used and why

| Technology | Why |
|---|---|
| **QNX timers with `SIGEV_PULSE`** | Periodic work arrives as messages in the existing `MsgReceive` loop: deterministic, single-threaded, no signal handlers |
| **Pulses** (`MsgSendPulse`) | Non-blocking fixed-size notifications. The sender can never get stuck, which is essential for heartbeats, enables and faults. |
| **Channel destruction as a death signal** | The kernel destroys a dead process's channel, so a failed pulse to it is a reliable, immediate liveness test |
| **Dead-man / enable pattern** | Standard in machine safety. Losing the signal causes the safe action, which covers faults nobody predicted. |
| **Resource manager** (`resmgr_attach`, `iofunc_*`) | The idiomatic QNX way to expose a service as a file. It needs no client tools on the target. |
| **Priorities 60 > 50 > 40 > 30 > 10** | The process that decides "stop" outranks what it watches; diagnostics come last |
| **Least-squares drift fit** | Measured clock-rate differences of 7–9 % make a fixed offset model fail. A line fit over 2 s handles them with 64 samples and a few microseconds of maths. |

## 6. Problems we hit and how we solved them

| Problem | Cause | Fix |
|---|---|---|
| Heartbeats were rejected as stale about 1 s after start, so the robot braked for no reason | QNX VM clock rate differs from the host's by 7–9 % (nested virtualization) | Drift-tolerant estimator (4.5). Measured, fixed and unit-tested at ±9 %. |
| Resource manager did not compile: `request for member 'offset' in something not a structure` | `RESMGR_OCB_T` defaults to `void` unless defined before the QNX headers | Define `RESMGR_HANDLE_T` / `RESMGR_OCB_T` before including `<sys/dispatch.h>` |
| Logs from different processes could not be compared | Each process logged time since its own start | Log the system-wide `CLOCK_MONOTONIC`. Now the watchdog's detection and the controller's braking line up to 0.1 ms. |
| `pidin` shows the validator at priority 60, not 40 | QNX priority inheritance: a server runs at the priority of the message or pulse it handles; the watchdog's PING pulse is sent at 60 | Expected behaviour; documented. See limitations. |

## 7. Results

**Host unit tests:** 64/64 (rules v2, heartbeat/reset/status, freshness under ±9 % drift, motion
profile, braking time and distance, no overshoot).

**Rule scenarios on QNX** (`run_milestone1.sh`): 13/13, now with every accepted move really executed
by the controller.

**Fail-safe scenarios on QNX** (`run_milestone2.sh`): **18/18 checks passed.**

| Scenario | What happened on QNX 8.0 |
|---|---|
| F1 safe by default | Move → `REJECT_SAFE_STATE`; RESET without heartbeat → `REJECT_SAFE_STATE` |
| F2 recovery | Heartbeats + RESET → `ACCEPT`, mode `NORMAL` |
| F3 stale command | Sent 300 ms "ago" → `REJECT_STALE` (measured 299.8–326.9 ms late, limit 100 ms) |
| F4 busy | Second move during the first → `REJECT_BUSY` |
| F5 AI goes silent mid-move | Watchdog: *"last heartbeat 75 was 202 ms ago"*. Controller, same timestamp ±0.1 ms: *"FAULT HEARTBEAT_LOST while moving at 0.398 m/s → BRAKING"*, then *"STOPPED after braking 398.6 ms over 0.0792 m → SAFE_STOP"*. Moves and RESET refused until heartbeats return. |
| F6 validator killed mid-move | Watchdog and controller log `VALIDATOR_DOWN` at the same millisecond; braked from 0.248 m/s in 248.3 ms over 0.0308 m. Gateway → `REJECT_UNAVAILABLE`. After restart + RESET → `NORMAL`. |

The braking numbers match the physics exactly. From speed *v* at 1 m/s²: time *v*/1 and
distance *v*²/2 (0.398 → 0.398 s and 0.0792 m; 0.248 → 0.248 s and 0.0308 m).

**`cat /dev/interlock` on the target:**

```
Interlock RT status
  mode           : SAFE_STOP
  last fault     : HEARTBEAT_LOST
  position (m)   : 0.000 0.130 0.300
  speed (m/s)    : 0.000
  last ENABLE    : 333 ms ago (timeout 30 ms)
  moves executed : 1
  control loop   : 17479 ticks, period last 1.013 ms, min 0.001 ms, max 5.670 ms, overruns 37
```

**Timing finding:** in QEMU nested inside WSL2, the 1 ms control loop showed a worst period of
5.67 ms and 37 overruns in 17,479 ticks (0.2 %). The guest's timer interrupts are unsteady in
nested virtualization, and the same effect causes the clock drift above. This is a property of
the test environment, not of QNX. We will quantify it in M4 and, if possible, compare it with real
hardware.

## 8. Limitations and open items

* **Priority inheritance:** a QNX server runs at the priority of the client it is serving. The
  validator therefore checks commands at the gateway's priority (30) and pings at the watchdog's
  (60). That is correct QNX behaviour, but it means "command-path priority" is set by the
  gateway. M4 will decide whether to fix server priorities with `_NTO_CHF_FIXED_PRIORITY` and
  measure the difference under load.
* **Freshness detects changes in delay.** A link that is *permanently* slow is caught by the
  heartbeat timeout, not by `REJECT_STALE`.
* **Restarted processes do not reconnect state automatically.** For example, a restarted
  controller starts at the home position. A real system would read encoders; the simulator in
  M3 will report position.
* **Timing in QEMU-in-WSL2 is approximate** (see the timing finding above).
* **Heartbeats travel through the validator.** If it dies, heartbeats stop too. The watchdog
  still reports the root cause (`VALIDATOR_DOWN`) because it checks the validator first.

## 9. Next

[M3: Robot simulator and AI planner](M3-simulator-and-planner.md): a real AI proposes moves for a
simulated arm, and the simulator draws only what the QNX controller reports.
