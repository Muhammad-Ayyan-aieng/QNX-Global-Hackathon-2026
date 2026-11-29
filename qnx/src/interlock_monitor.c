/*
 * interlock_monitor - exposes Interlock RT's live state as a file, the QNX way.
 *
 * A QNX resource manager: it registers the path /dev/interlock in the
 * pathname space, and every read() of it asks the controller for its STATUS
 * (MsgSend) and returns a text report. So on the target:
 *
 *     cat /dev/interlock
 *
 * shows mode, fault, robot position and speed, enable age, move count and the
 * measured control-loop period - with no special tools.
 *
 * The file is read-only (mode 0444): nothing can change safety limits through
 * it. It runs at low priority because diagnostics must never disturb safety.
 *
 * Usage: interlock_monitor [-p priority] [-n path]
 */
/* Tell the resource-manager headers which OCB / handle types we use; this
 * must come before they are included. */
struct _iofunc_attr;
struct _iofunc_ocb;
#define RESMGR_HANDLE_T struct _iofunc_attr
#define RESMGR_OCB_T    struct _iofunc_ocb

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/neutrino.h>
#include <sys/stat.h>

#include "interlock_ipc.h"
#include "interlock_qnx.h"
#include "interlock_rules.h"

#define DEFAULT_PATH "/dev/interlock"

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

static int format_report(char *buf, size_t size)
{
    interlock_ipc_status_t s;
    if (read_status(&s) != 0) {
        return snprintf(buf, size,
                        "Interlock RT status\n"
                        "  controller : UNREACHABLE (robot cannot move without it)\n");
    }
    const char *enable_age = "never";
    char age_buf[32];
    if (s.enable_age_ms != UINT32_MAX) {
        snprintf(age_buf, sizeof(age_buf), "%u ms ago", (unsigned)s.enable_age_ms);
        enable_age = age_buf;
    }
    char person[96] = "none detected";
    if (s.person_present) {
        snprintf(person, sizeof(person), "x %.2f..%.2f, y %.2f..%.2f",
                 s.person_min_m[0], s.person_max_m[0], s.person_min_m[1], s.person_max_m[1]);
    }
    return snprintf(buf, size,
        "Interlock RT status\n"
        "  mode           : %s\n"
        "  last fault     : %s\n"
        "  position (m)   : %.3f %.3f %.3f\n"
        "  speed (m/s)    : %.3f%s\n"
        "  last ENABLE    : %s (timeout %u ms)\n"
        "  person (M7)    : %s\n"
        "  separation     : %.3f m needed at the current speed\n"
        "  moves executed : %llu\n"
        "  control loop   : %llu ticks, period last %.3f ms, min %.3f ms, max %.3f ms, overruns %u\n",
        interlock_mode_name(s.mode), interlock_fault_name(s.fault),
        s.position_m[0], s.position_m[1], s.position_m[2],
        s.speed_mps, s.moving ? " (moving)" : "",
        enable_age, INTERLOCK_ENABLE_TIMEOUT_MS,
        person, s.separation_m,
        (unsigned long long)s.moves_executed,
        (unsigned long long)s.ticks,
        s.period_last_ns / 1e6, s.period_min_ns / 1e6, s.period_max_ns / 1e6,
        (unsigned)s.overruns);
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    /* A fresh snapshot for every read; reading continues at the OCB offset so
     * tools that read in chunks (cat, less) see one consistent-looking text. */
    char report[1024];
    int len = format_report(report, sizeof(report));
    if (len < 0) len = 0;
    if ((size_t)len >= sizeof(report)) len = (int)sizeof(report) - 1;

    const off_t off = ocb->offset;
    size_t nbytes = 0;
    if (off < len) {
        nbytes = (size_t)(len - off);
        if (nbytes > msg->i.nbytes) nbytes = msg->i.nbytes;
    }

    /* Reply from here so the stack buffer is still valid. */
    MsgReply(ctp->rcvid, (long)nbytes, report + off, nbytes);
    ocb->offset += (off_t)nbytes;
    if (nbytes > 0) {
        ocb->attr->flags |= IOFUNC_ATTR_ATIME;
    }
    return _RESMGR_NOREPLY;
}

int main(int argc, char *argv[])
{
    int prio = 10;
    const char *path = DEFAULT_PATH;
    int opt;

    while ((opt = getopt(argc, argv, "p:n:")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'n': path = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-p priority] [-n path]\n", argv[0]);
            return EXIT_FAILURE;
        }
    }

    int rc = interlock_set_fifo_priority(prio);
    if (rc != EOK) {
        fprintf(stderr, "monitor: cannot set priority %d: %s\n", prio, strerror(rc));
    }

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) {
        perror("monitor: dispatch_create");
        return EXIT_FAILURE;
    }

    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;

    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    iofunc_attr_init(&attr, S_IFREG | 0444, NULL, NULL);   /* read-only file */

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max   = 1;
    rattr.msg_max_size = 2048;

    if (resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) == -1) {
        perror("monitor: resmgr_attach");
        return EXIT_FAILURE;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        perror("monitor: dispatch_context_alloc");
        return EXIT_FAILURE;
    }

    printf("interlock_monitor: pid %d, prio %d, serving %s (read-only)\n", getpid(), prio, path);
    fflush(stdout);

    for (;;) {
        if ((ctp = dispatch_block(ctp)) == NULL) {
            perror("monitor: dispatch_block");
            return EXIT_FAILURE;
        }
        dispatch_handler(ctp);
    }
}
