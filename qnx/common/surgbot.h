/*
 * surgbot.h - definitions shared by every SurgBot process on QNX 8.0.
 *
 * Process map (QNX priorities: higher number = more urgent):
 *
 *   safetymon  prio 70  independent watchdog, supervises armctl
 *   armctl     prio 60  1 kHz motion controller (timer pulse driven)
 *   cell       prio 58  who is inside the cell; the arm needs its word
 *   vision     prio 15  passes the camera AI's reports to cell, nothing else
 *   devarm     (inherits client priority) resource manager for /dev/surgarm
 *   telemetry  prio 15  streams state to the host dashboard over UDP
 *   aiload     prio 10  "AI vision" compute workload, best effort
 *
 * armctl <-> devarm talk through devctl() on /dev/surgarm (QNX message
 * passing, so devarm runs at armctl's priority while serving it).
 * armctl -> safetymon heartbeats are QNX pulses.
 * Statistics for the dashboard live in POSIX shared memory.
 * Events are logged to slogger2 and to the kernel trace (log.c).
 */
#ifndef SURGBOT_H
#define SURGBOT_H

#include <stdint.h>
#include <sys/types.h>
#include "diarylib.h"
#ifdef __QNXNTO__
#include <devctl.h>
#include <sys/neutrino.h>
#include <sys/slog2.h>
#endif   /* the pure-C tests (make check) also build on the host */

#define SB_SHM_NAME     "/surgbot-v5"
#define SB_AI_SHM_NAME  "/surgbot-ai"
#define SB_SIM_SHM_NAME "/surgbot-sim"
#define SB_SAFETY_NAME  "surgbot_safety"
#define SB_ARM_PATH     "/dev/surgarm"
/* The cell keeper's own way into the driver. Nobody else may open it, and
 * nothing but DCMD_SB_CELL works on it. */
#define SB_ARM_CELL_PATH "/dev/surgarm-cell"
#define SB_CELL_PATH    "/dev/cell"
#define SB_CELL_CAM_PATH "/dev/cell-camera"
/* The action diary shows what happened, as text. Read only: nothing that decides
 * about movement reads it, and nothing writes to it. */
#define SB_HISTORY_PATH "/dev/history"

/* ---- priorities ---- */
#define SB_PRIO_SAFETY      70
#define SB_PRIO_CONTROL     60
#define SB_PRIO_CELL        58
#define SB_PRIO_DRIVER_IO   55
#define SB_PRIO_TELEMETRY   15
#define SB_PRIO_DIARY       12
#define SB_PRIO_AI          10

/* ---- timing ---- */
#define SB_PERIOD_NS        1000000ull   /* 1 kHz control loop */
#define SB_WIN_CYCLES       10           /* one dashboard sample per 10 ms */

/* Group that may write camera reports: the vision program's own, so that it
 * shares nothing else with any other program. */
#define SB_VISION_GID       205

/* ---- arm ---- */
#define SB_NJ 3   /* base yaw, shoulder pitch, elbow pitch (+ gripper below) */

typedef struct {
    float q[SB_NJ];   /* radians */
    float grip;       /* 0 = open, 1 = closed */
} sb_joints_t;

/* Operator ("surgeon") input, always expressed as a hand position in mm. */
typedef struct {
    float    hand[3];
    float    grip;
    uint32_t buttons;   /* SB_BTN_* */
    uint32_t seq;       /* increments on every new input sample */
} sb_input_t;

#define SB_BTN_ESTOP   0x1u
#define SB_BTN_CLUTCH  0x2u

/* Reasons devarm is holding the arm still. Arm moves only when mask == 0. */
#define SB_HOLD_ESTOP   0x1u   /* operator emergency stop */
#define SB_HOLD_SAFETY  0x2u   /* safety monitor */
#define SB_HOLD_LINK    0x4u   /* lost link to the arm hardware */
#define SB_HOLD_REARM   0x8u   /* only devarm can accept a human re-arm */
#define SB_HOLD_PEOPLE  0x10u  /* somebody is, or may be, inside the cell */
#define SB_HOLD_CAMERA  0x20u  /* the camera does not say the cell is clear */
#define SB_HOLD_CELL    (SB_HOLD_PEOPLE | SB_HOLD_CAMERA)

#define SB_BACKEND_SIM     0u
#define SB_BACKEND_SERIAL  1u

typedef struct {
    sb_joints_t cmd;
    uint64_t    cycle;
} sb_arm_cmd_t;

typedef struct {
    sb_joints_t meas;
    sb_input_t  input;
    uint32_t    hold;
    uint32_t    backend;
    uint32_t    link_age_us;
    pid_t       ctl_pid;
    pid_t       safety_pid;
    uint32_t    starts;        /* accepted start presses */
    uint32_t    refused;       /* start presses refused */
    uint32_t    refused_hold;  /* what was holding the arm at the last one */
    uint32_t    pose_gen;      /* counts the times the board lost the pose of the arm */
    uint32_t    start_no;      /* the number a start press must carry; 0 = not ready for start */
} sb_arm_state_t;

typedef union {
    sb_arm_cmd_t   cmd;     /* in:  joint command */
    sb_arm_state_t state;   /* out: measured joints + operator input */
} sb_arm_xchg_t;

#define DCMD_SB_XCHG      __DIOTF(_DCMD_MISC, 0x51, sb_arm_xchg_t)
#define DCMD_SB_GETSTATE  __DIOF (_DCMD_MISC, 0x52, sb_arm_state_t)
#define DCMD_SB_HOLD      __DIOT (_DCMD_MISC, 0x53, uint32_t)
#define DCMD_SB_RELEASE   __DIOT (_DCMD_MISC, 0x54, uint32_t)
#define DCMD_SB_ALIVE     __DIOF (_DCMD_MISC, 0x55, uint32_t)
/* Read only: copies the driver's last events (diarylib.h). Does not advance the arm,
 * take a lease or change anything. The cell keeper has the same on SB_CELL_PATH. */
#define DCMD_SB_EVENTS    __DIOTF(_DCMD_MISC, 0x57, sb_events_xchg_t)
/* only on SB_ARM_CELL_PATH */
#define DCMD_SB_CELL      __DIOT (_DCMD_MISC, 0x56, uint32_t)   /* cell keeper: its holds now */

/* Without a DCMD_SB_CELL for this long the driver sets SB_HOLD_CELL itself. */
#define SB_CELL_FRESH_NS  300000000ull

/* ---- pulse codes ---- */
#define SB_PULSE_TICK       (_PULSE_CODE_MINAVAIL + 1)
#define SB_PULSE_HEARTBEAT  (_PULSE_CODE_MINAVAIL + 2)

/* ---- kernel trace ---- */
/* User event code of every SurgBot event in a tracelogger capture. */
#define SB_TRACE_EVENT      (_NTO_TRACE_USERFIRST + 0x5b)

/* ---- shared memory ---- */
#define SB_MAGIC      0x53424f54u   /* "SBOT" */
#define SB_VERSION    5u
#define SB_MISS_WIN   128u   /* safetymon deadline-miss window, periods */
#define SB_LAT_BINS   12
#define SB_RING       1024

/* Upper edges (us) of the latency histogram bins; last bin is open-ended. */
extern const float sb_lat_edges_us[SB_LAT_BINS];

/* One dashboard sample, written every SB_WIN_CYCLES control cycles. */
typedef struct {
    uint64_t cycle;
    float    lat_max_us;
    float    lat_avg_us;
    float    exec_max_us;
    float    hand_raw[3];   /* operator motion mapped to tip frame, unfiltered */
    float    tip_cmd[3];    /* after tremor filter and no-go zone */
    uint32_t misses;        /* deadline misses inside this window */
    uint32_t hold;
} sb_win_t;

enum { SB_SAFE_STARTING = 0, SB_SAFE_RUNNING = 1, SB_SAFE_HOLDING = 2 };

typedef struct {
    uint32_t magic;
    uint32_t version;

    /* ---- written by armctl ---- */
    volatile uint32_t ctl_seq;
    pid_t       ctl_pid;
    int32_t     ctl_prio;
    uint32_t    ctl_timer_precise;
    uint64_t    cycles;
    uint64_t    misses;
    float       lat_last_us, lat_min_us, lat_max_us, lat_mean_us;
    float       exec_last_us, exec_max_us;
    uint64_t    lat_hist[SB_LAT_BINS];
    float       hand_raw[3];
    float       tip_cmd[3];
    float       tip_meas[3];
    sb_joints_t q_cmd, q_meas;
    uint32_t    nogo_active;
    uint64_t    nogo_events;
    uint32_t    arm_hold;
    uint32_t    arm_backend;
    uint32_t    filter_on;
    float       filter_hz;
    float       scale;
    float       nogo_center[3];
    float       nogo_radius;
    volatile uint64_t win_head;      /* total windows written */
    sb_win_t    win[SB_RING];

    /* ---- written by safetymon ---- */
    volatile uint32_t safe_seq;
    pid_t       safe_pid;
    uint32_t    safe_state;
    uint64_t    heartbeats;
    float       hb_gap_last_us, hb_gap_max_us;
    uint32_t    faults, restarts;
    float       last_detect_ms;      /* last heartbeat -> arm held */
    float       last_recover_ms;     /* fault -> healthy controller */
    char        last_fault[64];
    uint32_t    miss_win_missed;     /* missed periods in the last SB_MISS_WIN */
    uint32_t    miss_win_limit;      /* more than this -> hold */
    uint32_t    miss_win_worst;      /* worst value seen while running */
    uint32_t    window_us;           /* heartbeat watchdog window */

    /* ---- commands from the host (written by telemetry) ---- */
    volatile int32_t  cmd_ai_threads;   /* 0..8 */
    volatile int32_t  cmd_unsafe_prio;  /* 1 = run controller at AI priority */
    volatile int32_t  cmd_filter_on;
    volatile int32_t  cmd_scale_pct;
    volatile uint32_t cmd_reset_seq;    /* increment to reset statistics */
} sb_shm_t;

/* Written only by aiload, read by telemetry: keeps aiload read-only on SB_SHM_NAME. */
typedef struct {
    uint32_t          ai_threads;
    volatile uint64_t ai_inferences;
} sb_ai_shm_t;

/* Written only by devarm (sim backend): survives a driver crash, isolated to uid 200. */
typedef struct {
    uint32_t    sim_seq;
    sb_joints_t sim_pose[2];
} sb_sim_shm_t;

/* shm.c */
sb_shm_t       *sb_shm_open(void);
const sb_shm_t *sb_shm_open_ro(void);
sb_ai_shm_t    *sb_ai_shm_open(int rw);
sb_sim_shm_t   *sb_sim_shm_open(void);

/* rt.c */
uint64_t sb_now_ns(void);
int      sb_set_prio(int policy, int prio);
void     sb_seq_write_begin(volatile uint32_t *seq);
void     sb_seq_write_end(volatile uint32_t *seq);
int      sb_lat_bin(float us);

/* log.c - severity is one of slog2's SLOG2_INFO, SLOG2_WARNING, ... */
void     sb_log_init(const char *name);
void     sb_log(int severity, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void     sb_log_rt(int severity, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
void     sb_thread_name(const char *name);

#endif /* SURGBOT_H */
