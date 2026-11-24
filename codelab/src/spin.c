/*
 * spin.c - step 8: a CPU hog, to see QNX priorities at work.
 *
 * Usage: spin [priority] [threads] [seconds]
 *
 * Starts `threads` busy-looping threads at FIFO `priority` for `seconds`.
 * Anything at a LOWER priority gets no CPU on the cores they occupy; anything
 * at a HIGHER priority is not affected at all.
 *
 * Careful: a hog above sshd's priority (about 10) on every core makes your SSH
 * session freeze until it ends. That is expected; it stops by itself.
 */
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "codelab.h"

static int seconds = 3;

static void *burn(void *arg)
{
    (void)arg;
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    volatile unsigned long x = 0;
    do {
        for (int i = 0; i < 100000; i++) x++;
        clock_gettime(CLOCK_MONOTONIC, &now);
    } while (now.tv_sec - start.tv_sec < seconds);
    return NULL;
}

int main(int argc, char *argv[])
{
    int prio    = argc > 1 ? atoi(argv[1]) : 20;
    int threads = argc > 2 ? atoi(argv[2]) : 2;
    seconds     = argc > 3 ? atoi(argv[3]) : 3;
    if (threads < 1 || threads > 16) threads = 2;

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param sp = { .sched_priority = prio };
    pthread_attr_setschedparam(&attr, &sp);

    printf("spin: %d threads at prio %d for %d s\n", threads, prio, seconds);
    fflush(stdout);
    pthread_t t[16];
    for (int i = 0; i < threads; i++) {
        int rc = pthread_create(&t[i], &attr, burn, NULL);
        if (rc != EOK) {
            fprintf(stderr, "spin: pthread_create: %s\n", strerror(rc));
            return EXIT_FAILURE;
        }
    }
    for (int i = 0; i < threads; i++) pthread_join(t[i], NULL);
    printf("spin: done\n");
    return EXIT_SUCCESS;
}
