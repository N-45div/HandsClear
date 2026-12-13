/*
 * roster.h - who is inside the robot cell, and what the camera last said.
 *
 * Two rules decide everything here:
 *   - not knowing counts as occupied: a missing, damaged or unreadable record
 *     puts "unknown" on the list, it never gives an empty one
 *   - people leave by their own code. The camera can put "unknown" on the
 *     list, nothing the camera says can take anybody off it
 *
 * Plain C with no QNX calls, so tests/roster_test.c runs anywhere.
 */
#ifndef SB_ROSTER_H
#define SB_ROSTER_H

#include <stddef.h>
#include <stdint.h>

#define SB_ROSTER_MAX   8
#define SB_NAME_MAX     16              /* including the terminating 0 */
#define SB_CODE_MAX     9               /* 4 to 8 digits */
#define SB_VISIT_MAX    9               /* 8 hex digits and the 0 */
#define SB_UNKNOWN      "unknown"       /* somebody, we do not know who */

typedef struct {
    char name[SB_NAME_MAX];
    char code[SB_CODE_MAX];             /* empty for SB_UNKNOWN */
    char visit[SB_VISIT_MAX];           /* who signed in: the sign-in's own id, or empty */
} sb_person_t;

/* This is also the file format. */
typedef struct {
    uint32_t    magic, version;
    uint32_t    seq;                    /* changes made so far */
    uint32_t    n;
    sb_person_t who[SB_ROSTER_MAX];
    uint32_t    crc;
} sb_roster_t;

/* Results. Anything but SB_R_OK left the list as it was. */
enum { SB_R_OK = 0, SB_R_FORMAT, SB_R_FULL, SB_R_ALREADY, SB_R_NOT_IN, SB_R_CODE };
const char *sb_roster_error(int rc);

/* The state to start from when there is no record to trust. */
void sb_roster_init_unknown(sb_roster_t *r);
/* Take a record read from storage. Returns 0, or -1 and unknown. Records
 * from before visits (no id) load too, with empty ids. */
int  sb_roster_load(sb_roster_t *r, const void *buf, size_t len);
/* The record is kept twice. Both loaded (ok flags), the result is: either if
 * both say the same, and the union of the two lists if they differ (a person
 * too many is safe, one too few is not). With only one valid, its names and
 * "unknown": the other may have held more. Neither valid: unknown. Returns 0
 * for two that agree, 1 for a union, 2 for one copy and unknown, -1 for
 * unknown. */
int  sb_roster_merge(sb_roster_t *out, const sb_roster_t *a, int a_ok, const sb_roster_t *b, int b_ok);
/* Put SB_UNKNOWN on the list if it is not there (just it, if the list is full). */
void sb_roster_add_unknown(sb_roster_t *r);
/* 1 if both lists name the same people with the same codes and visits. */
int  sb_roster_same(const sb_roster_t *a, const sb_roster_t *b);
/* Is the text 8 lower-case hex digits (a visit id)? */
int  sb_visit_ok(const char *s);
/* Fill in the checksum before writing the record out. */
void sb_roster_seal(sb_roster_t *r);

/* A list never takes the last place unless SB_UNKNOWN is on it: SB_R_FULL. */
int  sb_roster_enter(sb_roster_t *r, const char *name, const char *code);
int  sb_roster_leave(sb_roster_t *r, const char *name, const char *code);
/* The same with the visit: signing in keeps the id with the person; signing
 * out with an id works only for that visit (SB_R_NOT_IN for another one,
 * though the name is on the list), and with an empty one by name and code. */
int  sb_roster_enter_v(sb_roster_t *r, const char *name, const char *code, const char *visit);
int  sb_roster_leave_v(sb_roster_t *r, const char *name, const char *code, const char *visit);
/* A supervisor who has looked removes somebody without their code. This is the
 * only way SB_UNKNOWN ever leaves. The caller checks who asks. */
int  sb_roster_override(sb_roster_t *r, const char *name);
/* The camera saw a hand and nobody is signed in. Returns 1 if that added
 * SB_UNKNOWN, 0 if somebody was on the list already. */
int  sb_roster_seen(sb_roster_t *r);

/* ---- camera reports ---- */
enum { SB_CAM_SILENT = 0, SB_CAM_CLEAR, SB_CAM_HAND, SB_CAM_BLIND };

#define SB_CAM_FRESH_MS  800   /* older than this is silence: room for a busy laptop */
#define SB_CAM_HAND_MS   300   /* a hand seen over this long is a person */
#define SB_CAM_VETO_MS   400   /* no "clear" is believed this soon after a veto */
#define SB_CAM_GONE_MS   500   /* ... unless it was out of view for this long between */
#define SB_CAM_HAND_STEP 25    /* a hand stamp this close to a kept one is not kept */
#define SB_CAM_RELAY_STEP 20   /* vision's queue may thin this much off the start of a hand (common/relay.h) */
/* Enough kept stamps to cover SB_CAM_HAND_MS + SB_CAM_GONE_MS, at any rate. */
#define SB_CAM_RING      ((SB_CAM_HAND_MS + SB_CAM_GONE_MS) / SB_CAM_HAND_STEP + 1)

/* Every report carries the target's own clock as the detector last received
 * it BEFORE taking the picture. So the age of a picture is measured with one
 * clock, and an old, repeated or replayed report is simply stale. */
typedef struct {
    uint64_t clear_ms;         /* stamp of the newest "clear" */
    uint64_t veto_ms;          /* stamp of the newest "hand" or "blind" */
    uint64_t veto_at_ms;       /* when the newest ARRIVED, of any stamp */
    int      veto;             /* the word of the newest stamp (a hand wins a tie) */
    uint64_t hand_newest;      /* the newest stamp of any hand */
    uint64_t hand[SB_CAM_RING];  /* hand stamps kept, at least SB_CAM_HAND_STEP apart */
    unsigned hands;
    uint32_t rejected;
} sb_cam_t;

/* Parse "clear T", "hand T" or "blind T". Returns 0 if it was accepted. */
int  sb_cam_report(sb_cam_t *c, const char *line, uint64_t now_ms);
/* What to believe now: SB_CAM_SILENT unless the last report is fresh. */
int  sb_cam_now(const sb_cam_t *c, uint64_t now_ms);
/* 1 once hand stamps cover SB_CAM_HAND_MS - SB_CAM_HAND_STEP - SB_CAM_RELAY_STEP (each within SB_CAM_GONE_MS of the
 * next, whatever else arrived between or in which order) and the arm is held
 * by the camera. Single pictures in which the detector missed the hand do not
 * start the count again. */
int  sb_cam_person(const sb_cam_t *c, uint64_t now_ms);

/* ---- the record on disk ----
 * Everything that can fail is behind these calls, so that a test can fail
 * each of them. The record is two files, FILE and FILE.2, each written whole
 * under FILE.new first. Errors come back as errno. */
typedef struct {
    int (*write_new)(void *ctx, const char *path, const sb_roster_t *r);   /* whole, on disk */
    int (*rename)(void *ctx, const char *from, const char *to);
    int (*sync_dir)(void *ctx, const char *path);       /* the directory that holds path */
    int (*unlink)(void *ctx, const char *path);         /* no file is not an error */
    void *ctx;
} sb_disk_t;

/* Both copies, one after the other: 0 only if everything worked, down to the
 * last directory. SB_SAVE_LATE: both have their new name and only the last
 * directory sync failed. -1: no. *replaced says if a copy may have its new
 * name, which the disk may keep when the answer is no. */
enum { SB_SAVE_LATE = 1 };
int  sb_store_save(const sb_disk_t *d, const char *file, const sb_roster_t *r, int *replaced);
/* Somebody leaves: save the list without them. Once the second copy has its
 * new name the person is out, whatever the last sync said (SB_SAVE_LATE; if
 * the disk lost that rename, they come back, which is the safe side). If
 * anything fails before, the second copy still has them: they stay, and the
 * copies are made equal again with the old list, as far as that works. */
int  sb_store_shrink(const sb_disk_t *d, const char *file, const sb_roster_t *next, const sb_roster_t *old);
/* The list cannot be written: take away ONE copy, the first, so that a restart
 * does not believe a record that is behind (it finds one copy: its names and
 * unknown). The second is always written last, so after a failed sign-out it
 * is the one that still has the person.
 * The directory is synced after, so that a power cut does not bring it back. */
int  sb_store_give_up(const sb_disk_t *d, const char *file);

#endif /* SB_ROSTER_H */
