#include "interlock_qnx.h"

#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <string.h>

#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>
#include <sys/syspage.h>

int interlock_set_fifo_priority(int prio)
{
    struct sched_param param;
    memset(&param, 0, sizeof(param));
    param.sched_priority = prio;
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
}

int interlock_lock_memory(void)
{
    return mlockall(MCL_CURRENT | MCL_FUTURE) == 0 ? EOK : errno;
}

uint64_t interlock_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

double interlock_uptime_ms(void)
{
    /* CLOCK_MONOTONIC is system-wide, so timestamps from different Interlock
     * processes can be compared directly (e.g. watchdog fault -> controller brake). */
    return (double)interlock_now_us() / 1000.0;
}

uint64_t interlock_cycles_to_ns(uint64_t cycles)
{
    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    if (cps == 0) {
        return 0;
    }
    /* Split to avoid overflow for large deltas. */
    return (cycles / cps) * 1000000000ull + (cycles % cps) * 1000000000ull / cps;
}

double interlock_cycles_to_s(uint64_t cycles)
{
    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    return cps ? (double)cycles / (double)cps : 0.0;
}

int interlock_start_periodic_pulse(int chid, int prio, int code, uint32_t period_ns,
                                   timer_t *out_timer)
{
    const int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        return -1;
    }

    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, code, 0);

    timer_t timer;
    if (timer_create(CLOCK_MONOTONIC, &ev, &timer) == -1) {
        return -1;
    }

    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec     = 0;
    its.it_value.tv_nsec    = (long)period_ns;
    its.it_interval.tv_sec  = 0;
    its.it_interval.tv_nsec = (long)period_ns;
    if (timer_settime(timer, 0, &its, NULL) == -1) {
        return -1;
    }

    if (out_timer) {
        *out_timer = timer;
    }
    return 0;
}
