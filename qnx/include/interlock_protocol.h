/*
 * interlock_protocol.h - wire format between the host (AI planner / test client)
 * and the QNX gateway. All fields are little-endian, structs are packed.
 *
 * The planner only *proposes* a target pose and a move duration. It does not
 * report its own velocity or acceleration: Interlock derives those itself from
 * the robot state it tracks, so a buggy or hostile planner cannot lie about them.
 */
#ifndef INTERLOCK_PROTOCOL_H
#define INTERLOCK_PROTOCOL_H

#include <stdint.h>

#define INTERLOCK_MAGIC    0x4B434C49u /* "ILCK" as little-endian bytes */
#define INTERLOCK_VERSION  1u
#define INTERLOCK_UDP_PORT 5555
#define INTERLOCK_MAX_WIRE 256         /* largest datagram the gateway forwards */

enum interlock_msg_type {
    INTERLOCK_MSG_COMMAND = 1,
};

/* Host -> Interlock: proposed move. Python: struct.pack('<IHHI3fII', ...) */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t type;          /* INTERLOCK_MSG_COMMAND */
    uint32_t seq;           /* strictly increasing per planner session */
    float    target_m[3];   /* x, y, z in metres, robot base frame */
    uint32_t duration_ms;   /* requested time to reach the target */
    uint32_t crc32;         /* CRC-32 (zlib) over all preceding bytes */
} interlock_cmd_wire_t;

typedef enum {
    INTERLOCK_ACCEPT              = 0,
    INTERLOCK_REJECT_MALFORMED    = 1, /* size, magic, version, type, NaN/inf */
    INTERLOCK_REJECT_CRC          = 2,
    INTERLOCK_REJECT_SEQUENCE     = 3, /* replayed or out-of-order command */
    INTERLOCK_REJECT_DURATION     = 4,
    INTERLOCK_REJECT_WORKSPACE    = 5, /* target outside the allowed volume */
    INTERLOCK_REJECT_KEEPOUT      = 6, /* path enters the keep-out zone */
    INTERLOCK_REJECT_VELOCITY     = 7, /* derived peak velocity too high */
    INTERLOCK_REJECT_ACCEL        = 8, /* derived peak acceleration too high */
    INTERLOCK_REJECT_UNAVAILABLE  = 9, /* validator unreachable: fail closed */
    INTERLOCK_VERDICT_COUNT
} interlock_verdict_t;

/* Interlock -> Host: decision. Python: struct.unpack('<IHHIffII', ...) */
typedef struct __attribute__((packed)) {
    uint32_t magic;
    uint16_t version;
    uint16_t verdict;       /* interlock_verdict_t */
    uint32_t seq;           /* echoed if the command was parseable, else 0 */
    float    measured;      /* value that triggered the verdict (rule-specific) */
    float    limit;         /* the configured limit it was compared against */
    uint32_t validate_ns;   /* time spent inside the validator, from ClockCycles() */
    uint32_t crc32;         /* CRC-32 over all preceding bytes */
} interlock_reply_wire_t;

#endif /* INTERLOCK_PROTOCOL_H */
