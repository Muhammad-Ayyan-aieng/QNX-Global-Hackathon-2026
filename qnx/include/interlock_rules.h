/*
 * interlock_rules.h - the safety rules. Pure C, no OS calls, so the exact same
 * code is unit-tested on the host (gcc) and runs on QNX (qcc).
 */
#ifndef INTERLOCK_RULES_H
#define INTERLOCK_RULES_H

#include <stddef.h>
#include <stdint.h>
#include "interlock_protocol.h"

typedef struct {
    float min[3];
    float max[3];
} interlock_box_t;

typedef struct {
    interlock_box_t workspace;       /* the arm's tool point must stay inside */
    interlock_box_t keepout;         /* e.g. operator zone: no path may enter */
    int            keepout_enabled;
    float          max_velocity_mps;
    float          max_accel_mps2;
    uint32_t       min_duration_ms;
    uint32_t       max_duration_ms;
} interlock_limits_t;

/* What Interlock believes about the robot. Owned by Interlock, never by the AI. */
typedef struct {
    float    position_m[3];
    uint32_t last_seq;
    int      have_seq;
} interlock_state_t;

typedef struct {
    interlock_verdict_t verdict;
    uint32_t           seq;      /* 0 if the command could not be parsed */
    float              measured;
    float              limit;
} interlock_decision_t;

void interlock_default_limits(interlock_limits_t *lim);
void interlock_state_init(interlock_state_t *st, const float home_m[3]);

/*
 * Evaluate one raw datagram. On ACCEPT the tracked position moves to the
 * target. Rules are applied in a fixed order and the first violation wins.
 */
interlock_decision_t interlock_evaluate(const interlock_limits_t *lim,
                                      interlock_state_t *st,
                                      const uint8_t *buf, size_t len);

const char *interlock_verdict_name(interlock_verdict_t v);

/* Exposed for tests: does the segment p0->p1 touch the (closed) box? */
int interlock_segment_hits_box(const float p0[3], const float p1[3],
                              const interlock_box_t *box);

#endif /* INTERLOCK_RULES_H */
