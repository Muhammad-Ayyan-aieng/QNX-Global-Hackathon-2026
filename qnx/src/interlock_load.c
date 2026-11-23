/*
 * interlock_load - CPU load generator for the M4 priority experiments.
 *
 *   interlock_load -p <priority> [-t <threads>] [-s <seconds>]
 *
 * Starts <threads> busy-looping threads at SCHED_FIFO <priority> for <seconds>
 * (default 2 threads, 10 s), then exits. With as many threads as CPUs, every
 * thread below <priority> gets no CPU at all for that time - which is exactly
 * what we want to measure: which Interlock processes keep their timing, and
 * whether the system still fails safe when they do not.
 *
 * The busy loop checks ClockCycles() itself, so the load always ends on time
 * even if it starves everything else (including the shell that started it).
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/neutrino.h>
#include <sys/syspage.h>

static int      g_prio = 10;
static uint64_t g_end_cycles;

static void *spin(void *arg)
{
    (void)arg;
    struct sched_param p;
    memset(&p, 0, sizeof(p));
    p.sched_priority = g_prio;
    pthread_setschedparam(pthread_self(), SCHED_FIFO, &p);
    volatile uint64_t n = 0;
    while (ClockCycles() < g_end_cycles) {
        n++;
    }
    return NULL;
}

int main(int argc, char *argv[])
{
    int threads = 2;
    double seconds = 10.0;
    int opt;
    while ((opt = getopt(argc, argv, "p:t:s:")) != -1) {
        switch (opt) {
        case 'p': g_prio = atoi(optarg); break;
        case 't': threads = atoi(optarg); break;
        case 's': seconds = atof(optarg); break;
        default:
            fprintf(stderr, "usage: %s -p priority [-t threads] [-s seconds]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }
    if (threads < 1 || threads > 64 || seconds <= 0 || seconds > 120) {
        fprintf(stderr, "interlock_load: threads 1..64, seconds 0..120\n");
        return EXIT_FAILURE;
    }

    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    g_end_cycles = ClockCycles() + (uint64_t)(seconds * (double)cps);
    printf("interlock_load: %d thread(s) at SCHED_FIFO %d for %.1f s\n", threads, g_prio, seconds);
    fflush(stdout);

    pthread_t tid[64];
    for (int i = 0; i < threads; i++) {
        if (pthread_create(&tid[i], NULL, spin, NULL) != 0) {
            perror("interlock_load: pthread_create");
            return EXIT_FAILURE;
        }
    }
    for (int i = 0; i < threads; i++) {
        pthread_join(tid[i], NULL);
    }
    printf("interlock_load: done\n");
    return EXIT_SUCCESS;
}
