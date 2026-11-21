# Protocol

Source of truth: [`qnx/include/interlock_protocol.h`](../qnx/include/interlock_protocol.h).
The Python side is [`host/interlock_client.py`](../host/interlock_client.py).

## Transport

| Item | Value |
|---|---|
| Transport | UDP, one command per datagram |
| Port | 5555 on the QNX target (`interlock_gateway -u` to change) |
| Byte order | Little-endian |
| Layout | C structs with `__attribute__((packed))`, no padding |
| Magic | `0x4B434C49`, the bytes `I L C K` |
| Version | 1 |
| Integrity | CRC-32 (IEEE 802.3, reflected polynomial `0xEDB88320`), the same as Python `zlib.crc32`, computed over every byte before the `crc32` field |
| Max datagram forwarded | 256 bytes (`INTERLOCK_MAX_WIRE`) |

## Command: host → QNX (32 bytes)

Python format: `struct.pack('<IHHI3fII', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `1` |
| 6 | 2 | `type` | u16 | `1` = move command |
| 8 | 4 | `seq` | u32 | Strictly increasing per session |
| 12 | 12 | `target_m[3]` | 3 × f32 | Target x, y, z in metres, robot base frame |
| 24 | 4 | `duration_ms` | u32 | Requested time to reach the target |
| 28 | 4 | `crc32` | u32 | CRC-32 of bytes 0–27 |

The command deliberately has **no velocity or acceleration fields**. Interlock derives them
itself. See [Safety rules](safety_rules.md).

## Reply: QNX → host (28 bytes)

Python format: `struct.unpack('<IHHIffII', ...)`

| Offset | Size | Field | Type | Meaning |
|---|---|---|---|---|
| 0 | 4 | `magic` | u32 | `0x4B434C49` |
| 4 | 2 | `version` | u16 | `1` |
| 6 | 2 | `verdict` | u16 | See the table below |
| 8 | 4 | `seq` | u32 | The command's sequence number, or 0 if it could not be parsed |
| 12 | 4 | `measured` | f32 | The value that triggered the verdict (rule-specific) |
| 16 | 4 | `limit` | f32 | The configured limit it was compared with |
| 20 | 4 | `validate_ns` | u32 | Time spent in the validator, from `ClockCycles()` |
| 24 | 4 | `crc32` | u32 | CRC-32 of bytes 0–23 |

## Verdict codes

| Code | Name | Meaning | `measured` / `limit` |
|---|---|---|---|
| 0 | `ACCEPT` | Move approved | derived peak velocity / max velocity |
| 1 | `REJECT_MALFORMED` | Wrong size, magic, version or type, or a NaN/infinite value | received bytes / expected bytes (size errors only) |
| 2 | `REJECT_CRC` | Corrupted data | — |
| 3 | `REJECT_SEQUENCE` | Replayed or out-of-order command | received seq / minimum allowed seq |
| 4 | `REJECT_DURATION` | Duration outside 50 ms – 10 s | duration / violated bound |
| 5 | `REJECT_WORKSPACE` | Target outside the workspace box | metres outside / 0 |
| 6 | `REJECT_KEEPOUT` | Path touches the keep-out zone | 1 / 0 |
| 7 | `REJECT_VELOCITY` | Derived peak velocity too high | m/s / max m/s |
| 8 | `REJECT_ACCEL` | Derived peak acceleration too high | m/s² / max m/s² |
| 9 | `REJECT_UNAVAILABLE` | Validator unreachable; the gateway failed closed | — |

## Internal QNX message (gateway → validator)

Defined in [`interlock_ipc.h`](../qnx/include/interlock_ipc.h). It is not visible on the
network.

| Field | Type | Meaning |
|---|---|---|
| `type` | u16 | `INTERLOCK_IPC_EVALUATE` = `_IO_MAX + 1`, above the range reserved for QNX I/O messages |
| `subtype` | u16 | Reserved, 0 |
| `len` | u32 | Number of bytes used in `data` |
| `data` | u8[256] | The datagram, unchanged |

The validator also checks `len` against the number of bytes the kernel reports it actually
received (`_msg_info.msglen`). A malformed envelope is therefore treated as malformed data
and cannot cause an out-of-bounds read.

## Planned additions

* **M2:** a heartbeat message type, a `sent_time` field and a session handshake for
  freshness, and `REJECT_STALE`.
* **M3:** a telemetry message (position, velocity, mode) from the controller to the host.

Every change will bump `version`, so old and new peers reject each other cleanly.
