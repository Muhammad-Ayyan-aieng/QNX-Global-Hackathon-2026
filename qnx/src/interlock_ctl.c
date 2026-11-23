/*
 * interlock_ctl - small on-target tool for measurements (M4).
 *
 *   interlock_ctl status        controller status incl. control-loop histogram
 *   interlock_ctl stats         same, one machine-readable line (key=value)
 *   interlock_ctl reset-stats   zero the controller's timing statistics
 *   interlock_ctl now           print CLOCK_MONOTONIC in ms (to timestamp tests)
 *
 * It talks to the controller over QNX message passing (name_open + MsgSend),
 * like every other Interlock process. It cannot move the robot or change
 * limits: STATS_RESET only zeroes counters.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "interlock_ipc.h"
#include "interlock_qnx.h"
#include "interlock_rules.h"

static int call(uint16_t type, void *reply, size_t reply_len)
{
    const int coid = name_open(INTERLOCK_CONTROLLER_NAME, 0);
    if (coid == -1) {
        fprintf(stderr, "interlock_ctl: controller not reachable: %s\n", strerror(errno));
        return -1;
    }
    const interlock_ipc_hdr_t req = { type, 0 };
    const long rc = MsgSend(coid, &req, sizeof(req), reply, reply_len);
    name_close(coid);
    if (rc == -1) {
        fprintf(stderr, "interlock_ctl: MsgSend failed: %s\n", strerror(errno));
        return -1;
    }
    return 0;
}

int main(int argc, char *argv[])
{
    const char *cmd = argc > 1 ? argv[1] : "status";

    if (strcmp(cmd, "now") == 0) {
        printf("%.3f\n", interlock_uptime_ms());
        return 0;
    }
    if (strcmp(cmd, "reset-stats") == 0) {
        interlock_ipc_result_t r;
        if (call(INTERLOCK_IPC_STATS_RESET, &r, sizeof(r)) != 0) return 1;
        printf("timing statistics reset\n");
        return 0;
    }

    interlock_ipc_status_t s;
    if (call(INTERLOCK_IPC_STATUS, &s, sizeof(s)) != 0) return 1;
    const double mean_us = s.period_count ? (double)s.period_sum_ns / (double)s.period_count / 1000.0 : 0.0;

    if (strcmp(cmd, "stats") == 0) {
        printf("mode=%s fault=%s ticks=%llu count=%llu mean_us=%.1f min_us=%.1f max_us=%.1f overruns=%u",
               interlock_mode_name(s.mode), interlock_fault_name(s.fault),
               (unsigned long long)s.ticks, (unsigned long long)s.period_count, mean_us,
               s.period_min_ns / 1000.0, s.period_max_ns / 1000.0, (unsigned)s.overruns);
        for (int b = 0; b < INTERLOCK_PERIOD_BUCKETS; b++) {
            printf(" h%d=%u", b, (unsigned)s.period_hist[b]);
        }
        printf("\n");
        return 0;
    }

    if (strcmp(cmd, "status") != 0) {
        fprintf(stderr, "usage: %s [status|stats|reset-stats|now]\n", argv[0]);
        return 2;
    }
    printf("mode %s, fault %s, %llu ticks, %llu moves\n", interlock_mode_name(s.mode),
           interlock_fault_name(s.fault), (unsigned long long)s.ticks,
           (unsigned long long)s.moves_executed);
    printf("control loop over %llu periods: mean %.1f us, min %.1f us, max %.1f us, overruns %u\n",
           (unsigned long long)s.period_count, mean_us, s.period_min_ns / 1000.0,
           s.period_max_ns / 1000.0, (unsigned)s.overruns);
    uint32_t lo = 0;
    for (int b = 0; b < INTERLOCK_PERIOD_BUCKETS; b++) {
        const uint32_t hi = interlock_period_bucket_us[b];
        const double pct = s.period_count ? 100.0 * s.period_hist[b] / (double)s.period_count : 0.0;
        if (hi == UINT32_MAX) {
            printf("  > %6u us      : %10u  (%6.3f %%)\n", lo, (unsigned)s.period_hist[b], pct);
        } else {
            printf("  %6u-%6u us : %10u  (%6.3f %%)\n", lo, hi, (unsigned)s.period_hist[b], pct);
        }
        lo = hi;
    }
    return 0;
}
