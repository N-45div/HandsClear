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
 *   - clears SAFETY (never REARM) only after SB_HEALTHY_BEATS consecutive on-time beats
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
#include <signal.h>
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
#define ALIVE_NS          50000000ull
#define HUNG_NS           1000000000ull
#define RESPAWN_NS   100000000ull   /* a controller that exits at once must not spin us */
#define STARTUP_NS        12000000000ull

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
static int hold_pending = 1;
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

static int arm_ctl(int dcmd, uint32_t *mask)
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
    int rc = devctl(arm_fd, dcmd, mask, sizeof(*mask), NULL);
    if (rc == EOK) {
        return 0;
    }
    /* A refused request leaves the connection and its lease intact. */
    if (rc != EPERM && rc != EBUSY && rc != EINVAL) {
        close(arm_fd);
        arm_fd = -1;
    }
    return -1;
}

static void request_hold(void)
{
    uint32_t mask = SB_HOLD_SAFETY | SB_HOLD_REARM;
    hold_pending = arm_ctl(DCMD_SB_HOLD, &mask) != 0;
    healthy = 0;
}

static void fault(const char *why, uint64_t now)
{
    healthy = 0;
    if (state == SB_SAFE_HOLDING) {
        return;
    }
    request_hold();
    fault_ns = now;
    state = SB_SAFE_HOLDING;

    float detect_ms = last_hb_ns ? (float)(now - last_hb_ns) / 1e6f : 0.0f;
    sb_seq_write_begin(&shm->safe_seq);
    shm->faults++;
    shm->last_detect_ms = detect_ms;
    shm->last_recover_ms = 0;
    snprintf(shm->last_fault, sizeof(shm->last_fault), "%s", why);
    shm->safe_state = state;
    sb_seq_write_end(&shm->safe_seq);

    sb_log_rt(SLOG2_WARNING, "FAULT '%s' - %s", why, hold_pending ? "hold pending" : "arm held");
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
    if (hold_pending) {
        return;
    }
    healthy = (gap != 0 && gap <= window_ns && missed >= 0 && !rate_bad) ? healthy + 1 : 0;
    if (healthy < SB_HEALTHY_BEATS) {
        return;
    }
    uint32_t mask = SB_HOLD_SAFETY;
    if (arm_ctl(DCMD_SB_RELEASE, &mask) != 0) {
        request_hold();
        return;
    }
    float rec = state == SB_SAFE_HOLDING ? (float)(now - fault_ns) / 1e6f : shm->last_recover_ms;
    sb_log_rt(SLOG2_INFO, "controller healthy, SAFETY released");
    state = SB_SAFE_RUNNING;
    sb_seq_write_begin(&shm->safe_seq);
    shm->last_recover_ms = rec;
    shm->safe_state = state;
    sb_seq_write_end(&shm->safe_seq);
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

    request_hold();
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

    pid_t child = -1;
    int hb_scoid = -1;
    uint64_t spawned = 0, retry_at = 0, next_alive = 0;
    sb_log(SLOG2_INFO, "watching '%s', window %llu us, miss limit %u/%u, restart %s",
           SB_SAFETY_NAME, (unsigned long long)(window_ns / 1000), miss_limit, SB_MISS_WIN,
           restart ? "on" : "off");

    uint32_t reset_seen = shm->cmd_reset_seq;
    sm_msg_t msg;
    for (;;) {
        uint64_t now = sb_now_ns();
        if (hold_pending) {
            request_hold();       /* retry on every pass, even without a heartbeat */
        }
        if (now >= next_alive) {
            uint32_t mask = 0;
            next_alive = now + ALIVE_NS;
            if (arm_ctl(DCMD_SB_ALIVE, &mask) != 0) {
                fault("arm driver unavailable", now);
                hold_pending = 1;
            } else if ((mask & SB_HOLD_SAFETY) && state == SB_SAFE_RUNNING) {
                fault("driver reported SAFETY hold", now);
            } else if (!(mask & SB_HOLD_SAFETY) && state != SB_SAFE_RUNNING) {
                request_hold();
            }
        }
        if (ctl_argv && child < 0 && now >= retry_at) {
            child = spawn_ctl(ctl_argv);
            if (child < 0) {
                fault("controller spawn failed", now);
                retry_at = now + HUNG_NS;
            } else {
                if (spawned) {
                    sb_seq_write_begin(&shm->safe_seq);
                    shm->restarts++;
                    sb_seq_write_end(&shm->safe_seq);
                }
                spawned = sb_now_ns();
            }
        }

        uint64_t timeout = window_ns < ALIVE_NS ? window_ns : ALIVE_NS;
        TimerTimeout(CLOCK_MONOTONIC, _NTO_TIMEOUT_RECEIVE, NULL, &timeout, NULL);
        int rcvid = MsgReceive(att->chid, &msg, sizeof(msg), NULL);
        now = sb_now_ns();
        if (state == SB_SAFE_RUNNING && now - last_hb_ns > window_ns) {
            fault("heartbeat lost (controller late or hung)", now);
        }

        if (rcvid == -1) {
            if (errno != ETIMEDOUT && errno != EINTR) {
                perror("safetymon: MsgReceive");
            }
        } else if (rcvid == 0) {
            switch (msg.pulse.code) {
            case SB_PULSE_HEARTBEAT:
                /* Do not credit a replacement with the old child's queued pulses. */
                if (hb_scoid == -1) {
                    struct _client_info info;
                    if (ConnectClientInfo(msg.pulse.scoid, &info, 0) == -1 ||
                        (ctl_argv && info.pid != child)) {
                        break;
                    }
                    hb_scoid = msg.pulse.scoid;
                }
                if (msg.pulse.scoid == hb_scoid) {
                    on_heartbeat(now, (uint32_t)msg.pulse.value.sival_int);
                }
                break;
            case _PULSE_CODE_DISCONNECT:
                ConnectDetach(msg.pulse.scoid);
                if (msg.pulse.scoid == hb_scoid) {
                    hb_scoid = -1;
                    fault("controller died (kernel disconnect)", now);
                    mw_reset();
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
            pid_t done = waitpid(child, &status, WNOHANG);
            if (done == child && (WIFEXITED(status) || WIFSIGNALED(status))) {
                fault("controller exited", now);
                child = -1;
                retry_at = now + RESPAWN_NS;
                hb_scoid = -1;
                last_hb_ns = 0;
                mw_reset();
                if (!restart) ctl_argv = NULL;
            } else if (done == 0 && (last_hb_ns ? now - last_hb_ns >= HUNG_NS
                                                 : now - spawned >= STARTUP_NS)) {
                /* Only our still-unreaped child. Never trust a PID from shm. */
                fault("controller unresponsive", now);
                kill(child, SIGKILL);
            }
        }

        uint32_t rs = shm->cmd_reset_seq;
        if (rs != reset_seen) {
            reset_seen = rs;
            sb_seq_write_begin(&shm->safe_seq);
            shm->hb_gap_max_us = 0.0f;
            shm->miss_win_worst = 0;
            sb_seq_write_end(&shm->safe_seq);
        }
    }
}
