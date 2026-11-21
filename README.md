# Interlock RT

**An independent real-time safety supervisor for AI-driven robotics, running on QNX 8.0.**

> Let AI think. Let Interlock verify.

AI motion planners can propose movements that are too fast, leave the safe workspace,
cut through an operator zone, arrive late, or are simply corrupted. Interlock sits between
the planner and the robot and independently decides whether each proposed movement may
execute. The AI proposes; Interlock disposes.

QNX Global Hackathon 2026 entry, **Robotics & Medical** category.

> **Status: Milestone 1 complete.** The validator and gateway run as separate processes on
> QNX 8.0 (x86_64, QEMU/KVM) and decide all 13 scripted scenarios correctly. Measured
> validation time on the target is about 1 µs on average (`ClockCycles()`).

### Milestone 1 result on QNX 8.0

```
$ pidin | grep interlock
 1142804   1 ./interlock_validator         40f RECEIVE        1
 1155093   1 ./interlock_gateway           30f REPLY          172045

 #  scenario                       verdict             measured    limit   qnx ns  result
 1  valid move                     ACCEPT                 0.283    0.500     2272  PASS
 2  too fast (0.4 m in 0.5 s)      REJECT_VELOCITY        1.600    0.500      818  PASS
 3  too abrupt (0.02 m in 0.1 s)   REJECT_ACCEL           8.000    1.000     1448  PASS
 4  outside workspace              REJECT_WORKSPACE       0.400    0.000      703  PASS
 7  path crosses operator zone     REJECT_KEEPOUT         1.000    0.000     1066  PASS
 8  corrupted in transit           REJECT_CRC             0.000    0.000      567  PASS
10  replay of seq 6                REJECT_SEQUENCE        6.000    8.000      663  PASS
...
13/13 scenarios behaved as expected
```

Timings are observed in QEMU with KVM, not a hard real-time guarantee. The very first
decision after a cold start measured 524 µs in one run (first-touch page faults); fixing
that with warm-up and memory locking is on the roadmap.

## Documentation

Full project documentation is in [docs/](docs/README.md):
[milestones](docs/milestones/README.md) (what we did, how and why, one document per
milestone), [architecture](docs/architecture.md), [technology stack](docs/tech-stack.md),
[design decisions](docs/decisions.md), [protocol](docs/protocol.md),
[safety rules](docs/safety_rules.md), [testing](docs/testing.md) and the
[QNX 8.0 setup guide](docs/qnx_setup.md).

## Architecture (Milestone 1)

```
Host (Windows/WSL)                QNX 8.0 target (QEMU)
------------------                -------------------------------------------------
interlock_client.py  --UDP 5555--> interlock_gateway     untrusted edge, prio 30
                                       | MsgSend()     raw bytes, unparsed
                                       v
                                  interlock_validator   trusted core, never touches the network
                                       | MsgReply()    verdict + reason + ClockCycles() timing
                    <--UDP------  (gateway forwards the reply)
```

* **Separate processes, separate address spaces.** The network-facing gateway cannot
  corrupt the validator's memory. They communicate only through QNX native message passing.
* **Fail closed.** If the validator is not running or dies, the gateway answers every
  command with `REJECT_UNAVAILABLE`.
* **Independent checks.** The planner sends only a target and a duration. Interlock tracks
  the robot position itself and *derives* peak velocity (2d/T) and acceleration (4d/T²);
  it never trusts motion values reported by the AI.

## Safety rules implemented

| Rule | Verdict |
|---|---|
| Packet size, magic, version, type | `REJECT_MALFORMED` |
| CRC-32 integrity | `REJECT_CRC` |
| NaN / infinite coordinates | `REJECT_MALFORMED` |
| Replayed or out-of-order sequence number | `REJECT_SEQUENCE` |
| Move duration within 50 ms to 10 s | `REJECT_DURATION` |
| Target inside workspace box | `REJECT_WORKSPACE` |
| Whole straight-line path avoids the keep-out (operator) zone | `REJECT_KEEPOUT` |
| Derived peak velocity ≤ 0.5 m/s | `REJECT_VELOCITY` |
| Derived peak acceleration ≤ 1.0 m/s² | `REJECT_ACCEL` |

Planned next: command/sensor freshness, AI heartbeat watchdog, controller process that owns
the robot state and brakes to a safe state, `/dev/interlock` resource manager, CPU-stress
jitter benchmark, simulator and dashboard.

## Where QNX is used (for reviewers)

| File | QNX-specific functionality |
|---|---|
| [qnx/src/interlock_validator.c](qnx/src/interlock_validator.c) | `name_attach`, `MsgReceive`, `MsgReply`, `MsgError`, disconnect pulses, `ClockCycles()` + `SYSPAGE_ENTRY(qtime)` timing, `SCHED_FIFO` priority |
| [qnx/src/interlock_gateway.c](qnx/src/interlock_gateway.c) | `name_open`, `MsgSend`, fail-closed reconnection, `SCHED_FIFO` priority, QNX `libsocket` |
| [qnx/include/interlock_ipc.h](qnx/include/interlock_ipc.h) | Message-passing contract (`_IO_MAX`-based private message type, pulse union) |
| [qnx/Makefile](qnx/Makefile) | Builds with `qcc -Vgcc_ntox86_64` / `-Vgcc_ntoaarch64le` |

## Build and run

**Tested setup:** QNX SDP 8.0, target x86_64 QEMU (built with `mkqnximage`), toolchain `qcc`
(gcc_ntox86_64), host Windows 11 + WSL2 Ubuntu 24.04. See [docs/qnx_setup.md](docs/qnx_setup.md)
for the full environment setup.

```bash
# 1. host unit tests (plain gcc, no QNX needed)
cd qnx && make test

# 2. build for QNX
source ~/qnx800/qnxsdp-env.sh
make                                  # -> build/x86_64/interlock_{validator,gateway}

# 3. one command: build, deploy to the QEMU target, start both processes,
#    show them in pidin, run all scenarios, print the target logs
cd .. && bash scripts/run_milestone1.sh <qnx-ip>

# manual alternative
make -C qnx deploy TARGET=<qnx-ip>     # -> /data/interlock on the target
#   on QNX:  /data/interlock/interlock_validator &
#            /data/interlock/interlock_gateway &
python3 host/interlock_client.py <qnx-ip>
bash scripts/qnx_status.sh <qnx-ip>    # processes, registered names, logs
```

## License

MIT. See [LICENSE](LICENSE).

This is a software prototype demonstrating a safety-supervision architecture. It is not a
certified safety system and makes no claim of compliance with any functional-safety standard.
