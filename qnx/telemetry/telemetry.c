/*
 * telemetry.c - streams SurgBot state to the host dashboard and accepts
 * demo commands from it. Runs at low priority: it must never disturb the
 * control loop. The driver is authoritative even when armctl is gone.
 *
 * Out: one JSON datagram per tick to HOST:5005 (default 30 Hz).
 * In:  text commands on UDP port 5006:
 *        ai <n>        run n AI worker threads (0..8)
 *        unsafe <0|1>  1 = drop the controller to the AI's priority (demo)
 *        filter <0|1>  tremor filter off/on
 *        scale <pct>   motion scaling, 5..100 %
 *        estop | resume | rearm
 *        crash         SIGKILL the controller (safety monitor must react)
 *        hang <ms>     SIGSTOP the controller for <ms>, then SIGCONT
 *        reset         reset statistics
 *        in | out NAME CODE   passed on to /dev/cell, which decides
 *
 * Usage: telemetry [-H host_ip] [-P port] [-L listen_port] [-r rate_hz]
 */
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sched.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#include "surgbot.h"
#include "kin.h"

static sb_shm_t *shm;
static const sb_ai_shm_t *ai_shm;
static int arm_fd = -1;
static uint64_t hang_until_ns;
static pid_t hang_pid;

static char out[24 * 1024];
static size_t pos;

static void put(const char *fmt, ...)
{
    if (pos >= sizeof(out)) {
        return;
    }
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(out + pos, sizeof(out) - pos, fmt, ap);
    va_end(ap);
    if (n > 0) {
        pos += (size_t)n;
        if (pos > sizeof(out)) {
            pos = sizeof(out);
        }
    }
}

static void put_vec(const char *key, const float *v, int n)
{
    put("\"%s\":[", key);
    for (int i = 0; i < n; i++) {
        put(i ? ",%.3f" : "%.3f", v[i]);
    }
    put("]");
}

static int arm_request(int dcmd, void *data, size_t len)
{
    if (arm_fd == -1) {
        arm_fd = open(SB_ARM_PATH, O_RDWR);
        if (arm_fd == -1) {
            return -1;
        }
    }
    int rc;
    if (dcmd) {
        rc = devctl(arm_fd, dcmd, data, len, NULL);
    } else {
        ssize_t n = write(arm_fd, data, len);
        rc = n < 0 ? errno : (size_t)n == len ? EOK : EIO;
    }
    if (rc == EOK) return 0;
    if (rc != EPERM && rc != EBUSY && rc != EINVAL) {
        close(arm_fd);
        arm_fd = -1;
    }
    return -1;
}

/* ---- the cell keeper, from a thread of its own ----
 * If it hangs, only this thread waits. The stop button and the state of the
 * arm must not depend on it. */
static struct {
    pthread_mutex_t mu;
    char     ask[16][64];       /* requests waiting, oldest first */
    char     askid[16][9];      /* the sender's own mark for each, or "" */
    int      asks;
    struct { char id[9]; int err; unsigned n; } ack[8];   /* what the keeper answered, newest last */
    int      acks;
    unsigned ack_n;             /* counts every answer, so a phone can tell a new one from an old one */
    char     text[640];         /* what /dev/cell said last */
    size_t   len;
    uint64_t at_ns;
} cell = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void *cell_thread(void *arg)
{
    (void)arg;
    sb_thread_name("cell-client");
    for (;;) {
        char ask[64] = "", id[9] = "", text[sizeof(cell.text)];
        pthread_mutex_lock(&cell.mu);
        if (cell.asks) {
            memcpy(ask, cell.ask[0], sizeof(ask));
            memcpy(id, cell.askid[0], sizeof(id));
            memmove(cell.ask[0], cell.ask[1], sizeof(cell.ask) - sizeof(cell.ask[0]));
            memmove(cell.askid[0], cell.askid[1], sizeof(cell.askid) - sizeof(cell.askid[0]));
            memset(cell.ask[--cell.asks], 0, sizeof(cell.ask[0]));
            memset(cell.askid[cell.asks], 0, sizeof(cell.askid[0]));
        }
        pthread_mutex_unlock(&cell.mu);

        int fd = open(SB_CELL_PATH, ask[0] ? O_RDWR : O_RDONLY);
        int err = fd == -1 ? (errno ? errno : EIO) : 0;
        ssize_t n = -1;
        if (fd != -1) {
            if (ask[0]) {
                /* The text says what happened last; the errno is the answer
                 * to this very request. */
                if (write(fd, ask, strlen(ask)) < 0) {
                    err = errno ? errno : EIO;
                }
                memset(ask, 0, sizeof(ask));
            }
            n = read(fd, text, sizeof(text) - 1);
            close(fd);
        }
        pthread_mutex_lock(&cell.mu);
        if (id[0]) {
            if (cell.acks == 8) {
                memmove(&cell.ack[0], &cell.ack[1], 7 * sizeof(cell.ack[0]));
                cell.acks--;
            }
            memcpy(cell.ack[cell.acks].id, id, sizeof(id));
            cell.ack[cell.acks].err = err;
            cell.ack[cell.acks++].n = ++cell.ack_n;
        }
        cell.len = n > 0 ? (size_t)n : 0;
        memcpy(cell.text, text, cell.len);
        cell.at_ns = sb_now_ns();
        pthread_mutex_unlock(&cell.mu);
        usleep(50000);
    }
    return NULL;
}

static int hex8(const char *s)
{
    if (strlen(s) != 8) {
        return 0;
    }
    for (; *s; s++) {
        if (!((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

/* Sign in or out. The code goes to the cell keeper and into no log.
 *   in NAME CODE [ID]          ID, 8 hex digits, marks this request and
 *                              becomes the id of the visit
 *   out NAME CODE [ID [VISIT]] ID marks this request; with VISIT only that
 *                              visit can be signed out
 * The answer to the request comes back under its ID (put_cell, "ack"). */
static void cell_request(const char *line)
{
    char verb[8], name[24], code[16], id[16] = "", visit[16] = "", more;
    int n = sscanf(line, "%7s %23s %15s %15s %15s %c", verb, name, code, id, visit, &more);
    int in = !strcmp(verb, "in");
    if (n < 3 || n > 5 || (id[0] && !hex8(id)) || (visit[0] && !hex8(visit)) || (in && n > 4)) {
        return;
    }
    char ask[64];
    /* The keeper hears the visit: for "in" that is the request's own id. */
    if (snprintf(ask, sizeof(ask), "%s %s %s%s%s", verb, name, code,
                 in ? (id[0] ? " " : "") : (visit[0] ? " " : ""),
                 in ? id : visit) >= (int)sizeof(ask)) {
        return;
    }
    pthread_mutex_lock(&cell.mu);
    if (cell.asks < 16) {
        strcpy(cell.ask[cell.asks], ask);
        strcpy(cell.askid[cell.asks++], id);
    }
    pthread_mutex_unlock(&cell.mu);
    memset(ask, 0, sizeof(ask));
}

/* The keeper's own text, as JSON. Names and messages are printable and carry
 * no quotes (cell.c); make sure of it here anyway. */
static void put_cell(void)
{
    char text[sizeof(cell.text)], *save = NULL;
    char aid[8][9];
    int aerr[8], acks;
    unsigned an[8];
    pthread_mutex_lock(&cell.mu);
    size_t n = sb_now_ns() - cell.at_ns < 1000000000ull ? cell.len : 0;
    memcpy(text, cell.text, n);
    for (int i = 0; i < cell.acks; i++) {
        memcpy(aid[i], cell.ack[i].id, sizeof(aid[i]));
        aerr[i] = cell.ack[i].err;
        an[i] = cell.ack[i].n;
    }
    acks = cell.acks;
    pthread_mutex_unlock(&cell.mu);
    if (n == 0) {
        put("\"cell\":null,");
        return;
    }
    text[n] = '\0';
    for (size_t i = 0; i < n; i++) {
        if (text[i] == '"' || text[i] == '\\' || (text[i] < ' ' && text[i] != '\n')) {
            text[i] = '?';
        }
    }
    put("\"cell\":{");
    const char *sep = "";
    for (char *l = strtok_r(text, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
        char *v = strchr(l, ' ');
        if (!v) {
            continue;
        }
        *v++ = '\0';
        v += strspn(v, " ");
        put("%s\"%s\":\"%s\"", sep, l, v);
        sep = ",";
    }
    put("%s\"ack\":[", sep);
    for (int i = 0; i < acks; i++) {
        put("%s[\"%s\",%d,%u]", i ? "," : "", aid[i], aerr[i], an[i]);
    }
    put("]},");
}

/* ---- the action diary, from a thread of its own ----
 * /dev/history is read here and nowhere else. If the diary hangs, only this
 * thread waits; the packet goes out with "history":null. Nothing in this file
 * that stops, holds or moves the arm reads it. */
#define HIST_SHOW 8
static struct {
    pthread_mutex_t mu;
    struct {
        unsigned n, boot, bad, hold;
        unsigned long long ms;
        char kind[12];
        char text[200];
    } e[HIST_SHOW];
    int      count;
    unsigned boot;
    int      state;             /* 1 saved, 2 being written, 0 not saved */
    int      pre;               /* the last start before the restart was refused: entry in prerow */
    struct { unsigned n, hold; char text[200]; } prerow;
    uint64_t at_ns;
} hist = { .mu = PTHREAD_MUTEX_INITIALIZER };

static void *hist_thread(void *arg)
{
    (void)arg;
    sb_thread_name("history-client");
    static char buf[16384];
    for (;;) {
        size_t len = 0;
        int fd = open(SB_HISTORY_PATH, O_RDONLY);
        if (fd != -1) {
            ssize_t r;
            while (len < sizeof(buf) - 1 && (r = read(fd, buf + len, sizeof(buf) - 1 - len)) > 0) {
                len += (size_t)r;
            }
            close(fd);
        }
        buf[len] = '\0';
        pthread_mutex_lock(&hist.mu);
        if (len && !strncmp(buf, "history", 7)) {
            char *save = NULL;
            int state = strstr(buf, "history  saved\n") == buf ? 1 : strstr(buf, "history  saving\n") == buf ? 2 : 0;
            unsigned boot = 0;
            int count = 0, dec_refused = 0;
            unsigned dec_boot = 0;
            struct { unsigned n, hold; char text[200]; } dec = { 0, 0, "" };
            struct { unsigned n, boot, bad, hold; unsigned long long ms; char kind[12]; char text[200]; } row[HIST_SHOW];
            for (char *l = strtok_r(buf, "\n", &save); l; l = strtok_r(NULL, "\n", &save)) {
                unsigned long long now;
                if (sscanf(l, "now %llu boot %u", &now, &boot) == 2) {
                    continue;
                }
                unsigned n, b, bad, hold;
                unsigned long long ms;
                char kind[12];
                int at = 0;
                if (sscanf(l, "%u %u %llu %u %11s %x %n", &n, &b, &ms, &bad, kind, &hold, &at) >= 6 && at > 0) {
                    if (count == HIST_SHOW) {
                        memmove(&row[0], &row[1], sizeof(row[0]) * (HIST_SHOW - 1));
                        count--;
                    }
                    if (!strcmp(kind, "refused") || !strcmp(kind, "started")) {
                        dec_refused = kind[0] == 'r';       /* the newest decision to start */
                        dec_boot = b;
                        dec.n = n; dec.hold = hold;
                        snprintf(dec.text, sizeof(dec.text), "%s", l + at);
                    }
                    row[count].n = n; row[count].boot = b; row[count].bad = bad ? 1 : 0;
                    row[count].hold = hold; row[count].ms = ms;
                    snprintf(row[count].kind, sizeof(row[0].kind), "%s", kind);
                    snprintf(row[count].text, sizeof(row[0].text), "%s", l + at);
                    count++;
                }
            }
            memcpy(hist.e, row, sizeof(hist.e));
            hist.count = count;
            hist.boot = boot;
            hist.state = state;
            hist.pre = dec_refused && dec_boot < boot;
            hist.prerow.n = dec.n; hist.prerow.hold = dec.hold;
            memcpy(hist.prerow.text, dec.text, sizeof(dec.text));
            hist.at_ns = sb_now_ns();
        } else {
            hist.count = -1;
        }
        pthread_mutex_unlock(&hist.mu);
        usleep(200000);
    }
    return NULL;
}

/* "history": the last entries, oldest first, or null when /dev/history is not there. */
static void put_history(void)
{
    pthread_mutex_lock(&hist.mu);
    int n = hist.count;
    if (n < 0 || !hist.at_ns || sb_now_ns() - hist.at_ns > 2000000000ull) {
        pthread_mutex_unlock(&hist.mu);
        put("\"history\":null,");
        return;
    }
    put("\"hsaved\":%d,", hist.state);
    if (hist.pre) {
        char text[sizeof(hist.prerow.text)];
        snprintf(text, sizeof(text), "%s", hist.prerow.text);
        for (char *p = text; *p; p++) {
            if (*p == '"' || *p == '\\' || (unsigned char)*p < ' ' || (unsigned char)*p > 126) {
                *p = '?';
            }
        }
        put("\"pre\":{\"n\":%u,\"h\":%u,\"text\":\"%s\"},", hist.prerow.n, hist.prerow.hold, text);
    } else {
        put("\"pre\":null,");
    }
    put("\"history\":[");
    for (int i = 0; i < n; i++) {
        char text[sizeof(hist.e[0].text)];
        snprintf(text, sizeof(text), "%s", hist.e[i].text);
        for (char *p = text; *p; p++) {
            if (*p == '"' || *p == '\\' || (unsigned char)*p < ' ' || (unsigned char)*p > 126) {
                *p = '?';
            }
        }
        put("%s{\"n\":%u,\"t\":%llu,\"text\":\"%s\",\"bad\":%u,\"before\":%d,\"k\":\"%s\",\"h\":%u}",
            i ? "," : "", hist.e[i].n, hist.e[i].ms, text, hist.e[i].bad,
            hist.e[i].boot < hist.boot ? 1 : 0, hist.e[i].kind, hist.e[i].hold);
    }
    pthread_mutex_unlock(&hist.mu);
    put("],");
}

static pid_t controller(void)
{
    sb_arm_state_t st;
    if (arm_request(DCMD_SB_GETSTATE, &st, sizeof(st)) == 0 && st.ctl_pid == shm->ctl_pid) {
        return st.ctl_pid;
    }
    return 0;
}

static void handle_cmd(char *line)
{
    char word[16] = "";
    long arg = 0;
    if (!strncmp(line, "in ", 3) || !strncmp(line, "out ", 4)) {
        cell_request(line);
        return;
    }
    if (!strncmp(line, "rearm ", 6)) {
        /* "rearm NUMBER": the number the screen was shown (8 hex digits) */
        for (int i = 6; i < 14; i++) {
            if (!((line[i] >= '0' && line[i] <= '9') || (line[i] >= 'a' && line[i] <= 'f'))) {
                return;
            }
        }
        if (line[14] == '\0') {
            sb_log_rt(SLOG2_INFO, "dashboard command: rearm");
            arm_request(0, line, 14);
        }
        return;
    }
    int n = sscanf(line, "%15s %ld", word, &arg);
    if (n < 1) {
        return;
    }
    /* Known commands go into the system log before they take effect, so a
     * "crash" is followed there by the safety monitor's FAULT line. Anything
     * else that arrives on the port is dropped without a trace. sb_log_rt():
     * no file write in front of an E-stop, and the log is a ring in memory,
     * so a flood of commands cannot fill a disk. */
    static const char *const known[] = {
        "ai", "unsafe", "filter", "scale", "estop", "resume", "rearm", "crash", "hang", "reset"
    };
    int is_known = 0;
    for (size_t i = 0; i < sizeof(known) / sizeof(known[0]); i++) {
        if (!strcmp(word, known[i])) {
            is_known = 1;
        }
    }
    if (!is_known) {
        return;
    }
    if (n == 2) {
        sb_log_rt(SLOG2_INFO, "dashboard command: %s %ld", word, arg);
    } else {
        sb_log_rt(SLOG2_INFO, "dashboard command: %s", word);
    }
    if (!strcmp(word, "ai") && n == 2) {
        shm->cmd_ai_threads = (int32_t)(arg < 0 ? 0 : (arg > 8 ? 8 : arg));
    } else if (!strcmp(word, "unsafe") && n == 2) {
        shm->cmd_unsafe_prio = arg ? 1 : 0;
    } else if (!strcmp(word, "filter") && n == 2) {
        shm->cmd_filter_on = arg ? 1 : 0;
    } else if (!strcmp(word, "scale") && n == 2 && arg >= 5 && arg <= 100) {
        shm->cmd_scale_pct = (int32_t)arg;
    } else if (!strcmp(word, "estop")) {
        uint32_t mask = SB_HOLD_ESTOP;
        arm_request(DCMD_SB_HOLD, &mask, sizeof(mask));
    } else if (!strcmp(word, "resume")) {
        uint32_t mask = SB_HOLD_ESTOP;
        arm_request(DCMD_SB_RELEASE, &mask, sizeof(mask));
    } else if (!strcmp(word, "rearm")) {
        arm_request(0, "rearm", 5);
    } else if (!strcmp(word, "crash")) {
        pid_t pid = controller();
        if (pid > 0) {
            kill(pid, SIGKILL);
        }
    } else if (!strcmp(word, "hang") && n == 2 && arg > 0 && arg <= 10000) {
        pid_t pid = controller();
        if (pid > 0 && hang_pid == 0 && kill(pid, SIGSTOP) == 0) {
            hang_pid = pid;
            hang_until_ns = sb_now_ns() + (uint64_t)arg * 1000000ull;
        }
    } else if (!strcmp(word, "reset")) {
        shm->cmd_reset_seq++;
    }
}

int main(int argc, char **argv)
{
    const char *host = "172.31.1.1";
    int port = 5005, lport = 5006, rate = 30;
    int opt;
    while ((opt = getopt(argc, argv, "H:P:L:r:")) != -1) {
        switch (opt) {
        case 'H': host = optarg; break;
        case 'P': port = atoi(optarg); break;
        case 'L': lport = atoi(optarg); break;
        case 'r': rate = atoi(optarg); break;
        default:
            fprintf(stderr, "usage: %s [-H host] [-P port] [-L listen_port] [-r hz]\n", argv[0]);
            return 1;
        }
    }
    if (rate < 1 || rate > 200) {
        rate = 30;
    }

    sb_log_init("telemetry");
    sb_thread_name("telemetry");

    shm = sb_shm_open();
    if (shm == NULL) {
        return 1;
    }
    sb_set_prio(SCHED_RR, SB_PRIO_TELEMETRY);

    pthread_t tid;
    if (pthread_create(&tid, NULL, cell_thread, NULL) != 0 ||
        pthread_create(&tid, NULL, hist_thread, NULL) != 0) {
        fprintf(stderr, "telemetry: no thread\n");
        return 1;
    }

    int tx = socket(AF_INET, SOCK_DGRAM, 0);
    int rx = socket(AF_INET, SOCK_DGRAM, 0);
    if (tx == -1 || rx == -1) {
        perror("socket");
        return 1;
    }
    struct sockaddr_in dst;
    memset(&dst, 0, sizeof(dst));
    dst.sin_family = AF_INET;
    dst.sin_port = htons((uint16_t)port);
    if (inet_pton(AF_INET, host, &dst.sin_addr) != 1) {
        fprintf(stderr, "telemetry: bad host %s\n", host);
        return 1;
    }
    struct sockaddr_in me;
    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    me.sin_port = htons((uint16_t)lport);
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (bind(rx, (struct sockaddr *)&me, sizeof(me)) == -1) {
        perror("bind");
        return 1;
    }
    fcntl(rx, F_SETFL, fcntl(rx, F_GETFL) | O_NONBLOCK);

    sb_log(SLOG2_INFO, "-> %s:%d at %d Hz, commands on :%d", host, port, rate, lport);

    sb_geom_t geom;
    if (sb_geom_load(&geom)) return 1;
    static sb_shm_t snap, safe_snap, tmp_snap;
    uint64_t last_win = 0;
    int first = 1;
    const uint64_t period = 1000000000ull / (uint64_t)rate;
    uint64_t next = sb_now_ns();

    for (;;) {
        next += period;
        struct timespec ts = { (time_t)(next / 1000000000ull), (long)(next % 1000000000ull) };
        clock_nanosleep(CLOCK_MONOTONIC, TIMER_ABSTIME, &ts, NULL);

        /* ---- commands ---- */
        char buf[256];
        ssize_t r;
        while ((r = recv(rx, buf, sizeof(buf) - 1, 0)) > 0) {
            buf[r] = '\0';
            if (!memchr(buf, '\0', (size_t)r)) handle_cmd(buf);
        }
        sb_arm_state_t arm = { 0 };
        int up = arm_request(DCMD_SB_GETSTATE, &arm, sizeof(arm)) == 0;
        if (hang_pid && sb_now_ns() >= hang_until_ns) {
            if (up && hang_pid == arm.ctl_pid) {
                kill(hang_pid, SIGCONT);
            }
            hang_pid = 0;
        }

        /* ---- consistent snapshot of the controller section ---- */
        for (int tries = 0; tries < 20; tries++) {
            uint32_t s1 = __atomic_load_n(&shm->ctl_seq, __ATOMIC_ACQUIRE);
            if (s1 & 1u) {
                continue;
            }
            memcpy(&tmp_snap, shm, sizeof(tmp_snap));
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&shm->ctl_seq, __ATOMIC_RELAXED) == s1) {
                snap = tmp_snap;
                break;
            }
        }

        /* ---- consistent snapshot of the safety monitor section ---- */
        for (int tries = 0; tries < 20; tries++) {
            uint32_t s1 = __atomic_load_n(&shm->safe_seq, __ATOMIC_ACQUIRE);
            if (s1 & 1u) {
                continue;
            }
            memcpy(&tmp_snap, shm, sizeof(tmp_snap));
            __atomic_thread_fence(__ATOMIC_ACQUIRE);
            if (__atomic_load_n(&shm->safe_seq, __ATOMIC_RELAXED) == s1) {
                safe_snap = tmp_snap;
                break;
            }
        }

        if (ai_shm == NULL) {
            ai_shm = sb_ai_shm_open(0);
        }

        if (up) {
            snap.q_meas = arm.meas;
            sb_fk(&geom, arm.meas.q, snap.tip_meas);
        }
        uint64_t head = snap.win_head;
        if (first || head < last_win) {
            last_win = head > 60 ? head - 60 : 0;
            first = 0;
        }
        if (head - last_win > 60) {
            last_win = head - 60;
        }

        pos = 0;
        put("{\"v\":1,\"t\":%llu,", (unsigned long long)(sb_now_ns() / 1000000ull));
        put_cell();
        put_history();
        put("\"ctl\":{\"pid\":%d,\"prio\":%d,\"precise\":%u,\"cyc\":%llu,\"miss\":%llu,",
            up ? arm.ctl_pid : 0, snap.ctl_prio, snap.ctl_timer_precise,
            (unsigned long long)snap.cycles, (unsigned long long)snap.misses);
        put("\"lat\":[%.2f,%.2f,%.2f,%.2f],\"exec\":[%.2f,%.2f],",
            snap.lat_last_us, snap.cycles ? snap.lat_min_us : 0.0f, snap.lat_max_us,
            snap.lat_mean_us, snap.exec_last_us, snap.exec_max_us);
        if (up) {
            put("\"driver\":true,\"hold\":%u,\"backend\":%u,", arm.hold, arm.backend);
            /* The last is the number a start press must carry, or "" */
            char no[9] = "";
            if (arm.start_no) {
                snprintf(no, sizeof(no), "%08x", arm.start_no);
            }
            put("\"start\":[%u,%u,%u,\"%s\"],", arm.starts, arm.refused, arm.refused_hold, no);
        } else {
            put("\"driver\":false,\"hold\":null,\"backend\":null,");
        }
        put("\"filter\":%u,\"fhz\":%.1f,\"scale\":%.2f,", snap.filter_on, snap.filter_hz, snap.scale);
        put("\"nogo\":{");
        put_vec("c", snap.nogo_center, 3);
        put(",\"r\":%.1f,\"on\":%u,\"ev\":%llu},", snap.nogo_radius, snap.nogo_active,
            (unsigned long long)snap.nogo_events);
        put_vec("q", snap.q_cmd.q, SB_NJ);
        put(",");
        put_vec("qm", snap.q_meas.q, SB_NJ);
        put(",\"grip\":%.5f,", snap.q_meas.grip);
        put_vec("tip", snap.tip_cmd, 3);
        put(",");
        put_vec("tipm", snap.tip_meas, 3);
        put(",");
        put_vec("hand", snap.hand_raw, 3);
        put("},\"hist\":[");
        for (int i = 0; i < SB_LAT_BINS; i++) {
            put(i ? ",%llu" : "%llu", (unsigned long long)snap.lat_hist[i]);
        }
        put("],\"edges\":[");
        for (int i = 0; i < SB_LAT_BINS - 1; i++) {
            put(i ? ",%.0f" : "%.0f", sb_lat_edges_us[i]);
        }
        put("],\"win\":[");
        for (uint64_t i = last_win; i < head; i++) {
            const sb_win_t *w = &snap.win[i % SB_RING];
            put("%s[%llu,%.2f,%.2f,%.2f,%.3f,%.3f,%.3f,%.3f,%.3f,%.3f,%u,%u]",
                i == last_win ? "" : ",", (unsigned long long)w->cycle,
                w->lat_max_us, w->lat_avg_us, w->exec_max_us,
                w->hand_raw[0], w->hand_raw[1], w->hand_raw[2],
                w->tip_cmd[0], w->tip_cmd[1], w->tip_cmd[2], w->misses, w->hold);
        }
        last_win = head;
        put("],\"safe\":{\"pid\":%d,\"state\":%u,\"hb\":%llu,\"gap\":[%.1f,%.1f],"
            "\"faults\":%u,\"restarts\":%u,\"det\":%.3f,\"rec\":%.1f,\"why\":\"%s\","
            "\"mw\":[%u,%u,%u,%u],\"wd\":%u},",
            safe_snap.safe_pid, safe_snap.safe_state, (unsigned long long)safe_snap.heartbeats,
            safe_snap.hb_gap_last_us, safe_snap.hb_gap_max_us, safe_snap.faults, safe_snap.restarts,
            safe_snap.last_detect_ms, safe_snap.last_recover_ms, safe_snap.last_fault,
            safe_snap.miss_win_missed, safe_snap.miss_win_limit, SB_MISS_WIN, safe_snap.miss_win_worst,
            safe_snap.window_us);
        uint32_t ai_thr = ai_shm ? __atomic_load_n(&ai_shm->ai_threads, __ATOMIC_RELAXED) : 0;
        uint64_t ai_inf = ai_shm ? __atomic_load_n(&ai_shm->ai_inferences, __ATOMIC_RELAXED) : 0;
        put("\"ai\":{\"thr\":%u,\"req\":%d,\"inf\":%llu},",
            ai_thr, shm->cmd_ai_threads, (unsigned long long)ai_inf);
        put("\"cmd\":{\"unsafe\":%d,\"hang\":%d}}", shm->cmd_unsafe_prio, hang_pid ? 1 : 0);

        if (pos < sizeof(out)) {
            sendto(tx, out, pos, 0, (struct sockaddr *)&dst, sizeof(dst));
        }
    }
}
