/*
 * interlock_watchdog - decides, 100 times a second, whether the robot may move.
 *
 * Runs at the highest Interlock priority so the processes it watches cannot
 * starve it. Every 10 ms (QNX timer pulse) it checks:
 *   - the AI planner's heartbeat (forwarded by the validator as a pulse) is
 *     younger than INTERLOCK_HEARTBEAT_TIMEOUT_MS;
 *   - the validator is alive: a PING pulse to it must succeed. When a server
 *     process dies its channel is destroyed and sending to it fails.
 * If both hold, it sends an ENABLE pulse to the controller. Otherwise it sends
 * one FAULT pulse with the reason and then simply stops sending ENABLE, so the
 * controller brakes even if that FAULT pulse were lost.
 *
 * Usage: interlock_watchdog [-p priority] [-t heartbeat_timeout_ms]
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "interlock_ipc.h"
#include "interlock_qnx.h"
#include "interlock_rules.h"

int main(int argc, char *argv[])
{
    int prio = INTERLOCK_PRIO_WATCHDOG;
    unsigned hb_timeout_ms = INTERLOCK_HEARTBEAT_TIMEOUT_MS;
    int opt;

    while ((opt = getopt(argc, argv, "p:t:")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 't': hb_timeout_ms = (unsigned)atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-p priority] [-t heartbeat_timeout_ms]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    int rc = interlock_set_fifo_priority(prio);
    if (rc != EOK) {
        fprintf(stderr, "watchdog: cannot set priority %d: %s\n", prio, strerror(rc));
    }
    rc = interlock_lock_memory();   /* no page fault may delay a safety check */
    if (rc != EOK) {
        fprintf(stderr, "watchdog: mlockall failed: %s (continuing)\n", strerror(rc));
    }
    (void)interlock_uptime_ms();

    name_attach_t *attach = name_attach(NULL, INTERLOCK_WATCHDOG_NAME, 0);
    if (attach == NULL) {
        perror("watchdog: name_attach");
        return EXIT_FAILURE;
    }
    if (interlock_start_periodic_pulse(attach->chid, prio, INTERLOCK_PULSE_TICK,
                                       INTERLOCK_WATCHDOG_PERIOD_NS, NULL) == -1) {
        perror("watchdog: timer");
        return EXIT_FAILURE;
    }

    printf("interlock_watchdog: pid %d, prio %d, check every %u ms, heartbeat timeout %u ms\n",
           getpid(), prio, INTERLOCK_WATCHDOG_PERIOD_NS / 1000000u, hb_timeout_ms);
    fflush(stdout);

    int      ctrl_coid = -1;
    int      val_coid  = -1;
    int      hb_seen   = 0;
    uint64_t last_hb   = 0;
    int      hb_seq    = 0;
    int      reported  = -1;   /* last fault reason we logged / sent */
    uint64_t enables   = 0;

    for (;;) {
        interlock_ipc_msg_t msg;
        const rcvid_t rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            perror("watchdog: MsgReceive");
            break;
        }

        if (rcvid > 0) {
            /* name_open() from the validator sends _IO_CONNECT. */
            if (msg.type == _IO_CONNECT) {
                MsgReply(rcvid, EOK, NULL, 0);
            } else {
                MsgError(rcvid, ENOSYS);
            }
            continue;
        }

        switch (msg.pulse.code) {
        case INTERLOCK_PULSE_HEARTBEAT:
            last_hb = ClockCycles();
            hb_seen = 1;
            hb_seq  = msg.pulse.value.sival_int;
            continue;
        case _PULSE_CODE_DISCONNECT:
            ConnectDetach(msg.pulse.scoid);
            continue;
        case INTERLOCK_PULSE_TICK:
            break;
        default:
            continue;
        }

        /* ---- periodic check ---- */
        const uint64_t now = ClockCycles();

        if (ctrl_coid == -1) ctrl_coid = name_open(INTERLOCK_CONTROLLER_NAME, 0);
        if (val_coid == -1)  val_coid  = name_open(INTERLOCK_VALIDATOR_NAME, 0);

        int val_ok = 0;
        if (val_coid != -1) {
            if (MsgSendPulse(val_coid, -1, INTERLOCK_PULSE_PING, 0) == 0) {
                val_ok = 1;
            } else {
                name_close(val_coid);
                val_coid = -1;
            }
        }

        const uint64_t hb_age_ms = hb_seen ? interlock_cycles_to_ns(now - last_hb) / 1000000ull
                                           : UINT64_MAX;
        const int hb_ok = hb_seen && hb_age_ms <= hb_timeout_ms;

        const int fault = !val_ok ? INTERLOCK_FAULT_VALIDATOR_DOWN
                        : !hb_ok  ? INTERLOCK_FAULT_HEARTBEAT_LOST
                                  : INTERLOCK_FAULT_NONE;

        if (ctrl_coid != -1) {
            int ok;
            if (fault == INTERLOCK_FAULT_NONE) {
                ok = MsgSendPulse(ctrl_coid, -1, INTERLOCK_PULSE_ENABLE, 0) == 0;
                if (ok) enables++;
            } else if (fault != reported) {
                ok = MsgSendPulse(ctrl_coid, -1, INTERLOCK_PULSE_FAULT, fault) == 0;
            } else {
                ok = 1;   /* fault already sent; keep withholding ENABLE */
            }
            if (!ok) {
                name_close(ctrl_coid);
                ctrl_coid = -1;
            }
        }

        if (fault != reported) {
            if (fault == INTERLOCK_FAULT_NONE) {
                printf("[%9.1f ms] ALL CLEAR: heartbeat %d fresh, validator alive -> sending ENABLE\n",
                       interlock_uptime_ms(), hb_seq);
            } else if (fault == INTERLOCK_FAULT_HEARTBEAT_LOST && hb_seen) {
                printf("[%9.1f ms] FAULT HEARTBEAT_LOST: last heartbeat %d was %llu ms ago (timeout %u ms)\n",
                       interlock_uptime_ms(), hb_seq, (unsigned long long)hb_age_ms, hb_timeout_ms);
            } else {
                printf("[%9.1f ms] FAULT %s%s\n", interlock_uptime_ms(), interlock_fault_name((unsigned)fault),
                       hb_seen ? "" : " (no heartbeat received yet)");
            }
            if (ctrl_coid == -1) {
                printf("            (controller not reachable)\n");
            }
            fflush(stdout);
            reported = fault;
        }
    }

    name_detach(attach, 0);
    return EXIT_FAILURE;
}
