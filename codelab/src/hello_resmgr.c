/*
 * hello_resmgr.c - step 9: your own file in /dev, served by your process.
 *
 * Usage: hello_resmgr [path]        (default /dev/codelab)
 *
 * A QNX resource manager registers a path name. When any program opens,
 * reads or writes that path, the kernel turns it into messages to us.
 *   cat /dev/codelab            -> io_read:  returns the counter as text
 *   echo 5 > /dev/codelab       -> io_write: adds 5 to the counter
 * Every other operation (open, stat, permissions...) is handled by the
 * default iofunc_*() library functions.
 */
/* Must come before the resmgr headers: the types our handlers receive. */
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

static long counter = 0;
static long reads = 0;

static int io_read(resmgr_context_t *ctp, io_read_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);   /* permissions, open mode */
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    /* Build the text once per open (offset 0), then hand it out piece by piece. */
    char text[128];
    if (ocb->offset == 0) reads++;
    int len = snprintf(text, sizeof(text), "counter = %ld (read #%ld, served by pid %d)\n",
                       counter, reads, getpid());

    size_t nbytes = 0;
    if (ocb->offset < len) {
        nbytes = (size_t)(len - ocb->offset);
        if (nbytes > msg->i.nbytes) nbytes = msg->i.nbytes;
    }
    /* Reply directly so `text` (on our stack) is still valid. */
    MsgReply(ctp->rcvid, (long)nbytes, text + ocb->offset, nbytes);
    ocb->offset += nbytes;
    return _RESMGR_NOREPLY;
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, RESMGR_OCB_T *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) return status;
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) return ENOSYS;

    /* The written bytes follow the io_write header in the client's message. */
    char buf[64];
    size_t n = msg->i.nbytes < sizeof(buf) - 1 ? msg->i.nbytes : sizeof(buf) - 1;
    if (resmgr_msgget(ctp, buf, n, sizeof(msg->i)) == -1) return errno;
    buf[n] = '\0';
    counter += strtol(buf, NULL, 10);

    _IO_SET_WRITE_NBYTES(ctp, msg->i.nbytes);   /* tell the writer: all bytes taken */
    return EOK;
}

int main(int argc, char *argv[])
{
    const char *path = argc > 1 ? argv[1] : "/dev/codelab";

    dispatch_t *dpp = dispatch_create();
    if (dpp == NULL) { perror("dispatch_create"); return EXIT_FAILURE; }

    /* Start from the defaults for every operation, then override read and write. */
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t      io_funcs;
    static iofunc_attr_t          attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read  = io_read;
    io_funcs.write = io_write;
    iofunc_attr_init(&attr, S_IFREG | 0666, NULL, NULL);   /* a regular file, read/write */

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max   = 1;
    rattr.msg_max_size = 2048;

    /* Register the path. From now on, opens of `path` come to us. */
    if (resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, 0, &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach (are you root?)");
        return EXIT_FAILURE;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    printf("hello_resmgr: serving %s (pid %d)\n", path, getpid());
    fflush(stdout);
    for (;;) {
        ctp = dispatch_block(ctp);       /* wait for the next message */
        if (ctp == NULL) { perror("dispatch_block"); return EXIT_FAILURE; }
        dispatch_handler(ctp);           /* calls io_read / io_write / the defaults */
    }
}
