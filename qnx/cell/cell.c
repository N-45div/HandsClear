/*
 * cell.c - keeps the list of people inside the robot cell: /dev/cell
 *
 * The arm may start only when this program keeps telling the arm driver that
 * the cell is clear. It owns two paths:
 *
 *   /dev/cell          write "in NAME CODE", "out NAME CODE" or
 *                      "claim NAME CODE" (the unknown person was me);
 *                      read for the list. "override NAME" is for root only.
 *   /dev/cell-camera   write only: "clear T", "hand T", "blind T". This is all
 *                      the AI can reach. It can veto movement and it can put
 *                      an unknown person on the list. It cannot take anybody
 *                      off, and it cannot start the arm.
 *
 * Why a crash cannot lose somebody:
 *   - the list is in a file, written and synced before the person is told
 *     "signed in"; a missing or damaged file counts as "unknown is inside"
 *   - the driver holds the arm unless it hears from this program, so while it
 *     is dead, hung or starting up the arm stays held (devarm.c)
 *   - every one of those holds also needs somebody to press start afterwards
 *
 * Usage: cell [-f file] [-N] [-U uid:gid]
 *   -N   no camera fitted: people and the start button only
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
#include <sys/stat.h>
#include <secpol/ids.h>
#include <secpol/secpol.h>

#include "roster.h"
#include "surgbot.h"

#define TICK_NS      50000000ull
#define WRONG_MAX    3              /* wrong codes before a pause */
#define WRONG_MS     10000u

static struct {
    sb_roster_t  roster;
    sb_cam_t     cam;
    int          camera;            /* 0 = none fitted */
    int          cam_was;
    const char  *file;
    int          arm_fd;
    uint32_t     told;              /* last hold bits the driver accepted */
    int          wrong;
    uint64_t     locked_until_ms;
    char         msg[64];           /* what happened last, for the screen */
    uint32_t     msg_seq;
    char         text[640];
    size_t       text_len;
    const void  *text_ocb;
} c;

static uint64_t now_ms(void)
{
    return sb_now_ns() / 1000000ull;
}

static void say(int severity, const char *fmt, const char *a, const char *b)
{
    snprintf(c.msg, sizeof(c.msg), fmt, a, b);
    c.msg_seq++;
    sb_log_rt(severity, "%s", c.msg);
}

/* ---- the record ---- */

static int save(const sb_roster_t *r)
{
    sb_roster_t t = *r;
    char tmp[256];
    snprintf(tmp, sizeof(tmp), "%s.new", c.file);
    sb_roster_seal(&t);
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    if (fd == -1) {
        return -1;
    }
    int ok = write(fd, &t, sizeof(t)) == (ssize_t)sizeof(t) && fsync(fd) == 0;
    ok = close(fd) == 0 && ok;
    /* The old record stays whole until the new one takes its name. */
    return ok && rename(tmp, c.file) == 0 ? 0 : -1;
}

static void load(void)
{
    char buf[sizeof(sb_roster_t) + 1];
    ssize_t n = -1;
    int fd = open(c.file, O_RDONLY);
    if (fd != -1) {
        n = read(fd, buf, sizeof(buf));
        close(fd);
    }
    if (sb_roster_load(&c.roster, buf, n < 0 ? 0 : (size_t)n) != 0) {
        say(SLOG2_WARNING, "no valid record%s%s: somebody may be inside", "", "");
    } else if (c.roster.n) {
        say(SLOG2_WARNING, "record read back: %s%s still inside", c.roster.who[0].name,
            c.roster.n > 1 ? " and others" : "");
    } else {
        say(SLOG2_INFO, "record read back: nobody inside%s%s", "", "");
    }
}

/* ---- the arm driver ---- */

static uint32_t wanted(void)
{
    uint32_t hold = c.roster.n ? SB_HOLD_PEOPLE : 0;
    if (c.camera && sb_cam_now(&c.cam, now_ms()) != SB_CAM_CLEAR) {
        hold |= SB_HOLD_CAMERA;
    }
    return hold;
}

/* Sent on every tick and at once on every change. If it stops arriving the
 * driver holds the arm by itself. */
static void tell_driver(void)
{
    uint32_t hold = wanted();
    if (c.arm_fd == -1) {
        c.arm_fd = open(SB_ARM_PATH, O_RDWR | O_CLOEXEC);
        if (c.arm_fd == -1) {
            c.told = SB_HOLD_CELL;
            return;
        }
    }
    int rc = devctl(c.arm_fd, DCMD_SB_CELL, &hold, sizeof(hold), NULL);
    if (rc == EOK) {
        c.told = hold;
        return;
    }
    c.told = SB_HOLD_CELL;
    if (rc != EBUSY) {
        close(c.arm_fd);
        c.arm_fd = -1;
    }
}

static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    uint64_t now = now_ms();
    if (c.camera) {
        static const char *const word[] = { "silent", "clear", "sees a hand", "blind" };
        int cam = sb_cam_now(&c.cam, now);
        if (cam != c.cam_was) {
            sb_log_rt(cam == SB_CAM_CLEAR ? SLOG2_INFO : SLOG2_WARNING, "camera %s", word[cam]);
            c.cam_was = cam;
        }
        if (sb_cam_person(&c.cam, now) && sb_roster_seen(&c.roster)) {
            tell_driver();
            if (save(&c.roster) != 0) {
                unlink(c.file);      /* no record means occupied */
            }
            say(SLOG2_WARNING, "camera: a hand, and nobody signed in%s%s", "", "");
        }
    }
    tell_driver();
    return 0;
}

/* ---- requests ---- */

static int is_root(resmgr_context_t *ctp)
{
    struct _client_info info;
    return ConnectClientInfo(ctp->info.scoid, &info, 0) != -1 && info.cred.euid == 0;
}

static int request(resmgr_context_t *ctp, const char *line)
{
    char verb[10] = "", name[SB_NAME_MAX + 1] = "", code[SB_CODE_MAX + 1] = "", more;
    int n = sscanf(line, "%9s %16s %9s %c", verb, name, code, &more);
    sb_roster_t next = c.roster;
    int rc;

    if (n == 3 && !strcmp(verb, "in")) {
        rc = sb_roster_enter(&next, name, code);
    } else if (n == 3 && !strcmp(verb, "claim")) {
        rc = sb_roster_claim(&next, name, code);
    } else if (n == 3 && !strcmp(verb, "out")) {
        if (now_ms() < c.locked_until_ms) {
            say(SLOG2_WARNING, "out refused%s%s: too many wrong codes, wait", "", "");
            return EAGAIN;
        }
        rc = sb_roster_leave(&next, name, code);
        if (rc == SB_R_CODE && ++c.wrong >= WRONG_MAX) {
            c.wrong = 0;
            c.locked_until_ms = now_ms() + WRONG_MS;
        } else if (rc == SB_R_OK) {
            c.wrong = 0;
        }
    } else if (n == 2 && !strcmp(verb, "override")) {
        if (!is_root(ctp)) {
            return EPERM;
        }
        rc = sb_roster_override(&next, name);
    } else {
        return EINVAL;
    }
    if (rc != SB_R_OK) {
        /* The name is not echoed: it may be the part that is not valid. */
        say(SLOG2_WARNING, "%s refused: %s", verb, sb_roster_error(rc));
        return rc == SB_R_CODE ? EACCES : rc == SB_R_FULL ? ENOSPC :
               rc == SB_R_FORMAT ? EINVAL : rc == SB_R_ALREADY ? EEXIST : ENOENT;
    }

    if (next.n >= c.roster.n) {
        /* Coming in: hold the arm first, then write it down, then answer. */
        c.roster = next;
        tell_driver();
        if (save(&c.roster) != 0) {
            int e = errno;
            unlink(c.file);          /* no record means occupied */
            say(SLOG2_ERROR, "%s is inside, but the record cannot be written%s", name, "");
            return e ? e : EIO;
        }
    } else {
        /* Going out: the person is inside until the record says otherwise. */
        if (save(&next) != 0) {
            int e = errno;
            say(SLOG2_ERROR, "%s stays inside: the record cannot be written%s", name, "");
            return e ? e : EIO;
        }
        c.roster = next;
        tell_driver();
    }
    say(!strcmp(verb, "override") ? SLOG2_WARNING : SLOG2_INFO, "%s %s", name,
        !strcmp(verb, "out") ? "signed out" :
        !strcmp(verb, "override") ? "removed by override" : "is inside");
    return EOK;
}

/* ---- /dev/cell and /dev/cell-camera ---- */

static iofunc_attr_t door_attr, cam_attr;

static int io_write(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE) {
        return ENOSYS;
    }
    char buf[64];
    size_t n = _IO_WRITE_GET_NBYTES(msg);
    if (n == 0 || n >= sizeof(buf) ||
        resmgr_msgread(ctp, buf, n, sizeof(msg->i)) != (ssize_t)n || memchr(buf, 0, n)) {
        return EINVAL;
    }
    buf[n] = '\0';
    if (ocb->attr == &cam_attr) {
        if (!c.camera || sb_cam_report(&c.cam, buf, now_ms()) != 0) {
            return EINVAL;
        }
        if (wanted() & ~c.told) {
            tell_driver();          /* a new veto does not wait for the tick */
        }
    } else {
        status = request(ctp, buf);
        memset(buf, 0, sizeof(buf));    /* it held a code */
        if (status != EOK) {
            return status;
        }
    }
    _IO_SET_WRITE_NBYTES(ctp, n);
    return _RESMGR_NPARTS(0);
}

static void format(void)
{
    static const char *const word[] = { "silent", "clear", "hand", "blind" };
    size_t cap = sizeof(c.text), n = 0;
#define PUT(...) do { \
        int k_ = snprintf(c.text + n, cap - n, __VA_ARGS__); \
        if (k_ > 0) { n = (n + (size_t)k_ < cap) ? n + (size_t)k_ : cap - 1; } \
    } while (0)
    PUT("inside  %u", c.roster.n);
    for (uint32_t i = 0; i < c.roster.n; i++) {
        PUT(" %s", c.roster.who[i].name);
    }
    PUT("\ncamera  %s\n", c.camera ? word[sb_cam_now(&c.cam, now_ms())] : "none");
    PUT("driver  %s\n", c.arm_fd == -1 ? "not reached" : "told");
    PUT("last    %u %s\n", c.msg_seq, c.msg);
#undef PUT
    c.text_len = n;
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
    if (ocb->attr == &cam_attr) {
        return EBADF;
    }
    if (ocb->offset == 0) {
        format();
        c.text_ocb = ocb;
    }
    size_t off = (size_t)ocb->offset;
    size_t left = (c.text_ocb == ocb && off < c.text_len) ? c.text_len - off : 0;
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes > left) {
        nbytes = left;
    }
    _IO_SET_READ_NBYTES(ctp, nbytes);
    if (nbytes == 0) {
        return _RESMGR_NPARTS(0);
    }
    SETIOV(ctp->iov, c.text + off, nbytes);
    ocb->offset += (off_t)nbytes;
    return _RESMGR_NPARTS(1);
}

static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    if (c.text_ocb == ocb) {
        c.text_ocb = NULL;
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

static int attach(dispatch_t *dpp, const char *path, iofunc_attr_t *attr, mode_t mode,
                  const resmgr_connect_funcs_t *cf, const resmgr_io_funcs_t *iof)
{
    resmgr_attr_t ra;
    memset(&ra, 0, sizeof(ra));
    ra.nparts_max = 1;
    ra.msg_max_size = 2048;
    iofunc_attr_init(attr, S_IFCHR | mode, NULL, NULL);
    int id = secpol_resmgr_attach(NULL, dpp, &ra, path, _FTYPE_ANY, 0, cf, iof, attr, NULL);
    if (id == -1) {
        id = resmgr_attach(dpp, &ra, path, _FTYPE_ANY, 0, cf, iof, attr);
    }
    if (id == -1) {
        fprintf(stderr, "cell: attach %s: %s\n", path, strerror(errno));
    }
    return id;
}

int main(int argc, char **argv)
{
    const char *run_as = NULL;
    c.file = "/data/surgbot/roster";
    c.camera = 1;
    c.arm_fd = -1;
    c.told = SB_HOLD_CELL;
    int opt;
    while ((opt = getopt(argc, argv, "f:NU:")) != -1) {
        switch (opt) {
        case 'f': c.file = optarg; break;
        case 'N': c.camera = 0; break;
        case 'U': run_as = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-f file] [-N] [-U uid:gid]\n", argv[0]);
            return 1;
        }
    }
    sb_log_init("cell");
    sb_thread_name("cell");
    load();

    dispatch_t *dpp = dispatch_create_channel(-1, DISPATCH_FLAG_NOLOCK);
    if (dpp == NULL) {
        perror("cell: dispatch_create_channel");
        return 1;
    }
    static resmgr_connect_funcs_t cf;
    static resmgr_io_funcs_t iof;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &cf, _RESMGR_IO_NFUNCS, &iof);
    iof.read = io_read;
    iof.read64 = io_read;
    iof.write = io_write;
    iof.write64 = io_write;
    iof.close_ocb = io_close_ocb;

    /* One cell keeper: a second one would be refused by the driver anyway. */
    if (access(SB_CELL_PATH, F_OK) == 0) {
        fprintf(stderr, "cell: %s exists already\n", SB_CELL_PATH);
        return 1;
    }
    if (attach(dpp, SB_CELL_PATH, &door_attr, 0664, &cf, &iof) == -1 ||
        attach(dpp, SB_CELL_CAM_PATH, &cam_attr, 0220, &cf, &iof) == -1) {
        return 1;
    }
    if (run_as != NULL && set_ids_from_arg(run_as) != EOK) {
        fprintf(stderr, "cell: -U %s: %s\n", run_as, strerror(errno));
        return 1;
    }

    int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    struct sigevent ev;
    timer_t tid;
    SIGEV_PULSE_INIT(&ev, coid, SB_PRIO_CELL, code, 0);
    struct itimerspec its = { { 0, TICK_NS }, { 0, TICK_NS } };
    if (code == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1 ||
        timer_settime(tid, 0, &its, NULL) == -1) {
        perror("cell: timer");
        return 1;
    }
    if (sb_set_prio(SCHED_FIFO, SB_PRIO_CELL) != 0) {
        return 1;
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        perror("cell: dispatch_context_alloc");
        return 1;
    }
    sb_log(SLOG2_INFO, "%s ready, record %s, camera %s", SB_CELL_PATH, c.file,
           c.camera ? "required" : "not fitted");
    for (;;) {
        dispatch_context_t *got = dispatch_block(ctp);
        if (got == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("cell: dispatch_block");
            return 1;
        }
        ctp = got;
        dispatch_handler(ctp);
    }
}
