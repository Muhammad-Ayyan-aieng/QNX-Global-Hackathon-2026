# M7: Person safety (speed and separation monitoring)

**Status:** ✅ Done, November 29, 2026 (first run November 26). Added after M5; no change to the
M6 submission plan.
**Run it:** `bash scripts/run_milestone7.sh <qnx-ip> --trials 20` (fresh deploy, then the checks;
stop Interlock Studio first). In Studio: **Fault injection → Person walks in**.
Raw results: [`results/m7_run.txt`](../../results/m7_run.txt) (check log),
[`results/m7_person.json`](../../results/m7_person.json) (per-trial data),
[`results/m7_controller_log.txt`](../../results/m7_controller_log.txt) (QNX controller log).

## 1. Summary

Until M7, Interlock RT kept the robot out of a **fixed** operator zone. Real cells have people who
move. M7 adds a simulated **person sensor**, modelled on a safety laser scanner, and applies the
idea of speed and separation monitoring from ISO/TS 15066. The robot must never head towards a
person who is closer to its path than the distance it needs to stop.

The check runs in two places on QNX:
- **Before a move**, the validator refuses any path that would pass within the separation distance
  of a person, judged at the move's own peak speed (`REJECT_PERSON`).
- **During a move**, the controller checks the remaining path on **every 1 ms tick**. If a person
  steps in, the controller brakes on its own (`PERSON_IN_PATH`). No planner, validator or host has
  to ask for it.

Over 20 trials, a person stepped in front of a full-speed move. Every time, QNX started braking
**0.2–1.1 ms** after it received the sensor report. The robot stopped **0.176–0.181 m** from the
person, never closer than the required 0.10 m clearance in any of 500 telemetry frames.

## 2. Goals and acceptance criteria

| Criterion | Result |
|---|---|
| A sensor report reaches QNX through the same validated path as every other message | ✅ PRESENCE message: CRC, its own sequence and freshness checks, shape checks (P1, P2) |
| Bad sensor reports are refused | ✅ Replayed `REJECT_SEQUENCE`, corrupted `REJECT_CRC`, 300 ms late `REJECT_STALE`, empty footprint `REJECT_MALFORMED` (P2) |
| Moves are judged against the person at their own speed | ✅ The same path is refused fast (needs 0.267 m) and accepted slowly (needs 0.194 m) (P3, P4) |
| No false stops | ✅ A slow move past a standing person runs to the end, robot still NORMAL (P4) |
| The controller stops the robot on its own when a person steps in | ✅ 20/20 trials, braking 0.2–1.1 ms after the report on QNX (P5) |
| The robot keeps the clearance in every telemetry frame | ✅ Closest 0.176 m over 500 frames; required 0.10 m (P5) |
| Recovery is deliberate | ✅ RESET works; moves near the person stay refused; the same move is accepted once the person leaves (P6) |
| The sensor can only add protection | ✅ With the area reported clear, the fixed operator zone is still enforced (P7) |
| Visible on the target | ✅ `cat /dev/interlock` shows the person and the separation distance (P8) |
| Earlier milestones unaffected | ✅ Regression on the M7 build: unit 102/102, M1 13/13, M2 23/23, M3 15/15, Studio 16/16 |

## 3. What we built

| Part | File | Job |
|---|---|---|
| Separation rule | [interlock_rules.c](../../qnx/src/interlock_rules.c) | `interlock_separation_m()` computes S(v); `interlock_path_near_person()` tests a path against the person's footprint grown by S; rule 11b `REJECT_PERSON` |
| Validator | [interlock_validator.c](../../qnx/src/interlock_validator.c) | Checks PRESENCE messages (CRC, sequence, freshness, shape) and forwards them to the controller with `MsgSend` |
| Controller | [interlock_controller.c](../../qnx/src/interlock_controller.c) | Owns the person zone like it owns the position; `person_in_path()` on every 1 ms tick; fault `PERSON_IN_PATH` → braking along the approved path |
| Telemetry and resource manager | [interlock_telemetry.c](../../qnx/src/interlock_telemetry.c), [interlock_monitor.c](../../qnx/src/interlock_monitor.c) | Telemetry carries the person zone and S (84 → 104 bytes); `/dev/interlock` shows them |
| Protocol | [protocol.md](../protocol.md), [interlock_protocol.h](../../qnx/include/interlock_protocol.h) | PRESENCE message (type 7, 44 bytes), verdicts `REJECT_PERSON` and `PRESENCE_ACK`, fault `PERSON_IN_PATH` |
| Host sensor | [interlock_proto.py](../../host/interlock_proto.py) | `PresenceSensor`: reports every 50 ms, or on demand |
| Studio | [studio.py](../../host/studio.py), [studio_faults.py](../../host/studio_faults.py), [web/index.html](../../host/web/index.html) | The person drawn with the distance QNX keeps; **Person walks in**, **Person leaves**, **Place by click** |
| Checks | [m7_check.py](../../host/m7_check.py), [test_rules.c](../../qnx/tests/test_rules.c) | P1–P8 on the target; unit tests for S(v) and the path test |

## 4. How we built it

### The separation distance

```
S(v) = v · T_r  +  v² / (2·a)  +  C
       travel      braking       fixed clearance
       before      distance      (C = 0.10 m)
       reacting    (a = 1.0 m/s²)
       (T_r = 0.10 s)
```

At the 0.5 m/s speed limit, S = 0.275 m; for a standing robot, S = 0.10 m. T_r covers the sensor
period (50 ms), the network and one control tick. The full rule, its geometry and its honest gaps
are in [safety_rules.md](../safety_rules.md#speed-and-separation-rule-11b-and-the-controller-check-m7).

### Two checks, two speeds

* The **validator** tests the whole path at the move's **peak** speed (2d/T). If a move is
  accepted, the person was already outside S at the fastest point, so the controller's in-motion
  check never fires for a person who stands still. This is why there are no false stops.
* The **controller** tests the **remaining** path at the **current** speed on every tick. When a
  person appears within S of where the robot is going, braking starts on that tick. Braking covers
  v²/2a, which is less than S − C, so the robot stops at least C from the person.

### Why the sensor has no planner session

A safety scanner in a real cell is wired to the safety controller, not to the AI. Here the sensor
is a separate sender with its own sequence numbers and freshness reference, and it needs no
planner session. **It can only add protection:**
- the fixed operator zone is enforced whatever it reports;
- if it falls silent, the controller keeps the last validated position, so a person never
  silently disappears.

## 5. Technology used and why

* **QNX message passing** (`MsgSend` validator → controller) for the person zone, as for every
  other message: the controller stays the single owner of what the robot is doing.
* **The existing 1 ms timer-pulse loop** in the controller: the person check is one more test per
  tick, so the reaction time is bounded by the loop, not by the planner or the network.
* **The same rule code** in the validator, the controller and the host unit tests (plain gcc), so
  the geometry is tested without QNX.

## 6. Problems we hit and how we solved them

* **Studio's sensor overwrote the test's reports.** Studio's simulated sensor reports "area clear"
  20 times a second. The check script and the runner now say to stop Studio first.
* **An early 3-trial run (November 26) recorded one trial without a stop**, and the robot stayed
  0.75 m from the person. We did not keep the log of that run, so we cannot say for certain why.
  The final runs on the current build (two runs of 20 trials each, November 29) stopped in every
  trial; we report the second one here.
* **"Braking from 0.00 m/s" in Studio.** When the person arrived between two moves, QNX held the
  robot before the next move could start. Studio now reports exactly that.

## 7. Results

Measured on QNX 8.0 (x86_64, QEMU/KVM inside WSL2), November 29, 2026.

**M7 checks** (`m7_check.py --trials 20`): **18/18 passed** ([log](../../results/m7_run.txt)).

**A person steps in front of a full-speed move, 20 trials:**

| | min | median | max |
|---|---|---|---|
| Report received → braking starts, on QNX (controller log) | 0.2 ms | 0.8 ms | 1.1 ms |
| Report sent → braking seen in telemetry, on the host (includes the 20 ms telemetry period) | 8.6 ms | 16.2 ms | 19.9 ms |
| Speed when braking started (controller log) | 0.482 m/s | | 0.486 m/s |
| Braking time / distance (controller log) | 481.2 ms / 0.1163 m | | 484.9 ms / 0.1181 m |
| Distance from the person when stopped | 0.176 m | 0.178 m | 0.181 m |

Braking matches the model: from 0.484 m/s at 1.0 m/s², v/a = 0.484 s and v²/2a = 0.117 m.
In all 500 telemetry frames after the person appeared, the robot kept at least the 0.10 m
clearance (closest 0.176 m).

**Regression on the M7 build:** unit tests 102/102, M1 rule scenarios 13/13, M2 fail-safe 23/23,
M3 planner missions 15/15, Studio check 16/16.

## 8. Limitations and open items

* **One person, as a box from a simulated sensor.** No real scanner, no tracking of several people.
* **The person's own speed and sensor uncertainty are not in S.** ISO/TS 15066 adds the person's
  approach speed (S_h) and measurement uncertainty; a real deployment would add both.
* **A person who appears suddenly closer than S gets less clearance**, as with any real machine.
  The reaction allowance T_r in S is there to cover the normal case.
* **Not authenticated.** Like the planner session, the sensor's sequence numbers stop accidents
  and replays, not a determined attacker.
* **Timing is from a virtual machine.** See [testing](../testing.md#5-how-to-read-the-timing-numbers).

## 9. Next

M6: the submission. The person scenario is part of the demo video and the Devpost text.
