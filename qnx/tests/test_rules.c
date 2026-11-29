/*
 * Host unit tests for the safety rules and the freshness estimator
 * (the same source that runs on QNX). Build and run with: make test
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "interlock_crc32.h"
#include "interlock_freshness.h"
#include "interlock_motion.h"
#include "interlock_rules.h"
#include "test_util.h"

static uint64_t now_us = 5000000; /* local clock; advanced by the tests */
static const uint64_t OFFSET = 1234567; /* host clock differs from local clock */
static const uint32_t SESSION = 0xABCD1234u;
static uint32_t msg_session = 0xABCD1234u; /* session ID put into test messages */

/* Pretend a planner session is open (as after an accepted RESET). */
static void own(interlock_state_t *st)
{
    st->controller_mode = INTERLOCK_MODE_NORMAL;
    st->session = SESSION;
    st->have_session = 1;
}

static interlock_cmd_wire_t make_cmd(uint32_t seq, float x, float y, float z, uint32_t ms)
{
    interlock_cmd_wire_t c;
    memset(&c, 0, sizeof(c));
    c.magic       = INTERLOCK_MAGIC;
    c.version     = INTERLOCK_VERSION;
    c.type        = INTERLOCK_MSG_COMMAND;
    c.seq         = seq;
    c.session     = msg_session;
    c.sent_us     = now_us - OFFSET - 500;   /* 0.5 ms network delay */
    c.target_m[0] = x;
    c.target_m[1] = y;
    c.target_m[2] = z;
    c.duration_ms = ms;
    c.crc32       = interlock_crc32(&c, offsetof(interlock_cmd_wire_t, crc32));
    return c;
}

static interlock_ctrl_wire_t make_ctrl(uint16_t type, uint32_t seq, uint64_t delay_us)
{
    interlock_ctrl_wire_t c;
    memset(&c, 0, sizeof(c));
    c.magic   = INTERLOCK_MAGIC;
    c.version = INTERLOCK_VERSION;
    c.type    = type;
    c.seq     = seq;
    c.session = msg_session;
    c.sent_us = now_us - OFFSET - delay_us;
    c.crc32   = interlock_crc32(&c, offsetof(interlock_ctrl_wire_t, crc32));
    return c;
}

/* Evaluate a command; on ACCEPT, emulate the controller executing it. */
static interlock_verdict_t run(const interlock_limits_t *lim, interlock_state_t *st,
                               const interlock_cmd_wire_t *c)
{
    now_us += 1000;
    interlock_decision_t d = interlock_evaluate(lim, st, (const uint8_t *)c, sizeof(*c), now_us);
    if (d.verdict == INTERLOCK_ACCEPT) {
        memcpy(st->position_m, d.target_m, sizeof(st->position_m));
    }
    return d.verdict;
}

static interlock_verdict_t run_ctrl(const interlock_limits_t *lim, interlock_state_t *st,
                                    const interlock_ctrl_wire_t *c)
{
    now_us += 1000;
    return interlock_evaluate(lim, st, (const uint8_t *)c, sizeof(*c), now_us).verdict;
}

static void test_rules(void)
{
    interlock_limits_t lim;
    interlock_state_t st;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_cmd_wire_t c;

    interlock_default_limits(&lim);

    /* Wire sizes are part of the protocol contract with the Python host. */
    EXPECT(sizeof(interlock_cmd_wire_t) == 44, "cmd size %zu", sizeof(interlock_cmd_wire_t));
    EXPECT(sizeof(interlock_ctrl_wire_t) == 28, "ctrl size %zu", sizeof(interlock_ctrl_wire_t));
    EXPECT(sizeof(interlock_reply_wire_t) == 36, "reply size %zu", sizeof(interlock_reply_wire_t));
    EXPECT(sizeof(interlock_telemetry_wire_t) == 104, "telemetry size %zu", sizeof(interlock_telemetry_wire_t));
    EXPECT(sizeof(interlock_presence_wire_t) == 44, "presence size %zu", sizeof(interlock_presence_wire_t));

    /* CRC-32 known answer ("123456789" -> 0xCBF43926), same as zlib.crc32. */
    EXPECT(interlock_crc32("123456789", 9) == 0xCBF43926u, "crc32 check value");

    /* The same scenario sequence the host client sends. */
    interlock_state_init(&st, home);
    own(&st);

    c = make_cmd(1, 0.10f, 0.10f, 0.30f, 1000);   /* d=0.141 m, v=0.28, a=0.57 */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    c = make_cmd(2, -0.30f, 0.10f, 0.30f, 500);   /* d=0.4 m in 0.5 s: v=1.6 */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_VELOCITY);

    c = make_cmd(3, 0.12f, 0.10f, 0.30f, 100);    /* d=0.02 m in 0.1 s: v=0.4, a=8 */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_ACCEL);

    c = make_cmd(4, 0.90f, 0.10f, 0.30f, 3000);   /* x beyond 0.5 m */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_WORKSPACE);

    c = make_cmd(5, 0.10f, -0.30f, 0.30f, 2000);  /* reposition, clear of keep-out */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    c = make_cmd(6, 0.35f, -0.30f, 0.30f, 1500);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    c = make_cmd(7, 0.35f, 0.30f, 0.30f, 3000);   /* both ends legal, path crosses zone */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_KEEPOUT);

    c = make_cmd(8, 0.0f, 0.0f, 0.30f, 2500);
    c.crc32 ^= 0x1u;                               /* corrupted in transit */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_CRC);

    c = make_cmd(9, NAN, 0.0f, 0.30f, 2500);       /* authentic but impossible */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_MALFORMED);

    c = make_cmd(6, 0.35f, -0.30f, 0.30f, 1500);  /* replay of an old command */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_SEQUENCE);

    c = make_cmd(10, 0.0f, 0.0f, 0.30f, 2500);
    EXPECT_VERDICT(interlock_evaluate(&lim, &st, (const uint8_t *)&c, sizeof(c) - 4, now_us).verdict,
                   INTERLOCK_REJECT_MALFORMED);   /* truncated datagram */

    c = make_cmd(11, 0.0f, 0.0f, 0.30f, 0);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_DURATION);

    c = make_cmd(12, 0.0f, 0.0f, 0.30f, 2500);     /* back home, path avoids zone */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    c = make_cmd(13, 0.30f, 0.0f, 0.30f, 3000);    /* target inside the keep-out zone */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_KEEPOUT);

    /* Version 1 messages are refused. */
    c = make_cmd(14, 0.0f, 0.0f, 0.30f, 2500);
    c.version = 1;
    c.crc32 = interlock_crc32(&c, offsetof(interlock_cmd_wire_t, crc32));
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_MALFORMED);

    /* A command sized like a control message is malformed. */
    c = make_cmd(15, 0.0f, 0.0f, 0.30f, 2500);
    EXPECT_VERDICT(interlock_evaluate(&lim, &st, (const uint8_t *)&c, sizeof(interlock_ctrl_wire_t), now_us).verdict,
                   INTERLOCK_REJECT_MALFORMED);

    /* NULL / empty input must not crash. */
    EXPECT_VERDICT(interlock_evaluate(&lim, &st, NULL, 0, now_us).verdict, INTERLOCK_REJECT_MALFORMED);
}

static void test_control_messages(void)
{
    interlock_limits_t lim;
    interlock_state_t st;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_default_limits(&lim);
    interlock_state_init(&st, home);
    own(&st);

    interlock_ctrl_wire_t hb = make_ctrl(INTERLOCK_MSG_HEARTBEAT, 1, 500);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &hb), INTERLOCK_HEARTBEAT_ACK);
    hb = make_ctrl(INTERLOCK_MSG_HEARTBEAT, 2, 500);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &hb), INTERLOCK_HEARTBEAT_ACK);
    hb = make_ctrl(INTERLOCK_MSG_HEARTBEAT, 2, 500);       /* replayed heartbeat */
    EXPECT_VERDICT(run_ctrl(&lim, &st, &hb), INTERLOCK_REJECT_SEQUENCE);

    /* Heartbeat and command sequences are independent. */
    interlock_ctrl_wire_t rs = make_ctrl(INTERLOCK_MSG_RESET, 1, 500);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &rs), INTERLOCK_ACCEPT);
    interlock_cmd_wire_t c = make_cmd(1, 0.0f, 0.0f, 0.30f, 1000); /* shares RESET's sequence */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_SEQUENCE);
    c = make_cmd(2, 0.0f, 0.1f, 0.30f, 1000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    /* STATUS is read-only: any sequence, no freshness requirement. */
    interlock_ctrl_wire_t s1 = make_ctrl(INTERLOCK_MSG_STATUS, 0, 900000);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &s1), INTERLOCK_STATUS_ACK);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &s1), INTERLOCK_STATUS_ACK);

    /* Freshness: 300 ms later than the best-seen delay is stale... */
    rs = make_ctrl(INTERLOCK_MSG_RESET, 3, 300500);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &rs), INTERLOCK_REJECT_STALE);
    c = make_cmd(4, 0.0f, 0.0f, 0.30f, 1000);
    c.sent_us -= 300000;
    c.crc32 = interlock_crc32(&c, offsetof(interlock_cmd_wire_t, crc32));
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_STALE);
    /* ...a stale heartbeat does not count as alive... */
    hb = make_ctrl(INTERLOCK_MSG_HEARTBEAT, 3, 250000);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &hb), INTERLOCK_REJECT_STALE);
    /* ...and 50 ms late is still acceptable. */
    c = make_cmd(5, 0.0f, 0.0f, 0.30f, 1000);
    c.sent_us -= 50000;
    c.crc32 = interlock_crc32(&c, offsetof(interlock_cmd_wire_t, crc32));
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);
}

/* Excess, then record if on time (what the rules do with a 100 ms limit). */
static int64_t fresh_add(interlock_fresh_t *f, uint64_t now, uint64_t sent)
{
    const int64_t e = interlock_fresh_excess(f, now, sent);
    if (e <= 100000) interlock_fresh_record(f, now, sent);
    return e;
}

/* Heartbeats every 50 ms of sender time; the local clock runs `rate` times as
 * fast as the sender's. Returns the worst excess seen after `settle_us`. */
static int64_t drift_run(interlock_fresh_t *f, double rate, int steps, uint64_t settle_us,
                         uint64_t *now_out, uint64_t *sent_out)
{
    const uint64_t off = 5000000000ull;
    int64_t worst = 0;
    uint64_t now = 0, sent = 0;
    for (int i = 0; i < steps; i++) {
        sent = off + (uint64_t)i * 50000u;
        now  = 1000000u + (uint64_t)((double)i * 50000.0 * rate) + 500u + (uint64_t)((i * 7) % 3) * 300u;
        const int64_t e = fresh_add(f, now, sent);
        if (now - 1000000u >= settle_us && e > worst) worst = e;
    }
    *now_out = now;
    *sent_out = sent;
    return worst;
}

static void test_freshness(void)
{
    interlock_fresh_t f;
    uint64_t now, sent;
    const uint64_t off = 987654321ull;

    /* Constant offset: lateness is measured against the best recent delivery. */
    interlock_fresh_init(&f);
    EXPECT(fresh_add(&f, 1000000, 1000000 - off - 800) == 0, "first sample has no excess");
    EXPECT(fresh_add(&f, 1010000, 1010000 - off - 500) == 0, "faster sample becomes new reference");
    EXPECT(fresh_add(&f, 1020000, 1020000 - off - 2500) == 2000, "2 ms later than best");

    /* Sender clock ahead of ours (negative samples) still works. */
    interlock_fresh_init(&f);
    EXPECT(fresh_add(&f, 100, 100 + off) == 0, "negative offset, first");
    EXPECT(fresh_add(&f, 200, 200 + off - 7000) == 7000, "negative offset, 7 ms late");

    /* Local clock 9 % fast (measured on QNX in QEMU-in-WSL2): on-time messages
     * must stay well under the 100 ms limit, and a 300 ms late one is caught. */
    interlock_fresh_init(&f);
    int64_t worst = drift_run(&f, 1.09, 200, 0, &now, &sent);
    EXPECT(worst < 60000, "9%% fast clock, whole run: worst excess %lld us", (long long)worst);
    interlock_fresh_init(&f);
    worst = drift_run(&f, 1.09, 200, 1000000, &now, &sent);
    EXPECT(worst < 3000, "9%% fast clock after 1 s of history: worst excess %lld us", (long long)worst);
    EXPECT(f.last_drift > 0.08 && f.last_drift < 0.10, "drift estimate %.4f", f.last_drift);
    /* 300 ms of extra local delay: once the 9 % rate difference is removed this
     * is about 300 * (1 - 0.09) = 273 ms of lateness - far above the limit. */
    const int64_t late = interlock_fresh_excess(&f, now + 54500 + 300000, sent + 50000);
    EXPECT(late > 260000 && late < 290000, "300 ms late detected under drift: %lld us", (long long)late);

    /* Local clock 9 % slow. */
    interlock_fresh_init(&f);
    worst = drift_run(&f, 0.91, 200, 1000000, &now, &sent);
    EXPECT(worst < 3000, "9%% slow clock after 1 s: worst excess %lld us", (long long)worst);

    /* A stale message is not recorded, so it cannot poison the reference. */
    interlock_fresh_init(&f);
    drift_run(&f, 1.0, 40, 0, &now, &sent);
    EXPECT(fresh_add(&f, now + 50000 + 300000, sent + 50000) > 100000, "stale message detected");
    EXPECT(fresh_add(&f, now + 100000, sent + 100000) < 2000, "next on-time message still fine");

    /* History older than 2 s expires (documented limitation: only changes in
     * delay are detected; a permanently slow link is caught by the heartbeat). */
    EXPECT(interlock_fresh_excess(&f, now + 100000 + 2500000 + 500000, sent + 2600000) == 0,
           "history expires after 2 s");
}

static void test_geometry(void)
{
    const interlock_box_t b = { { 0, 0, 0 }, { 1, 1, 1 } };
    const float a0[3] = { -1, 0.5f, 0.5f }, a1[3] = { 2, 0.5f, 0.5f };
    const float b0[3] = { -1, 2, 0.5f },    b1[3] = { 2, 2, 0.5f };
    const float c0[3] = { 0.5f, 0.5f, 0.5f };
    EXPECT(interlock_segment_hits_box(a0, a1, &b), "segment through box");
    EXPECT(!interlock_segment_hits_box(b0, b1, &b), "segment beside box");
    EXPECT(interlock_segment_hits_box(c0, c0, &b), "point inside box");
}

/* Protocol v3: planner sessions. */
static void test_sessions(void)
{
    interlock_limits_t lim;
    interlock_state_t st;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_default_limits(&lim);
    interlock_state_init(&st, home);          /* fresh: SAFE_STOP, no session */
    interlock_decision_t d;
    interlock_cmd_wire_t c;
    interlock_ctrl_wire_t m;

    /* No session yet: heartbeats with session 0 are fine, anything else is not. */
    msg_session = 0;
    m = make_ctrl(INTERLOCK_MSG_HEARTBEAT, 1, 500);
    EXPECT_VERDICT(run_ctrl(&lim, &st, &m), INTERLOCK_HEARTBEAT_ACK);
    msg_session = 77;
    m = make_ctrl(INTERLOCK_MSG_HEARTBEAT, 2, 500);  /* stale session ID */
    EXPECT_VERDICT(run_ctrl(&lim, &st, &m), INTERLOCK_REJECT_SESSION);
    msg_session = 0;
    c = make_cmd(1, 0.0f, 0.1f, 0.3f, 1000);        /* command without a session */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_SESSION);

    /* A RESET while stopped opens a session (the validator then assigns the ID). */
    m = make_ctrl(INTERLOCK_MSG_RESET, 2, 500);
    now_us += 1000;
    d = interlock_evaluate(&lim, &st, (const uint8_t *)&m, sizeof(m), now_us);
    EXPECT_VERDICT(d.verdict, INTERLOCK_ACCEPT);
    EXPECT(d.opens_session == 1, "stopped RESET opens a session");
    own(&st);                                       /* controller accepted; ID = SESSION */

    /* The owner's messages pass; a stranger's are refused... */
    msg_session = SESSION;
    c = make_cmd(3, 0.0f, 0.1f, 0.3f, 1000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);
    msg_session = 0;
    m = make_ctrl(INTERLOCK_MSG_HEARTBEAT, 3, 500); /* e.g. a forgotten Studio window */
    EXPECT_VERDICT(run_ctrl(&lim, &st, &m), INTERLOCK_REJECT_SESSION);
    m = make_ctrl(INTERLOCK_MSG_RESET, 100, 500);   /* hijack attempt while running */
    EXPECT_VERDICT(run_ctrl(&lim, &st, &m), INTERLOCK_REJECT_SESSION);
    msg_session = SESSION + 1;
    c = make_cmd(1000, 0.0f, 0.0f, 0.3f, 1000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_SESSION);

    /* ...and cannot disturb the owner's sequence numbering. */
    msg_session = SESSION;
    c = make_cmd(4, 0.0f, 0.0f, 0.3f, 1000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    /* The owner's RESET while running is accepted but opens nothing new. */
    m = make_ctrl(INTERLOCK_MSG_RESET, 5, 500);
    now_us += 1000;
    d = interlock_evaluate(&lim, &st, (const uint8_t *)&m, sizeof(m), now_us);
    EXPECT(d.verdict == INTERLOCK_ACCEPT && d.opens_session == 0, "owner RESET keeps the session");

    /* A safe stop ends the session: the old ID no longer works. */
    st.controller_mode = INTERLOCK_MODE_SAFE_STOP;
    c = make_cmd(6, 0.0f, 0.1f, 0.3f, 1000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_SESSION);
    EXPECT(st.have_session == 0, "session cleared in SAFE_STOP");

    msg_session = SESSION;   /* restore for the other tests */
}

/* ------------------------------------------------------------------ M7 */
static uint32_t ps_seq = 0;

static interlock_presence_wire_t make_presence(uint32_t present, float x0, float y0, float x1, float y1,
                                               uint64_t delay_us)
{
    interlock_presence_wire_t p;
    memset(&p, 0, sizeof(p));
    p.magic    = INTERLOCK_MAGIC;
    p.version  = INTERLOCK_VERSION;
    p.type     = INTERLOCK_MSG_PRESENCE;
    p.seq      = ++ps_seq;
    p.present  = present;
    p.sent_us  = now_us - 777777 - delay_us;   /* the sensor has its own clock */
    p.min_m[0] = x0; p.min_m[1] = y0;
    p.max_m[0] = x1; p.max_m[1] = y1;
    p.crc32    = interlock_crc32(&p, offsetof(interlock_presence_wire_t, crc32));
    return p;
}

static interlock_decision_t run_presence(const interlock_limits_t *lim, interlock_state_t *st,
                                         const interlock_presence_wire_t *p)
{
    now_us += 1000;
    return interlock_evaluate(lim, st, (const uint8_t *)p, sizeof(*p), now_us);
}

/* What the controller does with a validated report. */
static void track(interlock_state_t *st, const interlock_decision_t *d)
{
    st->person_present = d->person_present;
    const interlock_box_t b = { { d->person_min[0], d->person_min[1], 0 }, { d->person_max[0], d->person_max[1], 0 } };
    st->person = b;
}

static void test_person(void)
{
    interlock_limits_t lim;
    interlock_state_t st;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_default_limits(&lim);
    interlock_state_init(&st, home);          /* SAFE_STOP, no planner session */
    interlock_decision_t d;
    interlock_presence_wire_t p;

    /* Protective separation distance S = v*0.1 + v^2/2 + 0.1 */
    EXPECT(fabsf(interlock_separation_m(&lim, 0.0f) - 0.100f) < 1e-6f, "S at rest = clearance");
    EXPECT(fabsf(interlock_separation_m(&lim, 0.5f) - 0.275f) < 1e-6f, "S at 0.5 m/s = 0.275 m");

    /* Geometry: the footprint grows by the distance, at any height. */
    const interlock_box_t person = { { 0.30f, -0.40f, 0 }, { 0.40f, -0.30f, 0 } };
    const float a0[3] = { -0.4f, -0.35f, 0.7f }, a1[3] = { 0.1f, -0.35f, 0.7f };
    EXPECT(!interlock_path_near_person(a0, a1, &person, 0.15f), "path ends 0.20 m short: clear at 0.15");
    EXPECT(interlock_path_near_person(a0, a1, &person, 0.25f), "path ends 0.20 m short: near at 0.25");

    /* The sensor is heard without a planner session (robot stopped, nobody owns it). */
    p = make_presence(1, -0.40f, 0.20f, -0.30f, 0.30f, 500);
    d = run_presence(&lim, &st, &p);
    EXPECT_VERDICT(d.verdict, INTERLOCK_PRESENCE_ACK);
    EXPECT(d.person_present == 1 && d.person_min[0] == -0.40f && d.person_max[1] == 0.30f, "zone passed on");
    track(&st, &d);

    /* Replayed, corrupted, impossible or late reports are refused. */
    interlock_presence_wire_t old = p;
    EXPECT_VERDICT(run_presence(&lim, &st, &old).verdict, INTERLOCK_REJECT_SEQUENCE);
    p = make_presence(1, -0.40f, 0.20f, -0.30f, 0.30f, 500);
    p.crc32 ^= 1u;
    EXPECT_VERDICT(run_presence(&lim, &st, &p).verdict, INTERLOCK_REJECT_CRC);
    p = make_presence(1, NAN, 0.20f, -0.30f, 0.30f, 500);
    EXPECT_VERDICT(run_presence(&lim, &st, &p).verdict, INTERLOCK_REJECT_MALFORMED);
    p = make_presence(1, -0.30f, 0.20f, -0.40f, 0.30f, 500);   /* empty (min > max) */
    EXPECT_VERDICT(run_presence(&lim, &st, &p).verdict, INTERLOCK_REJECT_MALFORMED);
    p = make_presence(1, 5.0f, 0.20f, 5.1f, 0.30f, 500);       /* far outside the cell */
    EXPECT_VERDICT(run_presence(&lim, &st, &p).verdict, INTERLOCK_REJECT_MALFORMED);
    p = make_presence(2, -0.40f, 0.20f, -0.30f, 0.30f, 500);   /* present must be 0 or 1 */
    EXPECT_VERDICT(run_presence(&lim, &st, &p).verdict, INTERLOCK_REJECT_MALFORMED);
    p = make_presence(1, -0.40f, 0.20f, -0.30f, 0.30f, 300500); /* 300 ms late */
    EXPECT_VERDICT(run_presence(&lim, &st, &p).verdict, INTERLOCK_REJECT_STALE);

    /* Moves: judged at their own peak speed. A slow move ending 0.15 m from the
     * person is fine (S = 0.138 m); the same path fast is not (S = 0.267 m). */
    own(&st);
    interlock_cmd_wire_t c = make_cmd(500, -0.15f, 0.25f, 0.30f, 3000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);
    memcpy(st.position_m, home, sizeof(home));
    c = make_cmd(501, -0.15f, 0.25f, 0.30f, 1200);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_PERSON);
    c = make_cmd(502, -0.35f, 0.25f, 0.30f, 4000);            /* straight into the person */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_PERSON);
    c = make_cmd(503, 0.0f, -0.30f, 0.30f, 2000);             /* away from the person */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    /* The person leaves: the same fast move is allowed again. */
    p = make_presence(0, 0, 0, 0, 0, 500);
    d = run_presence(&lim, &st, &p);
    EXPECT(d.verdict == INTERLOCK_PRESENCE_ACK && d.person_present == 0, "area clear acknowledged");
    track(&st, &d);
    memcpy(st.position_m, home, sizeof(home));
    c = make_cmd(504, -0.15f, 0.25f, 0.30f, 1200);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    /* The fixed operator zone is unaffected by anything the sensor says. */
    memcpy(st.position_m, home, sizeof(home));
    c = make_cmd(505, 0.30f, 0.0f, 0.30f, 3000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_KEEPOUT);

    /* Controller loop, 1 ms ticks: a person steps in front of a full-speed move.
     * The controller's check (remaining path within S at the current speed)
     * fires at once and the braking robot stops at least the clearance away. */
    interlock_motion_t m;
    const float start[3] = { -0.45f, -0.35f, 0.3f }, goal[3] = { 0.45f, -0.35f, 0.3f };
    interlock_motion_init(&m, start, lim.max_accel_mps2);
    interlock_motion_start(&m, goal, 3.6f);                    /* peak 0.5 m/s at the middle */
    const interlock_box_t walker = { { 0.30f, -0.45f, 0 }, { 0.40f, -0.25f, 0 } };
    int present = 0, braked_at = -1;
    float speed_at_brake = 0.0f;
    for (int tick = 0; tick < 6000 && m.moving; tick++) {
        if (!present && m.pos[0] >= 0.0f) present = 1;        /* steps in when we pass x = 0 */
        float end[3];
        for (int i = 0; i < 3; i++) end[i] = m.start[i] + m.dir[i] * m.dist;
        if (present && braked_at < 0 && !m.braking &&
            interlock_path_near_person(m.pos, end, &walker, interlock_separation_m(&lim, m.speed))) {
            braked_at = tick;
            speed_at_brake = m.speed;
            interlock_motion_brake(&m);
        }
        interlock_motion_step(&m, 0.001f);
    }
    EXPECT(braked_at >= 0 && speed_at_brake > 0.45f, "brake triggered at %.3f m/s", speed_at_brake);
    const float gap = walker.min[0] - m.pos[0];
    EXPECT(!m.moving && gap >= lim.person_clearance_m, "stopped %.3f m from the person (>= %.2f)", gap,
           lim.person_clearance_m);
}

static void test_warm_up(void)
{
    interlock_limits_t lim;
    interlock_default_limits(&lim);
    EXPECT(interlock_warm_up_rules(&lim, 50) == 200, "warm-up self-test: all 200 synthetic verdicts as expected");
}

void test_motion_all(void); /* test_motion.c */

int main(void)
{
    test_rules();
    test_control_messages();
    test_freshness();
    test_geometry();
    test_sessions();
    test_person();
    test_warm_up();
    test_motion_all();
    return test_report();
}
