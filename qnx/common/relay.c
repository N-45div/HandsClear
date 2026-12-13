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
    memcpy(r->held, line, n);
    r->held_n = n;
}

void sb_relay_line(sb_relay_t *r, const char *line, size_t n)
{
    if (n == 0 || n > sizeof(r->held)) {
        return;
    }
    if (r->held_n && put(r, r->held, r->held_n) == 0) {
        r->held_n = 0;
    }
    if (r->held_n) {
        if (line[0] == 'h' || (line[0] == 'b' && r->held[0] != 'h')) {
            keep(r, line, n);       /* the newer veto takes its place, but a "blind" not that of a hand; a "clear" is dropped */
        }
        return;
    }
    if (put(r, line, n) != 0 && veto(line)) {
        keep(r, line, n);
    }
}
