# Testing

We test at three levels. Each level answers a different question.

| Level | Question | Where it runs | Command |
|---|---|---|---|
| 1. Unit tests | Are the rules correct? | Host, plain gcc | `make -C qnx test` |
| 2. End-to-end scenarios | Does it work on real QNX, through the network and message passing? | QNX 8.0 target + host client | `bash scripts/run_milestone1.sh` |
| 3. Fault injection and load (M4) | Does it stay correct and fast when things go wrong or the CPU is busy? | QNX 8.0 target | Planned |

## 1. Unit tests

File: [`qnx/tests/test_rules.c`](../qnx/tests/test_rules.c). It compiles the **same**
`interlock_rules.c` and `interlock_crc32.c` that run on QNX.

| What is checked | Examples |
|---|---|
| Protocol contract | Command is exactly 32 bytes, reply exactly 28 |
| CRC-32 known answer | `"123456789"` → `0xCBF43926` (the standard check value; equals `zlib.crc32`) |
| Every verdict | All 13 scenarios below, plus a target *inside* the keep-out zone |
| State handling | Position updates on ACCEPT and stays the same on REJECT |
| Robustness | NULL or empty input does not crash |
| Geometry | Segment through a box, beside a box, a point inside a box |

**Result (Nov 21, gcc 13.3, WSL):** `23/23 checks passed`, with no compiler warnings
(`-Wall -Wextra`).

## 2. End-to-end scenarios on QNX

File: [`host/interlock_client.py`](../host/interlock_client.py). The scenarios run in a fixed
order because the robot position carries over from one to the next.

| # | Scenario | Expected | Tests rule |
|---|---|---|---|
| 1 | Valid move | ACCEPT | All checks pass |
| 2 | 0.4 m in 0.5 s | REJECT_VELOCITY | Derived velocity |
| 3 | 0.02 m in 0.1 s | REJECT_ACCEL | Derived acceleration (velocity is fine) |
| 4 | Target x = 0.9 m | REJECT_WORKSPACE | Workspace |
| 5 | Reposition | ACCEPT | Sets up scenario 7 |
| 6 | Reposition | ACCEPT | Sets up scenario 7 |
| 7 | Both ends legal, path crosses the zone | REJECT_KEEPOUT | Path check |
| 8 | One CRC bit flipped | REJECT_CRC | Integrity |
| 9 | NaN coordinate with a valid CRC | REJECT_MALFORMED | Value check after CRC |
| 10 | Old sequence number 6 replayed | REJECT_SEQUENCE | Replay protection |
| 11 | Packet 4 bytes short | REJECT_MALFORMED | Size check |
| 12 | Duration 0 | REJECT_DURATION | Duration bounds |
| 13 | Return home | ACCEPT | Path avoids the zone |

The client also checks the **reply's** magic and CRC, so a corrupted reply counts as a failure,
not a pass.

**Result (Nov 21, QNX 8.0 x86_64, QEMU/KVM, 2 vCPUs):** `13/13 scenarios behaved as expected`.
Validation time per decision: 75–2,272 ns; average 973 ns over the first 10. Full table in
[M1 results](milestones/M1-safety-core.md#7-results).

## 3. How to read the timing numbers

* `validate_ns` is measured **inside the validator**, around `interlock_evaluate()` only. It
  does not include network or message-passing time.
* The numbers come from QEMU with KVM. They show the cost of the logic and are repeatable, but
  they are not a hard real-time guarantee.
* The first decision after a fresh boot was once 524 µs because of first-touch page faults.
  M4 will remove that and measure before and after.

## Planned (M4)

* Repeated fault runs with detection rates and time distributions (min, median, p99, max).
* Control-loop jitter with and without CPU load on QNX.
* Random fuzzing: no random input may ever be accepted or crash a process.
* A false-rejection check on a large set of random valid moves.

Results will be saved in `results/` and summarised here.
