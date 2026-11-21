/*
 * interlock_freshness.h - detect late messages without synchronised clocks.
 *
 * Every authentic message carries the sender's clock (sent_us). For each one we
 * look at   sample = local_now_us - sent_us
 * which equals (clock offset + one-way delay). We do not know the offset, and in
 * practice the two clocks do not even tick at the same rate: measured between
 * QNX in QEMU (nested in WSL2) and the host, the rates differed by 7-9 %.
 *
 * So we model the recent on-time samples as a straight line in local time
 * (least squares: offset + drift rate) and measure each new message against it:
 *     excess = (sample - fitted line) - (lowest residual seen recently)
 * A message's excess is how much later it arrived than the best recent
 * delivery, with clock offset and drift removed. Computed entirely by
 * Interlock, no clock synchronisation needed.
 *
 * Only on-time messages are recorded, so a late message can never skew the
 * reference. History older than INTERLOCK_FRESH_SPAN_US expires, so the
 * estimator recovers by itself. Limitation: it detects messages that are late
 * *relative to recent deliveries*; a link that is permanently slow is caught
 * by the heartbeat timeout instead.
 *
 * Pure C, no OS calls: unit-tested on the host.
 */
#ifndef INTERLOCK_FRESHNESS_H
#define INTERLOCK_FRESHNESS_H

#include <stdint.h>

#define INTERLOCK_FRESH_WINDOW   64        /* samples kept */
#define INTERLOCK_FRESH_SPAN_US  2000000u  /* only the last 2 s are used */
#define INTERLOCK_FRESH_MIN_FIT_SPAN_US 500000u /* need 0.5 s of data to fit drift */
#define INTERLOCK_FRESH_MAX_DRIFT 0.2      /* |rate difference| clamp: 20 % */

typedef struct {
    uint64_t local_us[INTERLOCK_FRESH_WINDOW];
    int64_t  sample_us[INTERLOCK_FRESH_WINDOW];
    unsigned count;
    unsigned next;
    double   last_drift;   /* last fitted rate difference, for diagnostics */
} interlock_fresh_t;

void interlock_fresh_init(interlock_fresh_t *f);

/* Excess delay (microseconds, >= 0) of a message received at local_now_us
 * that was sent at sent_us. Does not change the history. */
int64_t interlock_fresh_excess(interlock_fresh_t *f, uint64_t local_now_us, uint64_t sent_us);

/* Record an on-time message in the history. */
void interlock_fresh_record(interlock_fresh_t *f, uint64_t local_now_us, uint64_t sent_us);

#endif
