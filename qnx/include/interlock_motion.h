/*
 * interlock_motion.h - motion model executed by the QNX controller.
 *
 * Straight-line moves with a triangular velocity profile (accelerate for T/2,
 * decelerate for T/2), the same profile the validator uses to derive peak
 * velocity 2d/T and acceleration 4d/T^2.
 *
 * Braking decelerates along the *same* validated segment at the configured
 * maximum deceleration and is clamped to the segment end, so a braking robot
 * never leaves the path that was approved.
 *
 * Pure C, no OS calls: unit-tested on the host.
 */
#ifndef INTERLOCK_MOTION_H
#define INTERLOCK_MOTION_H

typedef struct {
    float pos[3];      /* current position, metres */
    float speed;       /* current speed along the path, m/s (>= 0) */
    int   moving;      /* executing a move (including while braking) */
    int   braking;

    /* active segment */
    float start[3];
    float dir[3];      /* unit vector */
    float dist;        /* segment length d */
    float duration;    /* planned time T, seconds */
    float elapsed;     /* time since start, seconds */
    float s;           /* distance travelled along the segment */

    float max_decel;   /* braking deceleration, m/s^2 */
} interlock_motion_t;

void interlock_motion_init(interlock_motion_t *m, const float home[3], float max_decel);

/* Start a move. Returns 0, or -1 if a move (or braking) is still in progress. */
int interlock_motion_start(interlock_motion_t *m, const float target[3], float duration_s);

/* Advance the model by dt seconds. */
void interlock_motion_step(interlock_motion_t *m, float dt);

/* Begin braking now. No effect if not moving. */
void interlock_motion_brake(interlock_motion_t *m);

#endif
