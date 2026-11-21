# Safety rules

Source of truth: [`qnx/src/interlock_rules.c`](../qnx/src/interlock_rules.c), function
`interlock_evaluate()`.

## Configured limits (defaults)

| Limit | Value | Meaning |
|---|---|---|
| Workspace | x ∈ [−0.5, 0.5] m, y ∈ [−0.5, 0.5] m, z ∈ [0, 0.8] m | Where the tool point may go |
| Keep-out zone | x ∈ [0.2, 0.5] m, y ∈ [−0.1, 0.1] m, z ∈ [0, 0.8] m | For example, where an operator stands. No path may touch it. |
| Max velocity | 0.5 m/s | Peak speed of the tool point |
| Max acceleration | 1.0 m/s² | Peak acceleration of the tool point |
| Duration | 50 ms – 10 s | Allowed move duration |
| Home position | (0, 0, 0.3) m | Where Interlock assumes the arm starts |

Limits are set inside the validator at start-up. Nothing on the network can change them.

## Rule order

Rules run in this order, and the **first** violation decides the verdict. The order matters:
data is never interpreted before it is proven well-formed and authentic.

| # | Check | Verdict on failure | Why it is in this position |
|---|---|---|---|
| 1 | Exactly 32 bytes | `REJECT_MALFORMED` | Never read fields from a buffer of the wrong size |
| 2 | Magic, version and type are correct | `REJECT_MALFORMED` | Not our protocol, or the wrong version |
| 3 | CRC-32 matches | `REJECT_CRC` | Corrupted data must not be interpreted |
| 4 | Coordinates are finite (no NaN or ∞) | `REJECT_MALFORMED` | NaN fails every comparison, so it could slip through later range checks |
| 5 | `seq` > last authentic `seq` | `REJECT_SEQUENCE` | Replayed or reordered commands are stale by definition |
| 6 | 50 ms ≤ duration ≤ 10 s | `REJECT_DURATION` | Zero would divide by zero; huge values are not meaningful moves |
| 7 | Target inside the workspace | `REJECT_WORKSPACE` | The destination must be reachable and allowed |
| 8 | Path does not touch the keep-out zone | `REJECT_KEEPOUT` | The route matters, not just the destination |
| 9 | Peak velocity ≤ limit | `REJECT_VELOCITY` | Speed limit |
| 10 | Peak acceleration ≤ limit | `REJECT_ACCEL` | Smoothness and force limit |

If every check passes, the verdict is `ACCEPT` and Interlock records the target as the new
robot position.

## The maths

### Peak velocity and acceleration (rules 9 and 10)

We assume each move follows a **triangular velocity profile**: constant acceleration for the
first half and constant deceleration for the second half, starting and ending at rest. For a
straight-line distance `d` covered in time `T`:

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

`d` is the distance from **Interlock's own record** of the current position to the target.
The planner never supplies it.

Worked examples from the test scenarios:

| Scenario | d | T | v_peak | a_peak | Verdict |
|---|---|---|---|---|---|
| Valid move | 0.141 m | 1.0 s | 0.283 m/s | 0.566 m/s² | ACCEPT |
| Too fast | 0.400 m | 0.5 s | **1.600 m/s** | 6.4 m/s² | REJECT_VELOCITY (checked first) |
| Too abrupt | 0.020 m | 0.1 s | 0.400 m/s | **8.000 m/s²** | REJECT_ACCEL |

The triangular profile is the gentlest profile for a given `d` and `T`, because it has the
lowest possible peak acceleration. If even that breaks the limits, any real motion would too.

### Keep-out path check (rule 8): the slab method

The path is the segment `P(t) = p0 + t·(p1 − p0)` for `t ∈ [0, 1]`. For each axis we work
out the range of `t` where the segment is inside that axis's slab `[min, max]`, then
intersect the three ranges:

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

The box is **closed**, so touching its boundary counts as a hit. That is the conservative
choice.

### Workspace (rule 7)

`measured` is how far, in metres, the target lies outside the box on its worst axis. That
makes the rejection reason concrete: "0.4 m outside".

## What these rules do *not* yet cover

| Gap | Planned in |
|---|---|
| Command age and freshness against Interlock's clock | M2 |
| AI heartbeat loss | M2 |
| Braking a move that is already in progress | M2 |
| Joint limits and arm kinematics (we check the tool point only) | Future work |
| Dynamic obstacles or people detected by sensors | Future work |
| Authentication of the sender | Future work |
