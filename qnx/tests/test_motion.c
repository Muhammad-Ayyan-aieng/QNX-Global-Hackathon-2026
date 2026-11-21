/* Host unit tests for the controller's motion model (interlock_motion.c). */
#include <math.h>
#include <string.h>

#include "interlock_motion.h"
#include "interlock_rules.h"
#include "test_util.h"

int test_failures = 0;
int test_checks   = 0;

static float dist3(const float a[3], const float b[3])
{
    float s = 0.0f;
    for (int i = 0; i < 3; i++) s += (a[i] - b[i]) * (a[i] - b[i]);
    return sqrtf(s);
}

static void run_for(interlock_motion_t *m, float seconds, float dt, float *peak_speed)
{
    for (float t = 0.0f; t < seconds; t += dt) {
        interlock_motion_step(m, dt);
        if (peak_speed && m->speed > *peak_speed) *peak_speed = m->speed;
    }
}

void test_motion_all(void)
{
    const float home[3]   = { 0.0f, 0.0f, 0.3f };
    const float target[3] = { 0.3f, 0.4f, 0.3f };   /* d = 0.5 m */
    const float dt = 0.001f;
    interlock_motion_t m;

    /* A full move: ends exactly at the target, peak speed = 2d/T. */
    interlock_motion_init(&m, home, 1.0f);
    EXPECT(interlock_motion_start(&m, target, 2.0f) == 0, "start move");
    EXPECT(interlock_motion_start(&m, target, 2.0f) == -1, "second start while moving is refused");
    float peak = 0.0f;
    run_for(&m, 2.05f, dt, &peak);
    EXPECT(!m.moving, "move finished");
    EXPECT_NEAR(dist3(m.pos, target), 0.0, 1e-5, "ends at target");
    EXPECT_NEAR(peak, 2.0 * 0.5 / 2.0, 0.002, "peak speed 2d/T");
    EXPECT_NEAR(m.speed, 0.0, 1e-6, "ends at rest");

    /* Halfway in time = halfway in distance (symmetric profile). */
    interlock_motion_init(&m, home, 1.0f);
    interlock_motion_start(&m, target, 2.0f);
    run_for(&m, 1.0f, dt, NULL);
    EXPECT_NEAR(dist3(m.pos, home), 0.25, 0.002, "half time -> half distance");

    /* Braking at peak speed v=0.5 m/s with 1 m/s^2: stops in 0.5 s over v^2/2a = 0.125 m,
     * and stays on the validated segment. */
    const float b0[3] = { m.pos[0], m.pos[1], m.pos[2] };
    const float v0 = m.speed;
    interlock_motion_brake(&m);
    float t_stop = 0.0f;
    while (m.moving && t_stop < 2.0f) {
        interlock_motion_step(&m, dt);
        t_stop += dt;
    }
    EXPECT(!m.moving && m.speed == 0.0f, "braking ends at rest");
    EXPECT_NEAR(t_stop, v0 / 1.0, 0.003, "braking time v/a");
    EXPECT_NEAR(dist3(m.pos, b0), (double)v0 * v0 / 2.0, 0.002, "braking distance v^2/2a");
    EXPECT(dist3(m.pos, home) + dist3(m.pos, target) - dist3(home, target) < 1e-4f,
           "braking stays on the segment");

    /* Braking near the end is clamped to the segment end: never overshoots. */
    interlock_motion_init(&m, home, 0.1f);           /* weak brake */
    interlock_motion_start(&m, target, 2.0f);
    run_for(&m, 1.9f, dt, NULL);
    interlock_motion_brake(&m);
    run_for(&m, 3.0f, dt, NULL);
    EXPECT(!m.moving, "weak brake still stops");
    EXPECT(dist3(m.pos, home) <= 0.5f + 1e-5f, "no overshoot past target");

    /* Brake while idle has no effect; a new move can start after stopping. */
    interlock_motion_brake(&m);
    EXPECT(!m.braking, "brake when idle is a no-op");
    EXPECT(interlock_motion_start(&m, home, 1.0f) == 0, "new move after stop");
}
