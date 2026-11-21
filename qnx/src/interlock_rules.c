#include "interlock_rules.h"
#include "interlock_crc32.h"

#include <math.h>
#include <string.h>

void interlock_default_limits(interlock_limits_t *lim)
{
    /* Workspace: 1.0 m x 1.0 m footprint, 0 - 0.8 m height. */
    const interlock_box_t ws = { { -0.5f, -0.5f, 0.0f }, { 0.5f, 0.5f, 0.8f } };
    /* Keep-out: an operator zone on the +x side of the table. */
    const interlock_box_t ko = { { 0.2f, -0.1f, 0.0f }, { 0.5f, 0.1f, 0.8f } };

    memset(lim, 0, sizeof(*lim));
    lim->workspace        = ws;
    lim->keepout          = ko;
    lim->keepout_enabled  = 1;
    lim->max_velocity_mps = 0.5f;
    lim->max_accel_mps2   = 1.0f;
    lim->min_duration_ms  = 50;
    lim->max_duration_ms  = 10000;
}

void interlock_state_init(interlock_state_t *st, const float home_m[3])
{
    memset(st, 0, sizeof(*st));
    memcpy(st->position_m, home_m, sizeof(st->position_m));
}

static interlock_decision_t decide(interlock_verdict_t v, uint32_t seq,
                                  float measured, float limit)
{
    interlock_decision_t d = { v, seq, measured, limit };
    return d;
}

int interlock_segment_hits_box(const float p0[3], const float p1[3],
                              const interlock_box_t *box)
{
    /* Slab method: intersect the parametric segment p0 + t*(p1-p0), t in [0,1],
     * with each axis-aligned slab and keep the overlapping t interval. */
    float tmin = 0.0f, tmax = 1.0f;

    for (int i = 0; i < 3; i++) {
        const float d = p1[i] - p0[i];
        if (fabsf(d) < 1e-9f) {
            if (p0[i] < box->min[i] || p0[i] > box->max[i]) {
                return 0;
            }
        } else {
            float t1 = (box->min[i] - p0[i]) / d;
            float t2 = (box->max[i] - p0[i]) / d;
            if (t1 > t2) {
                const float tmp = t1; t1 = t2; t2 = tmp;
            }
            if (t1 > tmin) tmin = t1;
            if (t2 < tmax) tmax = t2;
            if (tmin > tmax) {
                return 0;
            }
        }
    }
    return 1;
}

/* How far (metres) the point lies outside the box; 0 if inside. */
static float outside_distance(const float p[3], const interlock_box_t *box)
{
    float worst = 0.0f;
    for (int i = 0; i < 3; i++) {
        float excess = 0.0f;
        if (p[i] < box->min[i]) excess = box->min[i] - p[i];
        if (p[i] > box->max[i]) excess = p[i] - box->max[i];
        if (excess > worst) worst = excess;
    }
    return worst;
}

interlock_decision_t interlock_evaluate(const interlock_limits_t *lim,
                                      interlock_state_t *st,
                                      const uint8_t *buf, size_t len)
{
    interlock_cmd_wire_t cmd;

    /* Rule 7a: structure. Never interpret bytes we have not size-checked. */
    if (buf == NULL || len != sizeof(cmd)) {
        return decide(INTERLOCK_REJECT_MALFORMED, 0, (float)len, (float)sizeof(cmd));
    }
    memcpy(&cmd, buf, sizeof(cmd));

    if (cmd.magic != INTERLOCK_MAGIC || cmd.version != INTERLOCK_VERSION ||
        cmd.type != INTERLOCK_MSG_COMMAND) {
        return decide(INTERLOCK_REJECT_MALFORMED, 0, 0.0f, 0.0f);
    }

    /* Rule 7b: integrity. */
    const uint32_t crc = interlock_crc32(&cmd, offsetof(interlock_cmd_wire_t, crc32));
    if (crc != cmd.crc32) {
        return decide(INTERLOCK_REJECT_CRC, 0, 0.0f, 0.0f);
    }

    /* Rule 7c: impossible values. Copy out of the packed struct so we work on
     * a properly aligned array from here on. */
    float target[3];
    memcpy(target, cmd.target_m, sizeof(target));
    for (int i = 0; i < 3; i++) {
        if (!isfinite(target[i])) {
            return decide(INTERLOCK_REJECT_MALFORMED, cmd.seq, 0.0f, 0.0f);
        }
    }

    /* Rule 4 (partial): ordering. A replayed or reordered command is stale by
     * definition. The sequence advances for every authentic command, accepted
     * or not, so an old packet can never be executed later. */
    if (st->have_seq && cmd.seq <= st->last_seq) {
        return decide(INTERLOCK_REJECT_SEQUENCE, cmd.seq,
                      (float)cmd.seq, (float)st->last_seq + 1.0f);
    }
    st->last_seq = cmd.seq;
    st->have_seq = 1;

    if (cmd.duration_ms < lim->min_duration_ms || cmd.duration_ms > lim->max_duration_ms) {
        return decide(INTERLOCK_REJECT_DURATION, cmd.seq, (float)cmd.duration_ms,
                      cmd.duration_ms < lim->min_duration_ms ? (float)lim->min_duration_ms
                                                             : (float)lim->max_duration_ms);
    }

    /* Rule 3: workspace boundary. */
    const float out = outside_distance(target, &lim->workspace);
    if (out > 0.0f) {
        return decide(INTERLOCK_REJECT_WORKSPACE, cmd.seq, out, 0.0f);
    }

    /* Rule 3b: the whole straight-line path, not just the end point, must stay
     * out of the keep-out zone. */
    if (lim->keepout_enabled &&
        interlock_segment_hits_box(st->position_m, target, &lim->keepout)) {
        return decide(INTERLOCK_REJECT_KEEPOUT, cmd.seq, 1.0f, 0.0f);
    }

    /* Rules 1 & 2: derive motion demands ourselves. For a symmetric
     * accelerate-then-decelerate (triangular) profile over distance d and time T:
     *   peak velocity     v = 2d / T
     *   peak acceleration a = 4d / T^2                                         */
    float d2 = 0.0f;
    for (int i = 0; i < 3; i++) {
        const float delta = target[i] - st->position_m[i];
        d2 += delta * delta;
    }
    const float d = sqrtf(d2);
    const float t = (float)cmd.duration_ms / 1000.0f;
    const float v_peak = 2.0f * d / t;
    const float a_peak = 4.0f * d / (t * t);

    if (v_peak > lim->max_velocity_mps) {
        return decide(INTERLOCK_REJECT_VELOCITY, cmd.seq, v_peak, lim->max_velocity_mps);
    }
    if (a_peak > lim->max_accel_mps2) {
        return decide(INTERLOCK_REJECT_ACCEL, cmd.seq, a_peak, lim->max_accel_mps2);
    }

    memcpy(st->position_m, target, sizeof(st->position_m));
    return decide(INTERLOCK_ACCEPT, cmd.seq, v_peak, lim->max_velocity_mps);
}

const char *interlock_verdict_name(interlock_verdict_t v)
{
    static const char *const names[INTERLOCK_VERDICT_COUNT] = {
        "ACCEPT", "REJECT_MALFORMED", "REJECT_CRC", "REJECT_SEQUENCE",
        "REJECT_DURATION", "REJECT_WORKSPACE", "REJECT_KEEPOUT",
        "REJECT_VELOCITY", "REJECT_ACCEL", "REJECT_UNAVAILABLE",
    };
    return ((unsigned)v < INTERLOCK_VERDICT_COUNT) ? names[v] : "UNKNOWN";
}
