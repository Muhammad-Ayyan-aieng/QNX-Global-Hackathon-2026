/*
 * interlock_validator - the trusted safety core of Interlock RT.
 *
 * Runs as its own QNX process (own address space). It never touches the
 * network: it only receives raw candidate commands over QNX native message
 * passing (MsgReceive/MsgReply) from interlock_gateway, applies the safety
 * rules, and replies with a decision. Validation time is measured with
 * ClockCycles().
 *
 * Note on priorities: by default a QNX server thread inherits the priority of
 * the client whose message it is handling (priority inheritance across
 * MsgSend). The -p option sets the priority the validator idles at.
 *
 * Usage: interlock_validator [-p priority] [-q]
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/dispatch.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

#include "interlock_crc32.h"
#include "interlock_ipc.h"
#include "interlock_rules.h"

typedef struct {
    uint64_t total;
    uint64_t per_verdict[INTERLOCK_VERDICT_COUNT];
    uint64_t sum_ns;
    uint32_t max_ns;
} validator_stats_t;

static void set_priority(int prio)
{
    struct sched_param param;
    memset(&param, 0, sizeof(param));
    param.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), SCHED_FIFO, &param);
    if (rc != EOK) {
        fprintf(stderr, "validator: cannot set SCHED_FIFO priority %d: %s\n", prio, strerror(rc));
    }
}

static uint32_t cycles_to_ns(uint64_t cycles)
{
    const uint64_t cps = SYSPAGE_ENTRY(qtime)->cycles_per_sec;
    if (cps == 0) {
        return 0;
    }
    const uint64_t ns = cycles * 1000000000ull / cps;
    return ns > UINT32_MAX ? UINT32_MAX : (uint32_t)ns;
}

static void build_reply(interlock_reply_wire_t *r, const interlock_decision_t *d, uint32_t ns)
{
    memset(r, 0, sizeof(*r));
    r->magic       = INTERLOCK_MAGIC;
    r->version     = INTERLOCK_VERSION;
    r->verdict     = (uint16_t)d->verdict;
    r->seq         = d->seq;
    r->measured    = d->measured;
    r->limit       = d->limit;
    r->validate_ns = ns;
    r->crc32       = interlock_crc32(r, offsetof(interlock_reply_wire_t, crc32));
}

int main(int argc, char *argv[])
{
    int prio = 40;
    int quiet = 0;
    int opt;

    while ((opt = getopt(argc, argv, "p:q")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'q': quiet = 1; break;
        default:
            fprintf(stderr, "usage: %s [-p priority] [-q]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    set_priority(prio);

    name_attach_t *attach = name_attach(NULL, INTERLOCK_VALIDATOR_NAME, 0);
    if (attach == NULL) {
        perror("validator: name_attach");
        return EXIT_FAILURE;
    }

    interlock_limits_t limits;
    interlock_state_t state;
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_default_limits(&limits);
    interlock_state_init(&state, home);

    validator_stats_t stats;
    memset(&stats, 0, sizeof(stats));

    printf("interlock_validator: pid %d, chid %d, prio %d, registered as '%s'\n",
           getpid(), attach->chid, prio, INTERLOCK_VALIDATOR_NAME);
    printf("limits: v<=%.2f m/s a<=%.2f m/s^2 workspace=[%.2f..%.2f]x[%.2f..%.2f]x[%.2f..%.2f] keepout=%s\n",
           limits.max_velocity_mps, limits.max_accel_mps2,
           limits.workspace.min[0], limits.workspace.max[0],
           limits.workspace.min[1], limits.workspace.max[1],
           limits.workspace.min[2], limits.workspace.max[2],
           limits.keepout_enabled ? "on" : "off");
    fflush(stdout);

    for (;;) {
        interlock_ipc_msg_t msg;
        struct _msg_info info;

        const rcvid_t rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), &info);
        if (rcvid == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("validator: MsgReceive");
            break;
        }

        if (rcvid == 0) {
            /* Pulse. A client that called name_open() and then went away. */
            if (msg.pulse.code == _PULSE_CODE_DISCONNECT) {
                ConnectDetach(msg.pulse.scoid);
            }
            continue;
        }

        /* name_open() sends an _IO_CONNECT; accept it. Refuse other I/O messages. */
        if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }
        if (msg.type > _IO_BASE && msg.type <= _IO_MAX) {
            MsgError(rcvid, ENOSYS);
            continue;
        }
        if (msg.type != INTERLOCK_IPC_EVALUATE) {
            MsgError(rcvid, EINVAL);
            continue;
        }

        const size_t header = offsetof(interlock_ipc_eval_t, data);
        size_t len = msg.eval.len;
        const size_t received = info.msglen > 0 ? (size_t)info.msglen : 0;
        if (received < header || len > INTERLOCK_MAX_WIRE || len > received - header) {
            len = 0; /* inconsistent envelope: let the rules reject it as malformed */
        }

        const uint64_t t0 = ClockCycles();
        const interlock_decision_t d =
            interlock_evaluate(&limits, &state, len ? msg.eval.data : NULL, len);
        const uint64_t t1 = ClockCycles();
        const uint32_t ns = cycles_to_ns(t1 - t0);

        interlock_reply_wire_t reply;
        build_reply(&reply, &d, ns);
        MsgReply(rcvid, EOK, &reply, sizeof(reply));

        stats.total++;
        stats.per_verdict[d.verdict]++;
        stats.sum_ns += ns;
        if (ns > stats.max_ns) {
            stats.max_ns = ns;
        }

        if (!quiet) {
            printf("[seq %4u] %-18s measured=%8.3f limit=%8.3f  %6u ns  pos=(%.3f, %.3f, %.3f)\n",
                   (unsigned)d.seq, interlock_verdict_name(d.verdict), d.measured, d.limit,
                   (unsigned)ns, state.position_m[0], state.position_m[1], state.position_m[2]);
            if (stats.total % 10 == 0) {
                printf("  stats: %llu decisions, %llu accepted, avg %llu ns, max %u ns\n",
                       (unsigned long long)stats.total,
                       (unsigned long long)stats.per_verdict[INTERLOCK_ACCEPT],
                       (unsigned long long)(stats.sum_ns / stats.total),
                       (unsigned)stats.max_ns);
            }
            fflush(stdout);
        }
    }

    name_detach(attach, 0);
    return EXIT_FAILURE;
}
