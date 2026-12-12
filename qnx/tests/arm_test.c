/* Target only. Test the resource manager itself and sample it for surgbot-faults.sh. */
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "surgbot.h"

static int fd;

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
    CHECK(state(&st) == EOK && st.hold == (SB_HOLD_SAFETY | SB_HOLD_REARM));
    close(other);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_SAFETY) == EOK);
    CHECK(put("rearm\n", 6) == EBUSY);
    x.cmd.cmd = st.meas;
    CHECK(devctl(fd, DCMD_SB_XCHG, &x, sizeof(x), NULL) == EOK);
    CHECK(put("rearm", 5) == EOK && put("stop\n", 5) == EOK);
    CHECK(state(&st) == EOK && st.hold == (SB_HOLD_ESTOP | SB_HOLD_REARM));
    CHECK(put("rearm", 5) == EBUSY && ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) == EOK);
    CHECK(state(&st) == EOK && st.hold == SB_HOLD_REARM && st.safety_pid == getpid());
    CHECK(put("rearm\n", 6) == EOK && put("stop", 4) == EOK);
    CHECK(ctl(DCMD_SB_RELEASE, SB_HOLD_ESTOP) == EOK && put("rearm", 5) == EOK);
    CHECK(ctl(DCMD_SB_HOLD, SB_HOLD_REARM) == EOK);
    CHECK(state(&st) == EOK && st.hold == SB_HOLD_REARM);

    /* A cell keeper that goes silent while still connected. */
    CHECK(put("rearm", 5) == EOK);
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
