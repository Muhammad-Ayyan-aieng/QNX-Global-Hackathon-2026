/*
 * interlock_ipc.h - QNX native message-passing contract between
 * interlock_gateway (network edge) and interlock_validator (trusted core).
 * QNX-only header.
 */
#ifndef INTERLOCK_IPC_H
#define INTERLOCK_IPC_H

#include <stdint.h>
#include <sys/iomsg.h>
#include <sys/neutrino.h>
#include "interlock_protocol.h"

/* Registered with name_attach(); appears as /dev/name/local/interlock_validator */
#define INTERLOCK_VALIDATOR_NAME "interlock_validator"

/* Private message types must sit above the range reserved for I/O messages. */
#define INTERLOCK_IPC_EVALUATE (_IO_MAX + 1)

/* Gateway -> validator: the raw, untrusted datagram, forwarded byte-for-byte.
 * The gateway deliberately does not parse it; all checks live in the validator. */
typedef struct {
    uint16_t type;      /* INTERLOCK_IPC_EVALUATE */
    uint16_t subtype;   /* reserved, 0 */
    uint32_t len;       /* bytes used in data[] */
    uint8_t  data[INTERLOCK_MAX_WIRE];
} interlock_ipc_eval_t;

/* Everything the validator's MsgReceive() can get. */
typedef union {
    uint16_t            type;
    struct _pulse       pulse;
    interlock_ipc_eval_t eval;
} interlock_ipc_msg_t;

/* Validator -> gateway reply is a ready-to-send interlock_reply_wire_t. */

#endif /* INTERLOCK_IPC_H */
