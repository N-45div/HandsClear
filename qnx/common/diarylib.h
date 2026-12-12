/*
 * diarylib.h - the action diary: what the arm did, and what stopped it.
 *
 * Memory explains, it never permits. Nothing that decides about movement reads
 * any of this: not the driver, not the keeper, not the controller. The driver
 * and the keeper only write events into a ring in their own memory. The diary
 * program copies them out, writes them down and shows them.
 *
 * Plain C with no QNX calls, so tests/diary_test.c runs anywhere.
 *
 * Three parts:
 *   1. the event: a fixed-size record, and a ring of the last 64 of them
 *   2. the file: the last 50 entries as text, with a checksum
 *   3. the words: what an event says, using only what is known
 */
#ifndef SB_DIARY_H
#define SB_DIARY_H

#include <stddef.h>
#include <stdint.h>

#define SB_EV_RING      64      /* events kept by each source */
#define SB_EV_PER_CALL  16      /* events one read gives */
#define SB_EV_NAME      16

/* Where an event was made. Numbers are part of the wire format. */
enum {
    SB_EV_NONE = 0,
    /* the arm driver */
    SB_EV_DRV_START = 1,        /* arg: backend */
    SB_EV_START_OK,             /* the start press was accepted. arg: count */
    SB_EV_START_REFUSED,        /* hold: what held the arm. arg: 1 = a controller is connected */
    SB_EV_HOLD_ADDED,           /* hold: the new bits. arg: 1 = a controller was connected, q and
                                   grip are its last command, taken before the freeze */
    SB_EV_HOLDS_GONE,           /* every hold is gone but the start button */
    SB_EV_CTL_LOST,             /* the controller's connection closed */
    SB_EV_SAFETY_LOST,          /* the safety monitor's connection closed */
    SB_EV_KEEPER_LOST,          /* the cell keeper's connection closed */
    /* the cell keeper */
    SB_EV_CELL_START = 32,      /* arg: people on the saved list. hold: 1 = the record was valid */
    SB_EV_LISTED,               /* name: on the list after the start */
    SB_EV_SIGNED_IN,            /* name. After the record was written. */
    SB_EV_SIGNED_OUT,           /* name. After the record was written. */
    SB_EV_OVERRIDE,             /* name: taken off by a supervisor */
    SB_EV_SAVE_FAILED,          /* name. arg: 1 in, 2 out, 3 other */
    SB_EV_SAVE_OK,              /* the record was written again */
    SB_EV_MADE_UNKNOWN,         /* a hand, nobody signed in: "unknown" is on the list */
    SB_EV_CAM_VETO,             /* arg: 0 silent, 2 hand, 3 blind */
    SB_EV_CAM_CLEAR,
    /* the diary's own */
    SB_EV_DIARY_START = 64,
    SB_EV_GAP,                  /* arg: 1 events lost, 2 a source restarted */
    SB_EV_FILE_BAD,             /* the saved history was damaged */
    SB_EV_LAST
};

typedef struct {
    uint32_t seq;               /* 1, 2, 3 ... for this instance of the source */
    uint32_t kind;              /* SB_EV_* */
    uint32_t hold;
    uint32_t arg;
    uint64_t ms;                /* the source's monotonic clock */
    char     name[SB_EV_NAME];
    float    q[3];              /* joints, radians: the command before a freeze */
    float    grip;
} sb_event_t;

typedef struct {
    uint32_t instance;          /* random, new at every start of the source. 0 = none yet */
    uint32_t next;              /* the sequence number the next event gets */
    sb_event_t ev[SB_EV_RING];
} sb_ering_t;

/* The read-only question and its answer. The question names the instance and
 * the last sequence number the reader has. The answer is every event after it. */
typedef struct {
    uint32_t instance;
    uint32_t last_seq;
} sb_events_req_t;

typedef struct {
    uint32_t   instance;        /* of the source now */
    uint32_t   lost;            /* events the ring no longer had */
    uint32_t   n;               /* events in ev[] */
    uint32_t   more;            /* events still waiting after these */
    sb_event_t ev[SB_EV_PER_CALL];
} sb_events_rep_t;

typedef union {
    sb_events_req_t req;
    sb_events_rep_t rep;
} sb_events_xchg_t;

void sb_ering_init(sb_ering_t *r, uint32_t instance);
/* A fixed-size copy: no calls, no waiting. Sets e->seq. */
void sb_ering_add(sb_ering_t *r, const sb_event_t *e);
/* Only copies out. If the reader's instance is not ours, it gets everything we
 * have and says nothing is lost: the reader sees the new instance and knows. */
void sb_ering_read(const sb_ering_t *r, const sb_events_req_t *req, sb_events_rep_t *rep);

/* ---- the file ---- */

#define SB_HIST_MAX     50
#define SB_HIST_TEXT    200
#define SB_MIRROR_MAX   8

#define SB_HF_BAD       1u      /* bad news: shown in red */

typedef struct {
    uint32_t n;                 /* the entry number, counted on over reboots */
    uint32_t boot;              /* which start of the machine */
    uint64_t ms;                /* the source's clock, in that boot */
    uint32_t kind;
    uint32_t hold;
    uint32_t flags;
    uint32_t pad;
    char     text[SB_HIST_TEXT];
} sb_hist_entry_t;

/* This is also the file format. Two files in turn each hold the whole of it. */
typedef struct {
    uint32_t magic, version;
    uint32_t gen;               /* grows by one with every write; the higher valid one wins */
    uint32_t count;             /* entries in e[], oldest first */
    uint32_t next_n;            /* the number the next entry gets */
    uint32_t boot;              /* the boot of the last start of the diary */
    uint32_t mirror_n;
    uint32_t pad;
    uint32_t src_instance[2];   /* where the driver's and the keeper's rings stood */
    uint32_t src_seq[2];
    char     mirror[SB_MIRROR_MAX][SB_EV_NAME];   /* who the keeper last said is on the list */
    sb_hist_entry_t e[SB_HIST_MAX];
    uint32_t crc, pad2;
} sb_hist_file_t;

uint32_t sb_crc32(const void *data, size_t len);
void sb_hist_init(sb_hist_file_t *h);
void sb_hist_seal(sb_hist_file_t *h);
/* Take what was read from one file. Returns 0, or -1 and h is left as it was. */
int  sb_hist_check(sb_hist_file_t *h, const void *buf, size_t len);
/* Of two files read from storage: which one counts? 0 or 1, or -1 for neither.
 * ok0, ok1: sb_hist_check said 0. */
int  sb_hist_pick(const sb_hist_file_t *a, int ok0, const sb_hist_file_t *b, int ok1);
/* The file the next write goes to: the one that is not the newest good one. */
int  sb_hist_slot(int newest);
/* Add one entry. The oldest drops out after SB_HIST_MAX. Returns its number. */
uint32_t sb_hist_add(sb_hist_file_t *h, uint32_t boot, uint64_t ms, uint32_t kind, uint32_t hold,
                     uint32_t flags, const char *text);

/* What /dev/history says: the state, then the last SB_HIST_MAX entries, oldest
 * first, one line each:  N BOOT MS BAD KIND HOLD TEXT   (hold in hex)
 * state: 1 = all of it is on the disk, 2 = being written, 0 = it could not be
 * written and is tried again. */
size_t sb_hist_text(const sb_hist_file_t *h, uint64_t now_ms, int state, char *out, size_t cap);

/* A reply from the source `src` (0 the driver, 1 the keeper) arrived. Moves the
 * saved position on, and puts what is to be written down into out[], oldest
 * first: a gap entry first if events were lost, or if the source restarted
 * while we were watching (contacted: this run had a reply from it before).
 * Returns how many. A source that restarted before the diary looked is not a
 * gap: it says so itself, in its first event. */
size_t sb_hist_accept(sb_hist_file_t *h, int src, const sb_events_rep_t *rep, int contacted,
                      uint64_t now_ms, sb_event_t *out, size_t cap);
/* Write one event down: the words, with the people who were on the list at that
 * moment. Returns the entry number. */
uint32_t sb_hist_event(sb_hist_file_t *h, uint32_t boot, const sb_event_t *e);

/* ---- the words ---- */

/* Who the keeper says is on the list, to say who was inside when something
 * happened. Only for the words: nothing decides anything with it. */
void sb_mirror_apply(sb_hist_file_t *h, const sb_event_t *e);
void sb_mirror_names(const sb_hist_file_t *h, char *out, size_t cap);   /* "Maya, Tom" or "" */

/* The sentence for an event, from what the event knows. Names: who was on the
 * list at that moment (from the keeper's events), or "". Returns the flags. */
uint32_t sb_event_text(const sb_event_t *e, const char *names, char *out, size_t cap);
const char *sb_kind_name(uint32_t kind);

#endif /* SB_DIARY_H */
