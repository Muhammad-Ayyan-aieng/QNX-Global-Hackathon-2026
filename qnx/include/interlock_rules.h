/*
 * interlock_rules.h - the safety rules. Pure C, no OS calls, so the exact same
 * code is unit-tested on the host (gcc) and runs on QNX (qcc).
 */
#ifndef INTERLOCK_RULES_H
#define INTERLOCK_RULES_H

#include <stddef.h>
#include <stdint.h>
#include "interlock_freshness.h"
#include "interlock_protocol.h"

typedef struct {
    float min[3];
    float max[3];
} interlock_box_t;

typedef struct {
    interlock_box_t workspace;       /* the arm's tool point must stay inside */
    interlock_box_t keepout;         /* e.g. operator zone: no path may enter */
    int             keepout_enabled;
    float           max_velocity_mps;
    float           max_accel_mps2;
    uint32_t        min_duration_ms;
    uint32_t        max_duration_ms;
    uint32_t        max_excess_delay_us; /* freshness: lateness vs best-seen delay */
} interlock_limits_t;

/* Validator state. position_m is refreshed from the controller (which owns the
 * real robot state) before every evaluation; the rules never move it. */
typedef struct {
    float             position_m[3];
    uint32_t          last_seq;      /* COMMAND and RESET */
    int               have_seq;
    uint32_t          last_hb_seq;   /* HEARTBEAT */
    int               have_hb_seq;
    interlock_fresh_t fresh;
} interlock_state_t;

typedef struct {
    interlock_verdict_t verdict;
    uint16_t            msg_type;    /* interlock_msg_type, 0 if unparseable */
    uint32_t            seq;         /* 0 if the message could not be parsed */
    float               measured;
    float               limit;
    float               target_m[3]; /* valid for an accepted COMMAND */
    uint32_t            duration_ms; /* valid for an accepted COMMAND */
} interlock_decision_t;

void interlock_default_limits(interlock_limits_t *lim);
void interlock_state_init(interlock_state_t *st, const float home_m[3]);

/*
 * Evaluate one raw datagram received at local time now_us (monotonic clock).
 * Rules are applied in a fixed order and the first violation wins.
 *
 * Results by message type when every check passes:
 *   COMMAND   -> ACCEPT (caller must still get the controller to execute it)
 *   RESET     -> ACCEPT (caller asks the controller to leave the safe state)
 *   HEARTBEAT -> HEARTBEAT_ACK (caller forwards it to the watchdog)
 *   STATUS    -> STATUS_ACK (read-only: no sequence or freshness checks)
 */
interlock_decision_t interlock_evaluate(const interlock_limits_t *lim,
                                        interlock_state_t *st,
                                        const uint8_t *buf, size_t len,
                                        uint64_t now_us);

/*
 * Run the rules `iterations` times on synthetic packets (valid, unsafe and
 * corrupted) using a private scratch state, so code and data are paged in and
 * caches are warm before the first real command. Returns how many synthetic
 * decisions matched their expected verdict (a self-test: should equal
 * 4 * iterations).
 */
int interlock_warm_up_rules(const interlock_limits_t *lim, int iterations);

const char *interlock_verdict_name(interlock_verdict_t v);
const char *interlock_mode_name(unsigned mode);
const char *interlock_fault_name(unsigned fault);

/* Exposed for tests: does the segment p0->p1 touch the (closed) box? */
int interlock_segment_hits_box(const float p0[3], const float p1[3],
                               const interlock_box_t *box);

#endif /* INTERLOCK_RULES_H */
