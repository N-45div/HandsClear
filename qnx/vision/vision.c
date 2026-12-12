/*
 * vision.c - the only way in for the camera AI.
 *
 * The hand detector runs on another computer and sends one short line per
 * picture over UDP. This program passes the newest line to /dev/cell-camera
 * and does nothing else. Under the security policy its type can open that one
 * path and a socket: not the arm, not the list of people (qnx/image).
 *
 * Usage: vision [-L port]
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

#include "surgbot.h"

int main(int argc, char **argv)
{
    int port = 5007, opt;
    while ((opt = getopt(argc, argv, "L:")) != -1) {
        if (opt != 'L') {
            fprintf(stderr, "usage: %s [-L port]\n", argv[0]);
            return 1;
        }
        port = atoi(optarg);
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
    sb_log(SLOG2_INFO, "camera reports on :%d", port);

    int fd = -1;
    for (;;) {
        char buf[64], newer[64];
        ssize_t n = recv(rx, buf, sizeof(buf), 0), m;
        if (n <= 0) {
            continue;
        }
        while ((m = recv(rx, newer, sizeof(newer), MSG_DONTWAIT)) > 0) {
            /* Catch up, but never skip a "hand" on the way to a "clear". */
            if (buf[0] == 'h' && fd != -1) {
                (void)!write(fd, buf, (size_t)n);
            }
            memcpy(buf, newer, (size_t)m);
            n = m;
        }
        if (fd == -1 && (fd = open(SB_CELL_CAM_PATH, O_WRONLY)) == -1) {
            continue;
        }
        if (write(fd, buf, (size_t)n) == -1 && errno != EINVAL) {
            close(fd);
            fd = -1;
        }
    }
}
