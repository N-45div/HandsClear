/* relay.c - see relay.h. */
#include "relay.h"

#include <errno.h>
#include <string.h>

static int veto(const char *line)
{
    return line[0] == 'h' || line[0] == 'b';
}

/* A write that fails for another reason than a refusal (EINVAL: too old, not
 * understood) is tried once more on a new handle: the keeper may have
 * restarted. 0 if it was written or refused. */
static int put(sb_relay_t *r, const char *line, size_t n)
{
    for (int tries = 0; tries < 2; tries++) {
        if (r->fd == -1 && (r->fd = r->open(r->ctx)) == -1) {
            return -1;
        }
        if (r->write(r->ctx, r->fd, line, n) != -1 || errno == EINVAL) {
            return 0;
        }
        r->close(r->ctx, r->fd);
        r->fd = -1;
    }
    return -1;
}

static void keep(sb_relay_t *r, const char *line, size_t n)
{
    if (!r->held_n) {
        memcpy(r->held, line, n);
        r->held_n = n;
    } else if (!(line[0] == 'b' && r->last_n && r->last[0] == 'h')) {
        memcpy(r->last, line, n);       /* the newest beside the first; a blind not over a hand */
        r->last_n = n;
    }
}

/* What waits, oldest first. 0 when nothing waits any more. */
static int flush(sb_relay_t *r)
{
    if (r->held_n) {
        if (put(r, r->held, r->held_n) != 0) {
            return -1;
        }
        memcpy(r->held, r->last, r->last_n);
        r->held_n = r->last_n;
        r->last_n = 0;
    }
    if (r->held_n) {
        if (put(r, r->held, r->held_n) != 0) {
            return -1;
        }
        r->held_n = 0;
    }
    return 0;
}

void sb_relay_line(sb_relay_t *r, const char *line, size_t n)
{
    if (n == 0 || n > sizeof(r->held)) {
        return;
    }
    if (flush(r) != 0) {
        if (veto(line)) {
            keep(r, line, n);       /* a "clear" waits for no one: it is dropped */
        }
        return;
    }
    if (put(r, line, n) != 0 && veto(line)) {
        keep(r, line, n);
    }
}
