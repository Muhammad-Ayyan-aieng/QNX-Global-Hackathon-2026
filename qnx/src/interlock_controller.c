/*
 * interlock_controller - owns the robot state and executes approved moves.
 *
 * Safe by default:
 *   - starts in SAFE_STOP and needs an explicit RESET while healthy;
 *   - moves only while ENABLE pulses keep arriving from the watchdog. If they
 *     stop for INTERLOCK_ENABLE_TIMEOUT_MS (watchdog dead, starved, or it
 *     withheld them), or a FAULT pulse arrives, an in-progress move brakes along
 *     its validated path at the maximum deceleration and the robot ends in
 *     SAFE_STOP. Nothing has to *send* a stop for the robot to stop.
 *
 * Speed and separation (M7): while a move runs, every tick checks whether the
 * *remaining* path comes within the protective separation distance (at the
 * current speed) of the person reported by the presence sensor. If it does,
 * the controller brakes on its own (fault PERSON_IN_PATH) - no planner, no
 * validator and no host has to ask for it. With no sensor report the person
 * zone stays at its last validated position (never silently cleared).
 *
 * A 1 kHz QNX timer delivers TICK pulses to the same channel that receives
 * EXECUTE / STATUS / RESET messages, so everything runs in one MsgReceive()
 * loop with no locks. The real period of every tick is measured with
 * ClockCycles() and reported in STATUS (jitter evidence).
 *
 * Usage: interlock_controller [-p priority] [-q]
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/dispatch.h>
#include <sys/neutrino.h>

#include "interlock_ipc.h"
#include "interlock_motion.h"
#include "interlock_qnx.h"
#include "interlock_rules.h"

typedef struct {
    interlock_motion_t motion;
    uint16_t           mode;
    uint16_t           fault;
    int                enabled_ever;
    uint64_t           last_enable_cycles;
    uint64_t           last_tick_cycles;
    uint64_t           fault_cycles;      /* when the current fault started */
    float              fault_pos[3];      /* where braking began */
    interlock_ipc_status_t stats;
    int                quiet;
    interlock_limits_t lim;
    int                person_present;   /* M7: last validated sensor report */
    interlock_box_t    person;
} controller_t;

/* M7: does the rest of the current move head into the person's separation zone? */
static int person_in_path(const controller_t *c)
{
    if (!c->person_present || !c->motion.moving || c->motion.braking) {
        return 0;
    }
    float end[3];
    for (int i = 0; i < 3; i++) {
        end[i] = c->motion.start[i] + c->motion.dir[i] * c->motion.dist;
    }
    return interlock_path_near_person(c->motion.pos, end, &c->person,
                                      interlock_separation_m(&c->lim, c->motion.speed));
}

static uint32_t enable_age_ms(const controller_t *c, uint64_t now)
{
    if (!c->enabled_ever) {
        return UINT32_MAX;
    }
    const uint64_t ms = interlock_cycles_to_ns(now - c->last_enable_cycles) / 1000000ull;
    return ms > UINT32_MAX ? UINT32_MAX : (uint32_t)ms;
}

static void enter_fault(controller_t *c, uint16_t reason, uint64_t now)
{
    if (c->mode != INTERLOCK_MODE_NORMAL) {
        /* Already stopped: keep the latest reason so STATUS explains why a
         * RESET would currently be refused. Keep the braking reason as is. */
        if (c->mode == INTERLOCK_MODE_SAFE_STOP) {
            c->fault = reason;
        }
        return;
    }
    c->fault        = reason;
    c->fault_cycles = now;
    memcpy(c->fault_pos, c->motion.pos, sizeof(c->fault_pos));

    if (c->motion.moving) {
        interlock_motion_brake(&c->motion);
        c->mode = INTERLOCK_MODE_BRAKING;
        printf("[%9.1f ms] FAULT %s while moving at %.3f m/s -> BRAKING\n",
               interlock_uptime_ms(), interlock_fault_name(reason), c->motion.speed);
    } else {
        c->mode = INTERLOCK_MODE_SAFE_STOP;
        printf("[%9.1f ms] FAULT %s while idle -> SAFE_STOP\n",
               interlock_uptime_ms(), interlock_fault_name(reason));
    }
    fflush(stdout);
}

static void on_tick(controller_t *c)
{
    const uint64_t now = ClockCycles();

    /* Measured loop period (jitter evidence). */
    if (c->last_tick_cycles != 0) {
        const uint64_t ns64 = interlock_cycles_to_ns(now - c->last_tick_cycles);
        const uint32_t ns = ns64 > UINT32_MAX ? UINT32_MAX : (uint32_t)ns64;
        c->stats.period_last_ns = ns;
        if (c->stats.period_min_ns == 0 || ns < c->stats.period_min_ns) c->stats.period_min_ns = ns;
        if (ns64 > c->stats.period_max_ns) c->stats.period_max_ns = ns64;
        if (ns > INTERLOCK_CONTROL_PERIOD_NS + INTERLOCK_CONTROL_PERIOD_NS / 2) c->stats.overruns++;
        c->stats.period_sum_ns += ns64;
        c->stats.period_count++;
        const uint32_t us = ns / 1000u;
        int b = 0;
        while (b < INTERLOCK_PERIOD_BUCKETS - 1 && us > interlock_period_bucket_us[b]) b++;
        c->stats.period_hist[b]++;
    }
    float dt = (c->last_tick_cycles != 0)
                   ? (float)interlock_cycles_to_s(now - c->last_tick_cycles)
                   : (float)INTERLOCK_CONTROL_PERIOD_NS / 1e9f;
    if (dt > 0.05f) {
        dt = 0.05f;   /* never integrate a huge step after a stall */
    }
    c->last_tick_cycles = now;
    c->stats.ticks++;

    /* Dead-man check: no ENABLE for too long => fault. */
    if (c->mode == INTERLOCK_MODE_NORMAL && enable_age_ms(c, now) > INTERLOCK_ENABLE_TIMEOUT_MS) {
        enter_fault(c, INTERLOCK_FAULT_ENABLE_TIMEOUT, now);
    }

    /* Protective stop: a person is (or walked) too close to where we are going. */
    if (c->mode == INTERLOCK_MODE_NORMAL && person_in_path(c)) {
        enter_fault(c, INTERLOCK_FAULT_PERSON_IN_PATH, now);
    }

    const int was_moving = c->motion.moving;
    interlock_motion_step(&c->motion, dt);

    if (was_moving && !c->motion.moving) {
        if (c->mode == INTERLOCK_MODE_BRAKING) {
            float d2 = 0.0f;
            for (int i = 0; i < 3; i++) {
                const float dd = c->motion.pos[i] - c->fault_pos[i];
                d2 += dd * dd;
            }
            c->mode = INTERLOCK_MODE_SAFE_STOP;
            printf("[%9.1f ms] STOPPED after braking %.1f ms over %.4f m at (%.3f, %.3f, %.3f) -> SAFE_STOP\n",
                   interlock_uptime_ms(),
                   (double)interlock_cycles_to_ns(now - c->fault_cycles) / 1e6,
                   (double)sqrtf(d2),
                   c->motion.pos[0], c->motion.pos[1], c->motion.pos[2]);
        } else {
            c->stats.moves_executed++;
            if (!c->quiet) {
                printf("[%9.1f ms] move complete at (%.3f, %.3f, %.3f)\n", interlock_uptime_ms(),
                       c->motion.pos[0], c->motion.pos[1], c->motion.pos[2]);
            }
        }
        fflush(stdout);
    }
}

static void fill_status(const controller_t *c, interlock_ipc_status_t *s)
{
    const uint64_t now = ClockCycles();
    *s = c->stats;
    s->mode  = c->mode;
    s->fault = c->fault;
    memcpy(s->position_m, c->motion.pos, sizeof(s->position_m));
    s->speed_mps     = c->motion.speed;
    s->moving        = (uint32_t)c->motion.moving;
    s->braking       = (uint32_t)c->motion.braking;
    for (int i = 0; i < 3; i++) {
        s->segment_start_m[i] = c->motion.start[i];
        s->segment_end_m[i]   = c->motion.start[i] + c->motion.dir[i] * c->motion.dist;
    }
    s->enable_age_ms = enable_age_ms(c, now);
    s->person_present = (uint32_t)c->person_present;
    for (int i = 0; i < 2; i++) {
        s->person_min_m[i] = c->person.min[i];
        s->person_max_m[i] = c->person.max[i];
    }
    s->separation_m = interlock_separation_m(&c->lim, c->motion.speed);
}

static uint32_t on_presence(controller_t *c, const interlock_ipc_presence_t *p)
{
    const int was = c->person_present;
    c->person_present = p->present ? 1 : 0;
    if (c->person_present) {
        const interlock_box_t b = { { p->min_m[0], p->min_m[1], 0.0f }, { p->max_m[0], p->max_m[1], 0.0f } };
        c->person = b;
    }
    if (was != c->person_present) {
        if (c->person_present) {
            printf("[%9.1f ms] PERSON detected at x %.2f..%.2f y %.2f..%.2f\n", interlock_uptime_ms(),
                   c->person.min[0], c->person.max[0], c->person.min[1], c->person.max[1]);
        } else {
            printf("[%9.1f ms] PERSON left the cell\n", interlock_uptime_ms());
        }
        fflush(stdout);
    }
    return INTERLOCK_ACCEPT;
}

static uint32_t on_execute(controller_t *c, const interlock_ipc_execute_t *ex)
{
    const uint64_t now = ClockCycles();
    if (c->mode != INTERLOCK_MODE_NORMAL || enable_age_ms(c, now) > INTERLOCK_ENABLE_TIMEOUT_MS) {
        return INTERLOCK_REJECT_SAFE_STATE;
    }
    float target[3];
    memcpy(target, ex->target_m, sizeof(target));
    if (interlock_motion_start(&c->motion, target, (float)ex->duration_ms / 1000.0f) != 0) {
        return INTERLOCK_REJECT_BUSY;
    }
    if (!c->quiet) {
        printf("[%9.1f ms] EXECUTE to (%.3f, %.3f, %.3f) over %u ms\n", interlock_uptime_ms(),
               target[0], target[1], target[2], (unsigned)ex->duration_ms);
        fflush(stdout);
    }
    return INTERLOCK_ACCEPT;
}

static uint32_t on_reset(controller_t *c)
{
    const uint64_t now = ClockCycles();
    switch (c->mode) {
    case INTERLOCK_MODE_NORMAL:
        return INTERLOCK_ACCEPT;
    case INTERLOCK_MODE_BRAKING:
        return INTERLOCK_REJECT_SAFE_STATE;   /* finish stopping first */
    default:
        if (enable_age_ms(c, now) > INTERLOCK_ENABLE_TIMEOUT_MS) {
            return INTERLOCK_REJECT_SAFE_STATE; /* still unhealthy */
        }
        printf("[%9.1f ms] RESET accepted (%s cleared) -> NORMAL\n", interlock_uptime_ms(),
               interlock_fault_name(c->fault));
        fflush(stdout);
        c->mode  = INTERLOCK_MODE_NORMAL;
        c->fault = INTERLOCK_FAULT_NONE;
        return INTERLOCK_ACCEPT;
    }
}

int main(int argc, char *argv[])
{
    int prio = INTERLOCK_PRIO_CONTROLLER;
    controller_t c;
    memset(&c, 0, sizeof(c));
    int opt;

    while ((opt = getopt(argc, argv, "p:q")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'q': c.quiet = 1; break;
        default:
            fprintf(stderr, "usage: %s [-p priority] [-q]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    int rc = interlock_set_fifo_priority(prio);
    if (rc != EOK) {
        fprintf(stderr, "controller: cannot set priority %d: %s\n", prio, strerror(rc));
    }
    rc = interlock_lock_memory();   /* no page fault may delay the control loop */
    if (rc != EOK) {
        fprintf(stderr, "controller: mlockall failed: %s (continuing)\n", strerror(rc));
    }
    (void)interlock_uptime_ms();

    name_attach_t *attach = name_attach(NULL, INTERLOCK_CONTROLLER_NAME, 0);
    if (attach == NULL) {
        perror("controller: name_attach");
        return EXIT_FAILURE;
    }

    interlock_default_limits(&c.lim);
    const float home[3] = { 0.0f, 0.0f, 0.3f };
    interlock_motion_init(&c.motion, home, c.lim.max_accel_mps2);
    c.mode  = INTERLOCK_MODE_SAFE_STOP;   /* safe by default */
    c.fault = INTERLOCK_FAULT_STARTUP;

    if (interlock_start_periodic_pulse(attach->chid, prio, INTERLOCK_PULSE_TICK,
                                       INTERLOCK_CONTROL_PERIOD_NS, NULL) == -1) {
        perror("controller: timer");
        return EXIT_FAILURE;
    }

    printf("interlock_controller: pid %d, prio %d, %u Hz loop, enable timeout %u ms, start mode %s\n",
           getpid(), prio, 1000000000u / INTERLOCK_CONTROL_PERIOD_NS,
           INTERLOCK_ENABLE_TIMEOUT_MS, interlock_mode_name(c.mode));
    fflush(stdout);

    for (;;) {
        interlock_ipc_msg_t msg;
        const rcvid_t rcvid = MsgReceive(attach->chid, &msg, sizeof(msg), NULL);
        if (rcvid == -1) {
            if (errno == EINTR) continue;
            perror("controller: MsgReceive");
            break;
        }

        if (rcvid == 0) {
            switch (msg.pulse.code) {
            case INTERLOCK_PULSE_TICK:
                on_tick(&c);
                break;
            case INTERLOCK_PULSE_ENABLE:
                c.last_enable_cycles = ClockCycles();
                c.enabled_ever = 1;
                break;
            case INTERLOCK_PULSE_FAULT:
                enter_fault(&c, (uint16_t)msg.pulse.value.sival_int, ClockCycles());
                break;
            case _PULSE_CODE_DISCONNECT:
                ConnectDetach(msg.pulse.scoid);
                break;
            default:
                break;
            }
            continue;
        }

        if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);
            continue;
        }

        switch (msg.type) {
        case INTERLOCK_IPC_STATUS: {
            interlock_ipc_status_t s;
            fill_status(&c, &s);
            MsgReply(rcvid, EOK, &s, sizeof(s));
            break;
        }
        case INTERLOCK_IPC_EXECUTE: {
            interlock_ipc_result_t r = { on_execute(&c, &msg.execute) };
            MsgReply(rcvid, EOK, &r, sizeof(r));
            break;
        }
        case INTERLOCK_IPC_RESET: {
            interlock_ipc_result_t r = { on_reset(&c) };
            MsgReply(rcvid, EOK, &r, sizeof(r));
            break;
        }
        case INTERLOCK_IPC_PRESENCE: {
            interlock_ipc_result_t r = { on_presence(&c, &msg.presence) };
            MsgReply(rcvid, EOK, &r, sizeof(r));
            break;
        }
        case INTERLOCK_IPC_STATS_RESET: {
            /* Zero the timing statistics only; robot state is untouched. */
            c.stats.period_min_ns = c.stats.period_max_ns = c.stats.overruns = 0;
            c.stats.period_sum_ns = c.stats.period_count = 0;
            memset(c.stats.period_hist, 0, sizeof(c.stats.period_hist));
            c.last_tick_cycles = 0;
            interlock_ipc_result_t r = { INTERLOCK_ACCEPT };
            MsgReply(rcvid, EOK, &r, sizeof(r));
            break;
        }
        default:
            MsgError(rcvid, (msg.type > _IO_BASE && msg.type <= _IO_MAX) ? ENOSYS : EINVAL);
            break;
        }
    }

    name_detach(attach, 0);
    return EXIT_FAILURE;
}
