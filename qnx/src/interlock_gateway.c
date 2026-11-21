/*
 * interlock_gateway - the untrusted network edge of Interlock RT.
 *
 * Receives UDP datagrams from the host, forwards each one unparsed to
 * interlock_validator over QNX native message passing (MsgSend), and sends the
 * validator's reply back to the sender.
 *
 * Fail-closed: if the validator is not reachable (not started, crashed, or
 * killed), every command is answered with REJECT_UNAVAILABLE. Nothing is ever
 * approved without the validator.
 *
 * Usage: interlock_gateway [-u udp_port] [-p priority]
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/socket.h>

#include "interlock_crc32.h"
#include "interlock_ipc.h"

static void set_priority(int prio)
{
    struct sched_param param;
    memset(&param, 0, sizeof(param));
    param.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
    if (rc != EOK) {
        fprintf(stderr, "gateway: cannot set SCHED_FIFO priority %d: %s\n", prio, strerror(rc));
    }
}

static void unavailable_reply(interlock_reply_wire_t *r)
{
    memset(r, 0, sizeof(*r));
    r->magic   = INTERLOCK_MAGIC;
    r->version = INTERLOCK_VERSION;
    r->verdict = INTERLOCK_REJECT_UNAVAILABLE;
    r->mode    = INTERLOCK_MODE_UNKNOWN;
    r->fault   = INTERLOCK_FAULT_UNKNOWN;
    r->crc32   = interlock_crc32(r, offsetof(interlock_reply_wire_t, crc32));
}

int main(int argc, char *argv[])
{
    int port = INTERLOCK_UDP_PORT;
    int prio = 30;
    int opt;

    while ((opt = getopt(argc, argv, "u:p:")) != -1) {
        switch (opt) {
        case 'u': port = atoi(optarg); break;
        case 'p': prio = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-u udp_port] [-p priority]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    set_priority(prio);

    const int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == -1) {
        perror("gateway: socket");
        return EXIT_FAILURE;
    }

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        perror("gateway: bind");
        return EXIT_FAILURE;
    }

    printf("interlock_gateway: pid %d, prio %d, listening on udp/%d\n", getpid(), prio, port);
    fflush(stdout);

    int coid = -1;

    for (;;) {
        interlock_ipc_eval_t msg;
        struct sockaddr_in from;
        socklen_t fromlen = sizeof(from);

        const ssize_t n = recvfrom(sock, msg.data, sizeof(msg.data), 0,
                                   (struct sockaddr *)&from, &fromlen);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            perror("gateway: recvfrom");
            continue;
        }

        if (coid == -1) {
            coid = name_open(INTERLOCK_VALIDATOR_NAME, 0);
            if (coid == -1) {
                fprintf(stderr, "gateway: validator unavailable (%s), failing closed\n",
                        strerror(errno));
            }
        }

        interlock_reply_wire_t reply;
        int ok = 0;

        if (coid != -1) {
            msg.type    = INTERLOCK_IPC_EVALUATE;
            msg.subtype = 0;
            msg.len     = (uint32_t)n;
            const size_t send_len = offsetof(interlock_ipc_eval_t, data) + (size_t)n;

            if (MsgSend(coid, &msg, send_len, &reply, sizeof(reply)) == -1) {
                fprintf(stderr, "gateway: MsgSend failed (%s), failing closed\n", strerror(errno));
                name_close(coid);
                coid = -1;
            } else {
                ok = 1;
            }
        }

        if (!ok) {
            unavailable_reply(&reply);
        }

        if (sendto(sock, &reply, sizeof(reply), 0, (struct sockaddr *)&from, fromlen) == -1) {
            perror("gateway: sendto");
        }
    }
}
