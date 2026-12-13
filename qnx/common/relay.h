/*
 * relay.h - the camera AI's lines on their way to the list's keeper (vision.c).
 *
 * One rule: a "hand" or "blind" that could not be delivered goes out before
 * anything newer, a "clear" above all. While one is waiting, nothing newer
 * is sent. The vetoes that wait are kept in order, so that the keeper sees how
 * long a hand was in view: of each word at most two per SB_RELAY_STEP_MS of the
 * camera's stamps, and always the newest, SB_RELAY_WAIT in all. Stamps that
 * run backwards are not thinned and can fill the queue: only a camera AI that
 * lies sends them, and one that lies can as well say "clear" all the time. That covers more than
 * the time the keeper believes a report (SB_CAM_FRESH_MS), however fast the
 * camera sends, so when it is full the oldest goes: it is too old to count. The keeper judges the
 * stamps, so a veto that went out late is dropped by it if it is too old.
 *
 * Plain C, with the keeper behind three calls, so tests/relay_test.c runs anywhere.
 */
#ifndef SB_RELAY_H
#define SB_RELAY_H

#include <stddef.h>

#include "roster.h"

#define SB_RELAY_WAIT    192       /* two words, each at most two per 20 ms: 0.96 s, more than SB_CAM_FRESH_MS */
#define SB_RELAY_STEP_MS SB_CAM_RELAY_STEP   /* the keeper allows this much more on a hand's length */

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
