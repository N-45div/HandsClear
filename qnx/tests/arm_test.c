/* Target only. Test the resource manager itself and sample it for surgbot-faults.sh. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "surgbot.h"

static int fd, kfd = -1;

/* The monitor and the cell keeper each have to be heard every quarter of a second. */
static void ping(void)
{
    uint32_t none = 0, mask;
    devctl(fd, DCMD_SB_ALIVE, &mask, sizeof(mask), NULL);
    if (kfd >= 0) {
        devctl(kfd, DCMD_SB_CELL, &none, sizeof(none), NULL);
    }
}

static int ctl(int cmd, uint32_t bits)
{
    return devctl(fd, cmd, &bits, sizeof(bits), NULL);
}

static int state(sb_arm_state_t *st)
{
    return devctl(fd, DCMD_SB_GETSTATE, st, sizeof(*st), NULL);
}

static int put(const char *s, size_t n)
{
    ssize_t rc = write(fd, s, n);
    return rc < 0 ? errno : (size_t)rc == n ? EOK : EIO;
}

/* The press that fits the arm now: "rearm NUMBER", or a bare "rearm" when it is not ready. */
static size_t press_line(char *out, size_t cap)
{
    sb_arm_state_t st;
    if (state(&st) != EOK) {
        return (size_t)snprintf(out, cap, "rearm");
    }
    return (size_t)(st.start_no ? snprintf(out, cap, "rearm %08x", st.start_no)
                                : snprintf(out, cap, "rearm"));
}

/* The controller may not press start itself, so the rules test (which is the
 * controller) lets another process write this line. Returns its errno. */
static int press_by_other(const char *line)
{
    char now[24];
    if (line == NULL) {
        press_line(now, sizeof(now));
        line = now;
    }
    pid_t child = fork();
    if (child == 0) {
        int f = open(SB_ARM_PATH, O_RDWR);
        ssize_t rc = f < 0 ? -1 : write(f, line, strlen(line));
        _exit(rc < 0 ? errno : rc == (ssize_t)strlen(line) ? EOK : EIO);
    }
    int status = 0;
    return child > 0 && waitpid(child, &status, 0) == child && WIFEXITED(status)
           ? WEXITSTATUS(status) : EIO;
}

#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "FAIL  %s\n", #expr); return 1; } } while (0)

int main(int argc, char **argv)
{
    sb_arm_state_t st;
    CHECK(argc >= 2);
    fd = open(SB_ARM_PATH, O_RDWR);
    CHECK(fd != -1 && state(&st) == EOK);

    if (!strcmp(argv[1], "serial")) {
        CHECK(st.backend == SB_BACKEND_SERIAL && (st.hold & SB_HOLD_REARM));
        CHECK(put("rearm\n", 6) == EPERM);
        CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) == EPERM);
        CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP | SB_HOLD_SAFETY) == EPERM);
        CHECK(state(&st) == EOK && (st.hold & SB_HOLD_REARM));
        puts("serial refusals passed");
        return 0;
    }

    /* "press": what the start button does. Used by the shell tests. */
    if (!strcmp(argv[1], "press")) {
        char line[24];
        size_t n = press_line(line, sizeof(line));
        return put(line, n) != EOK;
    }
    /* "number": the number a start press needs now, or nothing */
    if (!strcmp(argv[1], "number")) {
        if (st.start_no) {
            printf("%08x\n", st.start_no);
        }
        return 0;
    }

    /* "cam WORD MS": report like the camera AI, 20 times a second. */
    if (!strcmp(argv[1], "cam") && argc == 4) {
        int cam = open(SB_CELL_CAM_PATH, O_WRONLY);
        CHECK(cam >= 0);
        for (int ms = atoi(argv[3]); ms > 0; ms -= 50) {
            char line[48];
            int n = snprintf(line, sizeof(line), "%s %llu", argv[2],
                             (unsigned long long)(sb_now_ns() / 1000000ull));
            CHECK(write(cam, line, (size_t)n) == n);
            usleep(50000);
        }
        return 0;
    }
    /* "refused BITS": was the last refused start refused for this reason? */
    if (!strcmp(argv[1], "refused") && argc == 3) {
        return !(st.refused && (st.refused_hold & (uint32_t)atoi(argv[2])));
    }

    CHECK(st.backend == SB_BACKEND_SIM);
    if (!strcmp(argv[1], "sample")) {
        printf("%u %d %d", st.hold, st.ctl_pid, st.safety_pid);
        for (int i = 0; i < SB_NJ; i++) printf(" %.7f", st.meas.q[i] * 180.0 / M_PI);
        printf(" %.9g\n", st.meas.grip);
        return 0;
    }
    if (!strcmp(argv[1], "resume")) return ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) != EOK;
    if (!strcmp(argv[1], "blocked")) {
        CHECK(ctl(DCMD_SB_HOLD, SB_HOLD_SAFETY) == EOK);
        CHECK(put("rearm", 5) == EBUSY);
        return 0;
    }

    /* Run against a freshly started sim driver without the monitor. */
    CHECK(!strcmp(argv[1], "rules") && !st.ctl_pid && !st.safety_pid);
    uint32_t boot = SB_HOLD_SAFETY | SB_HOLD_REARM | SB_HOLD_CELL;
    CHECK(st.hold == boot);
    sb_arm_xchg_t x = { 0 };
    x.cmd.cmd = st.meas;
    x.cmd.cmd.grip = NAN;
    CHECK(devctl(fd, DCMD_SB_XCHG, &x, sizeof(x), NULL) == EINVAL);
    CHECK(state(&st) == EOK && !st.ctl_pid);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_SAFETY | SB_HOLD_REARM) == EPERM);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_SAFETY | SB_HOLD_LINK) == EPERM);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_SAFETY | 0x100) == EINVAL);
    CHECK(ctl(DCMD_SB_HOLD, SB_HOLD_ESTOP | 0x100) == EINVAL);
    CHECK(ctl(DCMD_SB_HOLD, SB_HOLD_ESTOP | SB_HOLD_LINK) == EPERM);
    CHECK(put("stop\0", 5) == EINVAL && put("stop\n\n", 6) == EINVAL);
    CHECK(put("rearmx", 6) == EINVAL && put("rearm\nx", 7) == EINVAL);
    CHECK(put("sto", 3) == EINVAL && put("STOP", 4) == EINVAL);
    CHECK(state(&st) == EOK && st.hold == boot && !st.safety_pid);
    int rd = open(SB_ARM_PATH, O_RDONLY);
    CHECK(rd >= 0 && devctl(rd, DCMD_SB_HOLD, &boot, sizeof(boot), NULL) == EBADF);
    CHECK(devctl(rd, DCMD_SB_ALIVE, &boot, sizeof(boot), NULL) == EBADF);
    close(rd);

    uint32_t mask = 0;
    CHECK(devctl(fd, DCMD_SB_ALIVE, &mask, sizeof(mask), NULL) == EOK && mask == boot);
    /* A second connection can be neither the monitor nor the cell keeper. */
    int other = open(SB_ARM_PATH, O_RDWR);
    uint32_t none = 0, all = SB_HOLD_CELL, safety = SB_HOLD_SAFETY, stop = SB_HOLD_ESTOP;
    CHECK(other >= 0 && devctl(other, DCMD_SB_ALIVE, &mask, sizeof(mask), NULL) == EBUSY);
    CHECK(devctl(other, DCMD_SB_RELEASE, &safety, sizeof(safety), NULL) == EPERM);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_CELL) == EINVAL);

    /* Only the keeper's own path speaks for the cell, and it does only that. */
    int keeper = open(SB_ARM_CELL_PATH, O_WRONLY), second = open(SB_ARM_CELL_PATH, O_WRONLY);
    CHECK(keeper >= 0 && second >= 0);
    CHECK(devctl(fd, DCMD_SB_CELL, &none, sizeof(none), NULL) == EPERM);
    CHECK(devctl(keeper, DCMD_SB_HOLD, &stop, sizeof(stop), NULL) == EPERM);
    CHECK(devctl(keeper, DCMD_SB_RELEASE, &safety, sizeof(safety), NULL) == EPERM);
    CHECK(devctl(keeper, DCMD_SB_ALIVE, &mask, sizeof(mask), NULL) == EPERM);
    CHECK(devctl(keeper, DCMD_SB_XCHG, &x, sizeof(x), NULL) == EPERM);
    CHECK(write(keeper, "rearm", 5) == -1);
    CHECK(devctl(keeper, DCMD_SB_CELL, &stop, sizeof(stop), NULL) == EINVAL);
    CHECK(devctl(keeper, DCMD_SB_CELL, &all, sizeof(all), NULL) == EOK);
    CHECK(devctl(second, DCMD_SB_CELL, &none, sizeof(none), NULL) == EBUSY);
    CHECK(state(&st) == EOK && st.hold == boot);
    CHECK(devctl(keeper, DCMD_SB_CELL, &none, sizeof(none), NULL) == EOK);
    kfd = keeper;
    CHECK(state(&st) == EOK && st.hold == (SB_HOLD_SAFETY | SB_HOLD_REARM));
    close(other);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_SAFETY) == EOK);
    CHECK(put("rearm\n", 6) == EBUSY);
    CHECK(state(&st) == EOK);
    uint32_t before_ctl = st.start_no;
    x.cmd.cmd = st.meas;
    CHECK(devctl(fd, DCMD_SB_XCHG, &x, sizeof(x), NULL) == EOK);
    /* A controller that connects is a new state of the arm: the number shown before is no good. */
    CHECK(state(&st) == EOK && st.start_no != 0 && st.start_no != before_ctl);
    /* The job that moves the arm cannot start it. */
    ping();
    CHECK(put("rearm", 5) == EPERM);
    CHECK(state(&st) == EOK && st.start_no != 0);
    char own[24];
    snprintf(own, sizeof(own), "rearm %08x", st.start_no);
    CHECK(put(own, strlen(own)) == EPERM && state(&st) == EOK && st.hold == SB_HOLD_REARM);
    /* Nor does a bare press, a wrong number or a malformed one. */
    ping();
    uint32_t refused = st.refused;
    CHECK(press_by_other("rearm") == EBUSY && press_by_other("rearm 00000000") == EBUSY);
    CHECK(press_by_other("rearm 0123456g") == EINVAL && press_by_other("rearm 0123456") == EINVAL);
    CHECK(press_by_other("rearm 0A1B2C3D") == EINVAL && press_by_other("rearm  1234567") == EINVAL);
    CHECK(state(&st) == EOK && st.hold == SB_HOLD_REARM && st.refused == refused + 2);
    /* A number is for one state of the holds: an old one is refused later. */
    ping();
    uint32_t old = st.start_no;
    CHECK(put("stop", 4) == EOK && ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) == EOK);
    CHECK(state(&st) == EOK && st.hold == SB_HOLD_REARM && st.start_no != 0 && st.start_no != old);
    snprintf(own, sizeof(own), "rearm %08x", old);
    CHECK(press_by_other(own) == EBUSY && state(&st) == EOK && st.hold == SB_HOLD_REARM);
    ping();
    CHECK(put("stop", 4) == EOK && state(&st) == EOK && st.start_no == 0);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) == EOK && state(&st) == EOK && st.start_no != 0);
    CHECK(press_by_other(NULL) == EOK && state(&st) == EOK && st.hold == 0 && st.start_no == 0);
    /* The same press again does nothing, and a repeated stop makes a new number. */
    CHECK(press_by_other(own) == EBUSY && state(&st) == EOK && st.hold == 0);
    CHECK(put("stop\n", 5) == EOK);
    CHECK(state(&st) == EOK && st.hold == (SB_HOLD_ESTOP | SB_HOLD_REARM));
    CHECK(press_by_other(NULL) == EBUSY && ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) == EOK);
    CHECK(state(&st) == EOK && st.hold == SB_HOLD_REARM && st.safety_pid == getpid());
    CHECK(press_by_other(NULL) == EOK && put("stop", 4) == EOK);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) == EOK && press_by_other(NULL) == EOK);
    CHECK(ctl(DCMD_SB_HOLD, SB_HOLD_REARM) == EOK);
    CHECK(state(&st) == EOK && st.hold == SB_HOLD_REARM);

    /* A cell keeper that goes silent while still connected. */
    CHECK(press_by_other(NULL) == EOK);
    for (int i = 0; i < 8; i++) {
        usleep(50000);
        CHECK(devctl(fd, DCMD_SB_ALIVE, &mask, sizeof(mask), NULL) == EOK);
    }
    CHECK(mask == (SB_HOLD_CELL | SB_HOLD_REARM));

    volatile uint32_t seq = UINT32_MAX;
    sb_seq_write_begin(&seq);
    CHECK(seq == 1);
    sb_seq_write_end(&seq);
    sb_seq_write_begin(&seq);
    CHECK(seq == 3);
    puts("driver rules and sequence recovery passed");
    return 0;
}
