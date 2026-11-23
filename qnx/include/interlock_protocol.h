/*
 * interlock_protocol.h - wire format between the host (AI planner / tools) and the
 * QNX gateway. All fields are little-endian, structs are packed.
 *
 * The planner only *proposes* a target pose and a move duration. It never reports
 * its own velocity or acceleration: Interlock derives those itself from the robot
 * state owned by the QNX controller, so a buggy or hostile planner cannot lie
 * about them.
 *
 * Version history
 *   1  M1: move command (32 B), reply (28 B)
 *   2  M2: + sent_us timestamp, heartbeat / reset / status messages, mode and
 *          fault in every reply
 *   3  M4: + planner session. An accepted RESET (while stopped) opens a session
 *          and returns its random ID; COMMAND, HEARTBEAT and later RESETs must
 *          carry it. A safe stop ends the session. Command 44 B, control 28 B,
 *          reply 36 B.
 */
#ifndef INTERLOCK_PROTOCOL_H
#define INTERLOCK_PROTOCOL_H

#include <stdint.h>

#define INTERLOCK_MAGIC    0x4B434C49u /* "ILCK" as little-endian bytes */
#define INTERLOCK_VERSION  3u
#define INTERLOCK_UDP_PORT       5555  /* commands in, verdicts out (gateway) */
#define INTERLOCK_TELEMETRY_PORT 5556  /* subscriptions in, telemetry out (read-only) */
#define INTERLOCK_MAX_WIRE 256         /* largest datagram the gateway forwards */

enum interlock_msg_type {
    INTERLOCK_MSG_COMMAND   = 1, /* propose a move                 (interlock_cmd_wire_t)  */
    INTERLOCK_MSG_HEARTBEAT = 2, /* planner is alive               (interlock_ctrl_wire_t) */
    INTERLOCK_MSG_RESET     = 3, /* request leaving the safe state (interlock_ctrl_wire_t) */
    INTERLOCK_MSG_STATUS    = 4, /* read mode / fault / speed      (interlock_ctrl_wire_t) */
    INTERLOCK_MSG_TELEMETRY = 5, /* QNX -> host robot state stream (interlock_telemetry_wire_t) */
    INTERLOCK_MSG_SUBSCRIBE = 6, /* host -> telemetry port, renew every few s (interlock_ctrl_wire_t) */
};

/* Common first 12 bytes of every host -> Interlock message. */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t type;
    uint32_t seq;
} interlock_hdr_wire_t;

/* Move command, 44 bytes. Python: struct.pack('<IHHIIQ3fII', ...) */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t type;          /* INTERLOCK_MSG_COMMAND */
    uint32_t seq;           /* strictly increasing; shared with RESET */
    uint32_t session;       /* session ID returned by the RESET that opened it */
    uint64_t sent_us;       /* sender's monotonic clock, microseconds */
    float    target_m[3];   /* x, y, z in metres, robot base frame */
    uint32_t duration_ms;   /* requested time to reach the target */
    uint32_t crc32;         /* CRC-32 (zlib) over all preceding bytes */
} interlock_cmd_wire_t;

/* Heartbeat / reset / status / subscribe, 28 bytes. Python: struct.pack('<IHHIIQI', ...) */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t type;          /* HEARTBEAT, RESET, STATUS or SUBSCRIBE */
    uint32_t seq;           /* HEARTBEAT has its own sequence; RESET shares COMMAND's */
    uint32_t session;       /* 0 before a session exists (heartbeats, opening RESET) */
    uint64_t sent_us;
    uint32_t crc32;
} interlock_ctrl_wire_t;

typedef enum {
    INTERLOCK_ACCEPT              = 0,
    INTERLOCK_REJECT_MALFORMED    = 1,  /* size, magic, version, type, NaN/inf */
    INTERLOCK_REJECT_CRC          = 2,
    INTERLOCK_REJECT_SEQUENCE     = 3,  /* replayed or out-of-order message */
    INTERLOCK_REJECT_DURATION     = 4,
    INTERLOCK_REJECT_WORKSPACE    = 5,  /* target outside the allowed volume */
    INTERLOCK_REJECT_KEEPOUT      = 6,  /* path enters the keep-out zone */
    INTERLOCK_REJECT_VELOCITY     = 7,  /* derived peak velocity too high */
    INTERLOCK_REJECT_ACCEL        = 8,  /* derived peak acceleration too high */
    INTERLOCK_REJECT_UNAVAILABLE  = 9,  /* a safety process is unreachable: fail closed */
    INTERLOCK_REJECT_STALE        = 10, /* arrived too late compared with best-seen delay */
    INTERLOCK_REJECT_BUSY         = 11, /* robot is still executing the previous move */
    INTERLOCK_REJECT_SAFE_STATE   = 12, /* robot is braking or stopped by a fault */
    INTERLOCK_HEARTBEAT_ACK       = 13,
    INTERLOCK_STATUS_ACK          = 14,
    INTERLOCK_REJECT_SESSION      = 15, /* not from the planner session that owns the robot */
    INTERLOCK_VERDICT_COUNT
} interlock_verdict_t;

typedef enum {
    INTERLOCK_MODE_NORMAL    = 0,  /* enabled: idle or executing an approved move */
    INTERLOCK_MODE_BRAKING   = 1,  /* fault seen while moving: decelerating */
    INTERLOCK_MODE_SAFE_STOP = 2,  /* stopped; needs RESET while healthy to continue */
    INTERLOCK_MODE_UNKNOWN   = 0xFFFF,
} interlock_mode_t;

typedef enum {
    INTERLOCK_FAULT_NONE           = 0,
    INTERLOCK_FAULT_STARTUP        = 1, /* safe by default after power-up */
    INTERLOCK_FAULT_ENABLE_TIMEOUT = 2, /* controller stopped getting enable pulses */
    INTERLOCK_FAULT_HEARTBEAT_LOST = 3, /* AI planner went silent */
    INTERLOCK_FAULT_VALIDATOR_DOWN = 4, /* validator process unreachable */
    INTERLOCK_FAULT_UNKNOWN        = 0xFFFF,
} interlock_fault_t;

/* Interlock -> host reply, 36 bytes. Python: struct.unpack('<IHHIffIHHII', ...) */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t verdict;       /* interlock_verdict_t */
    uint32_t seq;           /* echoed if the message was parseable, else 0 */
    float    measured;      /* value that triggered the verdict (rule-specific) */
    float    limit;         /* the configured limit it was compared against */
    uint32_t validate_ns;   /* time spent in the rule check, from ClockCycles() */
    uint16_t mode;          /* interlock_mode_t of the controller after handling */
    uint16_t fault;         /* interlock_fault_t: last fault reason */
    uint32_t session;       /* the new session ID, only in the reply to the RESET that
                               opened it; 0 otherwise (it is never revealed again) */
    uint32_t crc32;         /* CRC-32 over all preceding bytes */
} interlock_reply_wire_t;

/* QNX -> host robot state, 84 bytes, sent at 50 Hz by interlock_telemetry to
 * subscribers. Read-only: it reports what the controller is really doing.
 * Python: struct.unpack('<IHHIQHH3ffBBH3f3fIIII', ...) */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t type;              /* INTERLOCK_MSG_TELEMETRY */
    uint32_t seq;               /* telemetry frame counter */
    uint64_t qnx_time_us;       /* CLOCK_MONOTONIC on the target */
    uint16_t mode;              /* interlock_mode_t */
    uint16_t fault;             /* interlock_fault_t */
    float    position_m[3];
    float    speed_mps;
    uint8_t  moving;
    uint8_t  braking;
    uint16_t reserved;
    float    segment_start_m[3]; /* current (or last) approved segment */
    float    segment_end_m[3];
    uint32_t moves_executed;
    uint32_t period_max_us;      /* worst control-loop period so far */
    uint32_t overruns;
    uint32_t crc32;
} interlock_telemetry_wire_t;

#endif /* INTERLOCK_PROTOCOL_H */
