/*
 * interlock_telemetry - streams the robot's real state to the host, read-only.
 *
 * Every 20 ms (50 Hz) it asks the controller for its STATUS over QNX message
 * passing and sends a 104-byte TELEMETRY datagram to each subscriber. Hosts
 * subscribe by sending a SUBSCRIBE message to UDP port 5556 and must renew it
 * at least every INTERLOCK_SUB_TTL_US, so dead viewers drop out by themselves.
 *
 * This is how the simulator and dashboard see the robot: they draw only what
 * the QNX controller reports, never what the AI asked for. Nothing received
 * here can change the robot or the limits.
 *
 * Usage: interlock_telemetry [-p priority] [-u udp_port]
 */
#include <errno.h>
#include <poll.h>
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
#include "interlock_qnx.h"

#define TELEMETRY_PERIOD_US 20000u     /* 50 Hz */
#define INTERLOCK_SUB_TTL_US 10000000u /* subscription lasts 10 s unless renewed */
#define MAX_SUBSCRIBERS 4

typedef struct {
    struct sockaddr_in addr;
    uint64_t           expires_us;
    int                used;
} subscriber_t;

static int ctrl_coid = -1;

static int read_status(interlock_ipc_status_t *s)
{
    const interlock_ipc_hdr_t req = { INTERLOCK_IPC_STATUS, 0 };
    for (int attempt = 0; attempt < 2; attempt++) {
        if (ctrl_coid == -1) {
            ctrl_coid = name_open(INTERLOCK_CONTROLLER_NAME, 0);
            if (ctrl_coid == -1) return -1;
        }
        if (MsgSend(ctrl_coid, &req, sizeof(req), s, sizeof(*s)) != -1) return 0;
        name_close(ctrl_coid);
        ctrl_coid = -1;
    }
    return -1;
}

static int valid_subscribe(const uint8_t *buf, ssize_t len)
{
    interlock_ctrl_wire_t m;
    if (len != (ssize_t)sizeof(m)) return 0;
    memcpy(&m, buf, sizeof(m));
    return m.magic == INTERLOCK_MAGIC && m.version == INTERLOCK_VERSION &&
           m.type == INTERLOCK_MSG_SUBSCRIBE &&
           m.crc32 == interlock_crc32(&m, offsetof(interlock_ctrl_wire_t, crc32));
}

static void add_subscriber(subscriber_t *subs, const struct sockaddr_in *from, uint64_t now)
{
    int slot = -1;
    for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
        if (subs[i].used && subs[i].addr.sin_addr.s_addr == from->sin_addr.s_addr &&
            subs[i].addr.sin_port == from->sin_port) {
            slot = i;   /* renewal */
            break;
        }
    }
    if (slot < 0) {
        uint64_t oldest = UINT64_MAX;
        for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
            if (!subs[i].used) { slot = i; break; }
            if (subs[i].expires_us < oldest) { oldest = subs[i].expires_us; slot = i; }
        }
        char ip[INET_ADDRSTRLEN];
        inet_ntop(AF_INET, &from->sin_addr, ip, sizeof(ip));
        printf("[%9.1f ms] subscriber %s:%u added\n", interlock_uptime_ms(), ip, ntohs(from->sin_port));
        fflush(stdout);
    }
    subs[slot].addr       = *from;
    subs[slot].expires_us = now + INTERLOCK_SUB_TTL_US;
    subs[slot].used       = 1;
}

int main(int argc, char *argv[])
{
    int prio = 20;
    int port = INTERLOCK_TELEMETRY_PORT;
    int opt;

    while ((opt = getopt(argc, argv, "p:u:")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'u': port = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-p priority] [-u udp_port]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    int rc = interlock_set_fifo_priority(prio);
    if (rc != EOK) {
        fprintf(stderr, "telemetry: cannot set priority %d: %s\n", prio, strerror(rc));
    }

    const int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock == -1) {
        perror("telemetry: socket");
        return EXIT_FAILURE;
    }
    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family      = AF_INET;
    addr.sin_port        = htons((uint16_t)port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(sock, (struct sockaddr *)&addr, sizeof(addr)) == -1) {
        perror("telemetry: bind");
        return EXIT_FAILURE;
    }

    printf("interlock_telemetry: pid %d, prio %d, udp/%d, %u Hz to up to %d subscribers\n",
           getpid(), prio, port, 1000000u / TELEMETRY_PERIOD_US, MAX_SUBSCRIBERS);
    fflush(stdout);

    subscriber_t subs[MAX_SUBSCRIBERS];
    memset(subs, 0, sizeof(subs));
    uint32_t frame = 0;
    uint64_t next = interlock_now_us() + TELEMETRY_PERIOD_US;

    for (;;) {
        uint64_t now = interlock_now_us();
        int timeout_ms = (next > now) ? (int)((next - now + 999) / 1000) : 0;

        struct pollfd pfd = { .fd = sock, .events = POLLIN, .revents = 0 };
        if (poll(&pfd, 1, timeout_ms) > 0 && (pfd.revents & POLLIN)) {
            uint8_t buf[INTERLOCK_MAX_WIRE];
            struct sockaddr_in from;
            socklen_t fromlen = sizeof(from);
            const ssize_t n = recvfrom(sock, buf, sizeof(buf), 0, (struct sockaddr *)&from, &fromlen);
            if (n > 0 && valid_subscribe(buf, n)) {
                add_subscriber(subs, &from, interlock_now_us());
            }
        }

        now = interlock_now_us();
        if (now < next) {
            continue;
        }
        next += TELEMETRY_PERIOD_US;
        if (next <= now) {
            next = now + TELEMETRY_PERIOD_US;   /* fell behind: do not burst */
        }

        int active = 0;
        for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
            if (subs[i].used && subs[i].expires_us < now) {
                subs[i].used = 0;
                printf("[%9.1f ms] subscriber expired\n", interlock_uptime_ms());
                fflush(stdout);
            }
            active += subs[i].used;
        }
        if (!active) {
            continue;
        }

        interlock_ipc_status_t s;
        interlock_telemetry_wire_t t;
        memset(&t, 0, sizeof(t));
        t.magic       = INTERLOCK_MAGIC;
        t.version     = INTERLOCK_VERSION;
        t.type        = INTERLOCK_MSG_TELEMETRY;
        t.seq         = ++frame;
        t.qnx_time_us = now;
        if (read_status(&s) == 0) {
            t.mode           = s.mode;
            t.fault          = s.fault;
            memcpy(t.position_m, s.position_m, sizeof(t.position_m));
            t.speed_mps      = s.speed_mps;
            t.moving         = (uint8_t)s.moving;
            t.braking        = (uint8_t)s.braking;
            memcpy(t.segment_start_m, s.segment_start_m, sizeof(t.segment_start_m));
            memcpy(t.segment_end_m, s.segment_end_m, sizeof(t.segment_end_m));
            t.moves_executed = (uint32_t)s.moves_executed;
            t.period_max_us  = (uint32_t)(s.period_max_ns / 1000u);
            t.overruns       = s.overruns;
            t.person         = (uint16_t)s.person_present;
            memcpy(t.person_min_m, s.person_min_m, sizeof(t.person_min_m));
            memcpy(t.person_max_m, s.person_max_m, sizeof(t.person_max_m));
            t.separation_m   = s.separation_m;
        } else {
            t.mode  = INTERLOCK_MODE_UNKNOWN;   /* controller unreachable */
            t.fault = INTERLOCK_FAULT_UNKNOWN;
        }
        t.crc32 = interlock_crc32(&t, offsetof(interlock_telemetry_wire_t, crc32));

        for (int i = 0; i < MAX_SUBSCRIBERS; i++) {
            if (subs[i].used) {
                sendto(sock, &t, sizeof(t), 0, (struct sockaddr *)&subs[i].addr, sizeof(subs[i].addr));
            }
        }
    }
}
