/*
 * devarm.c - QNX resource manager that owns the surgical arm: /dev/surgarm
 *
 * Clients use devctl():
 *   DCMD_SB_XCHG      joint command in, measured joints + operator input out
 *   DCMD_SB_GETSTATE  read-only state
 *   DCMD_SB_HOLD      add a hold reason (arm freezes in place)
 *   DCMD_SB_RELEASE   remove a hold reason
 *
 * Because this is QNX message passing, the thread serving a request runs at
 * the priority of the client that sent it: the 1 kHz controller is served at
 * its real-time priority, the dashboard telemetry at its low priority.
 *
 * Backends: "sim" (default) models servo dynamics and generates a surgeon's
 * hand motion with physiological tremor. The serial backend for the ESP32
 * arm controller is added in a later milestone.
 *
 * The arm starts in SB_HOLD_SAFETY: it does not move until the safety
 * monitor has seen a healthy controller and releases the hold (-n disables
 * that, for testing devarm on its own).
 */
#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iofunc.h>
#include <sys/stat.h>

#include "surgbot.h"
#include "kin.h"

static struct {
    sb_geom_t   geom;
    sb_joints_t cmd;
    sb_joints_t meas;
    sb_input_t  input;
    uint32_t    hold;
    uint64_t    t0_ns;
    uint64_t    t_last_ns;
    uint32_t    rng;
} g;

/* ---------------- simulation backend ---------------- */

#define SIM_TAU_S     0.015   /* servo response time constant */
#define SIM_VMAX      8.0     /* servo max speed, rad/s */

static double sim_noise(void)
{
    /* Cheap approximately-gaussian noise: sum of uniforms. */
    double s = 0.0;
    for (int i = 0; i < 4; i++) {
        g.rng = g.rng * 1664525u + 1013904223u;
        s += (double)(g.rng >> 8) / 16777216.0;
    }
    return s - 2.0;   /* mean 0, sd ~0.58 */
}

/* Operator hand: slow figure-like path (voluntary motion, < 0.5 Hz) plus
 * 9 Hz physiological tremor and sensor noise. Units: mm on the master side. */
static void sim_hand(uint64_t now)
{
    const double A = 100.0, B = 25.0;
    const double w = 2.0 * M_PI / 8.0;        /* one loop every 8 s */
    const double ft = 9.0, At = 2.5;          /* tremor: 9 Hz, 2.5 mm */
    double t = (double)(now - g.t0_ns) * 1e-9;
    double tr = 2.0 * M_PI * ft * t;

    g.input.hand[0] = (float)(A * cos(w * t) + At * sin(tr) + 0.4 * sim_noise());
    g.input.hand[1] = (float)(A * sin(w * t) + At * sin(tr + 1.3) + 0.4 * sim_noise());
    g.input.hand[2] = (float)(B * sin(2.0 * w * t) + 0.5 * At * sin(tr + 2.1) + 0.4 * sim_noise());
    g.input.grip = (float)(0.5 + 0.5 * sin(0.5 * w * t));
    g.input.buttons = 0;
    g.input.seq++;
}

static void sim_advance(uint64_t now)
{
    double dt = (double)(now - g.t_last_ns) * 1e-9;
    g.t_last_ns = now;
    if (dt <= 0.0) {
        return;
    }
    if (dt > 0.05) {
        dt = 0.05;
    }
    double alpha = 1.0 - exp(-dt / SIM_TAU_S);
    double vstep = SIM_VMAX * dt;
    for (int i = 0; i < SB_NJ; i++) {
        double err = g.cmd.q[i] - g.meas.q[i];
        double step = err * alpha;
        if (step > vstep) step = vstep;
        if (step < -vstep) step = -vstep;
        g.meas.q[i] += (float)step;
    }
    g.meas.grip += (float)((g.cmd.grip - g.meas.grip) * alpha);
    sim_hand(now);
}

static void sim_init(void)
{
    float tip[3] = { 130.0f, 0.0f, 40.0f };
    sb_ik(&g.geom, tip, g.meas.q);
    g.meas.grip = 0.0f;
    g.cmd = g.meas;
    g.rng = 12345u;
    g.t0_ns = g.t_last_ns = sb_now_ns();
    sim_hand(g.t0_ns);
}

/* ---------------- devctl handling ---------------- */

static int cmd_is_valid(const sb_joints_t *c)
{
    for (int i = 0; i < SB_NJ; i++) {
        if (!isfinite(c->q[i]) || c->q[i] < g.geom.qmin[i] - 1e-3f ||
            c->q[i] > g.geom.qmax[i] + 1e-3f) {
            return 0;
        }
    }
    return isfinite(c->grip) && c->grip >= 0.0f && c->grip <= 1.0f;
}

static void fill_state(sb_arm_state_t *st)
{
    memset(st, 0, sizeof(*st));
    st->meas = g.meas;
    st->input = g.input;
    st->hold = g.hold;
    st->backend = SB_BACKEND_SIM;
    st->link_age_us = 0;
}

static void apply_hold(uint32_t mask)
{
    if (mask & ~(SB_HOLD_ESTOP | SB_HOLD_SAFETY | SB_HOLD_LINK)) {
        return;
    }
    if ((g.hold | mask) != g.hold) {
        g.hold |= mask;
        g.cmd = g.meas;     /* freeze where the arm is right now */
    }
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, void *ocb)
{
    int status = iofunc_devctl_default(ctp, msg, ocb);
    if (status != _RESMGR_DEFAULT) {
        return status;
    }

    const void *in = _DEVCTL_DATA(msg->i);
    size_t in_len = msg->i.nbytes;
    size_t got = (size_t)ctp->info.msglen > sizeof(msg->i)
               ? (size_t)ctp->info.msglen - sizeof(msg->i) : 0;
    int dcmd = (int)msg->i.dcmd;
    unsigned out_len = 0;
    uint64_t now = sb_now_ns();

    sb_arm_state_t st;

    switch (dcmd) {
    case DCMD_SB_XCHG: {
        if (in_len < sizeof(sb_arm_cmd_t) || got < sizeof(sb_arm_cmd_t)) {
            return EINVAL;
        }
        sb_arm_cmd_t c;
        memcpy(&c, in, sizeof(c));
        if (!cmd_is_valid(&c.cmd)) {
            return EINVAL;
        }
        if (g.hold == 0) {
            g.cmd = c.cmd;
        }
        sim_advance(now);
        fill_state(&st);
        out_len = sizeof(st);
        break;
    }
    case DCMD_SB_GETSTATE:
        sim_advance(now);
        fill_state(&st);
        out_len = sizeof(st);
        break;
    case DCMD_SB_HOLD:
    case DCMD_SB_RELEASE: {
        if (in_len < sizeof(uint32_t) || got < sizeof(uint32_t)) {
            return EINVAL;
        }
        uint32_t mask;
        memcpy(&mask, in, sizeof(mask));
        sim_advance(now);
        if (dcmd == DCMD_SB_HOLD) {
            apply_hold(mask);
        } else {
            g.hold &= ~mask;
        }
        break;
    }
    default:
        return ENOSYS;
    }

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = out_len;
    if (out_len) {
        memcpy(_DEVCTL_DATA(msg->o), &st, out_len);
    }
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + out_len);
}

/* ---------------- main ---------------- */

int main(int argc, char **argv)
{
    int no_boot_hold = 0;
    int opt;
    while ((opt = getopt(argc, argv, "n")) != -1) {
        switch (opt) {
        case 'n': no_boot_hold = 1; break;
        default:
            fprintf(stderr, "usage: %s [-n]\n  -n  start without the safety hold\n", argv[0]);
            return 1;
        }
    }

    sb_geom_default(&g.geom);
    sim_init();
    g.hold = no_boot_hold ? 0 : SB_HOLD_SAFETY;

    dispatch_t *dpp = dispatch_create_channel(-1, DISPATCH_FLAG_NOLOCK);
    if (dpp == NULL) {
        perror("dispatch_create_channel");
        return 1;
    }

    resmgr_attr_t rattr;
    memset(&rattr, 0, sizeof(rattr));
    rattr.nparts_max = 1;
    rattr.msg_max_size = 2048;

    static resmgr_connect_funcs_t connect_funcs;
    static resmgr_io_funcs_t io_funcs;
    static iofunc_attr_t attr;
    iofunc_func_init(_RESMGR_CONNECT_NFUNCS, &connect_funcs, _RESMGR_IO_NFUNCS, &io_funcs);
    io_funcs.devctl = io_devctl;
    iofunc_attr_init(&attr, S_IFCHR | 0666, NULL, NULL);

    if (resmgr_attach(dpp, &rattr, SB_ARM_PATH, _FTYPE_ANY, 0,
                      &connect_funcs, &io_funcs, &attr) == -1) {
        perror("resmgr_attach " SB_ARM_PATH);
        return 1;
    }

    resmgr_context_t *ctp = resmgr_context_alloc(dpp);
    if (ctp == NULL) {
        perror("resmgr_context_alloc");
        return 1;
    }

    printf("devarm: %s ready (backend=sim, boot hold=%s)\n",
           SB_ARM_PATH, no_boot_hold ? "off" : "safety");
    fflush(stdout);

    for (;;) {
        if (resmgr_block(ctp) == NULL) {
            if (errno == EINTR) {
                continue;
            }
            perror("resmgr_block");
            return 1;
        }
        resmgr_handler(ctp);
    }
}
