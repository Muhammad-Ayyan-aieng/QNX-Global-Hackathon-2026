# Protocol (version 2)

Source of truth: [`qnx/include/interlock_protocol.h`](../qnx/include/interlock_protocol.h).
The Python side is [`host/interlock_proto.py`](../host/interlock_proto.py).

| Version | Milestone | Change |
|---|---|---|
| 1 | M1 | Move command (32 B) and reply (28 B) |
| 2 | M2 | `sent_us` timestamp; HEARTBEAT, RESET and STATUS messages; controller mode and fault in every reply. v1 messages are refused. |

## Transport

| Item | Value |
|---|---|
| Transport | UDP, one message per datagram |
| Port | 5555 on the QNX target (`interlock_gateway -u` to change) |
| Byte order | Little-endian |
| Layout | C structs with `__attribute__((packed))`, no padding |
| Magic | `0x4B434C49`, the bytes `I L C K` |
| Version | 2 |
| Integrity | CRC-32 (IEEE 802.3, reflected polynomial `0xEDB88320`), the same as Python `zlib.crc32`, over every byte before the final `crc32` field |
| Clock | `sent_us` is the sender's **monotonic** clock in microseconds. Clocks are never synchronised; see [Safety rules](safety_rules.md#freshness-rule-4b). |
| Max datagram forwarded | 256 bytes (`INTERLOCK_MAX_WIRE`) |

## Message types (host → QNX)

| Type | Name | Size | Sequence counter | Purpose |
|---|---|---|---|---|
| 1 | COMMAND | 40 B | shared with RESET | Propose a move |
| 2 | HEARTBEAT | 24 B | its own | "The planner is alive". Send every 50 ms. |
| 3 | RESET | 24 B | shared with COMMAND | Ask to leave the safe state |
| 4 | STATUS | 24 B | none (read-only) | Read mode, fault, speed and worst loop period |

### COMMAND (40 bytes)

Python: `struct.pack('<IHHIQ3fII', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `2` |
| 6 | 2 | `type` | u16 | `1` |
| 8 | 4 | `seq` | u32 | Strictly increasing (shared with RESET) |
| 12 | 8 | `sent_us` | u64 | Sender's monotonic clock, µs |
| 20 | 12 | `target_m[3]` | 3 × f32 | Target x, y, z in metres, robot base frame |
| 32 | 4 | `duration_ms` | u32 | Requested time to reach the target |
| 36 | 4 | `crc32` | u32 | CRC-32 of bytes 0–35 |

The command deliberately has **no velocity or acceleration fields**. Interlock derives them
itself from the controller's real position. See [Safety rules](safety_rules.md).

### HEARTBEAT / RESET / STATUS (24 bytes)

Python: `struct.pack('<IHHIQI', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `2` |
| 6 | 2 | `type` | u16 | `2`, `3` or `4` |
| 8 | 4 | `seq` | u32 | See the table above |
| 12 | 8 | `sent_us` | u64 | Sender's monotonic clock, µs |
| 20 | 4 | `crc32` | u32 | CRC-32 of bytes 0–19 |

## Reply (QNX → host, 32 bytes)

Python: `struct.unpack('<IHHIffIHHI', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `2` |
| 6 | 2 | `verdict` | u16 | See the table below |
| 8 | 4 | `seq` | u32 | The message's sequence number, or 0 if it could not be parsed |
| 12 | 4 | `measured` | f32 | Rule-specific value (see below) |
| 16 | 4 | `limit` | f32 | The limit it was compared with |
| 20 | 4 | `validate_ns` | u32 | Time spent in the rule check, from `ClockCycles()` |
| 24 | 2 | `mode` | u16 | Controller mode after handling: 0 NORMAL, 1 BRAKING, 2 SAFE_STOP, 0xFFFF unknown |
| 26 | 2 | `fault` | u16 | Last fault: 0 NONE, 1 STARTUP, 2 ENABLE_TIMEOUT, 3 HEARTBEAT_LOST, 4 VALIDATOR_DOWN, 0xFFFF unknown |
| 28 | 4 | `crc32` | u32 | CRC-32 of bytes 0–27 |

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

## Internal QNX messages (not on the network)

Defined in [`interlock_ipc.h`](../qnx/include/interlock_ipc.h).

| Message | From → to | Kind | Content |
|---|---|---|---|
| `EVALUATE` (`_IO_MAX+1`) | gateway → validator | MsgSend | The raw datagram, unchanged; reply is the 32-byte wire reply |
| `EXECUTE` (`_IO_MAX+2`) | validator → controller | MsgSend | Target and duration; reply is ACCEPT, BUSY or SAFE_STATE |
| `STATUS` (`_IO_MAX+3`) | validator, monitor → controller | MsgSend | Reply: mode, fault, position, speed, enable age, loop period statistics |
| `RESET` (`_IO_MAX+4`) | validator → controller | MsgSend | Reply: ACCEPT or SAFE_STATE |
| `TICK` pulse | timer → controller (1 kHz), watchdog (100 Hz) | pulse | — |
| `ENABLE` pulse | watchdog → controller | pulse | Sent every 10 ms while healthy |
| `FAULT` pulse | watchdog → controller | pulse | value = fault reason |
| `HEARTBEAT` pulse | validator → watchdog | pulse | value = heartbeat seq |
| `PING` pulse | watchdog → validator | pulse | Liveness probe; fails if the validator died |

The validator checks the envelope's `len` against the number of bytes the kernel says it
received (`_msg_info.msglen`). A malformed envelope is treated as malformed data and never
read out of bounds.
