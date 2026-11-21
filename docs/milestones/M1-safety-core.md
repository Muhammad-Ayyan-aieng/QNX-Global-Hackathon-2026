# M1: Safety core on QNX 8.0

**Status:** ✅ Done, November 21, 2026 (commit `f747dbf`)
**Run it:** `bash scripts/run_milestone1.sh` from WSL

## 1. Summary

We built the heart of Interlock RT: two QNX processes that receive a proposed robot movement
from the host, check it against nine safety checks, and answer **ACCEPT** or
**REJECT, with a reason**. On the QNX 8.0 target in QEMU, all 13 scripted scenarios gave the
expected decision. Each decision took about 1 µs on average, measured on QNX with
`ClockCycles()`.

## 2. Goals and acceptance criteria

| Criterion | Result |
|---|---|
| A real QNX 8.0 program receives commands from the host | ✅ `interlock_gateway` on UDP port 5555 |
| The safety decision runs in a separate trusted process | ✅ `interlock_validator`, reached only through QNX message passing |
| Valid moves are accepted, and unsafe or invalid ones are rejected with a reason | ✅ 13/13 scenarios |
| Validation time is measured on the target | ✅ `ClockCycles()`, reported in every reply |
| The same rule code is unit-tested on the host | ✅ 23/23 checks with plain gcc |
| One command reproduces the whole run | ✅ `scripts/run_milestone1.sh` |

## 3. What we built

```
Host (WSL / Linux)                    QNX 8.0 target (QEMU)
------------------                    -----------------------------------------------
interlock_client.py ──UDP :5555──►   interlock_gateway     SCHED_FIFO prio 30
  13 scripted scenarios                untrusted network edge, does NOT parse data
                                          │ MsgSend()  (QNX native message passing)
                                          ▼
                                       interlock_validator   SCHED_FIFO prio 40
                                         trusted core, never touches the network
                                         tracks robot position, applies the rules,
                                         times itself with ClockCycles()
                                          │ MsgReply()  verdict + reason + timing
                    ◄──UDP────────     (gateway forwards the reply)
```

| Component | File | Role |
|---|---|---|
| Wire protocol | [interlock_protocol.h](../../qnx/include/interlock_protocol.h) | 32-byte command, 28-byte reply, verdict codes |
| Safety rules | [interlock_rules.c](../../qnx/src/interlock_rules.c) | Plain C with no OS calls; runs on QNX and on the host |
| CRC-32 | [interlock_crc32.c](../../qnx/src/interlock_crc32.c) | Detects corrupted packets; same result as Python `zlib.crc32` |
| IPC contract | [interlock_ipc.h](../../qnx/include/interlock_ipc.h) | QNX message type and layout between gateway and validator |
| Validator | [interlock_validator.c](../../qnx/src/interlock_validator.c) | QNX server process: `name_attach`, `MsgReceive`, `MsgReply` |
| Gateway | [interlock_gateway.c](../../qnx/src/interlock_gateway.c) | QNX client process: UDP in, `MsgSend` to validator, UDP out |
| Unit tests | [test_rules.c](../../qnx/tests/test_rules.c) | 23 checks on the rules, CRC and geometry |
| Host client | [interlock_client.py](../../host/interlock_client.py) | Sends 13 scenarios, checks every reply |
| Build | [Makefile](../../qnx/Makefile) | `qcc -Vgcc_ntox86_64` for QNX, `gcc` for host tests |
| Automation | [run_milestone1.sh](../../scripts/run_milestone1.sh), [qnx_status.sh](../../scripts/qnx_status.sh) | Build, deploy, start, test, inspect |

## 4. How we built it

### 4.1 The protocol first

We fixed the message format before writing any logic, because both the C and the Python sides
depend on it. Commands are small, fixed-size, little-endian binary records with a magic
number (`ILCK`), a version, a sequence number and a CRC-32. Full spec: [Protocol](../protocol.md).

The AI planner sends only **where** to go (`target_m`) and **how long** to take
(`duration_ms`). It does not send a velocity or an acceleration. Interlock works those out
itself (see 4.3).

### 4.2 Rules as a pure function

All the safety logic sits in one function:

```c
interlock_decision_t interlock_evaluate(const interlock_limits_t *lim,
                                        interlock_state_t *st,
                                        const uint8_t *buf, size_t len);
```

It takes raw bytes and returns a decision. It makes no OS calls, so the **exact same file**
compiles with `gcc` for host unit tests and with `qcc` for QNX. Rules run in a fixed order,
and the first violation wins. Full details: [Safety rules](../safety_rules.md).

### 4.3 Deriving motion instead of trusting it

For a move of distance `d` in time `T` using a smooth accelerate-then-decelerate profile
(triangular velocity profile):

```
peak velocity      v = 2d / T
peak acceleration  a = 4d / T²
```

Interlock computes `d` from **its own record** of where the robot is, not from anything the
AI says. A buggy or hostile planner therefore cannot get a fast move approved by claiming it
is slow.

### 4.4 The path, not just the destination

A move can start and end in legal places but cut through a forbidden zone, such as the space
where an operator stands. We check the whole straight-line path against the keep-out box with
the **slab method**, a standard line-segment versus box intersection test (scenario 7).

### 4.5 Two QNX processes and native message passing

* **`interlock_validator`** registers a name with `name_attach("interlock_validator")`. It
  appears as `/dev/name/local/interlock_validator`. It then loops on `MsgReceive()`. It
  handles the `_IO_CONNECT` message that `name_open()` sends, disconnect pulses, and our
  private message type `_IO_MAX + 1`.
* **`interlock_gateway`** opens a UDP socket, finds the validator with `name_open()`, and
  forwards each datagram **unparsed** with `MsgSend()`. `MsgSend` blocks until the validator
  answers with `MsgReply()`, so there are no queues and no polling.
* **Fail closed:** if `name_open` or `MsgSend` fails, the gateway answers
  `REJECT_UNAVAILABLE` and tries to reconnect on the next packet. Nothing is ever approved
  without the validator.
* **Priorities:** validator `SCHED_FIFO` 40, gateway `SCHED_FIFO` 30, set with
  `pthread_setschedparam`. In QNX, a server thread handling a message runs at its **client's**
  priority (priority inheritance across `MsgSend`). This prevents a low-priority request from
  blocking a high-priority one.
* **Timing:** the validator reads `ClockCycles()` before and after `interlock_evaluate()` and
  converts to nanoseconds with `SYSPAGE_ENTRY(qtime)->cycles_per_sec`. The result goes back in
  every reply.

### 4.6 Build, deploy, run

`run_milestone1.sh` does everything in order:

1. Build with `qcc` for QNX x86_64.
2. Stop the old processes on the target and delete the old binaries.
3. Copy the new binaries to `/data/interlock` with `scp`.
4. Start the validator, then the gateway, and show them in `pidin`.
5. Run the 13 scenarios from the host.
6. Print both logs from the target.

## 5. Technology used and why

| Technology | Why |
|---|---|
| **C (C11 / gnu11)** | QNX's native language and APIs; predictable memory use with no garbage collector; the same code runs on host and target. |
| **QNX native message passing** (`MsgSend`/`MsgReceive`/`MsgReply`) | The core QNX microkernel feature: synchronous, copy-based, priority-aware. It is the natural way for isolated processes to talk on QNX. |
| **`name_attach` / `name_open`** | Lets the gateway find the validator by name without hard-coding process IDs. It also gives us automatic disconnect notification. |
| **Separate processes** | Each process has its own memory, so a bug in the network-facing code cannot corrupt the safety logic. This is the microkernel's main selling point. |
| **`SCHED_FIFO` priorities** | Deterministic scheduling: the higher-priority thread always runs first, with no time-slicing between equal levels. |
| **`ClockCycles()`** | QNX's high-resolution cycle counter. It is cheap enough to call around every decision. |
| **UDP** | One datagram is one command. A late command is useless, so we would rather drop it than wait for TCP to resend it. |
| **CRC-32** | Detects corrupted data cheaply. It is **not** security; authentication is out of scope for the prototype. |
| **Python 3 (host client)** | Fast to write; `struct` and `zlib` match our C structs and CRC exactly. |
| **Makefile + `qcc`** | QNX's standard compiler driver. A plain Makefile is easy for judges to read and run. |

Deeper reasoning and the alternatives we rejected: [Design decisions](../decisions.md).

## 6. Problems we hit and how we solved them

| Problem | Fix |
|---|---|
| GCC warned about taking the address of a field in a packed struct, which can be misaligned | Copy the target coordinates into an aligned local array before using them |
| Compiler warning when comparing a signed `msglen` with an unsigned size | Convert to `size_t` after checking it is not negative |
| `scp` could not overwrite the binaries on QNX | QNX's `sftp-server` will not replace an existing executable in place. Stop the processes and `rm` the old files first, then copy. |
| The SSH command that started the programs never returned | Background programs kept the SSH channel open. We wrap that one call in `timeout 6`; the programs keep running on QNX. |
| The validator seemed missing from `pidin` | Our `pidin -F` format filter hid it. Plain `pidin` shows it in `RECEIVE` state, waiting for messages, which is correct. |

## 7. Results

**Host unit tests** (`make test`, gcc 13.3 in WSL): **23/23 checks passed.**

**On QNX 8.0** (x86_64, QEMU with KVM, 2 vCPUs), full run of `run_milestone1.sh`:

```
 pid      tid name                    prio STATE    Blocked
 1142804   1 ./interlock_validator     40f RECEIVE  1         ← waiting on its channel
 1155093   1 ./interlock_gateway       30f REPLY    172045    ← waiting in io-sock (network)
```

| # | Scenario | Verdict | Measured / limit | Time on QNX |
|---|---|---|---|---|
| 1 | Valid move | ACCEPT | 0.283 / 0.5 m/s | 2,272 ns |
| 2 | Too fast: 0.4 m in 0.5 s | REJECT_VELOCITY | 1.600 / 0.5 m/s | 818 ns |
| 3 | Too abrupt: 0.02 m in 0.1 s | REJECT_ACCEL | 8.000 / 1.0 m/s² | 1,448 ns |
| 4 | Outside workspace | REJECT_WORKSPACE | 0.4 m outside | 703 ns |
| 5 | Reposition | ACCEPT | 0.400 / 0.5 m/s | 617 ns |
| 6 | Reposition | ACCEPT | 0.333 / 0.5 m/s | 961 ns |
| 7 | Path crosses operator zone | REJECT_KEEPOUT | n/a | 1,066 ns |
| 8 | Corrupted in transit | REJECT_CRC | n/a | 567 ns |
| 9 | NaN coordinate | REJECT_MALFORMED | n/a | 621 ns |
| 10 | Replay of sequence 6 | REJECT_SEQUENCE | got 6, needed ≥ 8 | 663 ns |
| 11 | Truncated packet | REJECT_MALFORMED | 28 / 32 bytes | 75 ns |
| 12 | Zero duration | REJECT_DURATION | 0 / min 50 ms | 796 ns |
| 13 | Return home | ACCEPT | 0.369 / 0.5 m/s | 1,029 ns |

**13/13 as expected.** Validator statistics after 10 decisions: average **973 ns**, maximum
**2,272 ns**.

**Cold start:** in the very first run on a freshly booted target, decision 1 took
**524,347 ns** (about 0.5 ms), while later ones took 0.05–4.5 µs. This is a first-touch cost:
code and memory pages load on first use. Real-time systems avoid it by locking memory and
warming up before going live. We will fix and measure it in [M4](M4-fault-injection-and-evidence.md).

## 8. Limitations and open items

* **The validator assumes every accepted move happens.** There is no controller process yet
  reporting the real robot state. That comes in M2.
* **No freshness or heartbeat yet.** Commands carry no timestamp that Interlock checks
  against its own clock, and nothing notices if the AI goes silent. Both come in M2.
* **The sequence number resets only when the validator restarts.** A new planner session
  needs a session handshake; planned for M2/M3.
* **CRC is not authentication.** Anyone on the network could send valid commands. Signed
  messages are out of scope for the prototype and are documented as future work.
* **Single-threaded validator.** That is fine at our message rate; worth revisiting if
  telemetry shares the channel.
* **The timing is QEMU timing.** It is observed and repeatable, but it is not a hard
  real-time guarantee.

## 9. Next

[M2: Fail-safe runtime](M2-fail-safe-runtime.md) adds what happens **when things break**: a
heartbeat watchdog, a controller that owns the robot state and brakes to a safe stop, command
freshness, and a fail-closed demonstration.
