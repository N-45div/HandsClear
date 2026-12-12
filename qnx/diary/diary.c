/*
 * diary.c - the action diary: what the arm did and what stopped it. /dev/history
 *
 * The arm driver and the people list each keep their last 64 events in memory
 * (common/diarylib.h). This program asks both for the new ones about 20 times a
 * second, writes them down, and shows the last 50 as text on /dev/history.
 *
 * Memory explains, it never permits: nothing that decides about the arm reads
 * /dev/history or the files. If this program is slow, stuck or dead, the arm
 * is not told and does not notice. Its questions only copy; they do not move,
 * hold or release anything (DCMD_SB_EVENTS).
 *
 * The files: two, in turn, in the directory. Each holds the whole of the last
 * 50 entries, a number that grows with every write, where in the two rings it
 * stopped, and a checksum. A write goes to the file that is not the newest,
 * under a new name, is synced, takes its name, and the directory is synced
 * (the same steps as the people list in cell.c). At start the newest file that
 * is whole counts. The size is fixed, so a full disk is the only way to fail,
 * and then /dev/history says "NOT SAVED" and the write is tried again.
 *
 * /dev/history is plain text, read only, and nobody can write to it.
 *
 * Usage: diary [-d dir] [-B name] [-U uid:gid]
 *   -d   directory of the two files (default /data/history)
 *   -B   shared-memory name that stays as long as the machine is up, so that
 *        a restart of this program is told from a restart of the machine
 */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/iofunc.h>      /* before dispatch.h: it defines the OCB type */
#include <sys/dispatch.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <secpol/ids.h>
#include <secpol/secpol.h>

#include "surgbot.h"

#define TICK_NS      50000000ull      /* 20 times a second */
#define WRITE_MS     250u             /* the least time between two writes */
#define RETRY_MS     1000u
#define PENDING_MAX  256

static struct {
    sb_hist_file_t h;
    const char    *dir;
    const char    *boot_name;
    uint32_t       boot;
    int            newest;            /* the file the newest good copy is in, or -1 */
    int            dirty;             /* what we know is not all in a file */
    int            saved;
    uint64_t       next_write_ms;
    int            fd[2];             /* the driver, the keeper */
    int            contacted[2];
    char           text[16384];
    size_t         text_len;
    const void    *text_ocb;
} d;

static uint64_t now_ms(void)
{
    return sb_now_ns() / 1000000ull;
}

/* ---- the files ---- */

static void path_of(int slot, int tmp, char *out, size_t cap)
{
    snprintf(out, cap, "%s/history.%c%s", d.dir, slot ? 'b' : 'a', tmp ? ".new" : "");
}

static int write_file(const sb_hist_file_t *h, int slot)
{
    char path[256], tmp[264];
    path_of(slot, 0, path, sizeof(path));
    path_of(slot, 1, tmp, sizeof(tmp));
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd == -1) {
        return -1;
    }
    int ok = write(fd, h, sizeof(*h)) == (ssize_t)sizeof(*h) && fsync(fd) == 0;
    int e = errno;
    ok = close(fd) == 0 && ok;
    /* The other copy stays whole until this one takes its name, and the name
     * counts only once the directory is on the disk too. */
    if (!ok || rename(tmp, path) != 0) {
        errno = ok ? errno : e;
        return -1;
    }
    fd = open(d.dir, O_RDONLY);
    if (fd == -1) {
        return -1;
    }
    ok = fsync(fd) == 0;
    e = errno;
    close(fd);
    errno = e;
    return ok ? 0 : -1;
}

/* Everything we know, to the disk. Fails quietly: the text says so. */
static void save(void)
{
    sb_hist_file_t t = d.h;
    t.gen = d.h.gen + 1u;
    t.boot = d.boot;
    sb_hist_seal(&t);
    int slot = d.newest < 0 ? 0 : sb_hist_slot(d.newest);
    if (write_file(&t, slot) == 0) {
        d.h = t;
        d.newest = slot;
        d.dirty = 0;
        if (!d.saved) {
            sb_log_rt(SLOG2_INFO, "the history is written again");
        }
        d.saved = 1;
        d.next_write_ms = now_ms() + WRITE_MS;
        return;
    }
    if (d.saved) {
        sb_log_rt(SLOG2_ERROR, "cannot write the history: %s", strerror(errno));
    }
    d.saved = 0;
    d.next_write_ms = now_ms() + RETRY_MS;
}

/* Read both files. Returns how many were there but not whole. */
static int load(void)
{
    sb_hist_file_t f[2];
    int ok[2] = { 0, 0 }, damaged = 0;
    for (int s = 0; s < 2; s++) {
        char path[256];
        path_of(s, 0, path, sizeof(path));
        int fd = open(path, O_RDONLY);
        if (fd == -1) {
            continue;
        }
        char *buf = malloc(sizeof(sb_hist_file_t) + 1);
        ssize_t n = buf ? read(fd, buf, sizeof(sb_hist_file_t) + 1) : -1;
        close(fd);
        ok[s] = n > 0 && sb_hist_check(&f[s], buf, (size_t)n) == 0;
        damaged += !ok[s];
        free(buf);
    }
    int pick = sb_hist_pick(&f[0], ok[0], &f[1], ok[1]);
    sb_hist_init(&d.h);
    d.newest = -1;
    if (pick >= 0) {
        d.h = f[pick];
        d.newest = pick;
    }
    return damaged;
}

/* Has the machine been restarted since the last time? A name in shared memory
 * outlives this program and not the machine. */
static uint32_t find_boot(void)
{
    int fd = shm_open(d.boot_name, O_CREAT | O_EXCL | O_RDWR, 0600);
    if (fd != -1) {
        close(fd);
        return d.h.boot + 1u;
    }
    if (errno == EEXIST && d.h.boot) {
        return d.h.boot;
    }
    return d.h.boot + 1u;
}

/* ---- the two sources ---- */

static void poll_sources(void)
{
    static sb_event_t pend[2][PENDING_MAX];
    size_t np[2] = { 0, 0 };
    static const char *const path[2] = { SB_ARM_PATH, SB_CELL_PATH };

    /* The driver first, the keeper after: every sign-in that came before an
     * event of the driver is in hand when the driver's event is written. */
    for (int s = 0; s < 2; s++) {
        for (int round = 0; round < 8; round++) {
            if (d.fd[s] == -1) {
                d.fd[s] = open(path[s], O_RDONLY | O_CLOEXEC);
                if (d.fd[s] == -1) {
                    break;
                }
            }
            sb_events_xchg_t x;
            memset(&x, 0, sizeof(x));
            x.req.instance = d.h.src_instance[s];
            x.req.last_seq = d.h.src_seq[s];
            int rc = devctl(d.fd[s], DCMD_SB_EVENTS, &x, sizeof(x), NULL);
            if (rc != EOK) {
                close(d.fd[s]);         /* the source is gone or restarting */
                d.fd[s] = -1;
                break;
            }
            sb_events_rep_t rep = x.rep;
            if (rep.n > SB_EV_PER_CALL) {
                break;
            }
            np[s] += sb_hist_accept(&d.h, s, &rep, d.contacted[s], now_ms(), pend[s] + np[s],
                                    PENDING_MAX - np[s]);
            d.contacted[s] = 1;
            if (!rep.more || np[s] + SB_EV_PER_CALL + 1 > PENDING_MAX) {
                break;
            }
        }
    }

    /* In the order they happened. The same millisecond: the keeper's first. */
    static const sb_event_t *order[2 * PENDING_MAX];
    size_t i = 0, k = 0, n = 0;
    while (i < np[0] || k < np[1]) {
        if (k >= np[1] || (i < np[0] && pend[0][i].ms < pend[1][k].ms)) {
            order[n++] = &pend[0][i++];
        } else {
            order[n++] = &pend[1][k++];
        }
    }
    /* The file holds the last SB_HIST_MAX entries. Of a burst bigger than that, the
     * first ones would be pushed out at once, and the note that some events
     * were missed with them. Those only change who is on the list. */
    size_t keep = n > SB_HIST_MAX - 4 ? n - (SB_HIST_MAX - 4) : 0;
    for (size_t j = 0; j < n; j++) {
        if (j < keep && order[j]->kind != SB_EV_GAP) {
            sb_mirror_apply(&d.h, order[j]);
        } else {
            sb_hist_event(&d.h, d.boot, order[j]);
        }
        d.dirty = 1;
    }
}

/* ---- /dev/history ---- */

static iofunc_attr_t hist_attr;

static void format(void)
{
    d.text_len = sb_hist_text(&d.h, now_ms(), !d.saved ? 0 : d.dirty ? 2 : 1, d.text, sizeof(d.text));
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    if (ocb->offset == 0) {
        format();
        d.text_ocb = ocb;
    }
    size_t off = (size_t)ocb->offset;
    size_t left = (d.text_ocb == ocb && off < d.text_len) ? d.text_len - off : 0;
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes > left) {
        nbytes = left;
    }
    _IO_SET_READ_NBYTES(ctp, nbytes);
    if (nbytes == 0) {
        return _RESMGR_NPARTS(0);
    }
    SETIOV(ctp->iov, d.text + off, nbytes);
    ocb->offset += (off_t)nbytes;
    return _RESMGR_NPARTS(1);
}

/* Nobody writes here. Not even root: the entries come from the two sources. */
static int io_write(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb)
{
    (void)ctp; (void)msg; (void)ocb;
    return EBADF;
}

static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    if (d.text_ocb == ocb) {
        d.text_ocb = NULL;
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    poll_sources();
    if ((d.dirty || !d.saved) && now_ms() >= d.next_write_ms) {
        save();
    }
    return 0;
}

static int fatal(const char *what)
{
    int e = errno;
    fprintf(stderr, "diary: %s: %s\n", what, strerror(e));
    sb_log(SLOG2_ERROR, "cannot start: %s: %s", what, strerror(e));
    return 1;
}

int main(int argc, char **argv)
{
    const char *run_as = NULL;
    d.dir = "/data/history";
    d.boot_name = "/surgbot-diary-boot";
    d.fd[0] = d.fd[1] = -1;
    int opt;
    while ((opt = getopt(argc, argv, "d:B:U:")) != -1) {
        switch (opt) {
        case 'd': d.dir = optarg; break;
        case 'B': d.boot_name = optarg; break;
        case 'U': run_as = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-d dir] [-B name] [-U uid:gid]\n", argv[0]);
            return 1;
        }
    }
    sb_log_init("diary");
    sb_thread_name("diary");

    if (mkdir(d.dir, 0700) != 0 && errno != EEXIST) {
        return fatal(d.dir);
    }
    int damaged = load();
    d.boot = find_boot();
    d.h.boot = d.boot;
    d.saved = 1;
    poll_sources();                 /* what happened while we were not there comes first */
    if (damaged) {
        sb_event_t e;
        memset(&e, 0, sizeof(e));
        e.kind = SB_EV_FILE_BAD;
        e.ms = now_ms();
        sb_hist_event(&d.h, d.boot, &e);
    }
    {
        sb_event_t e;
        memset(&e, 0, sizeof(e));
        e.kind = SB_EV_DIARY_START;
        e.ms = now_ms();
        sb_hist_event(&d.h, d.boot, &e);
    }
    d.dirty = 1;

    dispatch_t *dpp = dispatch_create_channel(-1, DISPATCH_FLAG_NOLOCK);
    if (dpp == NULL) {
        return fatal("dispatch_create_channel");
    }
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.read = io_read;
    iof.read64 = io_read;
    iof.write = io_write;
    iof.write64 = io_write;
    iof.close_ocb = io_close_ocb;

    if (access(SB_HISTORY_PATH, F_OK) == 0) {
        errno = EEXIST;
        return fatal(SB_HISTORY_PATH);
    }
    resmgr_attr_t ra;
    memset(&ra, 0, sizeof(ra));
    ra.nparts_max = 1;
    ra.msg_max_size = 2048;
    iofunc_attr_init(&hist_attr, S_IFCHR | 0444, NULL, NULL);
    int id = secpol_resmgr_attach(NULL, dpp, &ra, SB_HISTORY_PATH, _FTYPE_ANY, 0, &cf, &iof, &hist_attr, NULL);
    if (id == -1) {
        id = resmgr_attach(dpp, &ra, SB_HISTORY_PATH, _FTYPE_ANY, 0, &cf, &iof, &hist_attr);
    }
    if (id == -1) {
        return fatal(SB_HISTORY_PATH);
    }
    if (run_as != NULL && set_ids_from_arg(run_as) != EOK) {
        return fatal(run_as);
    }

    save();                         /* the first write: if it cannot be done, /dev/history says so */

    int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    struct sigevent ev;
    timer_t tid;
    SIGEV_PULSE_INIT(&ev, coid, SB_PRIO_DIARY, code, 0);
    struct itimerspec its = { { 0, TICK_NS }, { 0, TICK_NS } };
    if (code == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1 ||
        timer_settime(tid, 0, &its, NULL) == -1) {
        return fatal("timer");
    }
    if (sb_set_prio(SCHED_RR, SB_PRIO_DIARY) != 0) {
        return fatal("priority");
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        return fatal("dispatch_context_alloc");
    }
    sb_log(SLOG2_INFO, "%s ready, files in %s, boot %u", SB_HISTORY_PATH, d.dir, d.boot);
    for (;;) {
        dispatch_context_t *got = dispatch_block(ctp);
        if (got == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("diary: dispatch_block");
            return 1;
        }
        ctp = got;
        dispatch_handler(ctp);
    }
}
