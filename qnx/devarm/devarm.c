/*
 * devarm.c - QNX resource manager that owns the surgical arm: /dev/surgarm
 *
 * Clients use devctl():
 *   DCMD_SB_XCHG      joint command in, measured joints + operator input out
 *   DCMD_SB_GETSTATE  read-only state
 *   DCMD_SB_HOLD      add a hold reason (arm freezes in place)
 *   DCMD_SB_RELEASE   remove a hold reason
 *   DCMD_SB_ALIVE     monitor check-in, returns current hold reasons
 *   DCMD_SB_CELL      the cell keeper says what holds the arm: people, camera
 *                     (only on its own path, /dev/surgarm-cell)
 * write() accepts "stop" or, for the simulator, "rearm NUMBER" (the number is in the
 * state, and is new whenever the holds change; the controller itself may not)
 * and read() returns the state as text, so on the target
 *   cat /dev/surgarm
 * shows what the arm is doing with no special tool.
 *
 * Because this is QNX message passing, the thread serving a request runs at
 * the priority of the client that sent it: the 1 kHz controller is served at
 * its real-time priority, the dashboard telemetry at its low priority.
 *
 * The kernel also tells a resource manager when a client's connection closes,
 * including when the client died without closing anything. devarm ties two
 * rights to the connection of the process that holds them (common/lease.h):
 *   - one controller at a time may send joint commands; when its connection
 *     closes the command is frozen where the arm is
 *   - releasing SB_HOLD_SAFETY is a lease; when the safety monitor's
 *     connection closes, the hold comes back
 * The cell keeper (qnx/cell) has no lasting right at all: its word that the
 * cell is clear is good for 300 ms and ends with its connection.
 * So the arm does not stay free when the process answering for it is gone.
 *
 * Access: anyone may read the state, but moving or releasing the arm needs
 * the device opened for writing (owner and group only, mode 0664). The path
 * is attached with secpol_resmgr_attach(), so on a system with a security
 * policy the integrator sets owner, mode and ACLs there, with no change here.
 * With -U uid:gid devarm gives up root once it has its serial port and its
 * place in the pathname space, like the system's own drivers.
 *
 * Backends:
 *   sim     (default) models servo dynamics and generates a surgeon's hand
 *           motion with physiological tremor.
 *   serial  (-s /dev/serN) drives the ESP32-S3 arm board over the protocol in
 *           firmware/surgbot_arm/sbproto.h. The board's joysticks become the
 *           surgeon's hand, its E-stop becomes SB_HOLD_ESTOP, and a silent
 *           board becomes SB_HOLD_LINK.
 *
 * Every start and fault needs a human re-arm, even in standalone tests.
 */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>
#include <sys/iofunc.h>
#include <sys/dispatch.h>
#include <sys/stat.h>
#include <secpol/ids.h>
#include <secpol/secpol.h>

#include "surgbot.h"
#include "kin.h"
#include "lease.h"
#include "rearm.h"

#define DEG2RAD(x) ((float)((x) * M_PI / 180.0))
#define RAD2DEG(x) ((float)((x) * 180.0 / M_PI))

static struct {
    sb_geom_t   geom;
    uint32_t    backend;
    sb_joints_t cmd;
    sb_joints_t meas;
    sb_input_t  input;
    uint32_t    hold;        /* software holds: SB_HOLD_SAFETY, client holds */
    uint32_t    board_hold;  /* serial backend: SB_HOLD_ESTOP / SB_HOLD_LINK */
    uint32_t    link_age_us;
    uint64_t    t0_ns;
    uint64_t    t_last_ns;
    uint64_t    alive_ns;
    int         standalone;
    const void *monitor;     /* connection of the safety monitor, or NULL */
    const void *cell;        /* connection of the cell keeper, or NULL */
    pid_t       cell_pid;
    uint64_t    cell_ns;     /* when it last spoke */
    uint32_t    starts, refused, refused_hold;
    /* A start press is good for one state of the holds only: the number is
     * new whenever they change and after every stop (see start_refresh). */
    uint32_t    start_no, start_seen, stop_seq, start_stops, start_ctr;
    uint32_t    ctl_gen, start_ctl;   /* counts controller connections and disconnections */
    sb_sim_shm_t *sim;
    uint32_t    rng;
    float       tremor_mm;   /* synthetic tremor added to the hand (-T) */
    sb_lease_t  lease;       /* which client connection holds which right */
    pid_t       refused_pid; /* last would-be second controller (logged once) */
    const char *dev;         /* serial backend: port name */
    sb_ering_t  ring;        /* the last events, for the diary (common/diarylib.h) */
    uint32_t    seen_hold;   /* every hold, as of the last check for "all gone but start" */
    char        status[1024]; /* text served by read() */
    size_t      status_len;
    const void *status_ocb;  /* the open handle that text was made for */
} g;

static double noise(void)
{
    /* Cheap approximately-gaussian noise: sum of uniforms. */
    double s = 0.0;
    for (int i = 0; i < 4; i++) {
        g.rng = g.rng * 1664525u + 1013904223u;
        s += (double)(g.rng >> 8) / 16777216.0;
    }
    return s - 2.0;   /* mean 0, sd ~0.58 */
}

/* 9 Hz physiological tremor of amplitude a (mm) at time t (s). */
static void tremor(double t, double a, float out[3])
{
    double tr = 2.0 * M_PI * 9.0 * t;
    out[0] = (float)(a * sin(tr) + 0.16 * a * noise());
    out[1] = (float)(a * sin(tr + 1.3) + 0.16 * a * noise());
    out[2] = (float)(0.5 * a * sin(tr + 2.1) + 0.16 * a * noise());
}

/* ---------------- simulation backend ---------------- */

#define SIM_TAU_S     0.015   /* servo response time constant */
#define SIM_VMAX      8.0     /* servo max speed, rad/s */

/* Operator hand: slow figure-like path (voluntary motion, < 0.5 Hz) plus
 * 9 Hz physiological tremor and sensor noise. Units: mm on the master side. */
static void sim_hand(uint64_t now)
{
    const double A = 100.0, B = 25.0;
    const double w = 2.0 * M_PI / 8.0;        /* one loop every 8 s */
    double t = (double)(now - g.t0_ns) * 1e-9;
    float tr[3];
    tremor(t, 2.5, tr);

    g.input.hand[0] = (float)(A * cos(w * t)) + tr[0];
    g.input.hand[1] = (float)(A * sin(w * t)) + tr[1];
    g.input.hand[2] = (float)(B * sin(2.0 * w * t)) + tr[2];
    g.input.grip = (float)(0.5 + 0.5 * sin(0.5 * w * t));
    g.input.buttons = 0;
    g.input.seq++;
}

/* A kill during the copy leaves the previous complete pose selected. */
static void sim_save(void)
{
    uint32_t next = g.sim->sim_seq + 1u;
    if (!next) next = 2;
    g.sim->sim_pose[next & 1u] = g.meas;
    __atomic_store_n(&g.sim->sim_seq, next, __ATOMIC_RELEASE);
}

static void sim_advance(uint64_t now)
{
    double dt = (double)(now - g.t_last_ns) * 1e-9;
    g.t_last_ns = now;
    sim_hand(now);
    if (g.hold || dt <= 0.0) {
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
    sim_save();
}

static void sim_init(void)
{
    uint32_t seq = __atomic_load_n(&g.sim->sim_seq, __ATOMIC_ACQUIRE);
    if (seq) {
        g.meas = g.sim->sim_pose[seq & 1u];
    } else {
        float tip[3] = { 130.0f, 0.0f, 40.0f };
        sb_ik(&g.geom, tip, g.meas.q);
        sim_save();
    }
    g.cmd = g.meas;
    sim_hand(g.t0_ns);
}

/* ---------------- serial backend (ESP32-S3 arm board) ---------------- */

#define HAND_SPEED   200.0f   /* mm/s of "hand" at full stick (x scale = tip speed) */
#define GRIP_SPEED   1.0f     /* gripper 0..1 per second at full stick */
#define TX_PERIOD_NS (SBP_STATUS_MS * 1000000ull)

static struct {
    int      rfd, wfd;
    pthread_mutex_t mu;      /* guards the fields written by the rx thread */
    sbp_status_t st;         /* newest S frame */
    uint64_t rx_ns;          /* when it arrived */
    sb_board_t board;
    uint32_t pending;        /* faults between exchanges must survive a clean frame */
    uint32_t rx_frames, rx_bad;

    /* calibration: servo angle (deg) = 90 + sign * (joint deg - q90) */
    float    q90[SB_NJ];
    float    sign[SB_NJ];
    int      outside;                 /* cannot echo this board pose safely */
    float    grip_open, grip_closed;   /* gripper servo angles, deg */
    unsigned joy_invert;               /* bit per axis: A x, A y, B x, B y */

    uint64_t tx_ns;
    uint16_t jseq;           /* the last number sent */
    sb_answer_t ans;         /* a frame counts only after two random numbers were answered exactly */
    int      silent;         /* no frame for longer than the link allows */
    /* Every status frame since the last exchange. The line delivers them in
     * clumps, and the re-arm gesture must see each one in order. */
    sbp_status_t q[16];
    unsigned qn;
    int      flush;          /* a hold was set: frames from before it never count */
    sb_rearm_t rearm;
    int      b_down;         /* start button in the last frame looked at */
    int      pressing;       /* ignore the sticks until B is up and centred again */
    float    hand[3];                  /* integrated stick motion, mm */
    float    grip;
} ser = { .rfd = -1, .wfd = -1, .mu = PTHREAD_MUTEX_INITIALIZER };

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

static int16_t q_to_servo(int i, float q)
{
    float deg = 90.0f + ser.sign[i] * (RAD2DEG(q) - ser.q90[i]);
    return (int16_t)lrintf(clampf(deg, 0.0f, 180.0f) * 10.0f);
}

static float servo_to_q(int i, int16_t s10)
{
    float q = DEG2RAD(ser.q90[i] + ser.sign[i] * ((float)s10 / 10.0f - 90.0f));
    /* Keep it inside the controller's limits even if the board was jogged
     * further: armctl echoes measured joints back as commands while held. */
    return clampf(q, g.geom.qmin[i], g.geom.qmax[i]);
}

static int16_t grip_to_servo(float grip)
{
    float deg = ser.grip_open + clampf(grip, 0.0f, 1.0f) * (ser.grip_closed - ser.grip_open);
    return (int16_t)lrintf(deg * 10.0f);
}

static float servo_to_grip(int16_t s10)
{
    float span = ser.grip_closed - ser.grip_open;
    if (fabsf(span) < 1.0f) {
        return 0.0f;
    }
    return clampf(((float)s10 / 10.0f - ser.grip_open) / span, 0.0f, 1.0f);
}

/* Clamping a reported pose and then echoing it would move the arm on B. */
static int outside_limits(const sbp_status_t *st)
{
    for (int i = 0; i < SB_NJ; i++) {
        if (q_to_servo(i, servo_to_q(i, st->servo[i])) != st->servo[i]) return 1;
    }
    return grip_to_servo(servo_to_grip(st->servo[3])) != st->servo[3];
}

static void ser_send(const char *body)
{
    char buf[SBP_LINE_MAX];
    size_t n = strlen(body);
    if (n >= sizeof buf) {
        return;
    }
    memcpy(buf, body, n);
    n = sbp_finish(buf, n, sizeof buf);
    /* Non-blocking: if the UART buffer is full the line is dropped, and the
     * board's own 100 ms watchdog takes over. Never stall the control loop. */
    if (n && write(ser.wfd, buf, n) != (ssize_t)n) {
        sb_log_rt(SLOG2_WARNING, "serial %s not sent", body);
    }
}

/* An event for the diary: a fixed-size copy into a ring, no calls that wait.
 * Nothing here ever reads it back. */
static void ev_add(uint32_t kind, uint32_t hold, uint32_t arg, const sb_joints_t *cmd)
{
    sb_event_t e;
    memset(&e, 0, sizeof(e));
    e.kind = kind;
    e.hold = hold;
    e.arg = arg;
    e.ms = sb_now_ns() / 1000000ull;
    if (cmd) {
        memcpy(e.q, cmd->q, sizeof(e.q));
        e.grip = cmd->grip;
    }
    sb_ering_add(&g.ring, &e);
}

/* Everything is held but the start button: say so once. */
static void ev_holds_check(void)
{
    uint32_t now = g.hold | g.board_hold;
    if ((g.seen_hold & ~SB_HOLD_REARM) && !(now & ~SB_HOLD_REARM) && (now & SB_HOLD_REARM)) {
        ev_add(SB_EV_HOLDS_GONE, now, 0, NULL);
    }
    g.seen_hold = now;
}

/* The number a start press must carry. It is new whenever the holds are not
 * what they were when it was made, after every stop and whenever a controller
 * connects or disconnects, so a press that was
 * refused, delayed or repeated can never start the arm later. Not secret: the
 * screen sends back what it was shown. */
static void start_refresh(void)
{
    uint32_t h = g.hold | g.board_hold;
    if (g.start_no == 0 || h != g.start_seen || g.stop_seq != g.start_stops ||
        g.ctl_gen != g.start_ctl) {
        uint64_t x = sb_now_ns() ^ ((uint64_t)++g.start_ctr * 0x9e3779b97f4a7c15ull);
        x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33;
        g.start_no = (uint32_t)x ? (uint32_t)x : 1u;
        g.start_seen = h;
        g.start_stops = g.stop_seq;
        g.start_ctl = g.ctl_gen;
    }
}

/* The number to show: only while the arm waits for nothing but start. */
static uint32_t start_number(void)
{
    start_refresh();
    return (g.hold | g.board_hold) == SB_HOLD_REARM ? g.start_no : 0;
}

static void hold_arm(uint32_t mask)
{
    if (!mask) {
        return;
    }
    sb_lease_hold(&g.lease, mask & SB_HOLD_SAFETY);
    mask |= SB_HOLD_REARM;
    if ((g.hold & mask) == mask) {
        return;      /* repeating a hold must not flood the line or the gesture */
    }
    /* The command is written down before the freeze takes its place. */
    ev_add(SB_EV_HOLD_ADDED, mask & ~g.hold, g.lease.ctl != NULL, &g.cmd);
    g.hold |= mask;
    start_refresh();
    g.cmd = g.meas;
    if (g.backend == SB_BACKEND_SERIAL) {
        ser_send("H");
        sb_rearm_reset(&ser.rearm);
        ser.flush = 1;
        ser.grip = g.meas.grip;
    }
}

static void check_monitor(uint64_t now)
{
    if (!g.standalone && !(g.hold & SB_HOLD_SAFETY) &&
        (!g.alive_ns || now - g.alive_ns > 250000000ull)) {
        hold_arm(SB_HOLD_SAFETY);
        sb_log_rt(SLOG2_WARNING, "monitor silent: SAFETY + REARM");
    }
    if (!g.standalone && (g.hold & SB_HOLD_CELL) != SB_HOLD_CELL &&
        (!g.cell || now - g.cell_ns > SB_CELL_FRESH_NS)) {
        hold_arm(SB_HOLD_CELL);
        sb_log_rt(SLOG2_WARNING, "cell keeper silent: PEOPLE + CAMERA + REARM");
    }
}

/* Somebody pressed start while something else still holds the arm. */
static void start_refused(uint32_t hold)
{
    g.refused++;
    g.refused_hold = hold;
    ev_add(SB_EV_START_REFUSED, hold, g.lease.ctl != NULL, NULL);
    sb_log_rt(SLOG2_WARNING, "START REFUSED:%s%s%s%s%s",
              hold & SB_HOLD_PEOPLE ? " somebody is inside" : "",
              hold & SB_HOLD_CAMERA ? " camera not clear" : "",
              hold & SB_HOLD_ESTOP ? " E-stop" : "",
              hold & SB_HOLD_SAFETY ? " safety monitor" : "",
              hold & SB_HOLD_LINK ? " no link to the board" : "");
}

static void *ser_rx_thread(void *arg)
{
    (void)arg;
    char line[SBP_LINE_MAX];
    size_t len = 0;
    int overflow = 0;
    char buf[256];

    for (;;) {
        ssize_t r = read(ser.rfd, buf, sizeof buf);
        if (r <= 0) {
            if (r < 0 && errno != EINTR) {
                perror("devarm: serial read");
                usleep(10000);
            }
            continue;
        }
        for (ssize_t k = 0; k < r; k++) {
            char c = buf[k];
            if (c != '\n') {
                if (len < sizeof line - 1) {
                    line[len++] = c;
                } else {
                    overflow = 1;
                }
                continue;
            }
            if (len == 0 && !overflow) {
                continue;                       /* blank line */
            }
            int body = overflow ? -1 : sbp_check(line, len);
            len = 0;
            overflow = 0;
            sbp_status_t st;
            if (body > 0 && sb_board_parse(line, (size_t)body, &st) == 0) {
                pthread_mutex_lock(&ser.mu);
                uint64_t now = sb_now_ns();
                uint32_t before = ser.board.hold;
                if (sb_board_frame(&ser.board, &st)) {
                    if (ser.rx_ns && now - ser.rx_ns > SBP_LINK_MS * 1000000ull) {
                        sb_board_lost(&ser.board);
                    }
                    ser.st = st;
                    ser.rx_ns = now;
                    if (ser.qn < sizeof ser.q / sizeof ser.q[0]) {
                        ser.q[ser.qn++] = st;
                    }   /* else: the gap in the sequence restarts the gesture */
                    ser.rx_frames++;
                }
                if (ser.board.hold & ~before) {
                    ser.pending |= ser.board.hold;
                    ser_send("H");
                }
                pthread_mutex_unlock(&ser.mu);
            } else if (body > 0 && line[0] == 'I') {
                line[body] = '\0';
                sb_log(SLOG2_INFO, "board says %s", line);
            } else {
                pthread_mutex_lock(&ser.mu);
                ser.rx_bad++;
                pthread_mutex_unlock(&ser.mu);
            }
        }
    }
    return NULL;
}

static int ser_open(const char *dev, int baud)
{
    ser.rfd = open(dev, O_RDONLY | O_NOCTTY);
    ser.wfd = open(dev, O_WRONLY | O_NOCTTY | O_NONBLOCK);
    if (ser.rfd < 0 || ser.wfd < 0) {
        fprintf(stderr, "devarm: open %s: %s\n", dev, strerror(errno));
        return -1;
    }
    struct termios t;
    if (tcgetattr(ser.rfd, &t) != 0) {
        fprintf(stderr, "devarm: %s is not a serial port\n", dev);
        return -1;
    }
    /* Raw 8N1, no flow control, no echo, no line editing. */
    t.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL | IXON | IXOFF);
    t.c_oflag &= ~OPOST;
    t.c_lflag &= ~(ECHO | ECHONL | ICANON | ISIG | IEXTEN);
    t.c_cflag &= ~(CSIZE | PARENB | CSTOPB);
#ifdef IHFLOW
    t.c_cflag &= ~(IHFLOW | OHFLOW);
#endif
    t.c_cflag |= CS8 | CREAD | CLOCAL;
    t.c_cc[VMIN] = 1;
    t.c_cc[VTIME] = 0;
    cfsetispeed(&t, (speed_t)baud);   /* QNX: speed_t is the baud rate */
    cfsetospeed(&t, (speed_t)baud);
    if (tcsetattr(ser.rfd, TCSANOW, &t) != 0) {
        fprintf(stderr, "devarm: tcsetattr %s: %s\n", dev, strerror(errno));
        return -1;
    }
    tcflush(ser.rfd, TCIOFLUSH);
    ser_send("H");

    /* The reader runs just below the controller: above telemetry and the AI
     * load, so status frames are never left waiting behind best-effort work. */
    pthread_attr_t a;
    struct sched_param sp = { .sched_priority = SB_PRIO_DRIVER_IO };
    pthread_attr_init(&a);
    pthread_attr_setinheritsched(&a, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&a, SCHED_FIFO);
    pthread_attr_setschedparam(&a, &sp);
    pthread_t tid;
    if (pthread_create(&tid, &a, ser_rx_thread, NULL) != 0 &&
        pthread_create(&tid, NULL, ser_rx_thread, NULL) != 0) {
        perror("devarm: pthread_create");
        return -1;
    }
    pthread_setname_np(tid, "serial-rx");   /* shows up in pidin and in traces */
    return 0;
}

/* A new random 16-bit number: from the clock, a counter and the process. */
static uint16_t rnd16(void)
{
    static uint32_t n;
    uint64_t x = sb_now_ns() ^ ((uint64_t)++n * 0x9e3779b97f4a7c15ull) ^ ((uint64_t)getpid() << 32);
    x ^= x >> 33; x *= 0xff51afd7ed558ccdull; x ^= x >> 33; x *= 0xc4ceb9fe1a85ec53ull; x ^= x >> 29;
    return (uint16_t)x;
}

/* After a flush the board must answer two random numbers, one after the other, exactly. */
static void ser_answer_flush(void)
{
    uint16_t first = rnd16(), second = rnd16();
    sb_answer_flush(&ser.ans, first, second);
}

/* Only an exchange may accept a press. Reads can discover a fault. */
static void ser_update(uint64_t now, int exchange)
{
    const sbp_status_t st = ser.st;
    uint64_t age = !ser.board.seen ? UINT64_MAX : now > ser.rx_ns ? now - ser.rx_ns : 0;
    g.link_age_us = age > 4000000000000ull ? UINT32_MAX : (uint32_t)(age / 1000);
    uint32_t bh = ser.board.hold | ser.pending;
    ser.outside = ser.board.seen && outside_limits(&st);
    if (ser.outside) bh |= SB_HOLD_LINK;
    if (age > SBP_LINK_MS * 1000000ull) {
        bh |= SB_HOLD_LINK;
    }
    /* A silent board may be reset and parked before it is heard again. */
    if (age > SBP_LINK_MS * 1000000ull && !ser.silent) {
        sb_board_lost(&ser.board);
    }
    ser.silent = age > SBP_LINK_MS * 1000000ull;
    if (ser.pending || (bh & ~g.board_hold)) {
        hold_arm(SB_HOLD_REARM);
        sb_rearm_reset(&ser.rearm);
        ser.flush = 1;          /* frames from before the fault never count */
    }
    if (ser.flush) {
        ser.qn = 0;
        ser_answer_flush();   /* nor frames still on the line: the board must answer two new numbers */
        ser.flush = 0;
    }
    ser.pending = 0;
    if (bh != g.board_hold) {
        g.board_hold = bh;
        sb_log_rt(bh ? SLOG2_WARNING : SLOG2_INFO, "board holds 0x%x (total 0x%x)",
                  bh, bh | g.hold);
    }
    float dt = (float)((now - g.t_last_ns) * 1e-9);
    g.t_last_ns = now;
    if (dt > 0.05f) dt = 0.05f;
    if (!ser.board.seen) {
        return;
    }
    for (int i = 0; i < SB_NJ; i++) {
        g.meas.q[i] = servo_to_q(i, st.servo[i]);
    }
    g.meas.grip = servo_to_grip(st.servo[3]);

    uint32_t held = g.hold | bh;
    if (held) {
        g.cmd = g.meas;
        ser.grip = g.meas.grip;
    }
    for (unsigned k = 0; exchange && k < ser.qn; k++) {
        const sbp_status_t *f = &ser.q[k];
        int answer = sb_answer_frame(&ser.ans, (uint16_t)f->jseq);
        if (!answer) {
            continue;           /* made before the hold was last changed, or not the numbers asked for */
        }
        if (answer == 2) {
            ser.jseq = sb_answer_number(&ser.ans);   /* from here the numbers count up */
            sb_rearm_reset(&ser.rearm);     /* B must be seen released after this first reply */
        }
        int down = (f->btn & SBP_BTN_B) != 0;
        int action = sb_rearm_frame(&ser.rearm, f, g.hold | bh, g.lease.ctl != NULL);
        if (down && !ser.b_down && (g.hold & SB_HOLD_REARM) && action == SB_WAIT) {
            start_refused(g.hold | bh);
        }
        ser.b_down = down;
        switch (action) {
        case SB_RESET_ESTOP:
            if (f->flags & SBP_F_LATCHED) {
                ser_send("R");
            }
            g.hold &= ~SB_HOLD_ESTOP;
            sb_log_rt(SLOG2_INFO, "B pressed: reset E-stop, still held for re-arm");
            break;
        case SB_REARM:
            g.hold &= ~SB_HOLD_REARM;
            g.starts++;
            ev_add(SB_EV_START_OK, g.hold | bh, g.starts, NULL);
            ser.pressing = 1;
            sb_log_rt(SLOG2_INFO, "B pressed after neutral: re-armed");
            break;
        }
    }
    if (exchange) {
        ser.qn = 0;
    }
    if (!(st.btn & SBP_BTN_B) && abs(st.joy[2]) < 80 && abs(st.joy[3]) < 80) {
        ser.pressing = 0;
    }

    /* Joysticks are rate inputs: integrate them into a hand position, which
     * is what armctl's motion scaling, tremor filter and clutch work on.
     *   A up/down -> forward/back (x)   A left/right -> left/right (y)
     *   B up/down -> up/down (z)        B left/right -> close/open grip */
    float j[4];
    for (int k = 0; k < 4; k++) {
        j[k] = (float)st.joy[k] / 1000.0f * ((ser.joy_invert >> k) & 1 ? -1.0f : 1.0f);
    }
    if (!held && !ser.pressing) {
        ser.hand[0] += j[1] * HAND_SPEED * (float)dt;
        ser.hand[1] -= j[0] * HAND_SPEED * (float)dt;
        ser.hand[2] += j[3] * HAND_SPEED * (float)dt;
        ser.grip = clampf(ser.grip + j[2] * GRIP_SPEED * (float)dt, 0.0f, 1.0f);
    }
    float tr[3] = { 0.0f, 0.0f, 0.0f };
    if (g.tremor_mm > 0.0f) {
        tremor((double)(now - g.t0_ns) * 1e-9, g.tremor_mm, tr);
    }
    for (int i = 0; i < 3; i++) {
        g.input.hand[i] = ser.hand[i] + tr[i];
    }
    g.input.grip = ser.grip;
    g.input.buttons = (st.btn & SBP_BTN_A) ? SB_BTN_CLUTCH : 0;
    g.input.seq = ser.rx_frames;
}

/* Periodic traffic comes only from the controller. */
static void ser_transmit(uint64_t now)
{
    if (now - ser.tx_ns < TX_PERIOD_NS) {
        return;
    }
    ser.tx_ns = now;
    if (g.hold | g.board_hold) {
        char h[16];
        /* Until two random numbers were answered, the same number again and again. */
        unsigned num = ser.ans.stage < 2 ? sb_answer_number(&ser.ans) : (unsigned)++ser.jseq;
        snprintf(h, sizeof h, "H,%u", num);
        ser_send(h);
        return;
    }
    char buf[SBP_LINE_MAX];
    int16_t s[SBP_NSERVO];
    for (int i = 0; i < SB_NJ; i++) {
        s[i] = q_to_servo(i, g.cmd.q[i]);
    }
    s[3] = grip_to_servo(g.cmd.grip);
    size_t n = sbp_make_j(buf, sizeof buf, ++ser.jseq, s);
    if (n && write(ser.wfd, buf, n) == (ssize_t)n) {
        ser.board.sent_move = 1;
    } else {
        g.board_hold |= SB_HOLD_LINK;
        sb_board_lost(&ser.board);
        hold_arm(SB_HOLD_REARM);
        sb_log_rt(SLOG2_WARNING, "move not sent: LINK + REARM");
    }
}

/* ---------------- backend dispatch ---------------- */

static void advance(uint64_t now, const sb_joints_t *cmd)
{
    start_refresh();
    if (g.backend == SB_BACKEND_SERIAL) {
        /* No J can slip past the reader's H, even for a one-frame fault. */
        pthread_mutex_lock(&ser.mu);
        int held = (g.hold | g.board_hold) != 0;
        ser_update(now, cmd != NULL);
        if (cmd) {
            g.cmd = held || g.hold || g.board_hold ? g.meas : *cmd;
            ser_transmit(now);
        }
        pthread_mutex_unlock(&ser.mu);
    } else {
        sim_advance(now);
        if (cmd) {
            g.cmd = g.hold ? g.meas : *cmd;
        }
    }
    ev_holds_check();
}

/* ---------------- devctl handling ---------------- */

static iofunc_attr_t cell_attr;   /* /dev/surgarm-cell, see SB_ARM_CELL_PATH */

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
    st->hold = g.hold | g.board_hold;
    st->backend = g.backend;
    st->link_age_us = g.link_age_us;
    st->ctl_pid = g.lease.ctl_pid;
    st->safety_pid = g.lease.safety_pid;
    st->starts = g.starts;
    st->refused = g.refused;
    st->refused_hold = g.refused_hold;
    st->pose_gen = ser.board.gen;
    st->start_no = start_number();
}

static int check_mask(uint32_t mask, int release)
{
    if (mask & ~(SB_HOLD_ESTOP | SB_HOLD_SAFETY | SB_HOLD_LINK | SB_HOLD_REARM)) {
        return EINVAL;
    }
    if ((mask & SB_HOLD_LINK) ||
        (release && (mask & SB_HOLD_REARM)) ||
        (release && (mask & SB_HOLD_ESTOP) && g.backend == SB_BACKEND_SERIAL)) {
        return EPERM;
    }
    return EOK;
}

/* The kernel reports the last close of a client's connection, also when the
 * client died. Take back what that connection was holding. */
static int io_close_ocb(resmgr_context_t *ctp, void *reserved, iofunc_ocb_t *ocb)
{
    pid_t ctl_pid = g.lease.ctl_pid, safety_pid = g.lease.safety_pid;
    unsigned lost = sb_lease_close(&g.lease, ocb);
    if (g.status_ocb == ocb) {
        g.status_ocb = NULL;
    }
    if (g.monitor == ocb) {
        g.monitor = NULL;
        g.alive_ns = 0;
        if (!(lost & SB_LEASE_SAFETY_LOST)) {
            hold_arm(SB_HOLD_SAFETY);
        }
    }
    if (lost & SB_LEASE_SAFETY_LOST) {
        ev_add(SB_EV_SAFETY_LOST, g.hold, 0, NULL);
    }
    if (lost & SB_LEASE_CTL_LOST) {
        ev_add(SB_EV_CTL_LOST, g.hold, 0, NULL);
        g.ctl_gen++;
        start_refresh();
    }
    if (g.cell == ocb) {
        g.cell = NULL;
        hold_arm(SB_HOLD_CELL);
        ev_add(SB_EV_KEEPER_LOST, g.hold, 0, NULL);
        sb_log_rt(SLOG2_WARNING, "cell keeper (pid %d) closed its connection: "
                  "PEOPLE + CAMERA + REARM", (int)g.cell_pid);
        g.cell_pid = 0;
    }
    if (lost != 0) {
        hold_arm(lost & SB_LEASE_SAFETY_LOST ? SB_HOLD_SAFETY : SB_HOLD_REARM);
        /* The arm is safe; now say why. */
        if (lost & SB_LEASE_SAFETY_LOST) {
            sb_log_rt(SLOG2_WARNING, "safety monitor (pid %d) closed its connection: "
                   "SAFETY hold is back", (int)safety_pid);
        }
        if (lost & SB_LEASE_CTL_LOST) {
            sb_log_rt(SLOG2_WARNING, "controller (pid %d) closed its connection: "
                   "command frozen", (int)ctl_pid);
        }
    }
    return iofunc_close_ocb_default(ctp, reserved, ocb);
}

static int io_devctl(resmgr_context_t *ctp, io_devctl_t *msg, iofunc_ocb_t *ocb)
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

    /* The two paths share nothing: the cell keeper cannot move or release the
     * arm, and nobody on the arm's path can speak for the cell. */
    if ((ocb->attr == &cell_attr) != (dcmd == DCMD_SB_CELL)) {
        return EPERM;
    }

    switch (dcmd) {
    case DCMD_SB_EVENTS: {
        /* Read only: it copies the ring and nothing else. No advance(), no
         * lease, no state, and it works on a handle opened for reading. */
        if (in_len < sizeof(sb_events_req_t) || got < sizeof(sb_events_req_t)) {
            return EINVAL;
        }
        sb_events_req_t req;
        sb_events_rep_t rep;
        memcpy(&req, in, sizeof(req));
        sb_ering_read(&g.ring, &req, &rep);
        memset(&msg->o, 0, sizeof(msg->o));
        msg->o.nbytes = sizeof(rep);
        memcpy(_DEVCTL_DATA(msg->o), &rep, sizeof(rep));
        return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + sizeof(rep));
    }
    case DCMD_SB_XCHG: {
        if (in_len < sizeof(sb_arm_cmd_t) || got < sizeof(sb_arm_cmd_t)) {
            return EINVAL;
        }
        if (!(ocb->ioflag & _IO_FLAG_WR)) {
            return EBADF;       /* opened read-only: may look, not move */
        }
        sb_arm_cmd_t c;
        memcpy(&c, in, sizeof(c));
        if (!cmd_is_valid(&c.cmd)) {
            return EINVAL;
        }
        const void *ctl_before = g.lease.ctl;
        if (sb_lease_xchg(&g.lease, ocb, ctp->info.pid) != 0) {
            if (g.refused_pid != ctp->info.pid) {
                g.refused_pid = ctp->info.pid;
                sb_log_rt(SLOG2_WARNING, "refused joint commands from pid %d: pid %d is the controller",
                       (int)ctp->info.pid, g.lease.ctl_pid);
            }
            return EBUSY;
        }
        if (ctl_before != ocb) {
            g.ctl_gen++;
            sb_rearm_reset(&ser.rearm);
            g.refused_pid = 0;
            sb_log_rt(SLOG2_INFO, "controller connected (pid %d)", (int)ctp->info.pid);
        }
        check_monitor(now);
        advance(now, &c.cmd);
        fill_state(&st);
        out_len = sizeof(st);
        break;
    }
    case DCMD_SB_ALIVE:
        if (!(ocb->ioflag & _IO_FLAG_WR)) {
            return EBADF;
        }
        if (g.monitor && g.monitor != ocb) {
            return EBUSY;       /* nobody else can check in for it */
        }
        g.monitor = ocb;
        check_monitor(now);     /* A late check-in cannot hide a missed one. */
        g.alive_ns = now;
        g.standalone = 0;
        advance(now, NULL);
        memset(&st, 0, sizeof(st));
        st.hold = g.hold | g.board_hold;
        out_len = sizeof(st.hold);
        break;
    case DCMD_SB_CELL: {
        if (in_len < sizeof(uint32_t) || got < sizeof(uint32_t)) {
            return EINVAL;
        }
        if (!(ocb->ioflag & _IO_FLAG_WR)) {
            return EBADF;
        }
        uint32_t want;
        memcpy(&want, in, sizeof(want));
        if (want & ~SB_HOLD_CELL) {
            return EINVAL;
        }
        if (g.cell && g.cell != ocb) {
            return EBUSY;       /* the one that is connected speaks for the cell */
        }
        if (!g.cell) {
            g.cell = ocb;
            g.cell_pid = ctp->info.pid;
            sb_log_rt(SLOG2_INFO, "cell keeper connected (pid %d)", (int)ctp->info.pid);
        }
        check_monitor(now);     /* it was silent: that still costs a start press */
        uint32_t before = g.hold & SB_HOLD_CELL;
        g.cell_ns = now;
        if (want & ~before) {
            hold_arm(want & ~before);
        }
        if (before != want) {
            /* Never past the edge of a move: REARM is set whenever this was. */
            advance(now, NULL);
            ser.flush = 1;       /* discard presses queued before sign-out */
            g.hold = (g.hold & ~SB_HOLD_CELL) | want;
            start_refresh();
            sb_log_rt(SLOG2_INFO, "cell holds 0x%x -> 0x%x", before, want);
        }
        break;
    }
    case DCMD_SB_GETSTATE:
        advance(now, NULL);
        fill_state(&st);
        out_len = sizeof(st);
        break;
    case DCMD_SB_HOLD:
    case DCMD_SB_RELEASE: {
        if (in_len < sizeof(uint32_t) || got < sizeof(uint32_t)) {
            return EINVAL;
        }
        if (!(ocb->ioflag & _IO_FLAG_WR)) {
            return EBADF;
        }
        uint32_t mask;
        memcpy(&mask, in, sizeof(mask));
        status = check_mask(mask, dcmd == DCMD_SB_RELEASE);
        if (status != EOK) {
            return status;
        }
        if (dcmd == DCMD_SB_RELEASE && (mask & SB_HOLD_SAFETY) && g.monitor != ocb) {
            return EPERM;       /* only the connection that checks in */
        }
        uint32_t before = g.hold;
        if (dcmd == DCMD_SB_HOLD) {
            hold_arm(mask);
        } else {
            advance(now, NULL);
            if (mask & g.hold) ser.flush = 1;
            g.hold &= ~mask;
            start_refresh();
            sb_lease_release(&g.lease, ocb, ctp->info.pid, mask & SB_HOLD_SAFETY);
        }
        if (before != g.hold) {
            sb_log_rt(SLOG2_INFO, "holds 0x%x -> 0x%x (pid %d)", before, g.hold, ctp->info.pid);
        }
        break;
    }
    default:
        return ENOSYS;
    }
    ev_holds_check();

    memset(&msg->o, 0, sizeof(msg->o));
    msg->o.nbytes = out_len;
    if (out_len) {
        const void *out = dcmd == DCMD_SB_ALIVE ? (void *)&st.hold : (void *)&st;
        memcpy(_DEVCTL_DATA(msg->o), out, out_len);
    }
    return _RESMGR_PTR(ctp, &msg->o, sizeof(msg->o) + out_len);
}

/* ---------------- read(): the state as text ---------------- */

static void status_format(void)
{
    char hold[64] = "none (arm may move)";
    uint32_t h = g.hold | g.board_hold;
    if (h != 0) {
        snprintf(hold, sizeof(hold), "%s%s%s%s%s%s", (h & SB_HOLD_PEOPLE) ? "PEOPLE " : "",
                 (h & SB_HOLD_CAMERA) ? "CAMERA " : "", (h & SB_HOLD_ESTOP) ? "ESTOP " : "",
                 (h & SB_HOLD_SAFETY) ? "SAFETY " : "", (h & SB_HOLD_LINK) ? "LINK " : "",
                 (h & SB_HOLD_REARM) ? "REARM " : "");
    }
    float tip[3];
    sb_fk(&g.geom, g.meas.q, tip);

    char *s = g.status;
    size_t cap = sizeof(g.status), n = 0;
#define PUT(...) do { \
        int k_ = snprintf(s + n, cap - n, __VA_ARGS__); \
        if (k_ > 0) { n = (n + (size_t)k_ < cap) ? n + (size_t)k_ : cap - 1; } \
    } while (0)

    PUT("SurgBot arm driver %s\n", SB_ARM_PATH);
    if (g.backend == SB_BACKEND_SERIAL) {
        PUT("backend      serial, arm board on %s\n", g.dev);
    } else {
        PUT("backend      simulated arm\n");
    }
    PUT("hold         %s\n", hold);
    if (g.lease.ctl != NULL) {
        PUT("controller   pid %d\n", g.lease.ctl_pid);
    } else {
        PUT("controller   none\n");
    }
    if (g.lease.safety != NULL) {
        PUT("safety lease pid %d (the hold returns if it goes away)\n", g.lease.safety_pid);
    } else {
        PUT("safety lease none\n");
    }
    if (g.cell != NULL) {
        PUT("cell keeper  pid %d (who is inside: cat " SB_CELL_PATH ")\n", g.cell_pid);
    } else {
        PUT("cell keeper  none\n");
    }
    if (g.backend == SB_BACKEND_SIM) {
        uint32_t no = start_number();
        PUT("start number %s", no ? "" : "none (the arm is not ready for start)\n");
        if (no) {
            PUT("%08x  (write \"rearm %08x\" to start)\n", no, no);
        }
    }
    PUT("start button %u accepted, %u refused%s%s\n", g.starts, g.refused,
        g.refused_hold & SB_HOLD_PEOPLE ? ", last time: somebody inside" : "",
        g.refused_hold & SB_HOLD_CAMERA ? ", last time: camera" : "");
    PUT("joints deg   base %.1f  shoulder %.1f  elbow %.1f  grip %.2f\n",
        RAD2DEG(g.meas.q[0]), RAD2DEG(g.meas.q[1]), RAD2DEG(g.meas.q[2]), g.meas.grip);
    PUT("command deg  base %.1f  shoulder %.1f  elbow %.1f  grip %.2f\n",
        RAD2DEG(g.cmd.q[0]), RAD2DEG(g.cmd.q[1]), RAD2DEG(g.cmd.q[2]), g.cmd.grip);
    PUT("tip mm       x %.1f  y %.1f  z %.1f\n", tip[0], tip[1], tip[2]);
    PUT("hand mm      x %.1f  y %.1f  z %.1f  buttons 0x%x\n",
        g.input.hand[0], g.input.hand[1], g.input.hand[2], g.input.buttons);
    if (g.backend == SB_BACKEND_SERIAL) {
        pthread_mutex_lock(&ser.mu);
        uint32_t frames = ser.rx_frames, bad = ser.rx_bad;
        int neutral = ser.rearm.neutral;
        int unknown = ser.st.flags & SBP_F_UNKNOWN;
        pthread_mutex_unlock(&ser.mu);
        if (unknown) {
            PUT("board pose   unknown, PWM off. See first-run.md before park.\n");
        } else if (ser.outside) {
            PUT("board pose   outside joint or grip limits. Check calibration.\n");
        }
        if (g.link_age_us == UINT32_MAX) {
            PUT("board link   no status frame yet\n");
        } else {
            PUT("board link   last status %u ms ago, %u frames, %u rejected\n",
                g.link_age_us / 1000u, frames, bad);
        }
        if ((g.hold | g.board_hold) & SB_HOLD_REARM) {
            PUT("to re-arm    centre both sticks (seen %d of %d), then press the right stick\n",
                neutral, SB_REARM_NEUTRAL);
        }
    }
#undef PUT
    g.status_len = n;
}

static int io_read(resmgr_context_t *ctp, io_read_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_read_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE || ocb->attr == &cell_attr) {
        return ENOSYS;
    }
    /* A fresh snapshot at the start of each pass over the "file"; the rest
     * of that pass is served from it, and then read() returns 0 (EOF). There
     * is one snapshot: a reader that finds it replaced by another reader's
     * gets EOF and not a piece of the other one's text. */
    if (ocb->offset == 0) {
        advance(sb_now_ns(), NULL);
        status_format();
        g.status_ocb = ocb;
    }
    size_t off = (size_t)ocb->offset;
    size_t nleft = (g.status_ocb == ocb && off < g.status_len) ? g.status_len - off : 0;
    size_t nbytes = _IO_READ_GET_NBYTES(msg);
    if (nbytes > nleft) {
        nbytes = nleft;
    }
    if (nbytes == 0) {
        _IO_SET_READ_NBYTES(ctp, 0);
        return _RESMGR_NPARTS(0);
    }
    SETIOV(ctp->iov, g.status + off, nbytes);
    _IO_SET_READ_NBYTES(ctp, nbytes);
    ocb->offset += (off_t)nbytes;
    ocb->attr->flags |= IOFUNC_ATTR_ATIME;
    return _RESMGR_NPARTS(1);
}

static int io_write(resmgr_context_t *ctp, io_write_t *msg, iofunc_ocb_t *ocb)
{
    int status = iofunc_write_verify(ctp, msg, ocb, NULL);
    if (status != EOK) {
        return status;
    }
    if ((msg->i.xtype & _IO_XTYPE_MASK) != _IO_XTYPE_NONE || ocb->attr == &cell_attr) {
        return ENOSYS;
    }
    char buf[16];       /* "rearm 0123abcd\n" */
    size_t n = _IO_WRITE_GET_NBYTES(msg);
    if (n < 4 || n > sizeof(buf) ||
        resmgr_msgread(ctp, buf, n, sizeof(msg->i)) != (ssize_t)n) {
        return EINVAL;
    }
    size_t len = n - (buf[n - 1] == '\n');
    if (len == 4 && !memcmp(buf, "stop", 4)) {
        g.stop_seq++;
        hold_arm(SB_HOLD_ESTOP);
        start_refresh();
        sb_log_rt(SLOG2_WARNING, "stop: ESTOP + REARM (pid %d)", ctp->info.pid);
    } else if (len >= 5 && !memcmp(buf, "rearm", 5) && (len == 5 || (len == 14 && buf[5] == ' '))) {
        if (g.backend != SB_BACKEND_SIM) {
            return EPERM;
        }
        /* The job that moves the arm cannot press its start button. */
        if (g.lease.ctl && ctp->info.pid == g.lease.ctl_pid) {
            sb_log_rt(SLOG2_WARNING, "START REFUSED: from the controller itself (pid %d)",
                      (int)ctp->info.pid);
            return EPERM;
        }
        uint32_t given = 0;
        int numbered = len == 14;
        for (int i = 6; numbered && i < 14; i++) {
            int d = buf[i] >= '0' && buf[i] <= '9' ? buf[i] - '0' :
                    buf[i] >= 'a' && buf[i] <= 'f' ? buf[i] - 'a' + 10 : -1;
            if (d < 0) {
                return EINVAL;
            }
            given = given << 4 | (uint32_t)d;
        }
        uint64_t now = sb_now_ns();
        check_monitor(now);
        start_refresh();
        if (!g.lease.ctl || (g.hold & ~SB_HOLD_REARM)) {
            start_refused(g.hold);
            return EBUSY;
        }
        if (!numbered || given != g.start_no) {
            /* A press for another state of the arm, or none: it counts as refused. */
            start_refused(g.hold);
            return EBUSY;
        }
        sim_advance(now);
        if (g.hold & SB_HOLD_REARM) {
            g.starts++;
            ev_add(SB_EV_START_OK, g.hold & ~SB_HOLD_REARM, g.starts, NULL);
        }
        g.hold &= ~SB_HOLD_REARM;
        start_refresh();
        sb_log_rt(SLOG2_INFO, "sim re-armed (pid %d)", ctp->info.pid);
    } else {
        return EINVAL;
    }
    _IO_SET_WRITE_NBYTES(ctp, n);
    return _RESMGR_NPARTS(0);
}

/* ---------------- main ---------------- */

static void usage(const char *me)
{
    fprintf(stderr,
        "usage: %s [-n] [-U uid:gid] [-s /dev/serN [-b baud] [-i mask] [-o b,s,e]\n"
        "          [-g open,closed] [-J mask] [-T mm]]\n"
        "  -n          standalone simulator test with armctl -S (still needs re-arm)\n"
        "  -U uid:gid  run as this user once started (default: stay as started)\n"
        "  -s dev      serial backend: ESP32-S3 arm board on this port (default: sim)\n"
        "  -b baud     serial speed (default %d)\n"
        "  -i mask     reverse joint direction: 1 base, 2 shoulder, 4 elbow\n"
        "  -o b,s,e    joint angle (deg) when that servo is at 90 (default 0,90,-90)\n"
        "  -g o,c      gripper servo angle open,closed in deg (default 70,110)\n"
        "  -J mask     reverse joystick axis: 1 A x, 2 A y, 4 B x, 8 B y\n"
        "  -T mm       add 9 Hz synthetic tremor to the hand (demo of the filter)\n",
        me, SBP_BAUD);
}

int main(int argc, char **argv)
{
    int no_boot_hold = 0;
    const char *dev = NULL;
    const char *run_as = NULL;
    int baud = SBP_BAUD;
    unsigned inv = 0;
    float q90[3] = { 0.0f, 90.0f, -90.0f };
    int given = 0;                 /* -i, -o and -g, one bit each */
    float grip[2] = { 70.0f, 110.0f };
    int opt;

    memset(&g, 0, sizeof(g));
    g.rng = 12345u;
    sb_log_init("devarm");
    sb_thread_name("resmgr");
    while ((opt = getopt(argc, argv, "ns:b:i:o:g:J:T:U:")) != -1) {
        switch (opt) {
        case 'n': no_boot_hold = 1; break;
        case 'U': run_as = optarg; break;
        case 's': dev = optarg; break;
        case 'b': baud = atoi(optarg); break;
        case 'i':
            if (strlen(optarg) != 1 || *optarg < '0' || *optarg > '7') {
                fprintf(stderr, "devarm: joint reversal mask must be 0 to 7\n");
                return 1;
            }
            inv = *optarg - '0';
            given |= 1;
            break;
        case 'o':
            if (sb_numbers(optarg, q90, 3)) {
                fprintf(stderr, "devarm: need three joint offsets at servo 90 in degrees\n");
                return 1;
            }
            given |= 2;
            break;
        case 'g':
            if (sb_numbers(optarg, grip, 2)) {
                fprintf(stderr, "devarm: need open,closed servo angles in degrees\n");
                return 1;
            }
            given |= 4;
            break;
        case 'J': ser.joy_invert = (unsigned)strtoul(optarg, NULL, 0); break;
        case 'T': g.tremor_mm = strtof(optarg, NULL); break;
        default:
            usage(argv[0]);
            return 1;
        }
    }

    if (optind != argc || (dev && no_boot_hold)) {
        usage(argv[0]);
        return 1;
    }
    g.standalone = no_boot_hold;
    g.hold = SB_HOLD_REARM | (no_boot_hold ? 0 : SB_HOLD_SAFETY | SB_HOLD_CELL);
    g.seen_hold = g.hold;
    sb_ering_init(&g.ring, (uint32_t)(sb_now_ns() ^ ((uint64_t)getpid() << 20)) | 1u);
    ev_add(SB_EV_DRV_START, g.hold, 0, NULL);
    if (sb_geom_load(&g.geom)) return 1;
    g.t0_ns = g.t_last_ns = sb_now_ns();
    if (dev && (given != 7 || !getenv("SB_LINKS") || !getenv("SB_LIMITS"))) {
        fprintf(stderr, "devarm: a serial arm needs every number of arm.conf (links, limits, signs, "
                "offsets, gripper). Start it with surgbot-start.sh; see docs/first-run.md\n");
        return 1;
    }
    if (dev) {
        g.backend = SB_BACKEND_SERIAL;
        g.dev = dev;
        g.board_hold = SB_HOLD_LINK;   /* until the first status frame */
        for (int i = 0; i < SB_NJ; i++) {
            ser.q90[i] = q90[i];
            ser.sign[i] = (inv & (1u << i)) ? -1.0f : 1.0f;
            g.meas.q[i] = clampf(DEG2RAD(q90[i]), g.geom.qmin[i], g.geom.qmax[i]);
            if (getenv("SB_LIMITS")) {
                float a = 90 + ser.sign[i] * (RAD2DEG(g.geom.qmin[i]) - q90[i]);
                float b = 90 + ser.sign[i] * (RAD2DEG(g.geom.qmax[i]) - q90[i]);
                if (fminf(a, b) < LIM_LO[i]/10.f - 0.001f || fmaxf(a, b) > LIM_HI[i]/10.f + 0.001f) {
                    fprintf(stderr, "arm.conf: %s joint limits exceed servo travel. Check sign and offset.\n",
                            i == 0 ? "base" : i == 1 ? "shoulder" : "elbow");
                    return 1;
                }
            }
        }
        if (fabsf(grip[0] - grip[1]) < 1 || fminf(grip[0], grip[1]) < LIM_LO[3]/10.f ||
            fmaxf(grip[0], grip[1]) > LIM_HI[3]/10.f) {
            fprintf(stderr, "devarm: gripper angles must be within servo travel and differ by at least a degree\n");
            return 1;
        }
        ser.grip_open = grip[0];
        ser.grip_closed = grip[1];
        ser_answer_flush();
        g.cmd = g.meas;
        if (ser_open(dev, baud) != 0) {
            return 1;
        }
    } else {
        g.backend = SB_BACKEND_SIM;
        g.sim = sb_sim_shm_open();
        if (!g.sim) {
            return 1;
        }
        sim_init();
    }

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
    io_funcs.read = io_read;
    io_funcs.read64 = io_read;
    io_funcs.write = io_write;
    io_funcs.write64 = io_write;
    io_funcs.close_ocb = io_close_ocb;
    /* Everyone may read the state; only owner and group may open for writing,
     * which is what moving or releasing the arm requires. */
    iofunc_attr_init(&attr, S_IFCHR | 0664, NULL, NULL);

    /* secpol_resmgr_attach() is resmgr_attach() plus this: if the system has
     * a security policy, owner, mode and ACLs of the path come from it. With
     * no policy it is the same call. */
    int id = secpol_resmgr_attach(NULL, dpp, &rattr, SB_ARM_PATH, _FTYPE_ANY, 0,
                                  &connect_funcs, &io_funcs, &attr, NULL);
    if (id == -1) {
        sb_log(SLOG2_WARNING, "secpol_resmgr_attach %s: %s; trying resmgr_attach",
               SB_ARM_PATH, strerror(errno));
        id = resmgr_attach(dpp, &rattr, SB_ARM_PATH, _FTYPE_ANY, 0,
                           &connect_funcs, &io_funcs, &attr);
    }
    if (id != -1) {
        iofunc_attr_init(&cell_attr, S_IFCHR | 0200, NULL, NULL);
        id = secpol_resmgr_attach(NULL, dpp, &rattr, SB_ARM_CELL_PATH, _FTYPE_ANY, 0,
                                  &connect_funcs, &io_funcs, &cell_attr, NULL);
        if (id == -1) {
            id = resmgr_attach(dpp, &rattr, SB_ARM_CELL_PATH, _FTYPE_ANY, 0,
                               &connect_funcs, &io_funcs, &cell_attr);
        }
    }
    if (id == -1) {
        perror("resmgr_attach");
        return 1;
    }

    /* Root was needed for the serial port and the pathname space. Both are
     * ours now, and clients are served at their priority by the kernel, not
     * by anything this process is allowed to do: give root up. */
    if (run_as != NULL && set_ids_from_arg(run_as) != EOK) {
        fprintf(stderr, "devarm: -U %s: %s\n", run_as, strerror(errno));
        return 1;
    }

    resmgr_context_t *ctp = resmgr_context_alloc(dpp);
    if (ctp == NULL) {
        perror("resmgr_context_alloc");
        return 1;
    }

    sb_log(SLOG2_INFO, "running as uid %d gid %d", (int)geteuid(), (int)getegid());
    if (dev) {
        sb_log(SLOG2_INFO, "%s ready (backend=serial on %s at %d baud, boot hold=%s)",
               SB_ARM_PATH, dev, baud, no_boot_hold ? "rearm" : "safety+rearm");
        sb_log(SLOG2_INFO, "servo 90 deg = joint %.0f, %.0f, %.0f deg; signs %+.0f %+.0f %+.0f; "
               "grip %.0f..%.0f deg", ser.q90[0], ser.q90[1], ser.q90[2],
               ser.sign[0], ser.sign[1], ser.sign[2], ser.grip_open, ser.grip_closed);
    } else {
        sb_log(SLOG2_INFO, "%s ready (backend=sim, boot hold=%s)",
               SB_ARM_PATH, no_boot_hold ? "rearm" : "safety+rearm");
    }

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
