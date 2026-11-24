# Safety rules

Source of truth: [`qnx/src/interlock_rules.c`](../qnx/src/interlock_rules.c), function
`interlock_evaluate()`, and [`interlock_freshness.c`](../qnx/src/interlock_freshness.c).
Runtime enforcement (braking, safe state) is in the controller and watchdog; see
[M2](milestones/M2-fail-safe-runtime.md).

## Configured limits (defaults)

| Limit | Value | Meaning |
|---|---|---|
| Workspace | x ∈ [−0.5, 0.5] m, y ∈ [−0.5, 0.5] m, z ∈ [0, 0.8] m | Where the tool point may go |
| Keep-out zone | x ∈ [0.2, 0.5] m, y ∈ [−0.1, 0.1] m, z ∈ [0, 0.8] m | For example, where an operator stands. No path may touch it. |
| Max velocity | 0.5 m/s | Peak speed of the tool point |
| Max acceleration (and braking deceleration) | 1.0 m/s² | Peak acceleration; also used to brake |
| Duration | 50 ms – 10 s | Allowed move duration |
| Max lateness | 100 ms | How much later than recent deliveries a message may arrive |
| Heartbeat timeout | 200 ms | AI silent this long → fault (checked every 10 ms) |
| Enable timeout | 30 ms | Controller without ENABLE this long → brake |
| Home position | (0, 0, 0.3) m | Where the controller starts, in `SAFE_STOP` |

Limits are compiled into the QNX processes. Nothing on the network can change them, and
`/dev/interlock` is read-only.

## Rule order

Rules run in this order, and the **first** violation decides the verdict. Data is never
interpreted before it is proven well-formed and authentic.

| # | Check | Verdict on failure | Applies to |
|---|---|---|---|
| 1 | At least a 12-byte header; correct magic and version (3) | `REJECT_MALFORMED` | all |
| 2 | Exact size for the message type (44 or 28 bytes) | `REJECT_MALFORMED` | all |
| 3 | CRC-32 matches | `REJECT_CRC` | all |
| 4 | Coordinates are finite (no NaN or ∞) | `REJECT_MALFORMED` | COMMAND |
| — | STATUS stops here → `STATUS_ACK` (read-only) | | STATUS |
| 4a | **Planner session** (v3): the message carries the session ID that owns the robot. Without a session, only session-0 heartbeats and an opening RESET pass. A safe stop ends the session. Checked before the sequence number, so strangers cannot disturb it. | `REJECT_SESSION` | COMMAND, RESET, HEARTBEAT |
| 5 | `seq` > last authentic `seq` (heartbeats have their own counter) | `REJECT_SEQUENCE` | COMMAND, RESET, HEARTBEAT |
| 6 | Not late (see freshness below) | `REJECT_STALE` | COMMAND, RESET, HEARTBEAT |
| — | HEARTBEAT stops here → `HEARTBEAT_ACK`, forwarded to the watchdog | | HEARTBEAT |
| — | RESET stops here → the controller decides (only while healthy) | | RESET |
| 7 | 50 ms ≤ duration ≤ 10 s | `REJECT_DURATION` | COMMAND |
| 8 | Target inside the workspace | `REJECT_WORKSPACE` | COMMAND |
| 9 | Path does not touch the keep-out zone | `REJECT_KEEPOUT` | COMMAND |
| 10 | Peak velocity ≤ limit | `REJECT_VELOCITY` | COMMAND |
| 11 | Peak acceleration ≤ limit | `REJECT_ACCEL` | COMMAND |
| 12 | Controller is in NORMAL mode and has a fresh ENABLE | `REJECT_SAFE_STATE` | COMMAND (checked by the controller) |
| 13 | No move currently executing | `REJECT_BUSY` | COMMAND (checked by the controller) |

Rules 1–11 run in the validator. Rules 12–13 run in the controller, which owns the robot.
The robot's position used for rules 9–11 is read from the controller just before every
check; the rules never move it.

## The maths

### Peak velocity and acceleration (rules 10 and 11)

Each move follows a **triangular velocity profile**: constant acceleration for the first half and
constant deceleration for the second, starting and ending at rest. For straight-line distance `d`
covered in time `T`:

```
            v
            ▲        peak
            │        /\
            │       /  \          area under the curve = d
            │      /    \
            │     /      \
            └────/────────\──► t
                0    T/2    T

peak velocity:      v_peak = 2d / T
peak acceleration:  a_peak = v_peak / (T/2) = 4d / T²
```

`d` is the distance from the **controller's real position** to the target. The planner never
supplies it. The controller executes exactly this profile, so what was checked is what runs.

| Scenario | d | T | v_peak | a_peak | Verdict |
|---|---|---|---|---|---|
| Valid move | 0.141 m | 1.0 s | 0.283 m/s | 0.566 m/s² | ACCEPT |
| Too fast | 0.400 m | 0.5 s | **1.600 m/s** | 6.4 m/s² | REJECT_VELOCITY (checked first) |
| Too abrupt | 0.020 m | 0.1 s | 0.400 m/s | **8.000 m/s²** | REJECT_ACCEL |

### Keep-out path check (rule 9): the slab method

The path is the segment `P(t) = p0 + t·(p1 − p0)` for `t ∈ [0, 1]`. For each axis we work out
the range of `t` where the segment is inside that axis's slab `[min, max]`, then intersect the
three ranges:

```
for each axis i:
    if the segment is parallel to the slab:
        if p0[i] is outside [min, max]: no hit
    else:
        t1 = (min − p0[i]) / (p1[i] − p0[i])
        t2 = (max − p0[i]) / (p1[i] − p0[i])
        narrow [tmin, tmax] to [max(tmin, min(t1,t2)), min(tmax, max(t1,t2))]
        if tmin > tmax: no hit
hit
```

The box is **closed**, so touching its boundary counts as a hit (the conservative choice).

### Freshness (rule 4b)

Implemented in [`interlock_freshness.c`](../qnx/src/interlock_freshness.c). The rule number is
kept from the original rule list; it is row 6 in the order above.

For each message, `sample = local_now − sent_us` equals clock offset + delay. The clocks are
not synchronised and, as we measured in M2, **do not even tick at the same rate** (7–9 %
apart between QNX in QEMU-in-WSL2 and the host). So:

1. Take the on-time messages of the last 2 s, as (local time, sample) pairs.
2. If they span at least 0.5 s, fit a least-squares line through them. Its slope is the clock
   drift rate (clamped to ±20 %).
3. Lateness = how far the new sample lies above that line, compared with the lowest point.
4. Lateness > 100 ms → `REJECT_STALE`. Only on-time messages are recorded, so a late one
   never shifts the reference. History older than 2 s expires.

Measured on QNX: on-time heartbeats show ≤ 22 ms of lateness while the fit warms up, then under
1 ms. A message 300 ms late is rejected. **Limitation:** this detects messages that are late
*compared with recent deliveries*. A permanently slow link is caught by the heartbeat timeout.

### Braking (controller)

When a fault occurs mid-move, the controller decelerates at 1.0 m/s² **along the approved
segment**, clamped to its end. From speed `v` it stops after `v / a` seconds over `v² / 2a`
metres, and never leaves the checked path. Measured on QNX: from 0.398 m/s, stopped in
398.6 ms over 0.0792 m.

## What these rules do *not* yet cover

| Gap | Planned in |
|---|---|
| Joint limits and arm kinematics (we check the tool point only) | Future work |
| Dynamic obstacles or people detected by sensors | Future work |
| Authentication of the sender (CRC is integrity; the v3 session ID prevents accidental cross-talk but can be copied by anyone watching the network) | Future work |
| Sensor-data freshness (the age of what the AI *saw*, not just when it sent) | M3 |
