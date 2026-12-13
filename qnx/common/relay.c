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

static unsigned long long stamp(const char *line, size_t n)
{
    unsigned long long t = 0;
    size_t i = 0;
    while (i < n && line[i] != ' ') i++;
    for (i++; i < n && line[i] >= '0' && line[i] <= '9'; i++) t = t * 10 + (unsigned long long)(line[i] - '0');
    return t;
}

static void keep(sb_relay_t *r, const char *line, size_t n)
{
    for (unsigned i = r->waiting; i-- > 0;) {
        unsigned k = (r->first + i) % SB_RELAY_WAIT;
        if (r->wait[k][0] != line[0]) {
            continue;
        }
        /* The newest waiting one with the same word: one this soon after it adds nothing the keeper needs. */
        unsigned long long t = stamp(line, n), last = stamp(r->wait[k], r->wait_n[k]);
        if (t >= last && t - last < SB_RELAY_STEP_MS) {
            return;
        }
        break;
    }
    if (r->waiting == SB_RELAY_WAIT) {
        r->first = (r->first + 1) % SB_RELAY_WAIT;      /* the oldest goes */
        r->waiting--;
    }
    unsigned k = (r->first + r->waiting++) % SB_RELAY_WAIT;
    memcpy(r->wait[k], line, n);
    r->wait_n[k] = n;
}

/* What waits, oldest first. 0 when nothing waits any more. */
static int flush(sb_relay_t *r)
{
    while (r->waiting) {
        if (put(r, r->wait[r->first], r->wait_n[r->first]) != 0) {
            return -1;
        }
        r->first = (r->first + 1) % SB_RELAY_WAIT;
        r->waiting--;
    }
    return 0;
}

void sb_relay_line(sb_relay_t *r, const char *line, size_t n)
{
    if (n == 0 || n > sizeof(r->wait[0])) {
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
