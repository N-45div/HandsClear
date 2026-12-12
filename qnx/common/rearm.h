/* rearm.h - board health and the deliberate button gesture. Plain C. */
#ifndef SB_REARM_H
#define SB_REARM_H

#include "surgbot.h"
#include "sbproto.h"

/* sbp_ints accepts only nine digits. The uptime field can need ten. */
int sb_board_parse(const char *body, size_t len, sbp_status_t *st);

typedef struct {
    uint32_t seq, ms, hold;
    int seen, sent_move;
} sb_board_t;

/* Inspect every S line, including ones between controller exchanges.
 * Returns 1 for a new frame. Repeats cannot refresh the link. */
int sb_board_frame(sb_board_t *b, const sbp_status_t *st);

typedef struct {
    uint32_t seq;
    int seen, neutral, released, tilted, estop;
} sb_rearm_t;

#define SB_REARM_NEUTRAL 30   /* consecutive frames with both sticks centred */
#define SB_REARM_TILT    50   /* frames B may be tilted before its button closes */

enum { SB_WAIT, SB_RESET_ESTOP, SB_REARM };

/* Reset on new faults and ownership changes, even between S lines. */
void sb_rearm_reset(sb_rearm_t *r);
int sb_rearm_frame(sb_rearm_t *r, const sbp_status_t *st, uint32_t hold, int controller);

#endif
