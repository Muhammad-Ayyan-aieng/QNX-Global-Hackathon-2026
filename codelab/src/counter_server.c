/*
 * counter_server.c - step 7: a QNX message-passing server.
 *
 * It registers a name, then loops forever:
 *   MsgReceive()  - block until a client sends something (or a pulse arrives)
 *   handle it
 *   MsgReply()    - unblock that client with the answer
 *
 * There are no sockets, no locks and no polling: the kernel copies the message
 * from the client straight into our buffer and back.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "codelab.h"

int main(void)
{
    /* Create a channel and publish its name. Clients find it with name_open(). */
    name_attach_t *att = name_attach(NULL, COUNTER_NAME, 0);
    if (att == NULL) {
        perror("name_attach");
        return EXIT_FAILURE;
    }
    printf("server: listening as /dev/name/local/%s (pid %d)\n", COUNTER_NAME, getpid());
    fflush(stdout);

    int64_t total = 0;
    for (;;) {
        /* Everything we can receive, overlaid in one buffer. */
        union {
            uint16_t          type;
            struct _pulse     pulse;
            struct _io_connect connect;
            add_msg_t         add;
        } msg;

        int rcvid = MsgReceive(att->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            perror("MsgReceive");
            break;
        }

        if (rcvid == 0) {
            /* rcvid 0 means a pulse: a small one-way notification. Nobody waits for a reply. */
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                /* QNX tells us a client went away (closed, exited or crashed). */
                printf("server: client disconnected\n");
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }

        /* name_open() sends an _IO_CONNECT message first; accept it. */
        if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }

        if (msg.type == MSG_ADD) {
            total += msg.add.amount;
            add_reply_t reply = { .total = total, .server_prio = current_priority() };
            MsgReply(rcvid, EOK, &reply, sizeof(reply));   /* unblocks the client */
            continue;
        }

        /* Anything else (other I/O messages): politely refuse. */
        MsgError(rcvid, ENOSYS);
    }
    name_detach(att, 0);
    return EXIT_FAILURE;
}
