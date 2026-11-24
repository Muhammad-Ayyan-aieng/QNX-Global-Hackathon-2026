/*
 * ticker.c - step 8: a periodic real-time loop driven by timer pulses.
 *
 * Usage: ticker [priority] [period_us] [seconds]
 *
 * A QNX timer delivers a PULSE to our channel every period. We block in
 * MsgReceivePulse(), wake up on each tick, and measure how long each period
 * really was with ClockCycles(). At the end we print a small histogram.
 *
 * This is the skeleton of every control loop: the rest of the work would go
 * where the comment says "do the periodic work here".
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>
#include <time.h>

#include "codelab.h"

#define PULSE_TICK (_PULSE_CODE_MINAVAIL + 0)

int main(int argc, char *argv[])
{
    int prio      = argc > 1 ? atoi(argv[1]) : 30;
    int period_us = argc > 2 ? atoi(argv[2]) : 1000;
    int seconds   = argc > 3 ? atoi(argv[3]) : 5;

    int rc = set_fifo_priority(prio);
    if (rc != EOK) {
        fprintf(stderr, "ticker: cannot set priority %d: %s\n", prio, strerror(rc));
    }

    /* 1. A channel to receive on, and a connection to it for the timer to use. */
    int chid = ChannelCreate(0);
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);

    /* 2. "When the timer fires, send this pulse, at this priority." */
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, PULSE_TICK, 0);

    /* 3. A periodic timer on the monotonic clock. */
    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        perror("timer_create");
        return EXIT_FAILURE;
    }
    struct itimerspec its = {
        .it_value    = { 0, (long)period_us * 1000 },
        .it_interval = { 0, (long)period_us * 1000 },
    };
    timer_settime(timer, 0, &its, NULL);

    const double cps = (double)SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    const int    ticks = seconds * 1000000 / period_us;
    /* Histogram buckets, in multiples of the period. */
    const double edges[] = { 0.9, 1.1, 1.5, 2.0, 5.0 };
    const char  *labels[] = { "< 0.9", "0.9-1.1", "1.1-1.5", "1.5-2", "2-5", "> 5" };
    long hist[6] = { 0 };
    double min_us = 1e18, max_us = 0, sum_us = 0;
    uint64_t last = 0;

    printf("ticker: prio %d, period %d us, %d s ...\n", prio, period_us, seconds);
    fflush(stdout);

    for (int i = 0; i <= ticks; i++) {
        struct _pulse pulse;
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL) == -1) {
            perror("MsgReceivePulse");
            return EXIT_FAILURE;
        }
        uint64_t now = ClockCycles();
        /* ... do the periodic work here ... */
        if (i > 0) {
            double us = (double)(now - last) * 1e6 / cps;
            if (us < min_us) min_us = us;
            if (us > max_us) max_us = us;
            sum_us += us;
            int b = 0;
            while (b < 5 && us / period_us >= edges[b]) b++;
            hist[b]++;
        }
        last = now;
    }

    printf("periods: %d  mean %.1f us  min %.1f us  max %.1f us\n", ticks, sum_us / ticks, min_us, max_us);
    for (int b = 0; b < 6; b++) {
        printf("  %-8s x period: %7ld\n", labels[b], hist[b]);
    }
    return EXIT_SUCCESS;
}
