/* rearm.h - board health and the deliberate button gesture. Plain C. */
#ifndef SB_REARM_H
#define SB_REARM_H

#include "surgbot.h"
#include "sbproto.h"

/* sbp_ints accepts only nine digits. The uptime field can need ten. */
int sb_board_parse(const char *body, size_t len, sbp_status_t *st);

typedef struct {
    uint32_t seq, ms, hold, flags;
    uint32_t gen;        /* new whenever the pose the controller knew may be gone: the first frame,
                            a reboot, a link fault, an unknown pose, a gap in the frames */
    int seen, sent_move;
} sb_board_t;

/* Inspect every S line, including ones between controller exchanges.
 * Returns 1 for a new frame. Repeats cannot refresh the link. */
int sb_board_frame(sb_board_t *b, const sbp_status_t *st);

/* No frame for too long, or the link failed. */
void sb_board_lost(sb_board_t *b);

/* Which status frames are fresh, after the last change of the holds. The board keeps the number
 * of the last command it took, so a line of old frames can carry any number. Numbers that count
 * up from one start can meet such a line. So the driver sends a random number in H and repeats
 * that same one until the board answers exactly it, then a second, independent random one in the
 * same way. Only frames after the exact answer to the second count. After that the numbers count
 * up as before. */
typedef struct {
    uint16_t want, second;
    int stage;               /* 0: waiting for the first number, 1: for the second, 2: done */
} sb_answer_t;

void sb_answer_flush(sb_answer_t *a, uint16_t first, uint16_t second);
/* The number that H must carry now (the one in this stage). */
uint16_t sb_answer_number(const sb_answer_t *a);
/* 0: does not count. 1: counts. 2: counts, and it is the exact answer to the second number. */
int sb_answer_frame(sb_answer_t *a, uint16_t jseq);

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
