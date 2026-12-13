/*
 * relay.h - the camera AI's lines on their way to the list's keeper (vision.c).
 *
 * One rule: a "hand" or "blind" that could not be delivered goes out before
 * anything newer, a "clear" above all. While one is waiting, nothing newer
 * is sent. Every veto that waits is kept, in order, so that the keeper sees how
 * long a hand was in view: SB_RELAY_WAIT of them, more than the camera sends
 * in the time the keeper believes a report (SB_CAM_FRESH_MS). When that is
 * full the oldest goes: it is too old to count anyway. The keeper judges the
 * stamps, so a veto that went out late is dropped by it if it is too old.
 *
 * Plain C, with the keeper behind three calls, so tests/relay_test.c runs anywhere.
 */
#ifndef SB_RELAY_H
#define SB_RELAY_H

#include <stddef.h>

#define SB_RELAY_WAIT 64           /* 2 s of reports at 30 a second */

typedef struct {
    int    (*open)(void *ctx);                                   /* a handle, or -1 */
    int    (*write)(void *ctx, int fd, const char *line, size_t n);   /* -1 and errno, EINVAL: refused */
    void   (*close)(void *ctx, int fd);
    void   *ctx;
    int     fd;                    /* start with -1 */
    char    wait[SB_RELAY_WAIT][64];    /* the vetoes that wait, oldest at first */
    size_t  wait_n[SB_RELAY_WAIT];
    unsigned first, waiting;
} sb_relay_t;

/* One line, in the order they came. */
void sb_relay_line(sb_relay_t *r, const char *line, size_t n);

#endif
