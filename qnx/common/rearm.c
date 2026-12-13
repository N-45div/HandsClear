/* rearm.c - only fresh board input can clear the physical arm's holds. */
#include "rearm.h"

int sb_board_parse(const char *body, size_t len, sbp_status_t *st)
{
    if (len < 3 || len >= SBP_LINE_MAX || body[0] != 'S' || body[1] != ',') {
        return -1;
    }
    const char *end = body + len;
    const char *comma = memchr(body + 2, ',', len - 2);
    if (!comma || comma + 1 == end) {
        return -1;
    }
    const char *p = comma + 1;
    uint64_t ms = 0;
    while (p < end && *p >= '0' && *p <= '9') {
        ms = ms * 10 + (*p++ - '0');
        if (ms > UINT32_MAX) {
            return -1;
        }
    }
    if (p == comma + 1 || p == end || *p != ',') {
        return -1;
    }
    /* Use the protocol parser for the rest, substituting one digit. */
    char line[SBP_LINE_MAX];
    size_t n = (size_t)(comma + 1 - body);
    memcpy(line, body, n);
    line[n++] = '0';
    memcpy(line + n, p, (size_t)(end - p));
    if (sbp_parse_status(line, n + (size_t)(end - p), st) || st->seq > UINT16_MAX) {
        return -1;
    }
    st->ms = (uint32_t)ms;
    return 0;
}

int sb_board_frame(sb_board_t *b, const sbp_status_t *st)
{
    int reboot = b->seen && st->ms - b->ms > UINT32_MAX / 2;
    int fresh = !b->seen || st->seq != b->seq || reboot;
    uint32_t hold = 0;
    if (st->flags & (SBP_F_ESTOP | SBP_F_LATCHED)) {
        hold |= SB_HOLD_ESTOP;
    }
    if (reboot || (st->flags & (SBP_F_LINK | SBP_F_LOCAL | SBP_F_UNKNOWN | SBP_F_CLAMPED)) ||
        (b->sent_move && (st->flags & SBP_F_WAITING))) {
        hold |= SB_HOLD_LINK;
    }
    if (fresh) {
        if (!b->seen || reboot || ((st->flags & SBP_F_UNKNOWN) && !(b->flags & SBP_F_UNKNOWN)) ||
            ((hold & SB_HOLD_LINK) && !(b->hold & SB_HOLD_LINK))) {
            b->gen++;
        }
        b->seq = st->seq;
        b->ms = st->ms;
        b->flags = st->flags;
        b->seen = 1;
        b->hold = hold;
    } else {
        b->hold |= hold;
    }
    return fresh;
}

void sb_board_lost(sb_board_t *b)
{
    b->hold |= SB_HOLD_LINK;
    b->gen++;
}

void sb_answer_flush(sb_answer_t *a, uint16_t first, uint16_t second)
{
    a->want = first;
    a->second = second == first ? (uint16_t)(second + 1) : second;
    a->stage = 0;
}

uint16_t sb_answer_number(const sb_answer_t *a)
{
    return a->want;
}

int sb_answer_frame(sb_answer_t *a, uint16_t jseq)
{
    if (a->stage == 2) {
        return 1;
    }
    if (jseq != a->want) {
        return 0;
    }
    if (a->stage == 0) {
        a->stage = 1;
        a->want = a->second;
        return 0;
    }
    a->stage = 2;
    return 2;
}

void sb_rearm_reset(sb_rearm_t *r)
{
    r->neutral = r->released = r->tilted = 0;
}

int sb_rearm_frame(sb_rearm_t *r, const sbp_status_t *st, uint32_t hold, int controller)
{
    int stop = (hold & SB_HOLD_ESTOP) != 0;
    int blocked = !controller || !(hold & SB_HOLD_REARM) ||
                  (hold & ~(SB_HOLD_REARM | SB_HOLD_ESTOP)) ||
                  (st->flags & (SBP_F_ESTOP | SBP_F_LINK | SBP_F_LOCAL | SBP_F_WAITING));
    if (blocked || stop != r->estop) {
        sb_rearm_reset(r);
    }
    r->estop = stop;
    if (r->seen && st->seq == r->seq) {
        return SB_WAIT;
    }
    /* The board increments a uint16_t status counter. */
    if (r->seen && st->seq != (uint16_t)(r->seq + 1u)) {
        sb_rearm_reset(r);
    }
    r->seen = 1;
    r->seq = st->seq;
    if (blocked) {
        return SB_WAIT;
    }

    int down = (st->btn & SBP_BTN_B) != 0;
    int press = down && r->released;
    r->released = !down;
    if (stop) {
        /* Resetting an E-stop never counts towards the neutral run. */
        return press ? SB_RESET_ESTOP : SB_WAIT;
    }

    int a = abs(st->joy[0]) < 80 && abs(st->joy[1]) < 80;
    int b = abs(st->joy[2]) < 80 && abs(st->joy[3]) < 80;
    int tilt = a && abs(st->joy[2]) <= 300 && abs(st->joy[3]) <= 300;
    int ready = r->neutral >= SB_REARM_NEUTRAL;
    if (press && ready && tilt) {
        sb_rearm_reset(r);
        return SB_REARM;
    }
    if (a && b) {
        r->tilted = 0;
        if (!ready) {
            r->neutral++;
        }
    } else if (!(ready && tilt && ++r->tilted <= SB_REARM_TILT)) {
        /* Pressing stick B tilts it before the button closes, so once both
         * sticks have been centred a small, short tilt of B is allowed. */
        sb_rearm_reset(r);
    }
    return SB_WAIT;
}
