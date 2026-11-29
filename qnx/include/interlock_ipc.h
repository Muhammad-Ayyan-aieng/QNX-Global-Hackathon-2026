/*
 * interlock_ipc.h - QNX native message-passing contract between the Interlock
 * processes. QNX-only header.
 *
 *   gateway  --MsgSend EVALUATE-->  validator  --MsgSend STATUS/EXECUTE/RESET--> controller
 *                                   validator  --pulse HEARTBEAT-->              watchdog
 *   watchdog --pulse PING-->        validator  (liveness probe: fails if it died)
 *   watchdog --pulse ENABLE/FAULT--> controller (no ENABLE for too long => brake)
 *   timers   --pulse TICK-->        controller (1 kHz), watchdog (100 Hz)
 */
#ifndef INTERLOCK_IPC_H
#define INTERLOCK_IPC_H

#include <stdint.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include "interlock_protocol.h"

/* Registered with name_attach(); they appear under /dev/name/local/ */
#define INTERLOCK_VALIDATOR_NAME  "interlock_validator"
#define INTERLOCK_CONTROLLER_NAME "interlock_controller"
#define INTERLOCK_WATCHDOG_NAME   "interlock_watchdog"

/* Default SCHED_FIFO priorities: closest to safety = highest. */
#define INTERLOCK_PRIO_WATCHDOG   60
#define INTERLOCK_PRIO_CONTROLLER 50
#define INTERLOCK_PRIO_VALIDATOR  40
#define INTERLOCK_PRIO_GATEWAY    30

/* Timing. */
#define INTERLOCK_CONTROL_PERIOD_NS   1000000u   /* controller loop: 1 kHz */
#define INTERLOCK_WATCHDOG_PERIOD_NS  10000000u  /* watchdog check: 100 Hz */
#define INTERLOCK_HEARTBEAT_TIMEOUT_MS 200u      /* planner silent this long => fault */
#define INTERLOCK_ENABLE_TIMEOUT_MS    30u       /* controller without ENABLE => brake */

/* Private message types must sit above the range reserved for I/O messages. */
#define INTERLOCK_IPC_EVALUATE (_IO_MAX + 1) /* gateway -> validator */
#define INTERLOCK_IPC_EXECUTE  (_IO_MAX + 2) /* validator -> controller */
#define INTERLOCK_IPC_STATUS   (_IO_MAX + 3) /* anyone -> controller */
#define INTERLOCK_IPC_RESET    (_IO_MAX + 4) /* validator -> controller */
#define INTERLOCK_IPC_STATS_RESET (_IO_MAX + 5) /* interlock_ctl -> controller: zero timing stats */
#define INTERLOCK_IPC_PRESENCE (_IO_MAX + 6) /* validator -> controller: person sensor report (M7) */

/* Pulse codes (user range starts at _PULSE_CODE_MINAVAIL). */
#define INTERLOCK_PULSE_TICK      (_PULSE_CODE_MINAVAIL + 0)
#define INTERLOCK_PULSE_ENABLE    (_PULSE_CODE_MINAVAIL + 1)
#define INTERLOCK_PULSE_FAULT     (_PULSE_CODE_MINAVAIL + 2) /* value = interlock_fault_t */
#define INTERLOCK_PULSE_HEARTBEAT (_PULSE_CODE_MINAVAIL + 3) /* value = heartbeat seq */
#define INTERLOCK_PULSE_PING      (_PULSE_CODE_MINAVAIL + 4)

/* Gateway -> validator: the raw, untrusted datagram, forwarded byte-for-byte.
 * The gateway deliberately does not parse it; all checks live in the validator. */
typedef struct {
    uint16_t type;      /* INTERLOCK_IPC_EVALUATE */
    uint16_t subtype;   /* reserved, 0 */
    uint32_t len;       /* bytes used in data[] */
    uint8_t  data[INTERLOCK_MAX_WIRE];
} interlock_ipc_eval_t;

/* Validator -> controller: execute an approved move. Reply: interlock_ipc_result_t. */
typedef struct {
    uint16_t type;      /* INTERLOCK_IPC_EXECUTE */
    uint16_t subtype;
    float    target_m[3];
    uint32_t duration_ms;
} interlock_ipc_execute_t;

/* Validator -> controller: a validated person-sensor report. Reply: interlock_ipc_result_t. */
typedef struct {
    uint16_t type;      /* INTERLOCK_IPC_PRESENCE */
    uint16_t subtype;
    uint32_t present;   /* 1 = person detected, 0 = clear */
    float    min_m[2];  /* footprint x, y */
    float    max_m[2];
} interlock_ipc_presence_t;

/* STATUS / RESET requests carry only the header. */
typedef struct {
    uint16_t type;
    uint16_t subtype;
} interlock_ipc_hdr_t;

/* Controller reply to EXECUTE / RESET: an interlock_verdict_t
 * (ACCEPT, REJECT_BUSY or REJECT_SAFE_STATE). */
typedef struct {
    uint32_t verdict;
} interlock_ipc_result_t;

/* Control-loop period histogram: upper bounds (microseconds) of each bucket;
 * the last bucket is everything above the previous bound. Nominal period 1000 us. */
#define INTERLOCK_PERIOD_BUCKETS 8
static const uint32_t interlock_period_bucket_us[INTERLOCK_PERIOD_BUCKETS] __attribute__((unused)) = {
    900, 1100, 1250, 1500, 2000, 5000, 20000, UINT32_MAX
};

/* Controller reply to STATUS. */
typedef struct {
    uint16_t mode;            /* interlock_mode_t */
    uint16_t fault;           /* interlock_fault_t */
    float    position_m[3];
    float    speed_mps;
    uint32_t moving;
    uint32_t braking;
    float    segment_start_m[3]; /* current (or last) approved segment */
    float    segment_end_m[3];
    uint32_t enable_age_ms;   /* time since the last ENABLE pulse */
    uint64_t ticks;           /* control-loop iterations */
    uint64_t moves_executed;
    uint32_t period_last_ns;  /* measured control-loop period */
    uint32_t period_min_ns;
    uint64_t period_max_ns;   /* 64-bit: a starved loop can stall for seconds */
    uint32_t overruns;        /* periods longer than 1.5x nominal */
    uint64_t period_sum_ns;   /* for the mean: period_sum_ns / period_count */
    uint64_t period_count;
    uint32_t period_hist[INTERLOCK_PERIOD_BUCKETS]; /* see interlock_period_bucket_us */
    uint32_t person_present;  /* M7: the controller is tracking a person */
    float    person_min_m[2];
    float    person_max_m[2];
    float    separation_m;    /* protective separation distance at the current speed */
} interlock_ipc_status_t;

/* Everything a server's MsgReceive() can get. */
typedef union {
    uint16_t                type;
    struct _pulse           pulse;
    interlock_ipc_hdr_t     hdr;
    interlock_ipc_eval_t    eval;
    interlock_ipc_execute_t execute;
    interlock_ipc_presence_t presence;
} interlock_ipc_msg_t;

#endif /* INTERLOCK_IPC_H */
