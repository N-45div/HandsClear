/*
 * sbprobe.c - one access attempt, used by check.sh on the secure image.
 *
 *   sbprobe open-r  PATH    open(PATH, O_RDONLY)
 *   sbprobe open-w  PATH    open(PATH, O_WRONLY)
 *   sbprobe attach  PATH    put a channel of our own on PATH (resource manager)
 *   sbprobe shm     NAME    shm_open(NAME, O_RDWR), no create
 *   sbprobe shm-r   NAME    shm_open(NAME, O_RDONLY), no create
 *   sbprobe name    NAME    name_open(NAME): connect to a name_attach() server
 *   sbprobe socket  udp     socket(AF_INET, SOCK_DGRAM): reach the network stack
 *   sbprobe prio    N       give this thread FIFO priority N
 *   sbprobe spawn   PATH    start the program PATH (posix_spawn) and wait for it
 *
 * It prints who it is (user id and security type) and what the operating
 * system answered. Exit status: 0 the access was granted, 1 it was refused,
 * 2 bad usage. check.sh runs the same binary, as root, under different
 * security types (on -T type), so the only thing that differs between a
 * granted and a refused line is the type.
 *
 * Not part of the SurgBot stack: it never sends a command to the arm.
 */
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <sched.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/mman.h>
#include <sys/resmgr.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <secpol/secpol.h>

static const char *step = "";   /* which call was refused, for attach */

static int try_attach(const char *path)
{
    /* A resource manager needs a channel that other processes may connect
     * to, then a place in the pathname space for it. */
    step = " at dispatch_create_channel";
    dispatch_t *dpp = dispatch_create_channel(-1, DISPATCH_FLAG_NOLOCK);
    if (dpp == NULL) {
        return -1;
    }
    step = " at resmgr_attach";
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    static iofunc_attr_t attr;
    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iofunc_attr_init(&attr, S_IFCHR | 0600, NULL, NULL);
    /* _RESMGR_FLAG_AFTER: if this is granted while the real driver is
     * running, we sit behind it and never receive a client. */
    int id = resmgr_attach(dpp, &rattr, path, _FTYPE_ANY, _RESMGR_FLAG_AFTER, &cf, &iof, &attr);
    if (id == -1) {
        return -1;
    }
    resmgr_detach(dpp, id, _RESMGR_DETACH_ALL);
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "usage: %s open-r|open-w|attach|shm|shm-r|name|socket|prio|spawn TARGET\n",
                argv[0]);
        return 2;
    }
    const char *op = argv[1], *target = argv[2];
    int rc;

    errno = 0;
    if (strcmp(op, "open-r") == 0) {
        rc = open(target, O_RDONLY);
    } else if (strcmp(op, "open-w") == 0) {
        rc = open(target, O_WRONLY);
    } else if (strcmp(op, "attach") == 0) {
        rc = try_attach(target);
    } else if (strcmp(op, "shm") == 0) {
        rc = shm_open(target, O_RDWR, 0);
    } else if (strcmp(op, "shm-r") == 0) {
        rc = shm_open(target, O_RDONLY, 0);
    } else if (strcmp(op, "name") == 0) {
        rc = name_open(target, 0);
    } else if (strcmp(op, "socket") == 0) {
        rc = socket(AF_INET, SOCK_DGRAM, 0);
    } else if (strcmp(op, "prio") == 0) {
        struct sched_param sp;
        memset(&sp, 0, sizeof(sp));
        sp.sched_priority = atoi(target);
        errno = pthread_setschedparam(pthread_self(), SCHED_FIFO, &sp);
        rc = (errno == 0) ? 0 : -1;
    } else if (strcmp(op, "spawn") == 0) {
        char *child_argv[] = { (char *)target, "0", NULL };
        pid_t pid;
        errno = posix_spawn(&pid, target, NULL, NULL, child_argv, NULL);
        rc = (errno == 0) ? 0 : -1;
        if (rc == 0) {
            waitpid(pid, NULL, 0);
        }
    } else {
        fprintf(stderr, "%s: unknown operation %s\n", argv[0], op);
        return 2;
    }
    int err = errno;

    /* Our own type, by name: the policy file is opened once and kept, so the
     * name it returns stays valid. */
    uint32_t tid = secpol_type_id();
    secpol_file_t *pol = secpol_open(NULL, SECPOL_USE_AS_DEFAULT);
    const char *tname = (pol != NULL) ? secpol_get_type_name(pol, tid) : NULL;
    char tbuf[32];
    if (tname == NULL) {
        snprintf(tbuf, sizeof(tbuf), "type-id %u", (unsigned)tid);
        tname = tbuf;
    }
    if (rc == -1) {
        printf("uid %d, type %s: %s %s: REFUSED%s (%s)\n", (int)geteuid(), tname, op, target,
               step, strerror(err));
        return 1;
    }
    printf("uid %d, type %s: %s %s: granted\n", (int)geteuid(), tname, op, target);
    return 0;
}
