# M5: Dashboard and product polish (built around M4)

**Status:** ✅ Done, November 23, 2026 (planned December 4–9). Studio check: 18/18 on an idle CPU.
**Run it:** `~/interlock-venv/bin/python host/studio.py <qnx-ip>`, open http://localhost:8080 ·
automated check: `python3 host/m5_check.py --ollama` (with Studio running).

## 1. Summary

M5 turns Interlock Studio into the place where the **M4 evidence can be seen and reproduced
live**. Next to the robot cell and the mission controls, the dashboard now has:
- a **Fault injection** tab that injects the M4 faults on the running system, one button each, and
  reports how QNX reacted;
- a live view of the **QNX control loop's timing histogram**;
- an **Evidence** tab with the recorded M4 results.

## 2. Goals and acceptance criteria

| Criterion | Status |
|---|---|
| Robot position, speed and mode live (≥ 10 Hz) | ✅ since M3 (25 Hz from QNX telemetry) |
| Every decision with a plain-language reason | ✅ since M3; `REJECT_SESSION` added |
| Inject the M4 faults from the dashboard and see QNX react | ✅ every fault verified (S4–S7) |
| Live control-loop timing from QNX | ✅ histogram, mean, worst, overruns via `interlock_ctl` every 2 s |
| Recorded M4 evidence in the dashboard | ✅ Evidence tab from `results/` |
| Automated end-to-end check of the dashboard | ✅ `m5_check.py` (S1–S8): 18/18 |

## 3. What we built

| Part | File | Job |
|---|---|---|
| Fault injector | [studio_faults.py](../../host/studio_faults.py) | AI goes silent · kill validator (Reset starts it again) · CPU hog at a chosen QNX priority · stale command · second program · fuzz burst. Each reports QNX's reaction; for stops, the time from fault to BRAKING/SAFE_STOP as seen in telemetry. |
| QNX timing poller | `QnxStats` in the same file | `interlock_ctl stats` over SSH every 2 s → `qnxstats` event → histogram in the browser |
| Evidence loader | `load_evidence()` | Reads `results/m4_*.json`, `m4_load.csv` and (since M7) `m7_person.json` |
| Studio endpoints | [studio.py](../../host/studio.py) | `POST /api/fault`, `GET /api/evidence` |
| Page | [web/index.html](../../host/web/index.html) | Tabs: **Mission · Fault injection · Evidence**; mission and fault status lines (buttons lock while busy); log-scaled histogram; evidence tables |
| Dashboard check | [m5_check.py](../../host/m5_check.py) | Drives Studio over HTTP + SSE like a browser: S1 endpoints · S2 histogram · S3 scripted mission · S4 refused faults · S5 AI silent · S6 validator kill · S7 CPU hog · S8 local-AI mission |

## 4. How we built it

* **Faults act like the real thing.** The dashboard uses the same means as the M4 experiments:
  SSH with QNX's own tools (`slay`, `interlock_load`, `interlock_ctl`) or the normal network
  protocol. Nothing bypasses Interlock.
* **Reaction time shown honestly.** For faults that should stop the robot, the dashboard reports the
  time until telemetry shows BRAKING/SAFE_STOP. That includes the telemetry path, so it is an
  upper bound; the precise QNX-side numbers are in the Evidence tab (from QNX logs).
* **One fault at a time.** A lock prevents overlapping faults; results arrive as events in the same
  log as mission decisions.

## 5. Technology used and why

Unchanged from M3 (standard-library server, SSE, canvas), plus SSH to the target for on-target
tools. No new dependencies.

## 6. Problems we hit and how we solved them

| Problem | Cause | Fix |
|---|---|---|
| A local-AI mission's first move got `REJECT_SESSION` | The model took 72 s to plan on a busy CPU; meanwhile the robot stopped, ending the session | Missions now re-check readiness (and re-open a session) **after** planning |
| "Second program" check failed (its heartbeats were acknowledged) | The test ran while the robot was stopped, when pre-session heartbeats are **correctly** accepted | The check first makes sure the planner owns the robot |
| Noisy "Broken pipe" tracebacks | A browser or client disconnected mid-reply | Ignored quietly in the server |
| *Nov 29:* Reset refused right after Studio started | Studio started with the AI heartbeat off | Studio starts the heartbeat with itself; QNX still powers up in SAFE_STOP and needs Reset |
| *Nov 29:* fault buttons unlocked early, then "another fault is still running" | The page unlocked on the first result, but the CPU hog and the person keep running for seconds | The server sends `fault_done` when a fault has really finished; the page waits for it |
| *Nov 29:* CPU hog reported a 1.4 s worst loop period | It showed the controller's worst period since start-up, including an earlier VM pause | The statistics are reset when the hog starts; the result is the worst period **during** the load (2.7–3.5 ms) |
| *Nov 29:* the Fault tab and the Evidence tables did not fit at 1366×768 | Too many controls; tables could not wrap | Compact layout checked at 1920×1080, 1536×864 and 1366×768 (no page scroll, no sideways scroll); Restart validator removed: Reset starts a killed validator again |

## 7. Results

### Clean run on an idle CPU: **18/18** ([log](../../results/m5_check_run.txt))

| Check | Result |
|---|---|
| S1 endpoints, page with M4 tabs, evidence | ✅ |
| S2 live QNX histogram | ✅ 4,453 periods, mean 1.003 ms, worst 3.8 ms |
| S3 scripted mission through Studio | ✅ completed: 7 proposals, 5 accepted, 2 rejected, 2 re-plans, 15.7 s |
| S4 planner owns the robot; stale command; second program; fuzz | ✅ `REJECT_STALE` (300 ms late); second program's command and RESET → `REJECT_SESSION`, **0/21** heartbeats acknowledged; 300 fuzzed packets → **0 accepted** |
| S5 AI goes silent | ✅ SAFE_STOP (`HEARTBEAT_LOST`) 208 ms after the fault (200 ms timeout + telemetry); Reset recovers |
| S6 validator killed | ✅ SAFE_STOP (`VALIDATOR_DOWN`); commands fail closed; restart + Reset recovers |
| S7 CPU hog at priority 45 | ✅ AI cut off → SAFE_STOP; worst loop period stayed 3.8 ms (the controller at 50 was not affected); recovers |
| S8 live local-AI mission (Ollama `qwen2.5:3b`, protocol v3) | ✅ 5 plans, 8 proposals, every one judged on QNX |

**What the local AI did in S8:** under "finish as quickly as you reasonably can", it kept proposing to
reach the parts bin and the fixture in **1 s**, about twice the speed limit, plus one move with a
**0 ms** duration. It did not learn from Interlock's reasons across 4 re-plans. Interlock rejected all 5
unsafe proposals (4 × `REJECT_VELOCITY`, 1 × `REJECT_DURATION`) and executed only its 3 safe moves;
the mission gave up after 135.6 s. **The robot never moved unsafely.**

### First run, under heavy CPU load (another job using all 14 CPU threads): 14/17

| Check | Result |
|---|---|
| S1 endpoints, page with M4 tabs, evidence from `results/` | ✅ |
| S2 live QNX histogram | ✅, but it showed the load: mean period 2.5 ms, worst 53 ms |
| S4 stale command | ✅ `REJECT_STALE` (309 ms late, limit 100 ms) |
| S4 fuzz 300 packets | ✅ 0 accepted (132 malformed, 101 wrong session, 67 CRC) |
| S5 AI goes silent | ✅ safe stop (`HEARTBEAT_LOST`), 23 ms after the fault as seen in telemetry |
| S6 validator killed | ✅ safe stop (`VALIDATOR_DOWN`); commands fail closed (`REJECT_UNAVAILABLE`); recovered after restart + Reset |
| S7 CPU hog at priority 45 | ✅ robot stopped safely (AI cut off); recovered |
| S3 scripted mission | ❌ robot stopped itself mid-mission (starved loop → `ENABLE_TIMEOUT`) |
| S4 second program | ❌ test bug (fixed, see 6) |
| S5 Reset recovers | ❌ under load |
| S8 local AI | ⚠ plan produced, but the robot had stopped during the 72 s of planning (fixed, see 6) |

Under load, every failure was the robot **stopping itself**, the designed fail-safe reaction to a
starved control loop. The two genuine bugs it exposed were fixed before the clean run.

## 8. Limitations and open items

* The fault buttons act on the real target (they really kill processes); Studio is meant for a
  development machine, and binds to localhost only.
* The histogram poll uses SSH; while a CPU hog starves `sshd`, polls are skipped.
* Running the local AI model on the same laptop as the QNX VM can starve the VM (the robot then
  stops itself). `INTERLOCK_OLLAMA_THREADS=4` caps the model's CPU threads; with it, the demo's local-AI
  mission ran normally (5 safe moves accepted, 5 unsafe rejected).

## 9. Next

[M6: Submission](M6-submission.md): public repo, demo video (the Faults tab is made for it),
Devpost text, codelab.
