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
    lim->workspace           = ws;
    lim->keepout             = ko;
    lim->keepout_enabled     = 1;
    lim->max_velocity_mps    = 0.5f;
    lim->max_accel_mps2      = 1.0f;
    lim->min_duration_ms     = 50;
    lim->max_duration_ms     = 10000;
    lim->max_excess_delay_us = 100000; /* 100 ms later than the best-seen delay */
    lim->person_reaction_s   = 0.10f;  /* sensor period + network + one control tick */
    lim->person_clearance_m  = 0.10f;
}

float interlock_separation_m(const interlock_limits_t *lim, float speed_mps)
{
    const float v = speed_mps > 0.0f ? speed_mps : 0.0f;
    return v * lim->person_reaction_s + (v * v) / (2.0f * lim->max_accel_mps2) + lim->person_clearance_m;
}

int interlock_path_near_person(const float p0[3], const float p1[3],
                               const interlock_box_t *person, float distance)
{
    /* Grow the footprint by `distance` on every side (a box, so slightly
     * conservative at the corners) and give it unlimited height. */
    const interlock_box_t grown = {
        { person->min[0] - distance, person->min[1] - distance, -1e6f },
        { person->max[0] + distance, person->max[1] + distance,  1e6f },
    };
    return interlock_segment_hits_box(p0, p1, &grown);
}

void interlock_state_init(interlock_state_t *st, const float home_m[3])
{
    memset(st, 0, sizeof(*st));
    memcpy(st->position_m, home_m, sizeof(st->position_m));
    st->controller_mode = INTERLOCK_MODE_SAFE_STOP;   /* safe default until told otherwise */
    interlock_fresh_init(&st->fresh);
    interlock_fresh_init(&st->fresh_ps);
}

static interlock_decision_t decide(interlock_verdict_t v, uint16_t type, uint32_t seq,
                                   float measured, float limit)
{
    interlock_decision_t d;
    memset(&d, 0, sizeof(d));
    d.verdict  = v;
    d.msg_type = type;
    d.seq      = seq;
    d.measured = measured;
    d.limit    = limit;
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

static size_t expected_size(uint16_t type)
{
    switch (type) {
    case INTERLOCK_MSG_COMMAND:   return sizeof(interlock_cmd_wire_t);
    case INTERLOCK_MSG_HEARTBEAT:
    case INTERLOCK_MSG_RESET:
    case INTERLOCK_MSG_STATUS:    return sizeof(interlock_ctrl_wire_t);
    case INTERLOCK_MSG_PRESENCE:  return sizeof(interlock_presence_wire_t);
    default:                      return 0;
    }
}

/* Movement rules for an authentic, fresh COMMAND. */
static interlock_decision_t check_move(const interlock_limits_t *lim,
                                       const interlock_state_t *st,
                                       const interlock_cmd_wire_t *cmd,
                                       const float target[3])
{
    const uint16_t type = INTERLOCK_MSG_COMMAND;

    if (cmd->duration_ms < lim->min_duration_ms || cmd->duration_ms > lim->max_duration_ms) {
        return decide(INTERLOCK_REJECT_DURATION, type, cmd->seq, (float)cmd->duration_ms,
                      cmd->duration_ms < lim->min_duration_ms ? (float)lim->min_duration_ms
                                                              : (float)lim->max_duration_ms);
    }

    /* Rule 3: workspace boundary. */
    const float out = outside_distance(target, &lim->workspace);
    if (out > 0.0f) {
        return decide(INTERLOCK_REJECT_WORKSPACE, type, cmd->seq, out, 0.0f);
    }

    /* Rule 3b: the whole straight-line path, not just the end point, must stay
     * out of the keep-out zone. */
    if (lim->keepout_enabled &&
        interlock_segment_hits_box(st->position_m, target, &lim->keepout)) {
        return decide(INTERLOCK_REJECT_KEEPOUT, type, cmd->seq, 1.0f, 0.0f);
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
    const float t = (float)cmd->duration_ms / 1000.0f;
    const float v_peak = 2.0f * d / t;
    const float a_peak = 4.0f * d / (t * t);

    if (v_peak > lim->max_velocity_mps) {
        return decide(INTERLOCK_REJECT_VELOCITY, type, cmd->seq, v_peak, lim->max_velocity_mps);
    }
    if (a_peak > lim->max_accel_mps2) {
        return decide(INTERLOCK_REJECT_ACCEL, type, cmd->seq, a_peak, lim->max_accel_mps2);
    }

    /* Rule 8 (M7): speed and separation. Judged at the move's own peak speed,
     * so a person who stands still never triggers the controller's in-motion
     * check on a move accepted here. If the robot is already within that
     * distance of the person, every move is refused: it holds still. */
    if (st->person_present) {
        const float sep = interlock_separation_m(lim, v_peak);
        if (interlock_path_near_person(st->position_m, target, &st->person, sep)) {
            return decide(INTERLOCK_REJECT_PERSON, type, cmd->seq, sep, lim->person_clearance_m);
        }
    }

    interlock_decision_t ok = decide(INTERLOCK_ACCEPT, type, cmd->seq, v_peak, lim->max_velocity_mps);
    memcpy(ok.target_m, target, sizeof(ok.target_m));
    ok.duration_ms = cmd->duration_ms;
    return ok;
}

/* M7: a person-sensor report that passed the size and CRC checks. */
static interlock_decision_t check_presence(const interlock_limits_t *lim, interlock_state_t *st,
                                           const uint8_t *buf, uint64_t now_us)
{
    const uint16_t type = INTERLOCK_MSG_PRESENCE;
    interlock_presence_wire_t p;
    memcpy(&p, buf, sizeof(p));

    float zmin[2], zmax[2];
    memcpy(zmin, p.min_m, sizeof(zmin));
    memcpy(zmax, p.max_m, sizeof(zmax));
    if (p.present > 1) {
        return decide(INTERLOCK_REJECT_MALFORMED, type, p.seq, (float)p.present, 1.0f);
    }
    if (p.present) {
        for (int i = 0; i < 2; i++) {
            /* finite, non-empty, and within 1 m of the workspace */
            if (!isfinite(zmin[i]) || !isfinite(zmax[i]) || !(zmax[i] > zmin[i]) ||
                zmin[i] < lim->workspace.min[i] - 1.0f || zmax[i] > lim->workspace.max[i] + 1.0f) {
                return decide(INTERLOCK_REJECT_MALFORMED, type, p.seq, 0.0f, 0.0f);
            }
        }
    }

    /* The sensor's own ordering and freshness: an old position of a person is
     * a wrong position. Not tied to the planner session: the AI cannot stop
     * the sensor from being heard. */
    if (st->have_ps_seq && p.seq <= st->last_ps_seq) {
        return decide(INTERLOCK_REJECT_SEQUENCE, type, p.seq, (float)p.seq, (float)st->last_ps_seq + 1.0f);
    }
    st->last_ps_seq = p.seq;
    st->have_ps_seq = 1;
    const int64_t excess_us = interlock_fresh_excess(&st->fresh_ps, now_us, p.sent_us);
    if (excess_us > (int64_t)lim->max_excess_delay_us) {
        return decide(INTERLOCK_REJECT_STALE, type, p.seq,
                      (float)excess_us / 1000.0f, (float)lim->max_excess_delay_us / 1000.0f);
    }
    interlock_fresh_record(&st->fresh_ps, now_us, p.sent_us);

    interlock_decision_t d = decide(INTERLOCK_PRESENCE_ACK, type, p.seq, 0.0f, 0.0f);
    d.person_present = (int)p.present;
    if (p.present) {
        memcpy(d.person_min, zmin, sizeof(zmin));
        memcpy(d.person_max, zmax, sizeof(zmax));
    }
    return d;
}

interlock_decision_t interlock_evaluate(const interlock_limits_t *lim,
                                        interlock_state_t *st,
                                        const uint8_t *buf, size_t len,
                                        uint64_t now_us)
{
    interlock_hdr_wire_t hdr;

    /* Rule 7a: structure. Never interpret bytes we have not size-checked. */
    if (buf == NULL || len < sizeof(hdr)) {
        return decide(INTERLOCK_REJECT_MALFORMED, 0, 0, (float)len, (float)sizeof(hdr));
    }
    memcpy(&hdr, buf, sizeof(hdr));
    if (hdr.magic != INTERLOCK_MAGIC || hdr.version != INTERLOCK_VERSION) {
        return decide(INTERLOCK_REJECT_MALFORMED, 0, 0, 0.0f, 0.0f);
    }
    const size_t want = expected_size(hdr.type);
    if (want == 0 || len != want) {
        return decide(INTERLOCK_REJECT_MALFORMED, 0, 0, (float)len, (float)want);
    }

    /* Rule 7b: integrity. The CRC is the last 4 bytes of every message. */
    uint32_t wire_crc;
    memcpy(&wire_crc, buf + len - sizeof(wire_crc), sizeof(wire_crc));
    if (interlock_crc32(buf, len - sizeof(wire_crc)) != wire_crc) {
        return decide(INTERLOCK_REJECT_CRC, 0, 0, 0.0f, 0.0f);
    }

    const uint16_t type = hdr.type;
    if (type == INTERLOCK_MSG_PRESENCE) {
        return check_presence(lim, st, buf, now_us);
    }
    uint64_t sent_us;
    uint32_t msg_session;
    interlock_cmd_wire_t cmd;
    memset(&cmd, 0, sizeof(cmd));
    float target[3] = { 0.0f, 0.0f, 0.0f };

    if (type == INTERLOCK_MSG_COMMAND) {
        memcpy(&cmd, buf, sizeof(cmd));
        sent_us = cmd.sent_us;
        msg_session = cmd.session;
        /* Rule 7c: impossible values. Copy out of the packed struct into an
         * aligned array before using the coordinates. */
        memcpy(target, cmd.target_m, sizeof(target));
        for (int i = 0; i < 3; i++) {
            if (!isfinite(target[i])) {
                return decide(INTERLOCK_REJECT_MALFORMED, type, hdr.seq, 0.0f, 0.0f);
            }
        }
    } else {
        interlock_ctrl_wire_t ctrl;
        memcpy(&ctrl, buf, sizeof(ctrl));
        sent_us = ctrl.sent_us;
        msg_session = ctrl.session;
    }

    /* STATUS is read-only: no session, ordering or freshness requirements. */
    if (type == INTERLOCK_MSG_STATUS) {
        return decide(INTERLOCK_STATUS_ACK, type, hdr.seq, 0.0f, 0.0f);
    }

    /* Rule 5: planner session (protocol v3). A safe stop ends the session, so
     * whoever resets the robot next owns it. Checked before the sequence number
     * so that a stranger's messages cannot advance (and so disturb) the
     * planner's sequence. */
    if (st->controller_mode == INTERLOCK_MODE_SAFE_STOP) {
        st->have_session = 0;
    }
    int opens_session = 0;
    if (type == INTERLOCK_MSG_RESET) {
        if (st->have_session) {
            if (msg_session != st->session) {
                return decide(INTERLOCK_REJECT_SESSION, type, hdr.seq, (float)msg_session, 0.0f);
            }
        } else {
            opens_session = 1;          /* stopped, no owner: this RESET may open one */
        }
    } else if (st->have_session) {      /* COMMAND or HEARTBEAT */
        if (msg_session != st->session) {
            return decide(INTERLOCK_REJECT_SESSION, type, hdr.seq, (float)msg_session, 0.0f);
        }
    } else if (type == INTERLOCK_MSG_COMMAND || msg_session != 0) {
        /* No session yet: only heartbeats with session 0 (so a first RESET can
         * succeed). A command, or a stale session ID, is refused. */
        return decide(INTERLOCK_REJECT_SESSION, type, hdr.seq, (float)msg_session, 0.0f);
    }

    /* Rule 4a: ordering. A replayed or reordered message is stale by definition.
     * The sequence advances for every authentic message, accepted or not, so an
     * old packet can never be executed later. Heartbeats have their own counter. */
    uint32_t *last = (type == INTERLOCK_MSG_HEARTBEAT) ? &st->last_hb_seq : &st->last_seq;
    int *have      = (type == INTERLOCK_MSG_HEARTBEAT) ? &st->have_hb_seq : &st->have_seq;
    if (*have && hdr.seq <= *last) {
        return decide(INTERLOCK_REJECT_SEQUENCE, type, hdr.seq,
                      (float)hdr.seq, (float)*last + 1.0f);
    }
    *last = hdr.seq;
    *have = 1;

    /* Rule 4b: freshness, without synchronised clocks (see interlock_freshness.h).
     * Only on-time messages are recorded, so a late one cannot skew the reference. */
    const int64_t excess_us = interlock_fresh_excess(&st->fresh, now_us, sent_us);
    if (excess_us > (int64_t)lim->max_excess_delay_us) {
        return decide(INTERLOCK_REJECT_STALE, type, hdr.seq,
                      (float)excess_us / 1000.0f, (float)lim->max_excess_delay_us / 1000.0f);
    }
    interlock_fresh_record(&st->fresh, now_us, sent_us);

    switch (type) {
    case INTERLOCK_MSG_HEARTBEAT:
        return decide(INTERLOCK_HEARTBEAT_ACK, type, hdr.seq, (float)excess_us / 1000.0f, 0.0f);
    case INTERLOCK_MSG_RESET: {
        interlock_decision_t d = decide(INTERLOCK_ACCEPT, type, hdr.seq, 0.0f, 0.0f);
        d.opens_session = opens_session;
        return d;
    }
    default:
        return check_move(lim, st, &cmd, target);
    }
}

int interlock_warm_up_rules(const interlock_limits_t *lim, int iterations)
{
    interlock_state_t scratch;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_state_init(&scratch, home);
    scratch.controller_mode = INTERLOCK_MODE_NORMAL;   /* a scratch session in progress */
    scratch.session = 0x5EED5EEDu;
    scratch.have_session = 1;
    int matched = 0;
    uint64_t now = 1000000;

    for (int i = 0; i < iterations; i++) {
        interlock_cmd_wire_t c;
        memset(&c, 0, sizeof(c));
        c.magic   = INTERLOCK_MAGIC;
        c.version = INTERLOCK_VERSION;
        c.type    = INTERLOCK_MSG_COMMAND;
        c.session = scratch.session;
        now += 1000;
        c.sent_us = now - 500;

        /* 1) safe move, 2) too fast, 3) through the keep-out zone, 4) corrupted */
        const struct { float x, y, z; uint32_t ms; interlock_verdict_t want; int corrupt; } cases[4] = {
            { 0.05f, 0.05f, 0.30f, 1000, INTERLOCK_ACCEPT, 0 },
            { -0.40f, 0.00f, 0.30f, 200, INTERLOCK_REJECT_VELOCITY, 0 },
            { 0.40f, 0.00f, 0.30f, 5000, INTERLOCK_REJECT_KEEPOUT, 0 },
            { 0.00f, 0.00f, 0.30f, 1000, INTERLOCK_REJECT_CRC, 1 },
        };
        for (int k = 0; k < 4; k++) {
            c.seq = (uint32_t)(i * 4 + k + 1);
            c.target_m[0] = cases[k].x;
            c.target_m[1] = cases[k].y;
            c.target_m[2] = cases[k].z;
            c.duration_ms = cases[k].ms;
            c.crc32 = interlock_crc32(&c, offsetof(interlock_cmd_wire_t, crc32)) ^ (uint32_t)cases[k].corrupt;
            memcpy(scratch.position_m, home, sizeof(home));   /* always judge from home */
            const interlock_decision_t d =
                interlock_evaluate(lim, &scratch, (const uint8_t *)&c, sizeof(c), now);
            matched += (d.verdict == cases[k].want);
        }
    }
    return matched;
}

const char *interlock_verdict_name(interlock_verdict_t v)
{
    static const char *const names[INTERLOCK_VERDICT_COUNT] = {
        "ACCEPT", "REJECT_MALFORMED", "REJECT_CRC", "REJECT_SEQUENCE",
        "REJECT_DURATION", "REJECT_WORKSPACE", "REJECT_KEEPOUT",
        "REJECT_VELOCITY", "REJECT_ACCEL", "REJECT_UNAVAILABLE",
        "REJECT_STALE", "REJECT_BUSY", "REJECT_SAFE_STATE",
        "HEARTBEAT_ACK", "STATUS_ACK", "REJECT_SESSION",
        "REJECT_PERSON", "PRESENCE_ACK",
    };
    return ((unsigned)v < INTERLOCK_VERDICT_COUNT) ? names[v] : "UNKNOWN";
}

const char *interlock_mode_name(unsigned mode)
{
    switch (mode) {
    case INTERLOCK_MODE_NORMAL:    return "NORMAL";
    case INTERLOCK_MODE_BRAKING:   return "BRAKING";
    case INTERLOCK_MODE_SAFE_STOP: return "SAFE_STOP";
    default:                       return "UNKNOWN";
    }
}

const char *interlock_fault_name(unsigned fault)
{
    switch (fault) {
    case INTERLOCK_FAULT_NONE:           return "NONE";
    case INTERLOCK_FAULT_STARTUP:        return "STARTUP";
    case INTERLOCK_FAULT_ENABLE_TIMEOUT: return "ENABLE_TIMEOUT";
    case INTERLOCK_FAULT_HEARTBEAT_LOST: return "HEARTBEAT_LOST";
    case INTERLOCK_FAULT_VALIDATOR_DOWN: return "VALIDATOR_DOWN";
    case INTERLOCK_FAULT_PERSON_IN_PATH: return "PERSON_IN_PATH";
    default:                             return "UNKNOWN";
    }
}
