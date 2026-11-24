/*
 * counter_client.c - step 7: a QNX message-passing client.
 *
 * Usage: counter_client [priority] [count]
 *
 * Finds the server by name, sends `count` ADD messages and prints:
 *   - the running total the server replied with,
 *   - the priority the SERVER ran at while handling our message,
 *   - the round-trip time, measured with the CPU cycle counter.
 *
 * Run it at different priorities and watch the server's priority follow ours:
 * that is QNX priority inheritance.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

#include "codelab.h"

int main(int argc, char *argv[])
{
    int prio  = argc > 1 ? atoi(argv[1]) : 10;
    int count = argc > 2 ? atoi(argv[2]) : 5;

    int rc = set_fifo_priority(prio);
    if (rc != EOK) {
        fprintf(stderr, "client: cannot set priority %d: %s\n", prio, strerror(rc));
    }

    int coid = name_open(COUNTER_NAME, 0);
    if (coid == -1) {
        perror("client: name_open (is counter_server running?)");
        return EXIT_FAILURE;
    }

    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    for (int i = 1; i <= count; i++) {
        add_msg_t   msg = { .type = MSG_ADD, .amount = i };
        add_reply_t reply;

        uint64_t t0 = ClockCycles();
        /* Send, and block until the server replies. */
        if (MsgSend(coid, &msg, sizeof(msg), &reply, sizeof(reply)) == -1) {
            /* The server died or refused: fail safely instead of guessing. */
            perror("client: MsgSend");
            return 2;
        }
        uint64_t t1 = ClockCycles();

        printf("client (prio %d): add %d -> total %lld | server ran at prio %d | round trip %.1f us\n",
               current_priority(), i, (long long)reply.total, reply.server_prio,
               (double)(t1 - t0) * 1e6 / (double)cps);
    }
    name_close(coid);
    return EXIT_SUCCESS;
}
