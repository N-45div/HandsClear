/*
 * armctl.c - 1 kHz motion controller for the SurgBot arm.
 *
 * A QNX high-resolution timer (TIMER_PRECISE) delivers a pulse every 1 ms to a
 * private channel. Each cycle:
 *   1. measure wake-up latency against the ideal period boundary
 *   2. exchange with /dev/surgarm (devctl): send joint command, get measured
 *      joints and the surgeon's hand position
 *   3. motion scaling, tremor filter (2nd-order Butterworth low-pass),
 *      spherical no-go zone around a critical structure, inverse kinematics,
 *      joint rate limiting
 *   4. heartbeat pulse to the safety monitor (only if step 2 worked)
 *   5. publish statistics to shared memory for the dashboard
 *
 * Usage: armctl [-p prio] [-f filter_hz] [-N] [-S] [-V mm/s] [-z x,y,z,r]
 *               [-C x1,y1,x2,y2,low,high] [-K check only]
 *   -C  work by itself: carry a block from point 1 to point 2 and back, for
 *       ever. Same limits, filter and holds; the sticks do not move the arm.
 *   -S  standalone test without safetymon (devarm -n)
 *   -V  maximum tip speed, mm/s
 *   -N  do not request TIMER_PRECISE (timer with the default tolerance, for comparison)
 *   -z  no-go zone centre and radius in mm
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <sched.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/siginfo.h>

#include "surgbot.h"
#include "kin.h"
#include "sbproto.h"

#define DEG2RAD(x)  ((float)((x) * M_PI / 180.0))
#define JOINT_VMAX  4.0f    /* rad/s, joint rate limit */

/* Cycles in a row the driver may refuse or fail the exchange before this
 * process gives up and exits. A controller that cannot reach the arm is not
 * a healthy controller: it stops sending heartbeats at the first failure, so
 * the safety monitor holds the arm, and by exiting it gets restarted with a
 * fresh connection once /dev/surgarm is back (the driver is just another
 * process and can be restarted on its own). */
#define XCHG_FAIL_MAX  50

/* ---- the work cycle (-C) ---- */

#define CYC_SPEED    70.0f   /* mm/s along the path, before the filter */
#define CYC_GRIP     1.6f    /* gripper travel per second, full range = 1 */
#define CYC_SETTLE   250     /* cycles to stay at each point */

typedef struct {
    float x1, y1, x2, y2, low, high;
    int   step;              /* place in the cycle, kept over a stop */
    int   settled;
    int   started;           /* the step was chosen from the pose the board reported */
    int   phase;             /* after a start: 1 straight up, 2 across at that height */
    int   recover;           /* the jaws were not open at the start: keep them so until the place */
    int   blocked;           /* the way from the pose it has is not one the arm can take: no movement */
    float keep;              /* how far they were closed */
    float speed;
    float lift[3];           /* where phase 1 or 2 ends, above the start */
    float p[3];              /* moving target */
} cycle_t;

/* Pick at 1, place at 2, then pick at 2 and place at 1, so that nobody has to
 * reach in to put the block back. */
#define CYC_STEPS 14
static void cycle_goal(const cycle_t *c, float goal[3], float *grip)
{
    static const struct { uint8_t second, up, closed; } s[CYC_STEPS] = {
        { 0, 1, 0 }, { 0, 0, 0 }, { 0, 0, 1 }, { 0, 1, 1 },     /* pick at 1 */
        { 1, 1, 1 }, { 1, 0, 1 }, { 1, 0, 0 }, { 1, 1, 0 },     /* place at 2 */
        { 1, 0, 0 }, { 1, 0, 1 }, { 1, 1, 1 },                  /* pick at 2 */
        { 0, 1, 1 }, { 0, 0, 1 }, { 0, 0, 0 },                  /* place at 1 */
    };
    int i = c->step;
    goal[0] = s[i].second ? c->x2 : c->x1;
    goal[1] = s[i].second ? c->y2 : c->y1;
    goal[2] = s[i].up ? c->high : c->low;
    /* The jaws close only at a pick, low over a place. After a recovery they
     * stay as they were until they are put down. */
    *grip = s[i].closed ? (c->recover ? c->keep : 1.0f) : 0.0f;
    if (c->phase == 1) {
        memcpy(goal, c->lift, sizeof(c->lift));
    } else if (c->phase == 2) {
        goal[2] = c->lift[2];            /* across at the height it has */
    }
}

/* Where to begin after a start of the controller, or after the board lost
 * the pose. Nothing is known but the pose the board reports.
 *  - jaws open: no block is carried. It lies at the nearer place. Go up,
 *    across at CARRY or at the height the arm has, down, and pick it up.
 *  - jaws not open: a block may be in them. They are never closed first and
 *    never opened in the air. At a place, low: open them. Anywhere else go
 *    up, across at the height the arm has, down at the nearer place, open.
 * With one block and two places the nearer place is right for both. */
static void cycle_start(cycle_t *c, const sb_geom_t *g, const sb_joints_t *meas, const float tip[3])
{
    float d1 = hypotf(tip[0] - c->x1, tip[1] - c->y1), d2 = hypotf(tip[0] - c->x2, tip[1] - c->y2);
    int second = d2 < d1;
    int open = meas->grip < 0.001f;
    int at_place = fminf(d1, d2) < 4.0f && fabsf(tip[2] - c->low) < 4.0f;
    c->started = 1;
    c->recover = !open;
    c->keep = meas->grip;
    if (open) {
        c->step = second ? 7 : 0;
    } else {
        c->step = at_place ? (second ? 6 : 13) : (second ? 4 : 11);
    }
    c->phase = at_place && !open ? 0 : (tip[2] < c->high ? 1 : 2);
    memcpy(c->lift, tip, sizeof(c->lift));
    c->lift[2] = fmaxf(tip[2], c->high);

    /* The real way from here: up, across at that height, down. Not the rest pose's way. Few
     * samples, because this runs inside the 1 kHz loop (about 75 inverse kinematics, some
     * microseconds). A way that cannot be taken: no movement at all. */
    float bad[3];
    c->blocked = 0;
    if (!(at_place && !open) &&
        sb_way_ok(g, tip, second ? c->x2 : c->x1, second ? c->y2 : c->y1, c->high, 24, bad)) {
        c->blocked = 1;
        sb_log_rt(SLOG2_ERROR, "the way up, across and down from where the arm is now (x %.0f, y %.0f, "
                  "z %.0f mm) passes x %.0f, y %.0f, z %.0f mm, which it cannot reach or where a joint "
                  "would pass its limit. It does not move. Park the arm (docs/first-run.md).",
                  tip[0], tip[1], tip[2], bad[0], bad[1], bad[2]);
    }
}

/* One period of the cycle: move the target along a straight line at constant
 * speed, go to the next step once the arm and the gripper have arrived. */
static void cycle_step(cycle_t *c, const float tip[3], float actual_grip, float *grip)
{
    const float dt = (float)(SB_PERIOD_NS * 1e-9);
    float goal[3], want, d[3], len = 0, off = 0;
    cycle_goal(c, goal, &want);
    for (int i = 0; i < 3; i++) {
        d[i] = goal[i] - c->p[i];
        len += d[i] * d[i];
        off += (goal[i] - tip[i]) * (goal[i] - tip[i]);
    }
    len = sqrtf(len);
    float k = len > c->speed * dt ? c->speed * dt / len : 1.0f;
    for (int i = 0; i < 3; i++) {
        c->p[i] += k * d[i];
    }
    /* Open only at a placement, after the board reports the low pose.
     * The serial report is a PWM command, so still allow settling time. */
    float dg = want - *grip, most = CYC_GRIP * dt * c->speed / CYC_SPEED;
    if (dg > 0 || (off < 4.0f && (c->step == 6 || c->step == 13))) {
        *grip += dg > most ? most : (dg < -most ? -most : dg);
    }
    if (len <= c->speed * dt && off < 4.0f && *grip == want && fabsf(want - actual_grip) < 0.001f) {
        if (++c->settled >= CYC_SETTLE) {
            c->settled = 0;
            if (c->phase == 1 && c->lift[2] > c->high + 0.5f) {
                c->phase = 2;
            } else if (c->phase) {
                c->phase = 0;
            } else {
                if (c->recover && (c->step == 6 || c->step == 13)) c->recover = 0;
                c->step = (c->step + 1) % CYC_STEPS;
            }
        }
    } else {
        c->settled = 0;
    }
}

/* The rest pose the board takes on after a park, as a tip position. Needs
 * the offsets and signs of arm.conf (exported by surgbot-start.sh). */
static int rest_tip(const sb_geom_t *g, float tip[3])
{
    const char *o = getenv("SB_Q90"), *iv = getenv("SB_INVERT");
    float q90[3], q[SB_NJ] = { 0 };
    if (!o || !iv || sb_numbers(o, q90, 3)) return -1;
    int inv = atoi(iv);
    for (int i = 0; i < 3; i++) {
        float deg = q90[i] + ((inv >> i) & 1 ? -1.0f : 1.0f) * ((float)HOME[i] / 10.0f - 90.0f);
        q[i] = DEG2RAD(deg);
        if (q[i] < g->qmin[i] - 1e-4f || q[i] > g->qmax[i] + 1e-4f) {
            fprintf(stderr, "armctl: the rest pose (the pose after park) has the %s at %.0f degrees, outside "
                    "SB_LIMITS. Check Q90, INVERT and SB_LIMITS in arm.conf.\n",
                    i == 0 ? "base" : i == 1 ? "shoulder" : "elbow", deg);
            return -2;
        }
    }
    sb_fk(g, q, tip);
    return 0;
}

static int seg_ok(const sb_geom_t *g, const float *a, const float *b, const char *what)
{
    float p[3];
    if (sb_seg_ok(g, a, b, 512, p)) {
        fprintf(stderr, "armctl: %s passes x %.0f, y %.0f, z %.0f mm. The arm cannot reach it "
                "or a joint would pass its limit. Check POINTS, PICK, CARRY, SB_LINKS and SB_LIMITS in arm.conf.\n",
                what, p[0], p[1], p[2]);
        return -1;
    }
    return 0;
}

/* Check the whole cycle, and the first way after a park: straight up, across
 * at the height it has (CARRY at least), then straight down. Two reachable
 * ends can still put the elbow past its limit in the middle. */
static int cycle_check(const cycle_t *c, const sb_geom_t *g)
{
    float path[][3] = {
        { c->x1, c->y1, c->low }, { c->x1, c->y1, c->high },
        { c->x2, c->y2, c->high }, { c->x2, c->y2, c->low }
    };
    for (int i = 0; i < 3; i++) {
        if (seg_ok(g, path[i], path[i+1], "the cycle path")) return -1;
    }
    float r[3];
    int rc = rest_tip(g, r);
    if (rc == -2) return -1;
    if (rc == 0) {
        float zl = fmaxf(r[2], c->high), up[3] = { r[0], r[1], zl };
        if (seg_ok(g, r, up, "the first way up from the rest pose")) return -1;
        for (int k = 0; k < 2; k++) {
            float over[3] = { k ? c->x2 : c->x1, k ? c->y2 : c->y1, zl };
            float down[3] = { over[0], over[1], c->high };
            if (seg_ok(g, up, over, "the first way across from the rest pose") ||
                seg_ok(g, over, down, "the first way down from the rest pose")) return -1;
        }
    }
    return 0;
}

static int open_arm(void)
{
    for (int i = 0; i < 100; i++) {
        int fd = open(SB_ARM_PATH, O_RDWR);
        if (fd != -1) {
            return fd;
        }
        usleep(100000);
    }
    fprintf(stderr, "armctl: cannot open %s: %s\n", SB_ARM_PATH, strerror(errno));
    return -1;
}

static int open_safety(int tries)
{
    for (int i = 0; i < tries; i++) {
        int coid = name_open(SB_SAFETY_NAME, 0);
        if (coid != -1) {
            return coid;
        }
        if (i + 1 < tries) {
            usleep(50000);
        }
    }
    return -1;
}

int main(int argc, char **argv)
{
    int prio = SB_PRIO_CONTROL;
    double filter_hz = 4.0;
    int want_precise = 1, standalone = 0;
    float vmax = 120.0f;
    float nogo_c[3] = { 110.0f, 22.0f, 36.0f };
    float nogo_r = 8.0f;
    int cycle_on = 0, have_nogo = 0, have_v = 0, check = 0;
    cycle_t cyc = { 0 };

    int opt;
    while ((opt = getopt(argc, argv, "p:f:NSV:z:C:K")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'f': filter_hz = atof(optarg); break;
        case 'K': check = 1; break;
        case 'N': want_precise = 0; break;
        case 'S': standalone = 1; break;
        case 'V': {
            char *end;
            vmax = strtof(optarg, &end);
            if (*end || !(vmax > 0) || !isfinite(vmax)) {
                fprintf(stderr, "armctl: -V expects a positive speed in mm/s\n");
                return 1;
            }
            have_v = 1;
            break;
        }
        case 'z':
            if (sscanf(optarg, "%f,%f,%f,%f", &nogo_c[0], &nogo_c[1], &nogo_c[2], &nogo_r) != 4 ||
                !isfinite(nogo_c[0]) || !isfinite(nogo_c[1]) || !isfinite(nogo_c[2]) ||
                !isfinite(nogo_r) || nogo_r < 0) {
                fprintf(stderr, "armctl: -z expects x,y,z,r\n");
                return 1;
            }
            have_nogo = 1;
            break;
        case 'C': {
            float v[6];
            if (sb_numbers(optarg, v, 6) || v[4] >= v[5] || (v[0] == v[2] && v[1] == v[3])) {
                fprintf(stderr, "armctl: -C needs two different points x1,y1,x2,y2,low,high with low < high\n");
                return 1;
            }
            cyc.x1 = v[0]; cyc.y1 = v[1]; cyc.x2 = v[2]; cyc.y2 = v[3];
            cyc.low = v[4]; cyc.high = v[5];
            cycle_on = 1;
            break;
        }
        default:
            fprintf(stderr, "usage: %s [-p prio] [-f filter_hz] [-N] [-S] [-V mm/s] [-z x,y,z,r]\n"
                    "       [-C x1,y1,x2,y2,low,high] [-K check only]\n", argv[0]);
            return 1;
        }
    }

    sb_geom_t geom;
    if (optind != argc || sb_geom_load(&geom)) return 1;
    if (cycle_on) {
        if (!have_nogo) nogo_r = 0;
        if (have_v && vmax > CYC_SPEED) {
            fprintf(stderr, "armctl: the cycle speed (-V, SPEED in arm.conf) is at most %.0f mm/s\n", CYC_SPEED);
            return 1;
        }
        if (cycle_check(&cyc, &geom)) return 1;
    }
    if (check) return cycle_on ? 0 : 1;    /* script preflight, no device access */

    /* A competing controller must leave the shared stats and the monitor
     * alone. Claim the stream with a valid, stationary first command. */
    int fd = open_arm();
    if (fd == -1) {
        return 1;
    }
    sb_arm_state_t st;
    int rc = devctl(fd, DCMD_SB_GETSTATE, &st, sizeof(st), NULL);
    if (rc == EOK) {
        sb_arm_xchg_t first = { 0 };
        first.cmd.cmd = st.meas;
        rc = devctl(fd, DCMD_SB_XCHG, &first, sizeof(first), NULL);
        st = first.state;
    }
    if (rc != EOK) {
        fprintf(stderr, "armctl: cannot claim %s: %s\n", SB_ARM_PATH, strerror(rc));
        return 2;
    }
    int safety_coid = standalone ? -1 : open_safety(20);
    if (!standalone && safety_coid == -1) {
        fprintf(stderr, "armctl: safety monitor not found\n");
        return 3;
    }
    sb_log_init("armctl");
    sb_thread_name("control-1khz");

    sb_shm_t *shm = sb_shm_open();
    if (shm == NULL) {
        return 1;
    }

    /* Keep every page resident: no page faults inside the control loop. */
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) {
        perror("armctl: mlockall (continuing)");
    }
    if (sb_set_prio(SCHED_FIFO, prio) != 0) {
        return 1;
    }

    /* Anchor to the pose returned by the first exchange. */
    sb_joints_t qcmd = st.meas;
    float tip_ref[3], hand_ref[3], tip_cmd[3], hand_raw[3], tip_meas[3];
    sb_fk(&geom, st.meas.q, tip_ref);
    memcpy(hand_ref, st.input.hand, sizeof(hand_ref));
    memcpy(tip_cmd, tip_ref, sizeof(tip_cmd));
    memcpy(hand_raw, tip_ref, sizeof(hand_raw));
    memcpy(tip_meas, tip_ref, sizeof(tip_meas));
    cyc.speed = fminf(vmax, CYC_SPEED);
    uint32_t pose_gen = st.pose_gen;

    const double fs = 1e9 / (double)SB_PERIOD_NS;
    sb_lpf3_t lpf;
    sb_lpf_init(&lpf, filter_hz, fs, tip_ref);

    /* ---- periodic timer -> pulse on a private channel ---- */
    int chid = ChannelCreate(_NTO_CHF_PRIVATE | _NTO_CHF_FIXED_PRIORITY);
    if (chid == -1) {
        perror("ChannelCreate");
        return 1;
    }
    int coid = ConnectAttach(0, 0, chid, _NTO_SIDE_CHANNEL, 0);
    if (coid == -1) {
        perror("ConnectAttach");
        return 1;
    }
    struct sigevent ev;
    SIGEV_PULSE_INIT(&ev, coid, prio, SB_PULSE_TICK, 0);

    timer_t tid;
    if (timer_create(CLOCK_MONOTONIC, &ev, &tid) == -1) {
        perror("timer_create");
        return 1;
    }

    uint64_t start = (sb_now_ns() / SB_PERIOD_NS + 5) * SB_PERIOD_NS;
    struct itimerspec its;
    memset(&its, 0, sizeof(its));
    its.it_value.tv_sec = (time_t)(start / 1000000000ull);
    its.it_value.tv_nsec = (long)(start % 1000000000ull);
    its.it_interval.tv_nsec = (long)SB_PERIOD_NS;

    int precise = 0;
    if (want_precise && timer_settime(tid, TIMER_ABSTIME | TIMER_PRECISE, &its, NULL) == 0) {
        precise = 1;
    } else {
        if (want_precise) {
            perror("armctl: TIMER_PRECISE unavailable, falling back");
        }
        if (timer_settime(tid, TIMER_ABSTIME, &its, NULL) == -1) {
            perror("timer_settime");
            return 1;
        }
    }

    struct _clockperiod cp;
    if (ClockPeriod(CLOCK_REALTIME, NULL, &cp, 0) == -1) {
        cp.nsec = 0;
    }
    sb_log(SLOG2_INFO, "pid %d prio %d, period %llu us, timer %s, clock period %lu us, "
           "filter %.1f Hz, no-go (%.0f,%.0f,%.0f) r=%.0f mm",
           getpid(), prio, (unsigned long long)(SB_PERIOD_NS / 1000),
           precise ? "PRECISE" : "default tolerance", (unsigned long)(cp.nsec / 1000),
           filter_hz, nogo_c[0], nogo_c[1], nogo_c[2], nogo_r);

    /* ---- publish static info ---- */
    sb_seq_write_begin(&shm->ctl_seq);
    shm->ctl_pid = getpid();
    shm->ctl_prio = prio;
    shm->ctl_timer_precise = (uint32_t)precise;
    shm->filter_hz = (float)filter_hz;
    memcpy(shm->nogo_center, nogo_c, sizeof(nogo_c));
    shm->nogo_radius = nogo_r;
    sb_seq_write_end(&shm->ctl_seq);

    /* ---- loop state ---- */
    int64_t last_handled = -1;
    uint64_t cycles = 0, misses = 0, nogo_events = 0;
    double lat_sum = 0.0;
    float lat_min = 1e30f, lat_max = 0.0f, exec_max = 0.0f;
    uint64_t hist[SB_LAT_BINS] = { 0 };
    uint32_t nogo_active = 0;
    int was_held = 1;
    int cur_unsafe = 0;
    int cur_prio = prio;
    int filter_on = shm->cmd_filter_on;
    int scale_pct = shm->cmd_scale_pct > 0 ? shm->cmd_scale_pct : 20;
    uint32_t reset_seen = shm->cmd_reset_seq;
    const float tip_step = vmax * (float)(SB_PERIOD_NS * 1e-9);
    int xchg_fail = 0;
    /* Keep the light arm well below the board's slew limit, also on the
     * approach from an arbitrary initial pose. */
    float joint_rate = cycle_on && st.backend == SB_BACKEND_SERIAL
                     ? 0.8f * cyc.speed / CYC_SPEED : JOINT_VMAX;
    const float vstep = joint_rate * (float)(SB_PERIOD_NS * 1e-9);

    /* per-window accumulators */
    float w_lat_max = 0.0f, w_exec_max = 0.0f;
    double w_lat_sum = 0.0;
    uint32_t w_n = 0, w_miss = 0;

    struct _pulse pulse;
    for (;;) {
        if (MsgReceivePulse(chid, &pulse, sizeof(pulse), NULL) == -1) {
            if (errno == EINTR) {
                continue;
            }
            perror("MsgReceivePulse");
            return 1;
        }
        if (pulse.code != SB_PULSE_TICK) {
            continue;
        }

        uint64_t now = sb_now_ns();
        if (now < start) {
            continue;
        }
        int64_t n = (int64_t)((now - start) / SB_PERIOD_NS);
        int64_t k = last_handled + 1;      /* expiry this pulse belongs to */
        if (n < k) {
            continue;                       /* period already handled */
        }
        float lat_us = (float)(now - (start + (uint64_t)k * SB_PERIOD_NS)) / 1000.0f;
        uint64_t skipped = (uint64_t)(n - k);   /* whole periods with no output */
        last_handled = n;

        /* ---- 1. exchange with the arm driver ---- */
        sb_arm_xchg_t x;
        memset(&x, 0, sizeof(x));
        x.cmd.cmd = qcmd;
        x.cmd.cycle = cycles;
        rc = devctl(fd, DCMD_SB_XCHG, &x, sizeof(x), NULL);
        if (rc == EOK) {
            st = x.state;
            xchg_fail = 0;
            if (st.pose_gen != pose_gen) {
                pose_gen = st.pose_gen;
                cyc.started = 0;      /* the board lost the pose: the old step means nothing */
            }
        } else if (++xchg_fail >= XCHG_FAIL_MAX) {
            sb_log(SLOG2_ERROR, "%s is not taking commands (%s): exiting to be restarted",
                   SB_ARM_PATH, rc == EBUSY ? "another controller owns the arm" : strerror(rc));
            return 2;
        }
        sb_fk(&geom, st.meas.q, tip_meas);

        /* ---- 2. control law ---- */
        float scale = (float)scale_pct / 100.0f;
        if (st.hold != 0) {
            /* Arm frozen by driver: follow it so release is bumpless. */
            qcmd = st.meas;
            memcpy(tip_ref, tip_meas, sizeof(tip_ref));
            memcpy(hand_ref, st.input.hand, sizeof(hand_ref));
            memcpy(tip_cmd, tip_meas, sizeof(tip_cmd));
            memcpy(hand_raw, tip_meas, sizeof(hand_raw));
            sb_lpf_reset(&lpf, tip_meas);
            nogo_active = 0;
            was_held = 1;
        } else {
            if (was_held || (!cycle_on && (st.input.buttons & SB_BTN_CLUTCH))) {
                if (was_held) {
                    qcmd = st.meas;
                    /* The simulated grip approaches zero asymptotically. */
                    if (cycle_on && st.backend == SB_BACKEND_SIM && qcmd.grip < 0.001f)
                        qcmd.grip = 0;
                }
                sb_fk(&geom, qcmd.q, tip_ref);
                memcpy(hand_ref, st.input.hand, sizeof(hand_ref));
                sb_lpf_reset(&lpf, tip_ref);
                if (was_held) {
                    /* The first exchange may precede the first status line. */
                    if (cycle_on && !cyc.started) cycle_start(&cyc, &geom, &qcmd, tip_ref);
                    memcpy(tip_cmd, tip_ref, sizeof(tip_cmd));
                    memcpy(cyc.p, tip_ref, sizeof(cyc.p));   /* go on from here */
                    cyc.settled = 0;
                }
                was_held = 0;
            }
            float target[3];
            if (cycle_on && cyc.blocked) {
                /* The way is not one the arm can take: the command is the pose it has. Nothing is
                 * computed from a tip, which could move a joint that stands at its limit. */
                sb_keep_pose(&geom, &st.meas, &qcmd, tip_cmd);
                memcpy(hand_raw, tip_cmd, sizeof(hand_raw));
                memcpy(cyc.p, tip_cmd, sizeof(cyc.p));
                sb_lpf_reset(&lpf, tip_cmd);
                nogo_active = 0;
                goto commanded;
            }
            if (cycle_on) {
                cycle_step(&cyc, tip_meas, st.meas.grip, &qcmd.grip);
                memcpy(target, cyc.p, sizeof(target));
            } else {
                for (int i = 0; i < 3; i++) {
                    target[i] = tip_ref[i] + scale * (st.input.hand[i] - hand_ref[i]);
                }
            }
            memcpy(hand_raw, target, sizeof(hand_raw));

            float p[3];
            if (filter_on) {
                sb_lpf_step(&lpf, target, p);
            } else {
                memcpy(p, target, sizeof(p));
                sb_lpf_reset(&lpf, target);   /* bumpless if switched back on */
            }

            float excess[3];
            uint32_t contact = sb_tip_step(&geom, nogo_c, nogo_r, p, tip_step, vstep,
                                            qcmd.q, tip_cmd, excess);
            if (contact && !nogo_active) {
                nogo_events++;
            }
            nogo_active = contact;
            /* Do not accumulate stick travel beyond the reachable workspace. */
            for (int i = 0; i < 3; i++) {
                hand_ref[i] += excess[i] / scale;
            }
            if (!cycle_on) qcmd.grip = st.input.grip < 0.0f ? 0.0f : (st.input.grip > 1.0f ? 1.0f : st.input.grip);
        }
commanded:

        /* ---- 3. heartbeat to the safety monitor ---- */
        if (!xchg_fail && !standalone &&
            MsgSendPulse(safety_coid, SB_PRIO_SAFETY, SB_PULSE_HEARTBEAT,
                         (int)(uint32_t)n) == -1 && errno != EAGAIN) {
            sb_log_rt(SLOG2_ERROR, "heartbeat failed: exiting");
            return 3;
        }

        /* ---- 4. statistics ---- */
        uint64_t end = sb_now_ns();
        float exec_us = (float)(end - now) / 1000.0f;
        uint64_t miss_now = skipped;
        if (end > start + (uint64_t)(n + 1) * SB_PERIOD_NS) {
            miss_now++;
        }
        misses += miss_now;
        cycles++;
        lat_sum += lat_us;
        if (lat_us < lat_min) lat_min = lat_us;
        if (lat_us > lat_max) lat_max = lat_us;
        if (exec_us > exec_max) exec_max = exec_us;
        hist[sb_lat_bin(lat_us)]++;

        if (lat_us > w_lat_max) w_lat_max = lat_us;
        if (exec_us > w_exec_max) w_exec_max = exec_us;
        w_lat_sum += lat_us;
        w_miss += (uint32_t)miss_now;
        w_n++;

        sb_seq_write_begin(&shm->ctl_seq);
        shm->ctl_prio = cur_prio;
        shm->cycles = cycles;
        shm->misses = misses;
        shm->lat_last_us = lat_us;
        shm->lat_min_us = lat_min;
        shm->lat_max_us = lat_max;
        shm->lat_mean_us = (float)(lat_sum / (double)cycles);
        shm->exec_last_us = exec_us;
        shm->exec_max_us = exec_max;
        memcpy(shm->lat_hist, hist, sizeof(hist));
        memcpy(shm->hand_raw, hand_raw, sizeof(hand_raw));
        memcpy(shm->tip_cmd, tip_cmd, sizeof(tip_cmd));
        memcpy(shm->tip_meas, tip_meas, sizeof(tip_meas));
        shm->q_cmd = qcmd;
        shm->q_meas = st.meas;
        shm->nogo_active = nogo_active;
        shm->nogo_events = nogo_events;
        shm->arm_hold = st.hold;
        shm->arm_backend = st.backend;
        shm->filter_on = (uint32_t)filter_on;
        shm->scale = scale;
        if (w_n >= SB_WIN_CYCLES) {
            uint64_t h = shm->win_head;
            sb_win_t *w = &shm->win[h % SB_RING];
            w->cycle = cycles;
            w->lat_max_us = w_lat_max;
            w->lat_avg_us = (float)(w_lat_sum / w_n);
            w->exec_max_us = w_exec_max;
            memcpy(w->hand_raw, hand_raw, sizeof(hand_raw));
            memcpy(w->tip_cmd, tip_cmd, sizeof(tip_cmd));
            w->misses = w_miss;
            w->hold = st.hold;
            shm->win_head = h + 1;
            w_lat_max = w_exec_max = 0.0f;
            w_lat_sum = 0.0;
            w_n = w_miss = 0;
        }
        sb_seq_write_end(&shm->ctl_seq);

        /* ---- 5. commands from the dashboard ---- */
        uint32_t rs = shm->cmd_reset_seq;
        if (rs != reset_seen) {
            reset_seen = rs;
            cycles = misses = 0;
            lat_sum = 0.0;
            lat_min = 1e30f;
            lat_max = exec_max = 0.0f;
            memset(hist, 0, sizeof(hist));
            nogo_events = 0;
        }
        int unsafe = shm->cmd_unsafe_prio ? 1 : 0;
        if (unsafe != cur_unsafe) {
            /* Demo of a misconfigured system: controller at the AI's priority. */
            int p = unsafe ? SB_PRIO_AI : prio;
            sb_set_prio(unsafe ? SCHED_RR : SCHED_FIFO, p);
            sb_log_rt(unsafe ? SLOG2_WARNING : SLOG2_INFO, "now at priority %d (%s)", p,
                   unsafe ? "demo: same as the AI load, round-robin" : "normal, FIFO");
            cur_prio = p;
            cur_unsafe = unsafe;
        }
        int f = shm->cmd_filter_on ? 1 : 0;
        if (f != filter_on) {
            filter_on = f;
        }
        int sp = shm->cmd_scale_pct;
        if (sp >= 5 && sp <= 100 && sp != scale_pct) {
            /* Re-anchor so changing the scale does not make the arm jump. */
            memcpy(tip_ref, tip_cmd, sizeof(tip_ref));
            memcpy(hand_ref, st.input.hand, sizeof(hand_ref));
            scale_pct = sp;
        }
    }
}
