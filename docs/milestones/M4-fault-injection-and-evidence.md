# M4: Fault injection and real-time evidence

**Status:** 🟡 Part A (evidence) done, November 23, 2026; Part B (planner session binding) next.
Planned November 28 – December 3.
**Run it:** `python3 host/m4_load.py <ip>` (priority/load experiment) ·
`python3 host/m4_faults.py <ip> all` (fault injection, fuzzing, false rejections, cold start).
Raw results: [`results/`](../../results/).

## 1. Summary

M4 turns "it works" into numbers. We built on-target measurement tools and ran Interlock RT under
deliberate stress on QNX 8.0:
- a CPU hog at every priority level;
- 20 AI-heartbeat losses and 10 validator kills mid-move;
- 3,000 hostile or random messages;
- 100 random safe moves;
- repeated cold starts.

**Every safety check passed:** nothing unsafe was ever accepted, the robot never left an approved
path, and every fault ended in a safe stop. The load experiment also shows exactly what QNX's
priority scheduling guarantees, and where a priority configuration would be unsafe.

## 2. Goals and acceptance criteria

| Criterion | Result |
|---|---|
| Every fault scenario automated and repeated | ✅ Heartbeat loss ×20, validator kill ×10, fuzz ×3,000, safe moves ×100, cold start ×10 |
| Detection measured as a distribution | ✅ Heartbeat loss: detected at 201–210 ms (timeout 200 ms); braking 0.0–0.1 ms after detection. Validator kill: 7.4–18.8 ms from the kill command. |
| Timing under CPU load | ✅ 7 priority levels; the control loop at priority 50 kept its timing under loads at 10–45 |
| Cold-start spike addressed | ✅ Memory lock + warm-up: first decision 1.5 µs median (2.0 µs without); see 7.5 |
| No false rejections | ✅ 100/100 random safe moves accepted |
| Random input never accepted or crashes anything | ✅ 0 of 3,000 unsafe or garbage messages accepted; all processes alive |

## 3. What we built

| Tool | Where | Job |
|---|---|---|
| Loop histogram | [interlock_controller.c](../../qnx/src/interlock_controller.c) | Every 1 ms tick's real period goes into an 8-bucket histogram, with sum, min and a 64-bit max |
| `interlock_ctl` | [interlock_ctl.c](../../qnx/src/interlock_ctl.c) (on QNX) | `status` (histogram), `stats` (one machine-readable line), `reset-stats`, `now` (QNX monotonic ms, to timestamp a fault) |
| `interlock_load` | [interlock_load.c](../../qnx/src/interlock_load.c) (on QNX) | N busy threads at SCHED_FIFO priority P for S seconds; ends on its own even when it starves the shell |
| Memory lock + warm-up | `interlock_lock_memory()`, `interlock_warm_up_rules()` | `mlockall` in validator, controller and watchdog; validator runs 2,000 synthetic decisions (self-checked) before registering |
| Load experiment | [m4_load.py](../../host/m4_load.py) | Robot shuttles between two points while the hog runs at each priority |
| Fault experiments | [m4_faults.py](../../host/m4_faults.py) | heartbeat / validator / fuzz / safe / coldstart |

## 4. How we built it

* **Measure on the target, not the host.** Loop timing comes from the controller's own
  `ClockCycles()` histogram. Fault detection times come from QNX log timestamps on the system-wide
  `CLOCK_MONOTONIC`, and the validator kill is timestamped on QNX (`interlock_ctl now; slay …`) in
  the same SSH command.
* **Saturate the VM.** The QEMU target has 2 vCPUs, so the hog uses 2 threads, and anything below its
  priority gets no CPU at all for the 8 s.
* **Fuzz with an oracle.** Structured messages that are unsafe regardless of the robot's position
  (NaN/∞, outside the workspace, inside the operator zone, impossible duration) must never be
  accepted; garbage and bit-flipped packets must never be accepted at all. Legitimately safe random
  moves may be accepted, and the robot really executes them while telemetry is checked.

## 5. Technology used and why

| Technology | Why |
|---|---|
| **QNX `SCHED_FIFO` busy threads** | The harshest possible load: strict priority, no time slicing |
| **`mlockall(MCL_CURRENT \| MCL_FUTURE)`** | Standard real-time practice: no page fault can delay a safety decision |
| **On-target histograms via message passing** | No extra measurement process in the timing path; `interlock_ctl` reads them with the same `MsgSend` contract as everything else |

## 6. Problems we hit and how we solved them

| Problem | Cause | Fix |
|---|---|---|
| Impossible 0.1 ms command round trips under load | **Stale replies:** a reply arriving after its request timed out was taken as the next request's reply | `Link.request()` matches the reply's echoed sequence number and discards stale replies |
| Heartbeat counts were approximate | Counted by polling the last reply | Count inside the heartbeat sender (`sent`, `acked`) |
| Starved loop measured as exactly 4.29 s | The max-period counter was 32-bit ns | Widened to 64 bits |
| A rule scenario got `REJECT_BUSY` | The test waited exactly the move's duration + 0.1 s, but the VM clock runs up to 9 % off the host's | Wait 15 % + 0.2 s. (Interlock was right: the robot was still moving.) |

## 7. Results (QNX 8.0, QEMU/KVM, 2 vCPUs, Nov 23)

### 7.1 CPU load at every priority ([raw](../../results/m4_load.md))

Two busy threads for 8 s at each priority, while the robot shuttled between two points. Reference
priorities: watchdog 60, controller 50, validator 40, gateway 30, **network stack (`io-sock`) 21**,
telemetry 20, sshd 10.

| Load priority | Control loop worst period | Command round trip median / max | Heartbeats acked / sent | Robot afterwards |
|---|---|---|---|---|
| none | 13.0 ms | 0.7 / 1.0 ms | 224 / 224 | NORMAL |
| 10 | 10.5 ms | 1.2 / 1.5 ms | 244 / 244 | NORMAL |
| 25 | 6.6 ms | 1.2 / 190.8 ms (4 timeouts) | 228 / 244 | **SAFE_STOP** (heartbeat lost) |
| 35 | 15.9 ms | 2.0 / 199.2 ms (4 timeouts) | 229 / 244 | **SAFE_STOP** (heartbeat lost) |
| 45 | 10.0 ms | 1.0 / 190.6 ms (4 timeouts) | 228 / 244 | **SAFE_STOP** (heartbeat lost) |
| 55 | **7.81 s** | 1.4 / 207.1 ms (4 timeouts) | 229 / 244 | **SAFE_STOP** |
| 65 | **8.00 s** | 1.2 / 211.6 ms (4 timeouts) | 228 / 244 | **SAFE_STOP** |

What it shows:

1. **Priorities are honoured exactly.** Under loads at 25, 35 and 45, the control loop at priority 50
   kept its timing (worst 6.6–15.9 ms, the same as with no load at all; that is the VM's own jitter).
2. **The weakest link is the network.** The load at 25 already outranks the network stack's receive
   threads (21), so the AI's messages stop arriving. Interlock sees the heartbeat go silent and **stops
   the robot safely**. Losing the AI must, and does, mean a safe stop.
3. **Nothing may outrank the safety processes.** A load above the controller (55) or above everything
   (65) froze the controller for the whole 8 s. In simulation the robot simply froze; on a real robot,
   motion would continue uncontrolled. QNX enforces whatever priorities you configure; it cannot fix a
   wrong configuration. Real deployments therefore budget priorities carefully and keep a hardware
   safe-torque-off as the last line.

### 7.2 AI heartbeat loss, 20 trials at random points mid-move ([raw](../../results/m4_heartbeat.json))

| | min | median | p95 | max |
|---|---|---|---|---|
| Age of the last heartbeat at detection (timeout 200 ms, checked every 10 ms) | 201 ms | 205.5 ms | 210 ms | 210 ms |
| Watchdog detection → controller braking | 0.0 ms | 0.1 ms | 0.1 ms | 0.1 ms |

20/20 detected and braked; 0 failed trials.

### 7.3 Validator killed mid-move, 10 trials ([raw](../../results/m4_validator.json))

| | min | median | p95 | max |
|---|---|---|---|---|
| Kill command → watchdog detection | 7.4 ms | 14.4 ms | 18.8 ms | 18.8 ms |
| Kill command → controller braking | 7.4 ms | 14.4 ms | 18.9 ms | 18.9 ms |

Measured from just *before* `slay` runs, so it includes `slay`'s own start-up; true detection is a
little faster. Detection and braking happened in the same millisecond in all 10 trials.

### 7.4 Fuzzing, 3,000 messages ([raw](../../results/m4_fuzz.json))

| Result | Value |
|---|---|
| Unsafe or garbage messages accepted | **0** |
| Timeouts / crashed processes | 0 / 0 (all 6 alive) |
| Verdicts | 1,677 malformed · 375 CRC · 267 duration · 159 velocity · 117 workspace · 113 accepted (safe random moves) · 102 status · 59 heartbeat · 48 safe-state · 42 sequence · 40 keep-out · 1 acceleration |
| Telemetry frames during the run | 18,957: **0** on an unapproved segment, **0** in the operator zone |

### 7.5 False rejections ([raw](../../results/m4_safe.json))

**100/100** random moves that respect every limit with a 30 % margin were accepted (0 false rejections).

### 7.6 Cold start ([raw](../../results/m4_coldstart.json))

Validator decision time for the first command after a fresh start, 5 starts each:

| | First decision median / max | Second decision median / max |
|---|---|---|
| Without the fix (`-W`) | 2.0 / 2.6 µs | 1.2 / 2.1 µs |
| **With `mlockall` + warm-up** | **1.5 / 1.75 µs** | 1.1 / 1.4 µs |

The fix makes the first decision as fast as the following ones. The 524 µs spike seen once in M1
**did not reappear even without the fix**. It happened on the very first run after the VM booted,
when the program's pages still came from disk, a condition redeploying does not recreate.
Locking memory is the standard protection against exactly that case.

## 8. Limitations and open items

* **All timing is inside QEMU nested in WSL2.** Even with no load, the 1 ms loop shows worst periods
  of 10–13 ms from the virtualization layers. Real hardware (e.g. a Raspberry Pi 5 with the QNX
  starter image) would show what QNX itself achieves.
* **The network stack runs below Interlock's priorities** (21). That is a sensible default (load cuts
  off the AI, which fails safe), but raising `io-sock` priority would keep the AI connected under
  moderate load. It is a deployment choice we document rather than change.
* **Fixed server priorities** (`_NTO_CHF_FIXED_PRIORITY`) were not needed: with priority
  inheritance, the controller kept its timing under every load below it. Not pursued further.
* **Part B is still open:** heartbeats and commands are not yet bound to one planner session.

## 9. Next

**Part B: planner session binding**, then [M5: Dashboard and product polish](M5-dashboard.md).
