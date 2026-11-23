/*
 * Host unit tests for the safety rules and the freshness estimator
 * (the same source that runs on QNX). Build and run with: make test
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "interlock_crc32.h"
#include "interlock_freshness.h"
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
    EXPECT(sizeof(interlock_telemetry_wire_t) == 84, "telemetry size %zu", sizeof(interlock_telemetry_wire_t));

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
    test_warm_up();
    test_motion_all();
    return test_report();
}
