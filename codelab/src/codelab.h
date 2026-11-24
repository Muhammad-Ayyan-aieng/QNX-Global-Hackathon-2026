/*
 * codelab.h - shared definitions for the QNX 8.0 message-passing codelab.
 *
 * The server and the client agree on a name and on the layout of the
 * messages they exchange. That is the whole "protocol".
 */
#ifndef CODELAB_H
#define CODELAB_H

#include <stdint.h>
#include <sys/iomsg.h>

/* The server registers this name; it appears as /dev/name/local/codelab_counter. */
#define COUNTER_NAME "codelab_counter"

/* Our own message types must be above _IO_MAX, so they never collide with the
 * standard I/O messages (open, read, write...) that QNX may also send. */
#define MSG_ADD (_IO_MAX + 1)

typedef struct {
    uint16_t type;      /* MSG_ADD */
    uint16_t pad;
    int32_t  amount;    /* how much to add to the counter */
} add_msg_t;

typedef struct {
    int64_t total;       /* counter value after the add */
    int32_t server_prio; /* priority the server thread ran at while handling it */
    int32_t pad;
} add_reply_t;

/* Set the calling thread to FIFO real-time scheduling at `prio`.
 * Returns 0 on success, or an errno value. */
#include <pthread.h>
#include <sched.h>
static inline int set_fifo_priority(int prio)
{
    struct sched_param sp = { .sched_priority = prio };
    return pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
}

static inline int current_priority(void)
{
    struct sched_param sp;
    int policy;
    pthread_getschedparam(pthread_self(), &policy, &sp);
    return sp.sched_priority;
}

#endif
