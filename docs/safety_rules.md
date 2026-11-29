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
| Person reaction allowance | 0.10 s | Sensor period (50 ms) + network + one control tick, used in the separation distance (M7) |
| Person clearance C | 0.10 m | Fixed extra distance kept from a person (M7) |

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
| P | PRESENCE (M7) is checked on its own path: `present` is 0 or 1, footprint finite, non-empty and within 1 m of the workspace (`REJECT_MALFORMED`); its own sequence (`REJECT_SEQUENCE`) and freshness (`REJECT_STALE`); no planner session. → `PRESENCE_ACK`, passed to the controller | see left | PRESENCE |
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
| 11b | **Speed and separation (M7):** the path stays further than S(v_peak) from a tracked person | `REJECT_PERSON` | COMMAND |
| 12 | Controller is in NORMAL mode and has a fresh ENABLE | `REJECT_SAFE_STATE` | COMMAND (checked by the controller) |
| 13 | No move currently executing | `REJECT_BUSY` | COMMAND (checked by the controller) |

Rules 1–11b run in the validator. Rules 12–13 run in the controller, which owns the robot.
The robot's position (and, since M7, the person zone) used for rules 9–11b is read from the
controller just before every check; the rules never move it.

**In motion (controller, every 1 ms tick, M7):** if a person is tracked and the *remaining* path
comes within S(current speed) of them, the controller brakes on its own with fault
`PERSON_IN_PATH`, then ends in `SAFE_STOP`. No planner, validator or host is involved.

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

### Speed and separation (rule 11b and the controller check, M7)

In the spirit of the speed and separation monitoring of ISO/TS 15066, the robot must never be heading
towards a person who is closer to its path than the **protective separation distance**

```
S(v) = v · T_r  +  v² / (2·a)  +  C
       ───────     ─────────     ─
       travel      braking       fixed clearance
       before      distance      (0.10 m)
       reacting    (a = 1.0 m/s²)
       (T_r = 0.10 s)
```

| Speed v | S(v) |
|---|---|
| 0 (standing) | 0.100 m |
| 0.2 m/s | 0.140 m |
| 0.5 m/s (limit) | 0.275 m |

* **Geometry.** The person is an x/y footprint of unlimited height. It is grown by S on every
  side (a box, slightly conservative at the corners) and the path is tested against it with the
  slab method above.
* **Validator (rule 11b):** the *whole* path, at the move's **own peak speed**. So a person who
  stands still never triggers the controller's in-motion check on a move that was accepted:
  no false stops.
* **Controller (every 1 ms):** the *remaining* path at the *current* speed. If a person steps
  in, braking starts on the next tick. Braking covers v²/2a, which is less than S − C, so when the
  check fires as the person comes within S, the robot stops at least C from them. A person who
  appears suddenly *closer* than S (stepping out right in front of the arm) gets less, as with any
  real machine; that is why S includes the reaction allowance.
* **If the robot is already within S of the person, every move is refused:** it holds still until
  they move away.
* **Not modelled (honest gaps):** the person's own speed towards the robot (ISO/TS 15066's S_h
  term) and sensor measurement uncertainty. A real deployment would add both to S.

### Braking (controller)

When a fault occurs mid-move, the controller decelerates at 1.0 m/s² **along the approved
segment**, clamped to its end. From speed `v` it stops after `v / a` seconds over `v² / 2a`
metres, and never leaves the checked path. Measured on QNX: from 0.398 m/s, stopped in
398.6 ms over 0.0792 m.

## What these rules do *not* yet cover

| Gap | Planned in |
|---|---|
| Joint limits and arm kinematics (we check the tool point only) | Future work |
| People detected by a sensor | **M7**: one person, as a footprint from a simulated sensor; the person's own speed and sensor uncertainty are not yet added to S |
| Other dynamic obstacles | Future work |
| Authentication of the sender (CRC is integrity; the v3 session ID prevents accidental cross-talk but can be copied by anyone watching the network) | Future work |
| Sensor-data freshness (the age of what the AI *saw*, not just when it sent) | M3 |
