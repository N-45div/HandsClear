/*
 * vision.c - the only way in for the camera AI.
 *
 * The hand detector runs on another computer and sends one short line per
 * picture over UDP. This program passes the newest line to /dev/cell-camera
 * and does nothing else. Under the security policy its type can open that one
 * path and a socket: not the arm, not the list of people (qnx/image).
 *
 * Usage: vision [-L port] [-U uid:gid]
 */
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>
#include <secpol/ids.h>

#include "surgbot.h"

/* One line to the keeper. A write that fails for another reason than a
 * refusal (EINVAL: too old, not understood) is tried once more on a new
 * handle: the keeper may have restarted. 0 if it was written or refused. */
static int send_line(int *fd, const char *line, size_t n)
{
    for (int tries = 0; tries < 2; tries++) {
        if (*fd == -1 && (*fd = open(SB_CELL_CAM_PATH, O_WRONLY)) == -1) {
            return -1;
        }
        if (write(*fd, line, n) != -1 || errno == EINVAL) {
            return 0;
        }
        close(*fd);
        *fd = -1;
    }
    return -1;
}

/* The newest veto not delivered; sent again with the next report, where the
 * keeper still believes it (it judges the stamp). */
static void keep(char *held, size_t *held_n, const char *line, size_t n)
{
    memcpy(held, line, n);
    *held_n = n;
}

int main(int argc, char **argv)
{
    int port = 5007, opt;
    const char *run_as = NULL;
    while ((opt = getopt(argc, argv, "L:U:")) != -1) {
        switch (opt) {
        case 'L': port = atoi(optarg); break;
        case 'U': run_as = optarg; break;
        default:
            fprintf(stderr, "usage: %s [-L port] [-U uid:gid]\n", argv[0]);
            return 1;
        }
    }
    sb_log_init("vision");
    sb_thread_name("vision");
    sb_set_prio(SCHED_RR, SB_PRIO_TELEMETRY);

    int rx = socket(AF_INET, SOCK_DGRAM, 0);
    struct sockaddr_in me;
    memset(&me, 0, sizeof(me));
    me.sin_family = AF_INET;
    me.sin_port = htons((uint16_t)port);
    me.sin_addr.s_addr = htonl(INADDR_ANY);
    if (rx == -1 || bind(rx, (struct sockaddr *)&me, sizeof(me)) == -1) {
        perror("vision: socket");
        return 1;
    }
    if (run_as != NULL && set_ids_from_arg(run_as) != EOK) {
        fprintf(stderr, "vision: -U %s: %s\n", run_as, strerror(errno));
        return 1;
    }
    sb_log(SLOG2_INFO, "camera reports on :%d, running as uid %d", port, (int)geteuid());

    int fd = -1;
    char held[64];                      /* a veto that could not be delivered yet */
    size_t held_n = 0;
    for (;;) {
        char buf[64], newer[64];
        ssize_t n = recv(rx, buf, sizeof(buf), 0), m;
        if (n <= 0) {
            continue;
        }
        /* Open before anything is thrown away: with the list's keeper just
         * restarted the handle is stale or not there yet. */
        if (fd == -1) {
            fd = open(SB_CELL_CAM_PATH, O_WRONLY);
        }
        if (held_n && send_line(&fd, held, held_n) == 0) {
            held_n = 0;
        }
        while ((m = recv(rx, newer, sizeof(newer), MSG_DONTWAIT)) > 0) {
            /* Catch up, but never skip a "hand" or "blind" on the way to a "clear". */
            if ((buf[0] == 'h' || buf[0] == 'b') && send_line(&fd, buf, (size_t)n) != 0) {
                keep(held, &held_n, buf, (size_t)n);
            }
            memcpy(buf, newer, (size_t)m);
            n = m;
        }
        if (send_line(&fd, buf, (size_t)n) != 0 && (buf[0] == 'h' || buf[0] == 'b')) {
            keep(held, &held_n, buf, (size_t)n);
        }
    }
}
