# Testing

We test at seven levels. Each level answers a different question.

| Level | Question | Where it runs | Command |
|---|---|---|---|
| 1. Unit tests | Are the rules, freshness estimator and motion maths correct? | Host, plain gcc | `make -C qnx test` |
| 2. Rule scenarios | Does every rule work on real QNX, through the network and message passing? | QNX 8.0 target + host | `bash scripts/run_milestone1.sh` |
| 3. Fail-safe scenarios | Does the robot stay safe when the AI or Interlock itself fails? | QNX 8.0 target + host | `bash scripts/run_milestone2.sh` |
| 4. Planner missions (M3) | With planners driving, does the robot only ever move along approved segments? | QNX 8.0 target + host | `bash scripts/run_milestone3.sh` |
| 5. Fault injection and load (M4) | Does it stay correct and fast at scale and under CPU load? | QNX 8.0 target | `python3 host/m4_load.py <ip>` · `python3 host/m4_faults.py <ip> all` |
| 6. Dashboard (M5) | Does every fault button, the live timing and the evidence view work against the live system? | Studio + QNX target | `python3 host/m5_check.py` (Studio running): 16/16; with `--ollama`: 18/18 |
| 7. Person safety (M7) | Does the robot keep its distance from a person, and stop on its own when one steps in? | QNX 8.0 target + host | `bash scripts/run_milestone7.sh <ip> --trials 20` (Studio stopped): 18/18 |

## 1. Unit tests: 102/102

Files: [`test_rules.c`](../qnx/tests/test_rules.c), [`test_motion.c`](../qnx/tests/test_motion.c).
They compile the **same** pure-C sources that run on QNX (rules, CRC, freshness, motion).

| Area | What is checked |
|---|---|
| Protocol contract | Sizes: command 40 B, control 24 B, reply 32 B, telemetry 104 B (84 B before M7), presence 44 B. CRC-32 check value `0xCBF43926`. |
| Every rule verdict | The 13 scenarios below, a target inside the keep-out zone, v1 messages refused, wrong sizes refused, NULL input |
| Control messages | Heartbeat ACK, heartbeat replay, separate heartbeat/command sequences, RESET, STATUS needs no sequence or freshness |
| Freshness | 300 ms late → STALE (command, reset, heartbeat); 50 ms late → OK; **+9 % and −9 % clock drift** stay under 3 ms after 1 s; a late message under drift is still caught; late messages are not recorded; history expires after 2 s |
| Motion | Ends exactly at the target; peak speed 2d/T; half time = half distance; braking time v/a and distance v²/2a; braking stays on the segment; weak brake never overshoots; busy refusal |
| Geometry | Segment through, beside and inside a box |
| Person safety (M7) | Separation distance S(v) at rest (0.10 m) and at 0.5 m/s (0.275 m); path-near-person test either side of the threshold; moves near or into a person refused (`REJECT_PERSON`); the fixed operator zone still enforced with the area clear; PRESENCE checks (replayed, corrupted, stale, four malformed shapes), zone passed on, area clear acknowledged; a simulated person stepping in mid-move brakes the robot and it stops at least the 0.10 m clearance away; telemetry 104 B and PRESENCE 44 B sizes |

**Result (Nov 29, gcc 13.3, `-Wall -Wextra`, no warnings): 102/102 checks passed** (64 after M2; M3 added the telemetry size; M4 added the warm-up self-test and 13 planner-session checks, for 79; M7 added the person-safety checks).

## 2. Rule scenarios on QNX: 13/13

File: [`host/interlock_client.py`](../host/interlock_client.py). Since M2 the client first starts
heartbeats and sends RESET (the robot is safe by default), and it waits for each accepted move to
finish, because the controller really executes it.

| # | Scenario | Expected |
|---|---|---|
| 1 | Valid move | ACCEPT |
| 2 | 0.4 m in 0.5 s | REJECT_VELOCITY |
| 3 | 0.02 m in 0.1 s | REJECT_ACCEL |
| 4 | Target x = 0.9 m | REJECT_WORKSPACE |
| 5, 6 | Repositioning moves | ACCEPT |
| 7 | Both ends legal, path crosses the zone | REJECT_KEEPOUT |
| 8 | One CRC bit flipped | REJECT_CRC |
| 9 | NaN coordinate with a valid CRC | REJECT_MALFORMED |
| 10 | Exact replay of scenario 6's packet | REJECT_SEQUENCE |
| 11 | Packet 4 bytes short | REJECT_MALFORMED |
| 12 | Duration 0 | REJECT_DURATION |
| 13 | Return home | ACCEPT |

**Result (Nov 21, QNX 8.0 x86_64, QEMU/KVM): 13/13**, on both the M1 and the final M2 builds.
Validation time per decision: 35–1,545 ns on the M2 build.

## 3. Fail-safe scenarios on QNX: 23/23

File: [`host/fault_demo.py`](../host/fault_demo.py). It needs a fresh deploy and SSH access (to
kill and restart the validator).

| ID | Scenario | Checks |
|---|---|---|
| F1 | Safe by default | Move and RESET refused before any heartbeat |
| F2 | Recovery | RESET accepted once heartbeats are fresh |
| F3 | Stale command | Sent 300 ms "ago" → REJECT_STALE |
| F4 | Busy | Second move during the first → REJECT_BUSY |
| F5 | AI silent mid-move | Braking seen, SAFE_STOP reached, braking within timeout + 100 ms, moves and RESET refused while silent, RESET accepted after recovery |
| F6 | Validator killed mid-move | Gateway fails closed, controller log shows VALIDATOR_DOWN → BRAKING → SAFE_STOP, recovery after restart |

**Result (Nov 21): 18/18 checks passed** (twice, before and after adding the resource manager).
**Since M4 (protocol v3): 23/23**, with F7 added: a second program's command, RESET and heartbeats are refused (`REJECT_SESSION`, 0 of 7 heartbeats acknowledged), and the robot stops when the real planner goes silent even though the stranger keeps sending heartbeats.
Key numbers are in [M2 results](milestones/M2-fail-safe-runtime.md#7-results).

## 4. Planner missions on QNX: 15/15

File: [`host/m3_check.py`](../host/m3_check.py). It records **every** telemetry frame during the run
and checks an invariant over all of them.

| ID | Check |
|---|---|
| C1 | Scripted mission completes; `REJECT_VELOCITY` and `REJECT_KEEPOUT` happen; at least 2 re-plans; robot back home per telemetry |
| C2 | Heartbeat stopped 1 s into a mission → mission stops, telemetry shows braking then `SAFE_STOP` |
| C3 | 25 random proposals all judged; at least 15 rejected |
| C4 | For every frame: the segment end is a target Interlock approved; the position lies on that segment; never inside the operator zone; always inside the workspace |
| C5 | (`--ollama` / `--claude`) a live AI mission: the model plans, every proposal is judged on QNX, and C4 also covers what the model did. Done with Ollama `qwen2.5:3b` (17/17, twice); Claude optional. |

**Result (Nov 21): 15/15 checks passed**, C4 over 1,222 frames with 0 violations (and 15/15
again in the regression run, 1,220 frames). Details in
[M3 results](milestones/M3-simulator-and-planner.md#7-results).

**With a live local AI (Nov 23):** `run_milestone3.sh <ip> --ollama` gave 17/17 in two runs. The
model's own mistakes (a location inside the operator zone; 11.5-day durations) were all rejected,
and C4 held over 9,714 and 6,845 frames. A run while another job used all 14 CPU threads failed 5
mission checks because the starved VM kept failing safe (`ENABLE_TIMEOUT`), while C4 still held over
3,809 frames. Full log: [`results/m3_local_ai_run.txt`](../results/m3_local_ai_run.txt).

**Regression after M7 (Nov 29):** unit 102/102, rule scenarios 13/13, fail-safe 23/23, planner missions 15/15, Studio 16/16, person safety 18/18 (20/20 trials, [M7](milestones/M7-person-safety.md)).

**Regression after M4 / protocol v3 (Nov 23):** unit 79/79, rule scenarios 13/13, fail-safe 23/23, planner missions 15/15; all M4 experiments rerun on v3 with the same outcome.

**Regression after M3 (Nov 21):** unit 65/65, rule scenarios 13/13, fail-safe 18/18 (twice),
planner missions 15/15. One earlier M2 run gave 17/18 because a Studio instance left running
kept sending heartbeats. Interlock behaved correctly; the test setup was not isolated. See the
M3 limitations.

## 5. How to read the timing numbers

* `validate_ns` is measured **inside the validator**, around the rule check only. It does not
  include network or message-passing time.
* Detection and braking times come from QNX logs stamped with the system-wide `CLOCK_MONOTONIC`,
  so they can be compared between processes.
* **The environment matters:** QEMU runs inside WSL2, which is itself a VM. We measured QNX's clock
  running 7–9 % apart from the host's, and the 1 ms control loop showing a worst period of
  5.67 ms (37 overruns in 17,479 ticks). These numbers describe the test environment. They are
  not a claim about QNX on real hardware.
* The first decision after a fresh boot was once 524 µs because of first-touch page faults. M4 added
  memory locking and a warm-up; across 10 fresh starts the first decision then took 1.5 µs median
  (2.0 µs without the fix). The 524 µs case did not reappear in either mode.

## 6. Fault injection and load (M4)

Files: [`host/m4_load.py`](../host/m4_load.py), [`host/m4_faults.py`](../host/m4_faults.py); raw
results in [`results/`](../results/). Full tables in
[M4 results](milestones/M4-fault-injection-and-evidence.md#7-results-qnx-80-qemukvm-2-vcpus-nov-23).

| Experiment | Result (Nov 23) |
|---|---|
| CPU hog at priorities 10–65 while the robot works | Loop at priority 50 kept its timing under loads at 10–45; loads above the network stack (21) cut off the AI → safe stop; loads above the controller starved it (by design of that experiment) |
| AI heartbeat loss ×20 | Detected at 201–210 ms (timeout 200 ms); braking 0.0–0.1 ms after detection; 0 failed trials |
| Validator kill ×10 | Detection and braking 7.4–18.8 ms after the kill command; 0 failed trials |
| Fuzzing ×3,000 | 0 unsafe or garbage messages accepted; 0 crashes; 18,957 frames, 0 invariant violations |
| Random safe moves ×100 | 100/100 accepted (0 false rejections) |
| Cold start ×10 | First decision 1.5 µs median with the fix, 2.0 µs without |
