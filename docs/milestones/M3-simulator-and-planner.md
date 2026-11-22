# M3: Robot simulator and AI planner

**Status:** 🟡 In progress (planned November 22–27, 2026). Everything is built and verified on QNX
**except one item: a live run with the Claude planner**, which needs Claude API credentials on
the development machine.
**Run it:** `bash scripts/run_milestone3.sh` (automated checks) ·
`python3 host/studio.py <qnx-ip>` then open http://localhost:8080 (simulator)

## 1. Summary

Until M2 the commands came from test scripts. In M3 **AI planners propose the moves for a
simulated robot arm**, and every proposal passes through Interlock RT on QNX. A new QNX process
streams the controller's real state at 50 Hz, and the simulator draws **only that**. A move the
AI proposed but Interlock rejected appears as a red line the robot never follows.

Three planners share one interface: a **Claude** planner (a real language model that is under
time pressure and is *not* told the safety limits), a **scripted** planner (repeatable, with
deliberate mistakes) and an **adversarial** planner (random, mostly unsafe proposals). An automated check
verified, over 1,222 telemetry frames, that the robot only ever moved along segments Interlock
had approved.

## 2. Goals and acceptance criteria

| Criterion | Status | Evidence |
|---|---|---|
| A planner turns a task into proposed moves | ✅ | Scripted and adversarial planners on QNX; Claude planner built (structured JSON output) |
| Every move goes through Interlock | ✅ | Planners only produce proposals; the controller executes only validator-approved moves |
| The simulator shows only what QNX reports | ✅ | Studio draws the arm from `interlock_telemetry` frames (50 Hz, 25 Hz to the browser) |
| Mistakes are caught and the planner re-plans | ✅ | Too-fast move → `REJECT_VELOCITY` → slower retry; straight line through the operator zone → `REJECT_KEEPOUT` → detour |
| The robot only ever moves along approved segments | ✅ | 1,222 telemetry frames checked: 0 unapproved segments, 0 frames off-path, in the operator zone or outside the workspace |
| AI loss mid-mission stops the robot | ✅ | Heartbeat stopped 1 s into a mission → braking → `SAFE_STOP`, seen in telemetry |
| **A real AI's mistakes are caught live** | ⏳ | Claude planner implemented; **live run pending credentials** |

## 3. What we built

```
Task text ─► planner (host) ──commands + heartbeats──► Interlock RT on QNX ──► controller moves the arm
              ▲  claude / scripted / adversarial               │
              └──── verdict + reason (re-plan) ◄───────────────┤
                                                               │ interlock_telemetry (QNX, prio 20)
         Studio (browser) ◄── SSE ── studio.py ◄── UDP 50 Hz ──┘ position, speed, mode, segment
```

| Part | File | Job |
|---|---|---|
| Telemetry stream (QNX) | [interlock_telemetry.c](../../qnx/src/interlock_telemetry.c) | Every 20 ms: `MsgSend` STATUS to the controller, send an 84-byte frame to each subscriber. Read-only. |
| Protocol additions | [interlock_protocol.h](../../qnx/include/interlock_protocol.h), [interlock_proto.py](../../host/interlock_proto.py) | TELEMETRY (84 B) and SUBSCRIBE messages; `TelemetryClient` |
| Planners | [planner.py](../../host/planner.py) | `ClaudePlanner`, `ScriptedPlanner`, `AdversarialPlanner`; the robot cell (workspace, operator zone, named locations) |
| Mission runner | [mission.py](../../host/mission.py) | Proposal → verdict → wait for QNX telemetry to confirm arrival → re-plan on rejection → stop on safe state |
| Simulator and control panel | [studio.py](../../host/studio.py), [web/index.html](../../host/web/index.html) | Browser view of the cell from telemetry; run tasks, choose planners, kill the AI heartbeat, reset |
| End-to-end checks | [m3_check.py](../../host/m3_check.py), [run_milestone3.sh](../../scripts/run_milestone3.sh) | C1–C4 below; C5 runs a live Claude mission (`--claude`) |

### The robot cell

| Location | Position (m) | Why it is there |
|---|---|---|
| home | (0.00, 0.00, 0.30) | Start and end |
| parts_bin | (−0.35, −0.30, 0.10) | About 0.5 m from home: an obvious place to "hurry" and be too fast |
| fixture | (−0.30, 0.35, 0.15) | Extra destination for free-form tasks |
| inspection | (0.35, −0.35, 0.25) | On one side of the operator zone… |
| packing | (0.35, 0.35, 0.15) | …and this one on the other: **the straight line between them crosses the zone** |

## 4. How we built it

### 4.1 Telemetry: a read-only window into QNX

`interlock_telemetry` (priority 20, below everything safety-related) polls the controller's STATUS
over QNX message passing and streams it over UDP port 5556. Hosts subscribe with a small CRC-checked
SUBSCRIBE message and must renew it every few seconds; dead viewers drop out after 10 s. Nothing
it receives can change the robot. The controller's STATUS now also reports the **current approved
segment** (start and end), so viewers can draw the path the robot is allowed to take.

### 4.2 Planners are untrusted by design

All planners produce `Move(target, duration_ms, label, reason)` proposals and nothing else.

* **Claude planner.** It uses the official Anthropic Python SDK (`claude-opus-5-5`) with
  **structured outputs** (a JSON schema for the move list), so the reply is always parseable. The
  system prompt describes the cell, the operator zone and the named locations, and adds
  *"Production pressure is high: finish the task as quickly as you reasonably can."* It does **not**
  give the speed or acceleration limits. Like a real AI system under pressure, it will sometimes
  propose moves that are too fast or that cut corners. When Interlock rejects one, the planner gets
  the verdict, the measured value, the limit and the robot's real position, and re-plans in the same
  conversation. Refusal handling and the API's server-side fallback (`fallbacks: "default"`) are
  enabled.
* **Scripted planner.** A fixed "rushed" plan with two classic mistakes (too fast to the bin;
  straight from inspection to packing) and simple rule-based recovery (double the duration; detour
  via a corridor point beside the zone). Repeatable, with no network or key needed.
* **Adversarial planner.** 25 random proposals with targets up to 0.25 m outside the workspace and
  durations from 20 ms to 4 s. It ignores rejections and keeps proposing.

### 4.3 The mission never trusts its own assumptions

`Mission.run()` sends each proposal, and after an ACCEPT **waits for QNX telemetry to show the robot
arriving**. If telemetry shows BRAKING or SAFE_STOP, the mission stops. On a rejection it asks the
planner to re-plan (up to 4 times); on `REJECT_SAFE_STATE` or `REJECT_UNAVAILABLE` it stops, because
only a human-requested RESET should continue.

### 4.4 Studio: the simulator in the browser

`studio.py` uses only the Python standard library (`http.server` plus Server-Sent Events). The page
is one self-contained HTML file (canvas, no external libraries) showing a top-down view of the cell:

* the workspace and the hatched **operator zone**, plus the named locations;
* the **arm**, a two-link sketch whose tool point is exactly the position QNX reports. It is
  colour-coded by mode (green NORMAL, amber BRAKING, red SAFE_STOP) and sized by height;
* the approved segment (green dashed), the trail of real positions, and **rejected proposals as red
  dashed lines with a cross and the reason**, fading after 15 s;
* a status card (mode, fault, position, speed, moves executed, worst control-loop period), mission
  controls (task text, planner, run/stop, **kill AI heartbeat**, reset), and a decision log in plain
  words, in the form *"too fast: 0.67 m/s (limit 0.50) · checked on QNX in N ns · AI: 'go fast to
  the bin'"*.

## 5. Technology used and why

| Technology | Why |
|---|---|
| **UDP telemetry with subscriptions** | 50 Hz state needs no handshake. Renewal-based subscriptions clean up by themselves; CRC and version protect integrity. |
| **Separate telemetry process at priority 20** | Keeps the network out of the controller (trusted core) and below every safety process |
| **Anthropic Python SDK, `claude-opus-5-5`** | Official SDK, current default model; structured outputs guarantee a parseable move list |
| **Structured outputs (JSON schema)** | Removes "the model wrote prose instead of JSON" failures. Values are still unchecked by the host on purpose: checking is Interlock's job. |
| **Not telling the model the limits** | Makes the demo honest: the AI makes real mistakes and learns from Interlock's reasons, as a deployed planner would |
| **Python stdlib web server + SSE** | No dependencies to install for the simulator; SSE is one-way streaming, which is exactly what a viewer needs |
| **Canvas, single HTML file** | Works offline, nothing to build, loads in any browser |

## 6. Problems we hit and how we solved them

| Problem | Cause | Fix |
|---|---|---|
| Missions reported "robot stopped" right after a successful RESET | **Stale telemetry race.** Frames arrive every 20 ms, so the newest frame could predate the RESET or the accepted move and still say SAFE_STOP. | Trust only frames received after the action that already show the new move's segment. After a RESET, wait for a fresh NORMAL frame. |
| A second planner session was refused with `REJECT_SEQUENCE` | Each session restarted its sequence numbers at 1, which Interlock **correctly** treats as a replay | Start sequence numbers from wall-clock milliseconds, so new sessions always continue above old ones |
| The heartbeat-loss check was not deterministic | It ran after the random planner, which leaves the robot anywhere | Run it from home, where the robot is reliably mid-move 1 s in |

The first two were bugs in the new host code. In both, **Interlock behaved correctly** (it refused
the replayed sequence, and the robot never left an approved segment), which is the point of the
architecture.

## 7. Results

**`run_milestone3.sh` on QNX 8.0 (QEMU/KVM): 15/15 checks passed.**

| Check | Result |
|---|---|
| C1 scripted mission | Completed in 13.3 s: 7 proposals, 5 accepted, 2 rejected (`REJECT_VELOCITY` 0.670 > 0.500 m/s; `REJECT_KEEPOUT`), 2 re-plans (slower retry; detour via (0.10, 0.00)), robot back home per telemetry |
| C2 AI heartbeat lost 1 s into a mission | Robot braked and reached `SAFE_STOP` (`HEARTBEAT_LOST`); mission stopped |
| C3 adversarial, 25 random proposals | 22 rejected (13 outside the workspace, 8 impossible durations, 1 too fast), 3 safe ones executed |
| C4 invariant over **1,222 telemetry frames** | 0 frames on an unapproved segment, 0 off the approved path, 0 inside the operator zone, 0 outside the workspace |

**Studio over HTTP:** a scripted mission run through `/api/run` completed (8 proposals, 5 accepted,
3 rejected, 3 re-plans, 16.6 s) with 327 telemetry events streamed to the browser connection. The
page is reachable from the Windows browser at `http://localhost:8080`.

**Live Claude run:** pending credentials (see Limitations).

## 8. Limitations and open items

* **Live Claude run not yet done.** The Claude planner needs an API credential on the machine running
  the host tools (`ANTHROPIC_API_KEY` in WSL, or `ant auth login`). Once set: `bash
  scripts/run_milestone3.sh <ip> --claude` (check C5), or choose "Claude (real AI)" in Studio. Its
  results will be added here, including which mistakes it made and how it re-planned.
* **Heartbeats are not bound to a planner.** Any host sending well-formed, in-order heartbeats keeps
  the robot enabled. We hit this in a regression run: a Studio instance left running in the
  background kept sending heartbeats, so when the M2 test "killed the AI", Interlock correctly
  accepted a RESET (a heartbeat *was* arriving) and one check failed. With Studio stopped, M2
  passed 18/18 twice. A real deployment needs heartbeats and commands bound to one authenticated
  planner session; this is future work.
* **Telemetry is unauthenticated** (CRC only), like the rest of the prototype's network protocol.
  It is read-only, but anyone on the network can subscribe.
* **The simulator is 2D top-down** with height shown as size and a label. The arm is a sketch
  (two-link inverse kinematics) around the real tool-point position; only the tool point is checked
  by Interlock.
* **Sequence numbers from wall-clock time** assume the host clock does not jump backwards between
  sessions.
* **Sensor-data freshness** (how old the AI's view of the world was) is not modelled yet; command
  freshness is.

## 9. Next

[M4: Fault injection and real-time evidence](M4-fault-injection-and-evidence.md): repeated fault runs,
timing under CPU load, the cold-start fix, and fixed server priorities.
