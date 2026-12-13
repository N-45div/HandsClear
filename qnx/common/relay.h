/*
 * relay.h - the camera AI's lines on their way to the list's keeper (vision.c).
 *
 * One rule: a "hand" or "blind" that could not be delivered goes out before
 * anything newer, a "clear" above all. While one is waiting, nothing newer
 * is sent. The first veto that waits is kept, and the newest beside it (a
 * "blind" does not push out a waiting "hand"), so that the keeper sees how
 * long a hand was in view. The keeper judges the stamps, so a veto that went
 * out late is dropped by it if it is too old.
 *
 * Plain C, with the keeper behind three calls, so tests/relay_test.c runs anywhere.
 */
#ifndef SB_RELAY_H
#define SB_RELAY_H

#include <stddef.h>

typedef struct {
    int    (*open)(void *ctx);                                   /* a handle, or -1 */
    int    (*write)(void *ctx, int fd, const char *line, size_t n);   /* -1 and errno, EINVAL: refused */
    void   (*close)(void *ctx, int fd);
    void   *ctx;
    int     fd;                    /* start with -1 */
    char    held[64];              /* the first veto that waits */
    size_t  held_n;
    char    last[64];              /* the newest one that waits after it */
    size_t  last_n;
} sb_relay_t;

/* One line, in the order they came. */
void sb_relay_line(sb_relay_t *r, const char *line, size_t n);

#endif
