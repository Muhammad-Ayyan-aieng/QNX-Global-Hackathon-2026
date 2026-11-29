# Protocol (version 3)

Source of truth: [`qnx/include/interlock_protocol.h`](../qnx/include/interlock_protocol.h).
The Python side is [`host/interlock_proto.py`](../host/interlock_proto.py).

| Version | Milestone | Change |
|---|---|---|
| 1 | M1 | Move command (32 B) and reply (28 B) |
| 2 | M2 | `sent_us` timestamp; HEARTBEAT, RESET and STATUS messages; controller mode and fault in every reply. v1 messages are refused. |
| 3 | M4 | **Planner session**: a `session` field in every host message and in the reply. Command 44 B, control 28 B, reply 36 B. v2 messages are refused. |
| 3 | M7 | Still version 3; existing messages unchanged. **PRESENCE** message (type 7, 44 B) from a person sensor; verdicts `REJECT_PERSON` (16) and `PRESENCE_ACK` (17); fault `PERSON_IN_PATH` (5); telemetry grows from 84 to 104 B (person zone, separation distance). |

## Transport

| Item | Value |
|---|---|
| Transport | UDP, one message per datagram |
| Port | 5555 on the QNX target (`interlock_gateway -u` to change) |
| Byte order | Little-endian |
| Layout | C structs with `__attribute__((packed))`, no padding |
| Magic | `0x4B434C49`, the bytes `I L C K` |
| Version | 3 |
| Integrity | CRC-32 (IEEE 802.3, reflected polynomial `0xEDB88320`), the same as Python `zlib.crc32`, over every byte before the final `crc32` field |
| Clock | `sent_us` is the sender's **monotonic** clock in microseconds. Clocks are never synchronised; see [Safety rules](safety_rules.md#freshness-rule-4b). |
| Max datagram forwarded | 256 bytes (`INTERLOCK_MAX_WIRE`) |

## Message types (host → QNX)

| Type | Name | Size | Sequence counter | Session | Purpose |
|---|---|---|---|---|---|
| 1 | COMMAND | 44 B | shared with RESET | required | Propose a move |
| 2 | HEARTBEAT | 28 B | its own | required (0 before a session exists) | "The planner is alive". Send every 50 ms. |
| 3 | RESET | 28 B | shared with COMMAND | required while a session runs; opens one when stopped | Ask to leave the safe state |
| 4 | STATUS | 28 B | none (read-only) | ignored | Read mode, fault, speed and worst loop period |
| 7 | PRESENCE | 44 B | its own (the sensor's) | **not used**: a safety sensor is independent of the AI | Where a person is, or that the area is clear (M7). Send every 50 ms. |

## Planner sessions (v3)

A session ties the robot to **one** planner, so that a second program (a forgotten Studio
window, a test script, a stray process) cannot command it, reset it, or keep it alive with its
own heartbeats.

| Situation | Accepted | Refused with `REJECT_SESSION` |
|---|---|---|
| No session (after start-up or a safe stop) | HEARTBEAT with session 0; a RESET, which **opens** a session | COMMAND; HEARTBEAT with a non-zero (stale) session |
| Session running | COMMAND, HEARTBEAT, RESET carrying the session ID | Anything with another ID or 0 |

* The validator draws the session ID from QNX's `/dev/urandom` when the controller accepts an
  opening RESET, and sends it **only** in that RESET's reply (`session` field). Every other reply
  carries 0, so the ID is never revealed again.
* **A safe stop ends the session.** Whoever performs the next successful RESET (which needs live
  heartbeats) owns the robot.
* The session check runs **before** the sequence check, so a stranger's messages cannot advance
  the planner's sequence numbers.
* The host library handles this automatically: `Session.reset()` stores the ID; `Heartbeat.bind()`
  makes heartbeats carry it; on `REJECT_SESSION` the ID is dropped so pre-session heartbeats can
  enable the next RESET.
* **Scope:** a session ID prevents *accidental* cross-talk. It is not authentication: anyone who
  can watch the network can copy it. A deployed system needs authenticated messages (e.g. an HMAC
  or DTLS); that is future work.

### COMMAND (44 bytes)

Python: `struct.pack('<IHHIIQ3fII', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `3` |
| 6 | 2 | `type` | u16 | `1` |
| 8 | 4 | `seq` | u32 | Strictly increasing (shared with RESET) |
| 12 | 4 | `session` | u32 | The planner's session ID |
| 16 | 8 | `sent_us` | u64 | Sender's monotonic clock, µs |
| 24 | 12 | `target_m[3]` | 3 × f32 | Target x, y, z in metres, robot base frame |
| 36 | 4 | `duration_ms` | u32 | Requested time to reach the target |
| 40 | 4 | `crc32` | u32 | CRC-32 of bytes 0–39 |

The command deliberately has **no velocity or acceleration fields**. Interlock derives them
itself from the controller's real position. See [Safety rules](safety_rules.md).

### HEARTBEAT / RESET / STATUS / SUBSCRIBE (28 bytes)

Python: `struct.pack('<IHHIIQI', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `3` |
| 6 | 2 | `type` | u16 | `2`, `3`, `4` (or `6` SUBSCRIBE, telemetry port) |
| 8 | 4 | `seq` | u32 | See the table above |
| 12 | 4 | `session` | u32 | Session ID, or 0 before a session exists |
| 16 | 8 | `sent_us` | u64 | Sender's monotonic clock, µs |
| 24 | 4 | `crc32` | u32 | CRC-32 of bytes 0–23 |

### PRESENCE (44 bytes, M7)

Python: `struct.pack('<IHHIIQ4fI', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `3` |
| 6 | 2 | `type` | u16 | `7` |
| 8 | 4 | `seq` | u32 | Strictly increasing, the sensor's own counter |
| 12 | 4 | `present` | u32 | 1 = person detected, 0 = area clear (anything else is malformed) |
| 16 | 8 | `sent_us` | u64 | Sensor's monotonic clock, µs (own freshness reference) |
| 24 | 8 | `min_m[2]` | 2 × f32 | Footprint x_min, y_min (ignored when `present` = 0) |
| 32 | 8 | `max_m[2]` | 2 × f32 | Footprint x_max, y_max |
| 40 | 4 | `crc32` | u32 | CRC-32 of bytes 0–39 |

The footprint must be finite, non-empty and within 1 m of the workspace. The person is assumed to
fill the whole height of the cell. The sensor models a safety laser scanner: in a real cell it would
be wired to the safety controller, not to the AI, so it has no planner session. **It can only add
protection**: the fixed operator zone is enforced whatever it reports, and if it falls silent the
controller keeps the last validated position (a person never silently disappears). Like the planner
session, this is not authentication; see the scope note above.

## Reply (QNX → host, 36 bytes)

Python: `struct.unpack('<IHHIffIHHII', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `3` |
| 6 | 2 | `verdict` | u16 | See the table below |
| 8 | 4 | `seq` | u32 | The message's sequence number, or 0 if it could not be parsed |
| 12 | 4 | `measured` | f32 | Rule-specific value (see below) |
| 16 | 4 | `limit` | f32 | The limit it was compared with |
| 20 | 4 | `validate_ns` | u32 | Time spent in the rule check, from `ClockCycles()` |
| 24 | 2 | `mode` | u16 | Controller mode after handling: 0 NORMAL, 1 BRAKING, 2 SAFE_STOP, 0xFFFF unknown |
| 26 | 2 | `fault` | u16 | Last fault: 0 NONE, 1 STARTUP, 2 ENABLE_TIMEOUT, 3 HEARTBEAT_LOST, 4 VALIDATOR_DOWN, 5 PERSON_IN_PATH, 0xFFFF unknown |
| 28 | 4 | `session` | u32 | The new session ID, only in the reply to the RESET that opened it; otherwise 0 |
| 32 | 4 | `crc32` | u32 | CRC-32 of bytes 0–31 |

## Verdict codes

| Code | Name | Meaning | `measured` / `limit` |
|---|---|---|---|
| 0 | `ACCEPT` | Move started, or reset done | peak velocity / max velocity (moves) |
| 1 | `REJECT_MALFORMED` | Wrong size, magic, version or type, or NaN/∞ | received bytes / expected bytes (size errors) |
| 2 | `REJECT_CRC` | Corrupted data | — |
| 3 | `REJECT_SEQUENCE` | Replayed or out-of-order | received seq / minimum allowed |
| 4 | `REJECT_DURATION` | Duration outside 50 ms – 10 s | duration / violated bound |
| 5 | `REJECT_WORKSPACE` | Target outside the workspace | metres outside / 0 |
| 6 | `REJECT_KEEPOUT` | Path touches the keep-out zone | 1 / 0 |
| 7 | `REJECT_VELOCITY` | Derived peak velocity too high | m/s / max m/s |
| 8 | `REJECT_ACCEL` | Derived peak acceleration too high | m/s² / max m/s² |
| 9 | `REJECT_UNAVAILABLE` | A safety process is unreachable; the system failed closed | — |
| 10 | `REJECT_STALE` | Arrived too late compared with recent deliveries | ms late / limit ms |
| 11 | `REJECT_BUSY` | The robot is still executing the previous move | — |
| 12 | `REJECT_SAFE_STATE` | Braking or stopped by a fault; RESET while healthy first | — |
| 13 | `HEARTBEAT_ACK` | Heartbeat accepted and forwarded to the watchdog | ms late / 0 |
| 14 | `STATUS_ACK` | Status reply | current speed m/s / worst loop period µs |
| 15 | `REJECT_SESSION` | Not from the planner session that owns the robot (or no session yet) | the message's session ID / 0 |
| 16 | `REJECT_PERSON` | The path comes within the protective separation distance of a person (M7) | separation distance needed at the move's peak speed, m / fixed clearance, m |
| 17 | `PRESENCE_ACK` | Sensor report accepted and passed to the controller (M7) | — |

## Telemetry (M3): QNX → host, read-only

`interlock_telemetry` listens on **UDP port 5556**. A host sends a 28-byte control message with
`type = 6` (SUBSCRIBE, same layout as HEARTBEAT; `seq` is ignored) and then receives a TELEMETRY
frame every 20 ms. Subscriptions expire after 10 s unless renewed; the host library renews every 2 s.
Up to 4 subscribers.

### TELEMETRY (104 bytes)

Python: `struct.unpack('<IHHIQHH3ffBBH3f3fIII5fI', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `3` |
| 6 | 2 | `type` | u16 | `5` |
| 8 | 4 | `seq` | u32 | Frame counter |
| 12 | 8 | `qnx_time_us` | u64 | Target `CLOCK_MONOTONIC` |
| 20 | 2 | `mode` | u16 | Controller mode (as in the reply) |
| 22 | 2 | `fault` | u16 | Last fault (as in the reply) |
| 24 | 12 | `position_m[3]` | 3 × f32 | Tool point, as the controller has it |
| 36 | 4 | `speed_mps` | f32 | Current speed along the path |
| 40 | 1 | `moving` | u8 | Executing a move (including braking) |
| 41 | 1 | `braking` | u8 | Braking |
| 42 | 2 | `person` | u16 | 1 = the controller is tracking a person (M7), else 0 |
| 44 | 12 | `segment_start_m[3]` | 3 × f32 | Start of the current (or last) **approved** segment |
| 56 | 12 | `segment_end_m[3]` | 3 × f32 | End of that segment |
| 68 | 4 | `moves_executed` | u32 | Completed moves |
| 72 | 4 | `period_max_us` | u32 | Worst control-loop period so far |
| 76 | 4 | `overruns` | u32 | Loop periods over 1.5 ms |
| 80 | 8 | `person_min_m[2]` | 2 × f32 | Person footprint x_min, y_min, as the **controller** has it (M7) |
| 88 | 8 | `person_max_m[2]` | 2 × f32 | x_max, y_max |
| 96 | 4 | `separation_m` | f32 | Protective separation distance at the current speed (M7) |
| 100 | 4 | `crc32` | u32 | CRC-32 of bytes 0–99 |

If the controller is unreachable, frames carry mode and fault `0xFFFF` (unknown).

### Sequence numbers across sessions

Interlock rejects any COMMAND/RESET (or HEARTBEAT) sequence number that is not above the last one it
accepted. The host library therefore starts every new session and heartbeat stream at **wall-clock
milliseconds** (`initial_seq()` in `interlock_proto.py`), so a new session always continues above
an old one without shared state.

## Internal QNX messages (not on the network)

Defined in [`interlock_ipc.h`](../qnx/include/interlock_ipc.h).

| Message | From → to | Kind | Content |
|---|---|---|---|
| `EVALUATE` (`_IO_MAX+1`) | gateway → validator | MsgSend | The raw datagram, unchanged; reply is the 32-byte wire reply |
| `EXECUTE` (`_IO_MAX+2`) | validator → controller | MsgSend | Target and duration; reply is ACCEPT, BUSY or SAFE_STATE |
| `STATUS` (`_IO_MAX+3`) | validator, monitor, telemetry → controller | MsgSend | Reply: mode, fault, position, speed, moving/braking, current approved segment, enable age, loop period statistics, person zone and separation distance (M7) |
| `RESET` (`_IO_MAX+4`) | validator → controller | MsgSend | Reply: ACCEPT or SAFE_STATE |
| `STATS_RESET` (`_IO_MAX+5`) | interlock_ctl → controller | MsgSend | Zero the loop timing statistics |
| `PRESENCE` (`_IO_MAX+6`) | validator → controller | MsgSend | A validated person-sensor report (M7); the controller owns the person zone like it owns the position |
| `TICK` pulse | timer → controller (1 kHz), watchdog (100 Hz) | pulse | — |
| `ENABLE` pulse | watchdog → controller | pulse | Sent every 10 ms while healthy |
| `FAULT` pulse | watchdog → controller | pulse | value = fault reason |
| `HEARTBEAT` pulse | validator → watchdog | pulse | value = heartbeat seq |
| `PING` pulse | watchdog → validator | pulse | Liveness probe; fails if the validator died |

The validator checks the envelope's `len` against the number of bytes the kernel says it
received (`_msg_info.msglen`). A malformed envelope is treated as malformed data and never
read out of bounds.
