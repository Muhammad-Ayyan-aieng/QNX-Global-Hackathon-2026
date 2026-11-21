# M2: Fail-safe runtime

**Status:** Planned, November 24–30, 2026
*This is a plan. Sections 6–8 will be filled in when the milestone is done.*

## 1. Summary

M1 decides whether a move is safe. M2 makes sure the robot **stays safe when something
fails**: the AI stops talking, a command arrives late, Interlock itself crashes, or a move is
already in progress when a fault happens. The robot will be safe by default. Moving needs a
continuous "all clear" from Interlock, and losing that signal makes the robot brake to a stop.

## 2. Goals and acceptance criteria

| Criterion | How we will show it |
|---|---|
| A silent AI planner is detected within a fixed timeout | Kill the planner; the safe state is entered within the heartbeat timeout (target: 200 ms) |
| A stale command is rejected | Delay a command beyond its validity window; get `REJECT_STALE` |
| A crashed or killed validator leads to the safe state, not to unchecked motion | `slay interlock_validator` mid-move; the controller brakes and every new command gets `REJECT_UNAVAILABLE` |
| A move already in progress is stopped safely | Fault injected mid-move; the arm decelerates within its acceleration limit and stops |
| Leaving the safe state requires an explicit reset | After a fault, normal commands stay rejected until a reset command is accepted |
| The system state can be read on QNX without special tools | `cat /dev/interlock/status` shows the mode, last fault and counters |

## 3. What we plan to build

```
                                QNX 8.0 target
Host planner ─UDP─► gateway ─MsgSend─► validator ─MsgSend (approved only)─► controller
   heartbeat ──────► (forwarded) ─────► watchdog                          1 kHz motion loop
                                         │ "enable" pulse every cycle      owns robot state
                                         └──────── MsgSendPulse ─────────► no pulse = BRAKE
                                                                            │
                     /dev/interlock/{status,stats,limits}  ◄── resource manager
```

| New part | Responsibility |
|---|---|
| **interlock_controller** | Owns the robot state: position and velocity. Runs a 1 kHz motion loop driven by a QNX timer. Executes only moves approved by the validator. Brakes to a stop if the enable pulses stop. |
| **interlock_watchdog** | Highest priority. Watches AI heartbeats and validator liveness. Sends the controller an "enable" pulse every cycle while all is well. |
| **Freshness check** | Each command carries the planner's send time. A short clock-sync handshake when the session starts lets Interlock reject commands older than a validity window. |
| **Safe-state machine** | Modes: `NORMAL → FAULT_BRAKING → SAFE_STOP → (reset) → NORMAL`. Rejections and faults are recorded with a reason. |
| **Resource manager `/dev/interlock`** | Read-only status, stats and limits, using QNX's `resmgr` and `iofunc` framework. |

Planned priorities: watchdog 60 > controller 50 > validator 40 > gateway 30.

## 4. How we plan to build it

1. **Controller loop:** `timer_create()` with a `SIGEV_PULSE` event delivers a pulse every
   1 ms to the controller's channel. Each pulse moves the arm one step along a triangular
   velocity profile.
2. **Safe by default (dead-man design):** the controller counts cycles since the last enable
   pulse. If that count goes over N cycles, it switches to braking, slowing down at the
   allowed maximum deceleration until it stops. Nothing needs to *send* a stop for the robot
   to stop. Silence is enough.
3. **Heartbeats:** the planner sends a small heartbeat datagram every 50 ms. The gateway
   forwards it as a pulse (`MsgSendPulse`) to the watchdog.
4. **Liveness of Interlock's own processes:** the watchdog `name_open()`s the validator and
   receives the `_PULSE_CODE_COIDDEATH` or disconnect notification if it dies.
5. **Resource manager:** `resmgr_attach()` at `/dev/interlock`, with read handlers that
   format current state as text. Writes are refused, so limits cannot be changed from
   outside at runtime.
6. **Tests:** extend the host unit tests for the state machine, and add QNX scenarios that
   kill processes on purpose.

## 5. Technology and why

| Technology | Why |
|---|---|
| **QNX timers with `SIGEV_PULSE`** | Periodic wake-ups delivered as messages, so the control loop stays in the same `MsgReceive` loop as everything else. There are no signal handlers. |
| **Pulses (`MsgSendPulse`)** | Non-blocking, fixed-size notifications. Ideal for heartbeats and enable signals, because the sender can never get stuck. |
| **Dead-man / enable-signal pattern** | Standard in machine safety: loss of the signal causes the safe action. It covers faults we did not think of. |
| **Resource manager** | The idiomatic QNX way to expose a service as files. `cat` works on the target with no extra tools, which makes a good demo and a strong case for the QNX-specific technology bonus. |
| **Separate watchdog at top priority** | The process that decides "stop" must not be starved by the processes it watches. |

## 6. Problems and solutions

*To be filled in during the milestone.*

## 7. Results

*To be filled in: detection times for each fault, braking distance, and before/after logs.*

## 8. Limitations

*To be filled in.*

## 9. Next

[M3](M3-simulator-and-planner.md) connects a visual robot simulator and a real AI planner.
