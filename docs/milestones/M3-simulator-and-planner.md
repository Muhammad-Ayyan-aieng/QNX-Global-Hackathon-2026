# M3: Robot simulator and AI planner

**Status:** Planned, December 1–5, 2026
*This is a plan. Sections 6–8 will be filled in when the milestone is done.*

## 1. Summary

So far the commands come from a script. In M3 a **real AI planner** proposes moves for a
**simulated robot arm**, and every move passes through Interlock RT on QNX. The simulator
draws only what Interlock's controller reports, so an unapproved command can never appear to
move the robot.

## 2. Goals and acceptance criteria

| Criterion | How we will show it |
|---|---|
| The planner turns a task into proposed moves | Given "move the part to the bin, avoid the operator zone", it sends a sequence of commands |
| Every move goes through Interlock | The simulator has no input other than controller telemetry from QNX |
| AI mistakes are caught live | At least one real planner error (not scripted) is rejected with a reason during a demo run |
| The arm motion matches the controller | The simulated arm position equals the position QNX reports, at 30+ frames per second |
| The planner reacts to rejections | A rejected move leads the planner to re-plan, for example by going around the zone |

## 3. What we plan to build

```
Task text ─► AI planner (host, Python) ──commands + heartbeats──► Interlock RT (QNX)
                ▲                                                        │
                └────────── verdicts + reasons ◄─────────────────────────┤
                                                                         │ telemetry (UDP)
                                         robot simulator (host) ◄────────┘
                                         2D/3D arm, workspace, keep-out zone
```

| Part | Responsibility |
|---|---|
| **AI planner** | Turns a natural-language task into target poses and durations. Sends heartbeats. Reads verdicts and re-plans. |
| **Planner modes** | `llm` (a real language model through an API), `scripted` (repeatable tests), `adversarial` (deliberately unsafe, for demos) |
| **Simulator** | Draws the arm, workspace box, keep-out zone, approved path and rejected attempts as ghost lines |
| **Telemetry stream** | The controller on QNX sends position, velocity and mode at a fixed rate |

## 4. How we plan to build it

1. Define a telemetry message in the [protocol](../protocol.md), with the same rules as
   before: fixed size, CRC, version.
2. Add a telemetry sender to the QNX controller at 50–100 Hz.
3. Build the simulator in Python and draw from telemetry only.
4. Build the planner with a strict output format: the model must return a JSON list of
   targets, which we validate before sending. Rejections are fed back to the model as
   context.
5. Keep the model outside the trusted boundary. Its output is treated exactly like any other
   untrusted input.

## 5. Technology and why

| Technology | Why |
|---|---|
| **Python** for planner and simulator | Fast to build; good plotting and graphics libraries; the host side is not safety-critical by design |
| **A hosted language model** | Natural-language tasks make realistic mistakes, which is the problem Interlock solves. It runs on a laptop with no GPU. |
| **Scripted and adversarial modes** | A live AI is not repeatable, and judges need repeatable evidence. Both modes use the same interface. |
| **Telemetry-only simulator** | Proves the architecture: the robot moves only through QNX |

## 6–8. Problems, results, limitations

*To be filled in during the milestone.*

## 9. Next

[M4](M4-fault-injection-and-evidence.md) attacks the system on purpose and measures it under
load.
