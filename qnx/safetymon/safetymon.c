/*
 * safetymon.c - independent safety monitor for the SurgBot controller.
 *
 * Runs above the controller's priority. It:
 *   - spawns the controller (armctl) and restarts it if it dies
 *   - expects a heartbeat pulse every control cycle (1 ms); the pulse value is
 *     the controller's timer period index, so gaps in it are missed deadlines
 *   - freezes the arm (DCMD_SB_HOLD on /dev/surgarm) when
 *       * no heartbeat arrives within the watchdog window (hang), or
 *       * more than -m of the last SB_MISS_WIN periods were missed (the loop
 *         still runs but can no longer keep its timing, e.g. CPU starvation), or
 *       * the kernel reports the controller's connection gone (crash):
 *         QNX delivers _PULSE_CODE_DISCONNECT the moment the process dies
 *   - releases the arm only after SB_HEALTHY_BEATS consecutive on-time beats
 *     with the miss rate back under the limit
 *
 * Who watches the watchdog: the release is a lease held by this process's
 * connection to /dev/surgarm. If this process dies, the kernel closes the
 * connection and devarm puts the safety hold back.
 *
 * Usage: safetymon [-w window_us] [-m max_missed] [-R] -- /path/to/armctl [args...]
 *   -w  watchdog window, default 3000 us (3 missed cycles)
 *   -m  missed periods allowed in the last SB_MISS_WIN (128), default 12 (~10%)
 *   -R  do not restart the controller automatically
 */
#include <errno.h>
#include <fcntl.h>
#include <sched.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/dispatch.h>
#include <sys/iomsg.h>
#include <sys/mman.h>
#include <sys/neutrino.h>
#include <sys/wait.h>

#include "surgbot.h"

#define SB_HEALTHY_BEATS  50

extern char **environ;

typedef union {
    uint16_t      type;
    struct _pulse pulse;
    char          raw[1024];
} sm_msg_t;

static sb_shm_t *shm;
static int arm_fd = -1;
static uint32_t state = SB_SAFE_STARTING;
static uint64_t last_hb_ns, fault_ns;
static uint32_t healthy;
static uint64_t window_ns = 3000000ull;
static uint32_t miss_limit = 12;

/* ---- deadline-miss window over the controller's timer periods ---- */
static uint8_t  mw_got[SB_MISS_WIN];   /* 1 = a beat arrived for that period */
static uint32_t mw_ok;                 /* number of 1s in mw_got */
static uint32_t mw_filled;             /* periods covered so far (<= SB_MISS_WIN) */
static uint32_t mw_last;               /* last period index seen */
static int      mw_valid;

static void mw_reset(void)
{
    memset(mw_got, 0, sizeof(mw_got));
    mw_ok = mw_filled = 0;
    mw_valid = 0;
}

/* Record a beat for period idx. Returns missed periods in the window, or -1
 * while the window is not yet full. */
static int mw_update(uint32_t idx)
{
    if (!mw_valid) {
        mw_reset();
        mw_valid = 1;
        mw_last = idx;
        mw_got[idx % SB_MISS_WIN] = 1;
        mw_ok = mw_filled = 1;
        return -1;
    }
    uint32_t span = idx - mw_last;           /* wraps correctly */
    if (span == 0 || span > 0x80000000u) {
        return mw_filled >= SB_MISS_WIN ? (int)(SB_MISS_WIN - mw_ok) : -1;
    }
    uint32_t first = span > SB_MISS_WIN ? idx - SB_MISS_WIN + 1 : mw_last + 1;
    for (uint32_t p = first; p != idx + 1; p++) {
        uint32_t slot = p % SB_MISS_WIN;
        mw_ok -= mw_got[slot];
        mw_got[slot] = (p == idx);
        mw_ok += mw_got[slot];
    }
    mw_filled = (mw_filled + span > SB_MISS_WIN) ? SB_MISS_WIN : mw_filled + span;
    mw_last = idx;
    return mw_filled >= SB_MISS_WIN ? (int)(SB_MISS_WIN - mw_ok) : -1;
}

static void publish(void)
{
    sb_seq_write_begin(&shm->safe_seq);
    shm->safe_state = state;
    sb_seq_write_end(&shm->safe_seq);
}

static int arm_ctl(int dcmd, uint32_t mask)
{
    if (arm_fd == -1) {
        /* Close-on-exec: this connection carries the safety lease (devarm
         * puts the hold back when it closes), so the controller we spawn
         * must not inherit a copy that would outlive us. */
        arm_fd = open(SB_ARM_PATH, O_RDWR | O_CLOEXEC);
        if (arm_fd == -1) {
            return -1;
        }
    }
    int rc = devctl(arm_fd, dcmd, &mask, sizeof(mask), NULL);
    if (rc != EOK) {
        sb_log(SLOG2_ERROR, "devctl on %s failed: %s", SB_ARM_PATH, strerror(rc));
        close(arm_fd);
        arm_fd = -1;
        return -1;
    }
    return 0;
}

static void fault(const char *why, uint64_t now)
{
    if (state == SB_SAFE_HOLDING) {
        return;
    }
    arm_ctl(DCMD_SB_HOLD, SB_HOLD_SAFETY);   /* act first, log after */
    fault_ns = now;
    healthy = 0;
    state = SB_SAFE_HOLDING;

    float detect_ms = last_hb_ns ? (float)(now - last_hb_ns) / 1e6f : 0.0f;
    sb_seq_write_begin(&shm->safe_seq);
    shm->faults++;
    shm->last_detect_ms = detect_ms;
    snprintf(shm->last_fault, sizeof(shm->last_fault), "%s", why);
    shm->safe_state = state;
    sb_seq_write_end(&shm->safe_seq);

    sb_log(SLOG2_WARNING, "FAULT '%s' - arm held %.3f ms after last heartbeat", why, detect_ms);
}

static void on_heartbeat(uint64_t now, uint32_t idx)
{
    uint64_t gap = last_hb_ns ? now - last_hb_ns : 0;
    last_hb_ns = now;
    int missed = mw_update(idx);

    sb_seq_write_begin(&shm->safe_seq);
    shm->heartbeats++;
    shm->hb_gap_last_us = (float)gap / 1000.0f;
    if (state == SB_SAFE_RUNNING && shm->hb_gap_last_us > shm->hb_gap_max_us) {
        shm->hb_gap_max_us = shm->hb_gap_last_us;
    }
    if (missed >= 0) {
        shm->miss_win_missed = (uint32_t)missed;
        if (state == SB_SAFE_RUNNING && (uint32_t)missed > shm->miss_win_worst) {
            shm->miss_win_worst = (uint32_t)missed;
        }
    }
    sb_seq_write_end(&shm->safe_seq);

    int rate_bad = missed > (int)miss_limit;
    if (state == SB_SAFE_RUNNING) {
        if (rate_bad) {
            char why[64];
            snprintf(why, sizeof(why), "deadline misses %d/%u periods", missed, SB_MISS_WIN);
            fault(why, now);
        }
        return;
    }
    healthy = (gap != 0 && gap <= window_ns && missed >= 0 && !rate_bad) ? healthy + 1 : 0;
    if (healthy >= SB_HEALTHY_BEATS && arm_ctl(DCMD_SB_RELEASE, SB_HOLD_SAFETY) == 0) {
        if (state == SB_SAFE_HOLDING) {
            float rec = (float)(now - fault_ns) / 1e6f;
            shm->last_recover_ms = rec;
            sb_log(SLOG2_INFO, "controller healthy again, arm released after %.1f ms", rec);
        } else {
            sb_log(SLOG2_INFO, "controller healthy, arm released");
        }
        state = SB_SAFE_RUNNING;
        publish();
    }
}

static pid_t spawn_ctl(char **argv)
{
    pid_t pid;
    int rc = posix_spawn(&pid, argv[0], NULL, NULL, argv, environ);
    if (rc != 0) {
        sb_log(SLOG2_ERROR, "spawn %s: %s", argv[0], strerror(rc));
        return -1;
    }
    sb_log(SLOG2_INFO, "started controller %s (pid %d)", argv[0], pid);
    return pid;
}

int main(int argc, char **argv)
{
    int restart = 1;
    int opt;
    while ((opt = getopt(argc, argv, "w:m:R")) != -1) {
        switch (opt) {
        case 'w': window_ns = (uint64_t)atoll(optarg) * 1000ull; break;
        case 'm': miss_limit = (uint32_t)atoi(optarg); break;
        case 'R': restart = 0; break;
        default:
            fprintf(stderr, "usage: %s [-w window_us] [-m max_missed] [-R] -- armctl [args]\n", argv[0]);
            return 1;
        }
    }
    char **ctl_argv = (optind < argc) ? &argv[optind] : NULL;

    sb_log_init("safetymon");
    sb_thread_name("watchdog");

    shm = sb_shm_open();
    if (shm == NULL) {
        return 1;
    }
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) {
        perror("safetymon: mlockall (continuing)");
    }
    if (sb_set_prio(SCHED_FIFO, SB_PRIO_SAFETY) != 0) {
        return 1;
    }

    name_attach_t *att = name_attach(NULL, SB_SAFETY_NAME, 0);
    if (att == NULL) {
        perror("name_attach " SB_SAFETY_NAME);
        return 1;
    }

    /* Make sure the arm is held until a controller proves healthy. */
    for (int i = 0; i < 50 && arm_ctl(DCMD_SB_HOLD, SB_HOLD_SAFETY) != 0; i++) {
        usleep(100000);
    }

    sb_seq_write_begin(&shm->safe_seq);
    shm->safe_pid = getpid();
    shm->safe_state = state;
    shm->faults = shm->restarts = 0;
    shm->hb_gap_max_us = 0.0f;
    shm->last_fault[0] = '\0';
    shm->miss_win_missed = shm->miss_win_worst = 0;
    shm->miss_win_limit = miss_limit;
    shm->window_us = (uint32_t)(window_ns / 1000);
    sb_seq_write_end(&shm->safe_seq);

    pid_t child = ctl_argv ? spawn_ctl(ctl_argv) : -1;
    sb_log(SLOG2_INFO, "watching '%s', window %llu us, miss limit %u/%u, restart %s",
           SB_SAFETY_NAME, (unsigned long long)(window_ns / 1000), miss_limit, SB_MISS_WIN,
           restart ? "on" : "off");

    uint32_t reset_seen = shm->cmd_reset_seq;
    sm_msg_t msg;
    for (;;) {
        uint64_t timeout = window_ns;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &timeout, NULL);
        int rcvid = MsgReceive(att->chid, &msg, sizeof(msg), NULL);
        uint64_t now = sb_now_ns();

        if (rcvid == -1) {
            if (errno == ETIMEDOUT) {
                if (state == SB_SAFE_RUNNING) {
                    fault("heartbeat lost (controller late or hung)", now);
                }
            } else if (errno != EINTR) {
                perror("safetymon: MsgReceive");
            }
        } else if (rcvid == 0) {
            switch (msg.pulse.code) {
            case SB_PULSE_HEARTBEAT:
                on_heartbeat(now, (uint32_t)msg.pulse.value.sival_int);
                break;
            case _PULSE_CODE_DISCONNECT:
                ConnectDetach(msg.pulse.scoid);
                if (state == SB_SAFE_RUNNING) {
                    fault("controller died (kernel disconnect)", now);
                }
                break;
            default:
                break;
            }
        } else if (msg.type == _IO_CONNECT) {
            MsgReply(rcvid, EOK, NULL, 0);     /* name_open() from armctl */
        } else {
            MsgError(rcvid, ENOSYS);
        }

        /* Reap and restart a dead controller. */
        if (child > 0) {
            int status;
            if (waitpid(child, &status, WNOHANG) == child) {
                if (state == SB_SAFE_RUNNING) {
                    fault("controller exited", now);
                }
                child = -1;
                last_hb_ns = 0;
                mw_reset();       /* new controller, new timer index */
                if (restart && ctl_argv) {
                    child = spawn_ctl(ctl_argv);
                    shm->restarts++;
                }
            }
        }

        uint32_t rs = shm->cmd_reset_seq;
        if (rs != reset_seen) {
            reset_seen = rs;
            shm->hb_gap_max_us = 0.0f;
            shm->miss_win_worst = 0;
        }
    }
}
