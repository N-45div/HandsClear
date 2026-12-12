/*
 * safehold.c - a QNX resource manager that owns a machine: /dev/machine
 *
 *   cat /dev/machine      shows the machine's state
 *   write "run"           the writer becomes the controller, the machine runs
 *   write "stop"          the machine is held
 *
 * The machine runs only while the controller keeps /dev/machine open. When
 * the controller's open file is closed for the last time, the machine is
 * held. It does not matter how that happened: close(), exit(), a crash or
 * kill -9.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/stat.h>

#define DEV_PATH "/dev/machine"

static iofunc_ocb_t *controller;      /* the open file that may run the machine */
static pid_t         controller_pid;
static int           running;

/* The only place that touches the machine. A real driver switches its
 * outputs here. */
static void machine_set(int run, pid_t pid, const char *why)
{
    running = run;
    printf("machine %s: pid %d %s\n", run ? "RUNNING" : "HELD", (int)pid, why);
}

/* read(): one line of state for each open, so that "cat" works. */
static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb)
{
    static char text[80];

    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (ocb->offset != 0) {                 /* this open has had its line: end of file */
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }

    int len;
    if (controller == NULL) {
        len = snprintf(text, sizeof(text), "HELD, no controller\n");
    } else {
        len = snprintf(text, sizeof(text), "%s, controller is pid %d\n",
                       running ? "RUNNING" : "HELD", (int)controller_pid);
    }
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes > (size_t)len) {
        nbytes = (size_t)len;
    }
    SETIOV(ctp->iov, text, nbytes);
    _IO_SET_READ_NBYTES(ctp, nbytes);
    ocb->offset = len;
    return _RESMGR_NPARTS(1);
}

/* write(): the commands "run" and "stop". */
static int io_write(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;                      /* e.g. not opened for writing */
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }

    char   word[16] = "";
    size_t nbytes = _IO_WRITE_GET_NBYTES(msg);
    size_t n = nbytes < sizeof(word) - 1 ? nbytes : sizeof(word) - 1;
    if (resmgr_msgget(ctp, word, n, sizeof(msg->i)) == -1) {
        return errno;
    }
    word[strcspn(word, "\r\n")] = '\0';

    if (strcmp(word, "run") == 0) {
        if (controller != NULL && controller != ocb) {
            return EBUSY;                   /* one controller at a time */
        }
        controller = ocb;                   /* the open file, not the process */
        controller_pid = ctp->info.pid;
        machine_set(1, controller_pid, "said run");
    } else if (strcmp(word, "stop") == 0) {
        if (running) {
            machine_set(0, ctp->info.pid, "said stop");
        }
    } else {
        return EINVAL;
    }
    _IO_SET_WRITE_NBYTES(ctp, nbytes);
    return _RESMGR_NPARTS(0);
}

/* Called when an open file is closed for the last time, also when the
 * kernel did the closing because the client died. */
static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    if (ocb == controller) {
        if (running) {
            machine_set(0, controller_pid, "closed its connection");
        }
        controller = NULL;
        controller_pid = 0;
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

int main(void)
{
    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t      io_funcs;
    static iofunc_attr_t          attr;

    setvbuf(stdout, NULL, _IOLBF, 0);

    dispatch_t *dpp = dispatch_create_channel(-1, DISPATCH_FLAG_NOLOCK);
    if (dpp == NULL) {
        perror("dispatch_create_channel");
        return EXIT_FAILURE;
    }

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    /* Start from the library's defaults, then take over three handlers. */
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.read = io_read;
    io_funcs.read64 = io_read;
    io_funcs.write = io_write;
    io_funcs.write64 = io_write;
    io_funcs.close_ocb = io_close_ocb;

    /* 0666 keeps the lab simple. On a product, give write access only to
     * the user or group that is allowed to run the machine. */
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, DEV_PATH, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " DEV_PATH);
        return EXIT_FAILURE;
    }

    resmgr_context_t *ctp = resmgr_context_alloc(dpp);
    if (ctp == NULL) {
        perror("resmgr_context_alloc");
        return EXIT_FAILURE;
    }

    printf("%s ready, machine HELD\n", DEV_PATH);

    /* One thread, one message at a time: the handlers need no locks. */
    for (;;) {
        if (resmgr_block(ctp) == NULL) {
            perror("resmgr_block");
            return EXIT_FAILURE;
        }
        resmgr_handler(ctp);
    }
}
