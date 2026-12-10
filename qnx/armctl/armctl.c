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
 * Usage: armctl [-p prio] [-f filter_hz] [-N] [-z x,y,z,r]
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

#define JOINT_VMAX  4.0f    /* rad/s, joint rate limit */

/* Cycles in a row the driver may refuse or fail the exchange before this
 * process gives up and exits. A controller that cannot reach the arm is not
 * a healthy controller: it stops sending heartbeats at the first failure, so
 * the safety monitor holds the arm, and by exiting it gets restarted with a
 * fresh connection once /dev/surgarm is back (the driver is just another
 * process and can be restarted on its own). */
#define XCHG_FAIL_MAX  50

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
    int want_precise = 1;
    float nogo_c[3] = { 110.0f, 22.0f, 36.0f };
    float nogo_r = 8.0f;

    int opt;
    while ((opt = getopt(argc, argv, "p:f:Nz:")) != -1) {
        switch (opt) {
        case 'p': prio = atoi(optarg); break;
        case 'f': filter_hz = atof(optarg); break;
        case 'N': want_precise = 0; break;
        case 'z':
            if (sscanf(optarg, "%f,%f,%f,%f", &nogo_c[0], &nogo_c[1], &nogo_c[2], &nogo_r) != 4) {
                fprintf(stderr, "armctl: -z expects x,y,z,r\n");
                return 1;
            }
            break;
        default:
            fprintf(stderr, "usage: %s [-p prio] [-f filter_hz] [-N] [-z x,y,z,r]\n", argv[0]);
            return 1;
        }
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

    int fd = open_arm();
    if (fd == -1) {
        return 1;
    }
    int safety_coid = open_safety(20);
    if (safety_coid == -1) {
        sb_log(SLOG2_WARNING, "safety monitor not found, running without heartbeats");
    }

    sb_geom_t geom;
    sb_geom_default(&geom);

    /* Bumpless start: anchor to wherever the arm is now. */
    sb_arm_state_t st;
    int rc = devctl(fd, DCMD_SB_GETSTATE, &st, sizeof(st), NULL);
    if (rc != EOK) {
        fprintf(stderr, "armctl: GETSTATE failed: %s\n", strerror(rc));
        return 1;
    }
    sb_joints_t qcmd = st.meas;
    float tip_ref[3], hand_ref[3], tip_cmd[3], hand_raw[3], tip_meas[3];
    sb_fk(&geom, st.meas.q, tip_ref);
    memcpy(hand_ref, st.input.hand, sizeof(hand_ref));
    memcpy(tip_cmd, tip_ref, sizeof(tip_cmd));
    memcpy(hand_raw, tip_ref, sizeof(hand_raw));
    memcpy(tip_meas, tip_ref, sizeof(tip_meas));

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
    int filter_on = shm->cmd_filter_on;
    int scale_pct = shm->cmd_scale_pct > 0 ? shm->cmd_scale_pct : 20;
    uint32_t reset_seen = shm->cmd_reset_seq;
    uint64_t heartbeat_fail = 0;
    int xchg_fail = 0;
    const float vstep = JOINT_VMAX * (float)(SB_PERIOD_NS * 1e-9);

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
            if (was_held || (st.input.buttons & SB_BTN_CLUTCH)) {
                sb_fk(&geom, qcmd.q, tip_ref);
                memcpy(hand_ref, st.input.hand, sizeof(hand_ref));
                sb_lpf_reset(&lpf, tip_ref);
                was_held = 0;
            }
            float target[3];
            for (int i = 0; i < 3; i++) {
                target[i] = tip_ref[i] + scale * (st.input.hand[i] - hand_ref[i]);
            }
            memcpy(hand_raw, target, sizeof(hand_raw));

            float p[3];
            if (filter_on) {
                sb_lpf_step(&lpf, target, p);
            } else {
                memcpy(p, target, sizeof(p));
                sb_lpf_reset(&lpf, target);   /* bumpless if switched back on */
            }

            uint32_t clamped = (uint32_t)sb_nogo_apply(nogo_c, nogo_r, p);
            if (clamped && !nogo_active) {
                nogo_events++;
            }
            nogo_active = clamped;
            memcpy(tip_cmd, p, sizeof(tip_cmd));

            float qdes[SB_NJ];
            if (sb_ik(&geom, p, qdes)) {
                /* Out of reach: slide the hand anchor so the target stays at
                 * the workspace edge. Otherwise joystick motion past the edge
                 * piles up and the arm ignores the stick on the way back. */
                float reach[3];
                sb_fk(&geom, qdes, reach);
                for (int i = 0; i < 3; i++) {
                    hand_ref[i] += (p[i] - reach[i]) / scale;
                }
            }
            for (int i = 0; i < SB_NJ; i++) {
                float d = qdes[i] - qcmd.q[i];
                if (d > vstep) d = vstep;
                if (d < -vstep) d = -vstep;
                qcmd.q[i] += d;
            }
            qcmd.grip = st.input.grip < 0.0f ? 0.0f : (st.input.grip > 1.0f ? 1.0f : st.input.grip);
        }

        /* ---- 3. heartbeat to the safety monitor ---- */
        if (xchg_fail != 0) {
            /* No exchange with the arm, no heartbeat: let the monitor see it. */
        } else if (safety_coid != -1) {
            if (MsgSendPulse(safety_coid, SB_PRIO_SAFETY, SB_PULSE_HEARTBEAT,
                             (int)(uint32_t)n)   /* timer period index */ == -1) {
                if (errno == EBADF) {
                    /* The monitor's channel is gone: it died. devarm has
                     * already put the safety hold back (its lease). A
                     * controller does not carry on unsupervised; leaving also
                     * frees the arm for the controller a new monitor starts. */
                    sb_log(SLOG2_ERROR, "safety monitor is gone: exiting");
                    return 3;
                }
                ConnectDetach(safety_coid);
                safety_coid = -1;
                heartbeat_fail++;
            }
        } else if ((cycles % 1000) == 0) {
            safety_coid = open_safety(1);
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
            shm->ctl_prio = p;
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
