# M4: Fault injection and real-time evidence

**Status:** Planned, November 28 – December 3, 2026
*This is a plan. Sections 6–8 will be filled in when the milestone is done.*

## 1. Summary

M4 turns "it works" into "here is the evidence". A fault-injection runner repeats each fault
scenario many times and records the results. A load test shows that Interlock's timing stays
bounded while the QNX target is busy with other work, because of priority scheduling. That is
the core argument for using a real-time OS.

## 2. Goals and acceptance criteria

| Criterion | How we will show it |
|---|---|
| Every fault scenario from the project plan is automated | One command runs all of them N times and writes a report |
| Detection rate is measured | For example: "heartbeat loss detected in 1000/1000 runs" |
| Detection time is measured | Distribution (min, median, p99, max) of time from fault to safe state |
| Timing holds under CPU load | Control-loop jitter and validation latency with and without a CPU-hog process on QNX |
| The cold-start spike is fixed | First-decision latency before and after memory locking and warm-up (M1 saw 524 µs) |
| Valid commands are not wrongly rejected | False rejection rate on a large set of valid random moves = 0 |

## 3. Fault scenarios

| # | Fault | Expected result |
|---|---|---|
| F1 | Normal operation | Accepted, executed |
| F2 | Excessive velocity | `REJECT_VELOCITY` |
| F3 | Workspace violation | `REJECT_WORKSPACE` |
| F4 | Path through keep-out zone | `REJECT_KEEPOUT` |
| F5 | Excessive acceleration | `REJECT_ACCEL` |
| F6 | Stale or delayed command | `REJECT_STALE` |
| F7 | AI process killed | Heartbeat timeout, then safe state |
| F8 | Network interruption | Heartbeat timeout, then safe state |
| F9 | Malformed or corrupted data | `REJECT_MALFORMED` / `REJECT_CRC` |
| F10 | Validator killed mid-move | Controller brakes, then `REJECT_UNAVAILABLE` |
| F11 | Replay attack | `REJECT_SEQUENCE` |
| F12 | Random fuzzing (random bytes) | Never accepted, never crashes |

## 4. How we plan to build it

1. **Fault runner (host):** a Python tool that runs each scenario N times, talks to the
   planner, gateway and target over SSH, and saves results as CSV and Markdown.
2. **Load generator (QNX):** a small C program that spins at a chosen priority to steal CPU.
   We run it below and above Interlock's priorities and compare.
3. **Jitter measurement:** the controller records the actual period of each 1 ms loop with
   `ClockCycles()` into a histogram, read through `/dev/interlock/stats`.
4. **Cold-start fix:** `mlockall()`, then pre-touch buffers and run warm-up evaluations before
   registering the name, so the first real command is not the first execution.
5. **Optional baseline:** run the same validator code on Linux in WSL as a contrast, clearly
   labelled as a comparison, not a benchmark claim.
6. **Fixed server priorities:** compare QNX's default priority inheritance with
   `_NTO_CHF_FIXED_PRIORITY` channels under load (found in M2: the validator runs at its
   client's priority).
7. **Account for the environment:** M2 measured QNX's clock running 7–9 % apart from the host,
   and a worst 1 ms loop period of 5.67 ms, in QEMU nested inside WSL2. Report environment
   jitter separately from Interlock's own behaviour, and compare with a Raspberry Pi 5 if one
   becomes available.

## 5. Technology and why

| Technology | Why |
|---|---|
| **Priority-based preemptive scheduling** | Lets us show the high-priority safety work is unaffected by low-priority load. This is the reason to use QNX. |
| **`ClockCycles()` histograms** | Cheap, precise, and the measurement code runs on the target itself |
| **Repeat counts and percentiles** | One good run proves little; distributions show worst-case behaviour |
| **`mlockall` + warm-up** | Standard real-time practice to remove page-fault spikes |

## 6–8. Problems, results, limitations

*To be filled in. Results will go in `results/` and be summarised in [Testing](../testing.md).*

## 9. Next

[M5](M5-dashboard.md) shows all of this live in a dashboard.
