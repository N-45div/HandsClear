/* vision_send - plays the hand detector for surgbot-cell-test.sh: sends
 * "WORD STAMP" lines to the vision program on this machine, one after the
 * other with no pause, STAMP being this machine's own clock in ms.
 *   vision_send PORT WORD...        e.g.  vision_send 5107 hand clear */
#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (argc < 3) {
        fprintf(stderr, "usage: %s PORT WORD...\n", argv[0]);
        return 2;
    }
    struct sockaddr_in to;
    memset(&to, 0, sizeof(to));
    to.sin_family = AF_INET;
    to.sin_port = htons((uint16_t)atoi(argv[1]));
    to.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    for (int i = 2; s != -1 && i < argc; i++) {
        char line[48];
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);    /* the clock the keeper judges stamps by */
        int n = snprintf(line, sizeof(line), "%s %llu", argv[i],
                         (unsigned long long)ts.tv_sec * 1000ull + (unsigned long long)ts.tv_nsec / 1000000ull);
        if (sendto(s, line, (size_t)n, 0, (struct sockaddr *)&to, sizeof(to)) != n) {
            perror("vision_send");
            return 1;
        }
    }
    return s == -1;
}
