/*
 * interlock_validator - the trusted rule checker of Interlock RT.
 *
 * Runs as its own QNX process (own address space) and never touches the
 * network. It receives raw candidate messages from interlock_gateway over QNX
 * native message passing (MsgReceive/MsgReply) and:
 *   - asks the controller for the real robot state (MsgSend STATUS), which is
 *     the source of truth for position;
 *   - applies the safety rules (interlock_rules.c), timed with ClockCycles();
 *   - COMMAND accepted -> MsgSend EXECUTE to the controller (it may still
 *     refuse: busy or in safe state);
 *   - RESET accepted   -> MsgSend RESET to the controller;
 *   - HEARTBEAT valid  -> pulse to the watchdog.
 * If the controller is unreachable, nothing is approved (fail closed).
 *
 * Usage: interlock_validator [-p priority] [-q]
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "interlock_crc32.h"
#include "interlock_ipc.h"
#include "interlock_qnx.h"
#include "interlock_rules.h"

typedef struct {
    uint64_t total;
    uint64_t per_verdict[INTERLOCK_VERDICT_COUNT];
    uint64_t sum_ns;
    uint32_t max_ns;
} validator_stats_t;

static int ctrl_coid = -1;
static int wd_coid   = -1;

/* MsgSend to the controller, reconnecting once if needed. Returns 0 or -1. */
static int controller_call(const void *req, size_t req_len, void *rep, size_t rep_len)
{
    for (int attempt = 0; attempt < 2; attempt++) {
        if (ctrl_coid == -1) {
            ctrl_coid = name_open(INTERLOCK_CONTROLLER_NAME, 0);
            if (ctrl_coid == -1) {
                return -1;
            }
        }
        if (MsgSend(ctrl_coid, req, req_len, rep, rep_len) != -1) {
            return 0;
        }
        name_close(ctrl_coid);
        ctrl_coid = -1;
    }
    return -1;
}

static int controller_status(interlock_ipc_status_t *s)
{
    const interlock_ipc_hdr_t req = { INTERLOCK_IPC_STATUS, 0 };
    return controller_call(&req, sizeof(req), s, sizeof(*s));
}

static void forward_heartbeat(uint32_t seq)
{
    if (wd_coid == -1) {
        wd_coid = name_open(INTERLOCK_WATCHDOG_NAME, 0);
    }
    if (wd_coid != -1 && MsgSendPulse(wd_coid, -1, INTERLOCK_PULSE_HEARTBEAT, (int)seq) == -1) {
        name_close(wd_coid);
        wd_coid = -1;
    }
}

/* A fresh, non-zero, unpredictable session ID from the QNX random service. */
static uint32_t new_session_id(void)
{
    uint32_t id = 0;
    FILE *f = fopen("/dev/urandom", "rb");
    if (f) {
        if (fread(&id, sizeof(id), 1, f) != 1) id = 0;
        fclose(f);
    }
    if (id == 0) {   /* fallback: still unique per reset, not unpredictable */
        id = (uint32_t)(ClockCycles() ^ (ClockCycles() >> 32)) | 1u;
    }
    return id;
}

static void build_reply(interlock_reply_wire_t *r, const interlock_decision_t *d,
                        uint32_t ns, uint16_t mode, uint16_t fault, uint32_t session)
{
    memset(r, 0, sizeof(*r));
    r->magic       = INTERLOCK_MAGIC;
    r->version     = INTERLOCK_VERSION;
    r->verdict     = (uint16_t)d->verdict;
    r->seq         = d->seq;
    r->measured    = d->measured;
    r->limit       = d->limit;
    r->validate_ns = ns;
    r->mode        = mode;
    r->fault       = fault;
    r->session     = session;
    r->crc32       = interlock_crc32(r, offsetof(interlock_reply_wire_t, crc32));
}

int main(int argc, char *argv[])
{
    int prio = INTERLOCK_PRIO_VALIDATOR;
    int quiet = 0;
    int warm = 1;
    int opt;

    while ((opt = getopt(argc, argv, "p:qW")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'q': quiet = 1; break;
        case 'W': warm = 0; break;   /* measurement only: skip memory lock + warm-up */
        default:
            fprintf(stderr, "usage: %s [-p priority] [-q] [-W]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    int rc = interlock_set_fifo_priority(prio);
    if (rc != EOK) {
        fprintf(stderr, "validator: cannot set priority %d: %s\n", prio, strerror(rc));
    }
    (void)interlock_uptime_ms();

    interlock_limits_t limits;
    interlock_state_t state;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_default_limits(&limits);
    interlock_state_init(&state, home);

    /* Cold-start fix (M4): lock all memory and run the rules on synthetic
     * packets before registering, so the first real command does not pay for
     * page faults and first-touch costs. Uses a scratch state, so the real
     * sequence and freshness history start clean. */
    if (warm) {
        rc = interlock_lock_memory();
        if (rc != EOK) {
            fprintf(stderr, "validator: mlockall failed: %s (continuing)\n", strerror(rc));
        }
        const uint64_t w0 = ClockCycles();
        const int ok = interlock_warm_up_rules(&limits, 500);
        printf("validator: memory locked, rules warmed up in %llu us (self-test %d/2000)\n",
               (unsigned long long)(interlock_cycles_to_ns(ClockCycles() - w0) / 1000u), ok);
    } else {
        printf("validator: cold start (no memory lock, no warm-up)\n");
    }

    name_attach_t *attach = name_attach(NULL, INTERLOCK_VALIDATOR_NAME, 0);
    if (attach == NULL) {
        perror("validator: name_attach");
        return EXIT_FAILURE;
    }

    validator_stats_t stats;
    memset(&stats, 0, sizeof(stats));

    printf("interlock_validator: pid %d, chid %d, prio %d, registered as '%s', protocol v%u\n",
           getpid(), attach->chid, prio, INTERLOCK_VALIDATOR_NAME, INTERLOCK_VERSION);
    printf("limits: v<=%.2f m/s a<=%.2f m/s^2 workspace=[%.2f..%.2f]x[%.2f..%.2f]x[%.2f..%.2f] keepout=%s late<=%u ms\n",
           limits.max_velocity_mps, limits.max_accel_mps2,
           limits.workspace.min[0], limits.workspace.max[0],
           limits.workspace.min[1], limits.workspace.max[1],
           limits.workspace.min[2], limits.workspace.max[2],
           limits.keepout_enabled ? "on" : "off", limits.max_excess_delay_us / 1000u);
    fflush(stdout);

    for (;;) {
        interlock_ipc_msg_t msg;
        struct _msg_info info;

        const rcvid_t rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), &info);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            perror("validator: MsgReceive");
            break;
        }

        if (rcvid == 0) {
            /* PING pulses from the watchdog need no action: receiving them is
             * the point. A client that went away sends a disconnect pulse. */
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }

        if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (msg.type != INTERLOCK_IPC_EVALUATE) {
            MsgError(rcvid, (msg.type > _IO_BASE && msg.type <= _IO_MAX) ? ENOSYS : EINVAL);
            continue;
        }

        const size_t header = offsetof(interlock_ipc_eval_t, data);
        size_t len = msg.eval.len;
        const size_t received = info.msglen > 0 ? (size_t)info.msglen : 0;
        if (received < header || len > INTERLOCK_MAX_WIRE || len > received - header) {
            len = 0; /* inconsistent envelope: let the rules reject it as malformed */
        }

        /* The controller owns the robot state: read it first. */
        interlock_ipc_status_t st;
        const int ctrl_ok = controller_status(&st) == 0;
        if (ctrl_ok) {
            memcpy(state.position_m, st.position_m, sizeof(state.position_m));
            state.controller_mode = st.mode;   /* SAFE_STOP ends the planner session */
            /* M7: the person zone is the controller's, like the position. */
            state.person_present = (int)st.person_present;
            for (int i = 0; i < 2; i++) {
                state.person.min[i] = st.person_min_m[i];
                state.person.max[i] = st.person_max_m[i];
            }
        }

        const uint64_t now_us = interlock_now_us();
        const uint64_t t0 = ClockCycles();
        interlock_decision_t d =
            interlock_evaluate(&limits, &state, len ? msg.eval.data : NULL, len, now_us);
        const uint64_t t1 = ClockCycles();
        const uint64_t ns64 = interlock_cycles_to_ns(t1 - t0);
        const uint32_t ns = ns64 > UINT32_MAX ? UINT32_MAX : (uint32_t)ns64;

        /* Act on the decision. */
        uint32_t new_session = 0;   /* revealed only in the reply that opens it */
        if (d.verdict == INTERLOCK_HEARTBEAT_ACK) {
            forward_heartbeat(d.seq);
        } else if (d.verdict == INTERLOCK_PRESENCE_ACK) {
            /* M7: pass the validated sensor report to the controller, which
             * owns the person zone and checks it every 1 ms. */
            interlock_ipc_presence_t pr;
            memset(&pr, 0, sizeof(pr));
            pr.type    = INTERLOCK_IPC_PRESENCE;
            pr.present = (uint32_t)d.person_present;
            memcpy(pr.min_m, d.person_min, sizeof(pr.min_m));
            memcpy(pr.max_m, d.person_max, sizeof(pr.max_m));
            interlock_ipc_result_t res;
            if (controller_call(&pr, sizeof(pr), &res, sizeof(res)) != 0) {
                d.verdict = INTERLOCK_REJECT_UNAVAILABLE;
            }
        } else if (d.verdict == INTERLOCK_ACCEPT) {
            if (!ctrl_ok) {
                d.verdict = INTERLOCK_REJECT_UNAVAILABLE;
            } else if (d.msg_type == INTERLOCK_MSG_COMMAND) {
                interlock_ipc_execute_t ex;
                memset(&ex, 0, sizeof(ex));
                ex.type = INTERLOCK_IPC_EXECUTE;
                memcpy(ex.target_m, d.target_m, sizeof(ex.target_m));
                ex.duration_ms = d.duration_ms;
                interlock_ipc_result_t res;
                d.verdict = (controller_call(&ex, sizeof(ex), &res, sizeof(res)) == 0)
                                ? (interlock_verdict_t)res.verdict
                                : INTERLOCK_REJECT_UNAVAILABLE;
            } else if (d.msg_type == INTERLOCK_MSG_RESET) {
                const interlock_ipc_hdr_t req = { INTERLOCK_IPC_RESET, 0 };
                interlock_ipc_result_t res;
                d.verdict = (controller_call(&req, sizeof(req), &res, sizeof(res)) == 0)
                                ? (interlock_verdict_t)res.verdict
                                : INTERLOCK_REJECT_UNAVAILABLE;
                /* The controller left SAFE_STOP for this planner: it now owns the robot. */
                if (d.verdict == INTERLOCK_ACCEPT && d.opens_session) {
                    state.session = new_session_id();
                    state.have_session = 1;
                    state.controller_mode = INTERLOCK_MODE_NORMAL;
                    new_session = state.session;
                    printf("[%9.1f ms] new planner session opened\n", interlock_uptime_ms());
                }
            }
        }

        /* Report the controller's state after the action. */
        uint16_t mode = INTERLOCK_MODE_UNKNOWN, fault = INTERLOCK_FAULT_UNKNOWN;
        if (controller_status(&st) == 0) {
            mode  = st.mode;
            fault = st.fault;
            if (d.verdict == INTERLOCK_STATUS_ACK) {
                d.measured = st.speed_mps;
                d.limit    = (float)st.period_max_ns / 1000.0f; /* worst loop period, us */
            }
        }

        interlock_reply_wire_t reply;
        build_reply(&reply, &d, ns, mode, fault, new_session);
        MsgReply(rcvid, EOK, &reply, sizeof(reply));

        stats.total++;
        stats.per_verdict[d.verdict]++;
        stats.sum_ns += ns;
        if (ns > stats.max_ns) stats.max_ns = ns;

        const int noisy = d.verdict != INTERLOCK_HEARTBEAT_ACK && d.verdict != INTERLOCK_STATUS_ACK &&
                          d.verdict != INTERLOCK_PRESENCE_ACK;
        if (!quiet && noisy) {
            printf("[%9.1f ms] [seq %4u] %-19s measured=%8.3f limit=%8.3f %6u ns  mode=%s\n",
                   interlock_uptime_ms(), (unsigned)d.seq, interlock_verdict_name(d.verdict),
                   d.measured, d.limit, (unsigned)ns, interlock_mode_name(mode));
            fflush(stdout);
        }
    }

    name_detach(attach, 0);
    return EXIT_FAILURE;
}
