/*
 * Host unit tests for the safety rules (same source that runs on QNX).
 * Build and run with: make test
 */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "interlock_crc32.h"
#include "interlock_rules.h"

static int failures = 0;
static int checks = 0;

#define EXPECT(cond, ...)                                                    \
    do {                                                                     \
        checks++;                                                            \
        if (!(cond)) {                                                       \
            failures++;                                                      \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                      \
            printf(__VA_ARGS__);                                             \
            printf("\n");                                                    \
        }                                                                    \
    } while (0)

static interlock_cmd_wire_t make_cmd(uint32_t seq, float x, float y, float z, uint32_t ms)
{
    interlock_cmd_wire_t c;
    memset(&c, 0, sizeof(c));
    c.magic       = INTERLOCK_MAGIC;
    c.version     = INTERLOCK_VERSION;
    c.type        = INTERLOCK_MSG_COMMAND;
    c.seq         = seq;
    c.target_m[0] = x;
    c.target_m[1] = y;
    c.target_m[2] = z;
    c.duration_ms = ms;
    c.crc32       = interlock_crc32(&c, offsetof(interlock_cmd_wire_t, crc32));
    return c;
}

static interlock_verdict_t run(const interlock_limits_t *lim, interlock_state_t *st,
                              const interlock_cmd_wire_t *c)
{
    return interlock_evaluate(lim, st, (const uint8_t *)c, sizeof(*c)).verdict;
}

#define EXPECT_VERDICT(got, want) \
    EXPECT((got) == (want), "got %s, want %s", interlock_verdict_name(got), interlock_verdict_name(want))

int main(void)
{
    interlock_limits_t lim;
    interlock_state_t st;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_cmd_wire_t c;

    interlock_default_limits(&lim);

    /* Wire sizes are part of the protocol contract with the Python host. */
    EXPECT(sizeof(interlock_cmd_wire_t) == 32, "cmd size %zu", sizeof(interlock_cmd_wire_t));
    EXPECT(sizeof(interlock_reply_wire_t) == 28, "reply size %zu", sizeof(interlock_reply_wire_t));

    /* CRC-32 known answer ("123456789" -> 0xCBF43926), same as zlib.crc32. */
    EXPECT(interlock_crc32("123456789", 9) == 0xCBF43926u, "crc32 check value");

    /* The same scenario sequence the host client sends. */
    interlock_state_init(&st, home);

    c = make_cmd(1, 0.10f, 0.10f, 0.30f, 1000);   /* d=0.141 m, v=0.28, a=0.57 */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);
    EXPECT(fabsf(st.position_m[0] - 0.10f) < 1e-6f, "position updated on accept");

    c = make_cmd(2, -0.30f, 0.10f, 0.30f, 500);   /* d=0.4 m in 0.5 s: v=1.6 */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_VELOCITY);
    EXPECT(fabsf(st.position_m[0] - 0.10f) < 1e-6f, "position unchanged on reject");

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
    EXPECT_VERDICT(interlock_evaluate(&lim, &st, (const uint8_t *)&c, sizeof(c) - 4).verdict,
                   INTERLOCK_REJECT_MALFORMED);     /* truncated datagram */

    c = make_cmd(11, 0.0f, 0.0f, 0.30f, 0);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_DURATION);

    c = make_cmd(12, 0.0f, 0.0f, 0.30f, 2500);     /* back home, path avoids zone */
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_ACCEPT);

    /* Target inside the keep-out zone is rejected too. */
    c = make_cmd(13, 0.30f, 0.0f, 0.30f, 3000);
    EXPECT_VERDICT(run(&lim, &st, &c), INTERLOCK_REJECT_KEEPOUT);

    /* NULL / empty input must not crash. */
    EXPECT_VERDICT(interlock_evaluate(&lim, &st, NULL, 0).verdict, INTERLOCK_REJECT_MALFORMED);

    /* Geometry helper. */
    {
        const interlock_box_t b = { { 0, 0, 0 }, { 1, 1, 1 } };
        const float a0[3] = { -1, 0.5f, 0.5f }, a1[3] = { 2, 0.5f, 0.5f };
        const float b0[3] = { -1, 2, 0.5f },    b1[3] = { 2, 2, 0.5f };
        const float c0[3] = { 0.5f, 0.5f, 0.5f };
        EXPECT(interlock_segment_hits_box(a0, a1, &b), "segment through box");
        EXPECT(!interlock_segment_hits_box(b0, b1, &b), "segment beside box");
        EXPECT(interlock_segment_hits_box(c0, c0, &b), "point inside box");
    }

    printf("%d/%d checks passed\n", checks - failures, checks);
    return failures ? 1 : 0;
}
