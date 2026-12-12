/*
 * cell.c - keeps the list of people inside the robot cell: /dev/cell
 *
 * The arm may start only when this program keeps telling the arm driver that
 * the cell is clear. It owns two paths:
 *
 *   /dev/cell          write "in NAME CODE" or "out NAME CODE"; read for the
 *                      list. "override NAME" is for root on this machine only:
 *                      a supervisor who went and looked. "unknown" has no other
 *                      way off the list.
 *   /dev/cell-camera   write only: "clear T", "hand T", "blind T". This is all
 *                      the AI can reach. It can veto movement and it can put
 *                      an unknown person on the list. It cannot take anybody
 *                      off, and it cannot start the arm.
 *
 * Why a crash cannot lose somebody:
 *   - the list is in a file, written and synced before the person is told
 *     "signed in"; a missing or damaged file counts as "unknown is inside"
 *   - if the file cannot be written, the arm is held until it can, and a note
 *     in shared memory makes a restart start from "unknown" too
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
#include <sys/mman.h>
#include <sys/stat.h>
#include <secpol/ids.h>
#include <secpol/secpol.h>

#include "roster.h"
#include "surgbot.h"

#define TICK_NS      50000000ull
#define WRONG_MAX    3              /* wrong codes for one name before a pause */
#define WRONG_MS     10000u         /* first pause, doubled every time */
#define WRONG_MS_MAX 600000u
#define RETRY_MS     1000u
#define UNSAVED      "/cell-unsaved"

static struct {
    sb_roster_t  roster;
    sb_cam_t     cam;
    int          camera;            /* 0 = none fitted */
    int          cam_was;
    const char  *file;
    int          arm_fd;
    uint32_t     told;              /* last hold bits the driver accepted */
    int          unsaved;           /* the file does not say what we know */
    int          touched;           /* the last save may have replaced a copy on disk */
    uint64_t     retry_ms;
    int          refused;           /* the driver listens to another keeper */
    /* Wrong codes, for each person on the list. Only that person's own code,
     * or leaving the list, forgets them. */
    struct {
        char     name[SB_NAME_MAX];
        int      wrong;
        uint32_t pause_ms;
        uint64_t until_ms;
    } guess[SB_ROSTER_MAX];
    sb_ering_t   ring;              /* the last events, for the diary (common/diarylib.h) */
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

/* An event for the diary: a fixed-size copy, nothing waits. Nothing here ever
 * reads it back. */
static void ev(uint32_t kind, const char *name, uint32_t arg, uint32_t hold)
{
    sb_event_t e;
    memset(&e, 0, sizeof(e));
    e.kind = kind;
    e.arg = arg;
    e.hold = hold;
    e.ms = now_ms();
    snprintf(e.name, sizeof(e.name), "%s", name);
    sb_ering_add(&c.ring, &e);
}

static void say(int severity, const char *fmt, const char *a, const char *b)
{
    snprintf(c.msg, sizeof(c.msg), fmt, a, b);
    c.msg_seq++;
    sb_log_rt(severity, "%s", c.msg);
}

/* ---- the record ---- */

/* One copy of the record: written whole under another name, then given its
 * name, and counted only once the directory is on the disk too. The old copy
 * stays whole until the new one takes its name. */
static int save_one(const char *path, const sb_roster_t *r)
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
    if (!ok || rename(tmp, path) != 0) {
        return -1;
    }
    c.touched = 1;              /* from here on the disk may say something new */
    char dir[256];
    snprintf(dir, sizeof(dir), "%s", path);
    char *slash = strrchr(dir, '/');
    strcpy(slash ? (slash == dir ? slash + 1 : slash) : dir, slash ? "" : ".");
    fd = open(dir, O_RDONLY);
    if (fd == -1) {
        return -1;
    }
    ok = fsync(fd) == 0;
    int e = errno;
    close(fd);
    errno = e;
    return ok ? 0 : -1;
}

static void second_copy(char *out, size_t cap)
{
    snprintf(out, cap, "%s.2", c.file);
}

/* The record is kept twice, one after the other, so that at every moment one
 * copy is whole: the first copy is written and synced, then the second. A
 * failure after the first rename leaves the two different on disk, and at
 * start-up different copies mean both lists (see sb_roster_merge). */
static int save(const sb_roster_t *r)
{
    char two[256];
    second_copy(two, sizeof(two));
    c.touched = 0;
    if (save_one(c.file, r) != 0) {
        return -1;
    }
    return save_one(two, r);
}

/* Write down what we know. While that fails the arm stays held, and whoever
 * starts next must not believe the old file. */
static int record(void)
{
    if (save(&c.roster) == 0) {
        if (c.unsaved) {
            /* Recovered only when the note is gone: with it a restart would
             * throw away what was just written. */
            if (shm_unlink(UNSAVED) != 0 && errno != ENOENT) {
                sb_log_rt(SLOG2_ERROR, "the record is written, but the note cannot be removed");
                c.retry_ms = now_ms() + RETRY_MS;
                errno = EIO;
                return -1;
            }
            c.unsaved = 0;
            ev(SB_EV_SAVE_OK, "", 0, 0);
            sb_log_rt(SLOG2_INFO, "the record is written again");
        }
        return 0;
    }
    int e = errno ? errno : EIO;
    if (!c.unsaved) {
        c.unsaved = 1;
        int fd = shm_open(UNSAVED, O_CREAT | O_RDWR, 0600);
        if (fd != -1) {
            close(fd);
        } else {
            sb_log_rt(SLOG2_ERROR, "no note in shared memory either");
        }
        char two[256];
        second_copy(two, sizeof(two));
        if ((unlink(c.file) != 0 && errno != ENOENT) || (unlink(two) != 0 && errno != ENOENT)) {
            /* A disk that turned read-only: the old record outlives a reboot.
             * Nobody was told "signed in" since (docs/security-policy.md). */
            sb_log_rt(SLOG2_ERROR, "the old record could not be removed");
        }
        sb_log_rt(SLOG2_ERROR, "cannot write the record: %s. The arm stays held", strerror(e));
    }
    c.retry_ms = now_ms() + RETRY_MS;
    errno = e;
    return -1;
}

static int read_copy(const char *path, sb_roster_t *r)
{
    char buf[sizeof(sb_roster_t) + 1];
    ssize_t n = -1;
    int fd = open(path, O_RDONLY);
    if (fd != -1) {
        n = read(fd, buf, sizeof(buf));
        close(fd);
    }
    return sb_roster_load(r, buf, n < 0 ? 0 : (size_t)n) == 0;
}

static void load(void)
{
    sb_roster_t a, b;
    int a_ok = 0, b_ok = 0, how;
    int fd = shm_open(UNSAVED, O_RDONLY, 0);
    if (fd != -1) {
        close(fd);              /* the last keeper could not write all it knew */
    } else {
        char two[256];
        second_copy(two, sizeof(two));
        a_ok = read_copy(c.file, &a);
        b_ok = read_copy(two, &b);
    }
    how = sb_roster_merge(&c.roster, &a, a_ok, &b, b_ok);
    ev(SB_EV_CELL_START, "", c.roster.n, how < 0 ? 0 : 1);
    for (uint32_t i = 0; i < c.roster.n; i++) {
        ev(SB_EV_LISTED, c.roster.who[i].name, 0, 0);
    }
    if (how < 0) {
        say(SLOG2_WARNING, "no valid record%s%s: somebody may be inside", "", "");
    } else if (how > 0) {
        say(SLOG2_WARNING, "the two copies of the record differ%s%s: everybody on either is inside", "", "");
    } else if (c.roster.n) {
        say(SLOG2_WARNING, "record read back: %s%s still inside", c.roster.who[0].name,
            c.roster.n > 1 ? " and others" : "");
    } else {
        say(SLOG2_INFO, "record read back: nobody signed in%s%s", "", "");
    }
}

/* ---- the arm driver ---- */

static uint32_t wanted(void)
{
    uint32_t hold = c.roster.n || c.unsaved ? SB_HOLD_PEOPLE : 0;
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
        c.arm_fd = open(SB_ARM_CELL_PATH, O_WRONLY | O_CLOEXEC);
        if (c.arm_fd == -1) {
            c.told = SB_HOLD_CELL;
            return;
        }
    }
    int rc = devctl(c.arm_fd, DCMD_SB_CELL, &hold, sizeof(hold), NULL);
    if (rc == EOK) {
        c.told = hold;
        c.refused = 0;
        return;
    }
    c.told = SB_HOLD_CELL;
    if (rc == EBUSY && !c.refused) {
        c.refused = 1;
        sb_log_rt(SLOG2_ERROR, "the arm driver listens to another keeper");
    }
    if (rc != EBUSY) {
        close(c.arm_fd);
        c.arm_fd = -1;
    }
}

static void look_for_person(void)
{
    if (c.camera && sb_cam_person(&c.cam, now_ms()) && sb_roster_seen(&c.roster)) {
        tell_driver();
        if (record() == 0) {
            ev(SB_EV_MADE_UNKNOWN, SB_UNKNOWN, 0, 0);
        } else {
            ev(SB_EV_SAVE_FAILED, SB_UNKNOWN, 3, 0);
        }
        say(SLOG2_WARNING, "camera: a hand, and nobody signed in%s%s", "", "");
    }
}

static int on_tick(message_context_t *ctp, int code, unsigned flags, void *handle)
{
    (void)ctp; (void)code; (void)flags; (void)handle;
    uint64_t now = now_ms();
    if (c.unsaved && now >= c.retry_ms) {
        record();
    }
    if (c.camera) {
        static const char *const word[] = { "silent", "clear", "sees a hand", "blind" };
        int cam = sb_cam_now(&c.cam, now);
        if (cam != c.cam_was) {
            sb_log_rt(cam == SB_CAM_CLEAR ? SLOG2_INFO : SLOG2_WARNING, "camera %s", word[cam]);
            if (cam == SB_CAM_CLEAR) {
                ev(SB_EV_CAM_CLEAR, "", 0, 0);
            } else {
                ev(SB_EV_CAM_VETO, "", (uint32_t)cam == SB_CAM_SILENT ? 0 : (uint32_t)cam, 0);
            }
            c.cam_was = cam;
        }
        look_for_person();
    }
    tell_driver();
    return 0;
}

/* ---- requests ---- */

/* The wrong-code counter of somebody on the list; made when first needed. */
static int guess_slot(const char *name)
{
    int spare = 0;
    for (int i = 0; i < SB_ROSTER_MAX; i++) {
        if (!strcmp(c.guess[i].name, name)) {
            return i;
        }
        int used = 0;
        for (uint32_t k = 0; k < c.roster.n; k++) {
            used |= !strcmp(c.guess[i].name, c.roster.who[k].name);
        }
        if (!used) {
            spare = i;              /* as many slots as people: one is always spare */
        }
    }
    memset(&c.guess[spare], 0, sizeof(c.guess[0]));
    snprintf(c.guess[spare].name, sizeof(c.guess[0].name), "%s", name);
    return spare;
}

static int is_root(resmgr_context_t *ctp)
{
    struct _client_info info;
    return ConnectClientInfo(ctp->info.scoid, &info, 0) != -1 && info.cred.euid == 0;
}

static int request(resmgr_context_t *ctp, const char *line)
{
    char verb[10] = "", name[SB_NAME_MAX + 1] = "", code[SB_CODE_MAX + 1] = "", visit[10] = "", more;
    int n = sscanf(line, "%9s %16s %9s %9s %c", verb, name, code, visit, &more);
    int people = n == 3 || n == 4;      /* in / out NAME CODE [VISIT] */
    sb_roster_t next = c.roster;
    int rc;

    if (c.refused && people) {
        say(SLOG2_ERROR, "refused%s%s: the arm listens to another keeper", "", "");
        return EBUSY;
    }
    if (people && !strcmp(verb, "in")) {
        rc = sb_roster_enter_v(&next, name, code, visit);
    } else if (people && !strcmp(verb, "out")) {
        rc = sb_roster_leave_v(&next, name, code, visit);
        if (rc == SB_R_OK || rc == SB_R_CODE) {
            int g = guess_slot(name);
            if (now_ms() < c.guess[g].until_ms) {
                say(SLOG2_WARNING, "out refused%s%s: too many wrong codes, wait", "", "");
                return EAGAIN;      /* also for the right code: no hint */
            }
            if (rc == SB_R_OK) {
                memset(&c.guess[g], 0, sizeof(c.guess[0]));
            } else if (++c.guess[g].wrong >= WRONG_MAX) {
                uint32_t pause = c.guess[g].pause_ms ? c.guess[g].pause_ms * 2 : WRONG_MS;
                c.guess[g].wrong = 0;
                c.guess[g].pause_ms = pause > WRONG_MS_MAX ? WRONG_MS_MAX : pause;
                c.guess[g].until_ms = now_ms() + c.guess[g].pause_ms;
            }
        }
    } else if (n == 2 && !strcmp(verb, "override")) {
        if (!is_root(ctp)) {
            return EPERM;
        }
        rc = sb_roster_override(&next, name);
        for (int i = 0; rc == SB_R_OK && i < SB_ROSTER_MAX; i++) {
            if (!strcmp(c.guess[i].name, name)) {
                memset(&c.guess[i], 0, sizeof(c.guess[0]));
            }
        }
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
        if (record() != 0) {
            ev(SB_EV_SAVE_FAILED, name, 1, 0);
            say(SLOG2_ERROR, "%s is inside, but the record cannot be written%s", name, "");
            return EIO;
        }
    } else {
        /* Going out: the person is inside until the record says otherwise. */
        if (save(&next) != 0) {
            /* A copy may have been replaced, so the disk may already say
             * "gone" though the answer is no. Write what we know again, once;
             * if that fails too nothing is lost: the other copy still has
             * him, and two copies that differ mean both lists. If no copy was
             * replaced the disk is right as it is, and is left alone. */
            if (c.touched) {
                (void)save(&c.roster);
            }
            ev(SB_EV_SAVE_FAILED, name, 2, 0);
            say(SLOG2_ERROR, "%s stays inside: the record cannot be written%s", name, "");
            return EIO;
        }
        c.roster = next;
        tell_driver();
    }
    /* Only now, with the record on the disk. */
    ev(!strcmp(verb, "out") ? SB_EV_SIGNED_OUT : !strcmp(verb, "override") ? SB_EV_OVERRIDE :
       SB_EV_SIGNED_IN, name, c.roster.n, 0);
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
        look_for_person();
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
    PUT("\nvisits ");             /* the sign-in id of each, "-" when it has none */
    for (uint32_t i = 0; i < c.roster.n; i++) {
        PUT(" %s", c.roster.who[i].visit[0] ? c.roster.who[i].visit : "-");
    }
    PUT("\ncamera  %s\n", c.camera ? word[sb_cam_now(&c.cam, now_ms())] : "none");
    PUT("driver  %s\n", c.arm_fd == -1 ? "not reached" : c.refused ? "listens to another keeper" : "told");
    PUT("record  %s\n", c.unsaved ? "CANNOT BE WRITTEN, arm held" : "written");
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

/* The diary's question: the keeper's last events. Read only: it copies the
 * ring and changes nothing, and only a handle that could open the list gets here. */
static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }
    if ((int)msg->i.dcmd != DCMD_SB_EVENTS || ocb->attr == &cam_attr) {
        return ENOSYS;
    }
    size_t got = (size_t)ctp->info.msglen > sizeof(msg->i)
               ? (size_t)ctp->info.msglen - sizeof(msg->i) : 0;
    if (msg->i.nbytes < sizeof(sb_events_req_t) || got < sizeof(sb_events_req_t)) {
        return EINVAL;
    }
    sb_events_req_t req;
    sb_events_rep_t rep;
    memcpy(&req, _DEVCTL_DATA(msg->i), sizeof(req));
    sb_ering_read(&c.ring, &req, &rep);
    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = sizeof(rep);
    memcpy(_DEVCTL_DATA(msg->o), &rep, sizeof(rep));
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(rep));
}

static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    if (c.text_ocb == ocb) {
        c.text_ocb = NULL;
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

/* Said where a person and where SLM's starter can find it. */
static int fatal(const char *what)
{
    int e = errno;
    fprintf(stderr, "cell: %s: %s\n", what, strerror(e));
    sb_log(SLOG2_ERROR, "cannot start: %s: %s", what, strerror(e));
    return 1;
}

static int attach(dispatch_t *dpp, const char *path, iofunc_attr_t *attr, mode_t mode,
                  const resmgr_connect_funcs_t *cf, const resmgr_io_funcs_t *iof)
{
    resmgr_attr_t ra;
    memset(&ra, 0, sizeof(ra));
    ra.nparts_max = 1;
    ra.msg_max_size = 2048;
    iofunc_attr_init(attr, S_IFCHR | mode, NULL, NULL);
    if (attr == &cam_attr) {
        attr->gid = SB_VISION_GID;
    }
    int id = secpol_resmgr_attach(NULL, dpp, &ra, path, _FTYPE_ANY, 0, cf, iof, attr, NULL);
    if (id == -1) {
        id = resmgr_attach(dpp, &ra, path, _FTYPE_ANY, 0, cf, iof, attr);
    }
    if (id == -1) {
        fatal(path);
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
    sb_ering_init(&c.ring, (uint32_t)(sb_now_ns() ^ ((uint64_t)getpid() << 20)) | 1u);
    load();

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
    iof.devctl = io_devctl;
    iof.close_ocb = io_close_ocb;

    /* One cell keeper: a second one would be refused by the driver anyway. */
    if (access(SB_CELL_PATH, F_OK) == 0) {
        errno = EEXIST;
        return fatal(SB_CELL_PATH);
    }
    if (attach(dpp, SB_CELL_PATH, &door_attr, 0664, &cf, &iof) == -1 ||
        attach(dpp, SB_CELL_CAM_PATH, &cam_attr, 0220, &cf, &iof) == -1) {
        return 1;
    }
    if (run_as != NULL && set_ids_from_arg(run_as) != EOK) {
        return fatal(run_as);
    }

    /* Better no keeper than one that cannot write people down. */
    if (save(&c.roster) != 0) {
        return fatal(c.file);
    }
    if (shm_unlink(UNSAVED) != 0 && errno != ENOENT) {
        c.unsaved = 1;              /* the tick tries again */
        sb_log_rt(SLOG2_ERROR, "the note of an unsaved record cannot be removed");
    }

    int code = pulse_attach(dpp, MSG_FLAG_ALLOC_PULSE, 0, on_tick, NULL);
    int coid = message_connect(dpp, MSG_FLAG_SIDE_CHANNEL);
    struct sigevent ev;
    timer_t tid;
    SIGEV_PULSE_INIT(&ev, coid, SB_PRIO_CELL, code, 0);
    struct itimerspec its = { { 0, TICK_NS }, { 0, TICK_NS } };
    if (code == -1 || coid == -1 || timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1 ||
        timer_settime(tid, 0, &its, NULL) == -1) {
        return fatal("timer");
    }
    if (sb_set_prio(SCHED_FIFO, SB_PRIO_CELL) != 0) {
        return fatal("priority");
    }

    dispatch_context_t *ctp = dispatch_context_alloc(dpp);
    if (ctp == NULL) {
        return fatal("dispatch_context_alloc");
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
