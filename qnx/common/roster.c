/* roster.c - see roster.h. */
#include "roster.h"

#include <errno.h>
#include <stdio.h>
#include <string.h>

#define ROSTER_MAGIC    0x4d4f4f52u
#define ROSTER_VERSION  2u

/* Version 1 had no visit ids; such a file still loads. */
typedef struct { char name[SB_NAME_MAX]; char code[SB_CODE_MAX]; } v1_person_t;
typedef struct {
    uint32_t    magic, version, seq, n;
    v1_person_t who[SB_ROSTER_MAX];
    uint32_t    crc;
} v1_roster_t;

static uint32_t crc32(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t c = 0xffffffffu;
    while (len--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

const char *sb_roster_error(int rc)
{
    static const char *const text[] = {
        "ok", "name or code not valid", "the list is full", "already signed in",
        "not signed in", "wrong code"
    };
    return rc >= 0 && rc <= SB_R_CODE ? text[rc] : "?";
}

/* Letters, digits, - and _. The length is bounded before anything is copied. */
static int name_ok(const char *s)
{
    size_t n = strnlen(s, SB_NAME_MAX);
    if (n == 0 || n >= SB_NAME_MAX) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        char c = s[i];
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '-' || c == '_')) {
            return 0;
        }
    }
    return 1;
}

static int code_ok(const char *s)
{
    size_t n = strnlen(s, SB_CODE_MAX);
    if (n < 4 || n >= SB_CODE_MAX) {
        return 0;
    }
    for (size_t i = 0; i < n; i++) {
        if (s[i] < '0' || s[i] > '9') {
            return 0;
        }
    }
    return 1;
}

static int find(const sb_roster_t *r, const char *name)
{
    for (uint32_t i = 0; i < r->n; i++) {
        if (!strcmp(r->who[i].name, name)) {
            return (int)i;
        }
    }
    return -1;
}

int sb_visit_ok(const char *s)
{
    if (strnlen(s, SB_VISIT_MAX) != SB_VISIT_MAX - 1) {
        return 0;
    }
    for (int i = 0; i < SB_VISIT_MAX - 1; i++) {
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) {
            return 0;
        }
    }
    return 1;
}

static void set(sb_person_t *p, const char *name, const char *code, const char *visit)
{
    memset(p, 0, sizeof(*p));
    snprintf(p->name, sizeof(p->name), "%s", name);
    snprintf(p->code, sizeof(p->code), "%s", code);
    snprintf(p->visit, sizeof(p->visit), "%s", visit);
}

static void drop(sb_roster_t *r, int i)
{
    r->n--;
    memmove(&r->who[i], &r->who[i + 1], (r->n - (uint32_t)i) * sizeof(r->who[0]));
    memset(&r->who[r->n], 0, sizeof(r->who[0]));
    r->seq++;
}

void sb_roster_seal(sb_roster_t *r)
{
    r->crc = crc32(r, offsetof(sb_roster_t, crc));
}

void sb_roster_init_unknown(sb_roster_t *r)
{
    memset(r, 0, sizeof(*r));
    r->magic = ROSTER_MAGIC;
    r->version = ROSTER_VERSION;
    r->n = 1;
    set(&r->who[0], SB_UNKNOWN, "", "");
    sb_roster_seal(r);
}

/* Checks that hold for a person from either version of the file. */
static int person_ok(const char *name, const char *code, const char *visit)
{
    /* The checksum catches damage; this keeps a file written by something
     * else from leaving text without an end. */
    return name_ok(name) && (code_ok(code) || !strcmp(name, SB_UNKNOWN)) &&
           (visit[0] == '\0' || sb_visit_ok(visit));
}

int sb_roster_load(sb_roster_t *r, const void *buf, size_t len)
{
    sb_roster_t t;
    int ok = 0;
    if (len == sizeof(t)) {
        memcpy(&t, buf, sizeof(t));
        ok = t.magic == ROSTER_MAGIC && t.version == ROSTER_VERSION &&
             t.n <= SB_ROSTER_MAX && t.crc == crc32(&t, offsetof(sb_roster_t, crc));
        for (uint32_t i = 0; ok && i < t.n; i++) {
            ok = person_ok(t.who[i].name, t.who[i].code, t.who[i].visit);
        }
    } else if (len == sizeof(v1_roster_t)) {
        v1_roster_t o;
        memcpy(&o, buf, sizeof(o));
        ok = o.magic == ROSTER_MAGIC && o.version == 1u && o.n <= SB_ROSTER_MAX &&
             o.crc == crc32(&o, offsetof(v1_roster_t, crc));
        memset(&t, 0, sizeof(t));
        t.magic = ROSTER_MAGIC;
        t.version = ROSTER_VERSION;
        t.seq = o.seq;
        t.n = o.n;
        for (uint32_t i = 0; ok && i < o.n; i++) {
            ok = person_ok(o.who[i].name, o.who[i].code, "");
            set(&t.who[i], o.who[i].name, o.who[i].code, "");
        }
        sb_roster_seal(&t);
    }
    if (ok) {
        *r = t;
        return 0;
    }
    sb_roster_init_unknown(r);
    return -1;
}

int sb_roster_same(const sb_roster_t *a, const sb_roster_t *b)
{
    if (a->n != b->n) {
        return 0;
    }
    for (uint32_t i = 0; i < a->n; i++) {
        if (memcmp(&a->who[i], &b->who[i], sizeof(a->who[i]))) {
            return 0;
        }
    }
    return 1;
}

void sb_roster_add_unknown(sb_roster_t *r)
{
    if (find(r, SB_UNKNOWN) >= 0) {
        return;
    }
    if (r->n >= SB_ROSTER_MAX) {
        sb_roster_init_unknown(r);
        return;
    }
    set(&r->who[r->n++], SB_UNKNOWN, "", "");
    r->seq++;
    sb_roster_seal(r);
}

int sb_roster_merge(sb_roster_t *out, const sb_roster_t *a, int a_ok, const sb_roster_t *b, int b_ok)
{
    if (!a_ok && !b_ok) {
        sb_roster_init_unknown(out);
        return -1;
    }
    if (a_ok && b_ok && sb_roster_same(a, b)) {
        *out = *a;
        return 0;
    }
    if (!a_ok || !b_ok) {
        /* The one that could not be read may have held more. */
        *out = a_ok ? *a : *b;
        sb_roster_add_unknown(out);
        return 2;
    }
    sb_roster_t u = *a;
    for (uint32_t i = 0; i < b->n; i++) {
        if (find(&u, b->who[i].name) >= 0) {
            continue;
        }
        if (u.n >= SB_ROSTER_MAX) {         /* more than a list can hold: say "somebody" */
            sb_roster_init_unknown(out);
            return 1;
        }
        u.who[u.n++] = b->who[i];
    }
    u.seq = a->seq > b->seq ? a->seq : b->seq;
    sb_roster_seal(&u);
    *out = u;
    return 1;
}

int sb_roster_enter(sb_roster_t *r, const char *name, const char *code)
{
    return sb_roster_enter_v(r, name, code, "");
}

int sb_roster_enter_v(sb_roster_t *r, const char *name, const char *code, const char *visit)
{
    if (visit == NULL) {
        visit = "";
    }
    if (!name_ok(name) || !code_ok(code) || !strcmp(name, SB_UNKNOWN) ||
        (visit[0] && !sb_visit_ok(visit))) {
        return SB_R_FORMAT;
    }
    if (find(r, name) >= 0) {
        return SB_R_ALREADY;
    }
    /* One place stays free for "unknown", which must always fit. */
    if (r->n >= SB_ROSTER_MAX - (find(r, SB_UNKNOWN) >= 0 ? 0 : 1)) {
        return SB_R_FULL;
    }
    set(&r->who[r->n++], name, code, visit);
    r->seq++;
    return SB_R_OK;
}

int sb_roster_leave(sb_roster_t *r, const char *name, const char *code)
{
    return sb_roster_leave_v(r, name, code, "");
}

int sb_roster_leave_v(sb_roster_t *r, const char *name, const char *code, const char *visit)
{
    if (visit == NULL) {
        visit = "";
    }
    if (!name_ok(name) || !code_ok(code) || (visit[0] && !sb_visit_ok(visit))) {
        return SB_R_FORMAT;
    }
    int i = find(r, name);
    if (i < 0 || (visit[0] && strcmp(r->who[i].visit, visit))) {
        return SB_R_NOT_IN;         /* not on the list, or that visit is not */
    }
    if (strcmp(r->who[i].code, code)) {
        return SB_R_CODE;
    }
    drop(r, i);
    return SB_R_OK;
}

int sb_roster_override(sb_roster_t *r, const char *name)
{
    int i = name_ok(name) ? find(r, name) : -1;
    if (i < 0) {
        return SB_R_NOT_IN;
    }
    drop(r, i);
    return SB_R_OK;
}

int sb_roster_seen(sb_roster_t *r)
{
    if (r->n != 0) {
        return 0;
    }
    set(&r->who[r->n++], SB_UNKNOWN, "", "");
    r->seq++;
    return 1;
}

/* Kept with its own stamp, in whatever order it arrives. A stamp close to one
 * that is kept only moves the newest, so the ring holds at least
 * SB_CAM_HAND_MS + SB_CAM_GONE_MS however fast the reports come. When it is
 * full the oldest goes, unless the new one is older still. */
static void hand_add(sb_cam_t *c, uint64_t t)
{
    unsigned oldest = 0;
    if (t > c->hand_newest) {
        c->hand_newest = t;
    }
    for (unsigned i = 0; i < c->hands; i++) {
        if ((c->hand[i] > t ? c->hand[i] - t : t - c->hand[i]) < SB_CAM_HAND_STEP) {
            return;
        }
        if (c->hand[i] < c->hand[oldest]) {
            oldest = i;
        }
    }
    if (c->hands < SB_CAM_RING) {
        c->hand[c->hands++] = t;
    } else if (t > c->hand[oldest]) {
        c->hand[oldest] = t;
    }
}

int sb_cam_report(sb_cam_t *c, const char *line, uint64_t now_ms)
{
    static const struct { const char *word; int said; } words[] = {
        { "clear ", SB_CAM_CLEAR }, { "hand ", SB_CAM_HAND }, { "blind ", SB_CAM_BLIND }
    };
    for (size_t i = 0; i < sizeof(words) / sizeof(words[0]); i++) {
        size_t n = strlen(words[i].word);
        if (strncmp(line, words[i].word, n)) {
            continue;
        }
        const char *p = line + n;
        uint64_t t = 0;
        int digits = 0;
        while (*p >= '0' && *p <= '9' && digits < 18) {
            t = t * 10 + (uint64_t)(*p++ - '0');
            digits++;
        }
        if (!digits || (*p && *p != '\n') || (*p == '\n' && p[1])) {
            break;
        }
        /* From the future or too old. A "clear" must also be newer than the
         * last one. A veto need not: a second, faster sender of "clear" must
         * not be able to drown the camera that sees the hand. */
        if (t > now_ms || now_ms - t > SB_CAM_FRESH_MS ||
            (words[i].said == SB_CAM_CLEAR && t <= c->clear_ms)) {
            break;
        }
        if (words[i].said == SB_CAM_CLEAR) {
            c->clear_ms = t;
            return 0;
        }
        /* The word belongs to the newest stamp (a hand wins a tie); the
         * wait before a "clear" counts from when any veto arrived. */
        if (t > c->veto_ms || (t == c->veto_ms && words[i].said == SB_CAM_HAND) || !c->veto) {
            c->veto = words[i].said;
            c->veto_ms = t;
        }
        c->veto_at_ms = now_ms;
        if (words[i].said == SB_CAM_HAND) {
            hand_add(c, t);
        }
        return 0;
    }
    c->rejected++;
    return -1;
}

int sb_cam_now(const sb_cam_t *c, uint64_t now_ms)
{
    uint64_t newest = c->clear_ms > c->veto_ms ? c->clear_ms : c->veto_ms;
    if (c->veto && now_ms - c->veto_at_ms <= SB_CAM_VETO_MS) {
        return c->veto;
    }
    if (!newest || now_ms - newest > SB_CAM_FRESH_MS) {
        return SB_CAM_SILENT;
    }
    return c->clear_ms > c->veto_ms ? SB_CAM_CLEAR : c->veto;
}

int sb_cam_person(const sb_cam_t *c, uint64_t now_ms)
{
    int word = sb_cam_now(c, now_ms);
    if (c->hands == 0 || (word != SB_CAM_HAND && word != SB_CAM_BLIND)) {
        return 0;
    }
    /* The newest hand stamp, then back through the others for as long as no
     * two neighbours (by stamp) are further apart than SB_CAM_GONE_MS. A
     * stamp that was not kept lay within SB_CAM_HAND_STEP of one that was:
     * that much is allowed on top, so that a gap is never found too soon. */
    uint64_t newest = c->hand_newest;
    if (now_ms - newest > SB_CAM_FRESH_MS) {
        return 0;
    }
    uint64_t first = newest;
    for (int again = 1; again;) {
        again = 0;
        for (unsigned i = 0; i < c->hands; i++) {
            if (c->hand[i] < first && first - c->hand[i] <= SB_CAM_GONE_MS + SB_CAM_HAND_STEP) {
                first = c->hand[i];
                again = 1;
            }
        }
    }
    /* Thinning may have lost up to SB_CAM_HAND_STEP at each end of the run. */
    /* Vision's queue may have thinned up to SB_CAM_RELAY_STEP off the start too. */
    return newest - first + SB_CAM_HAND_STEP + SB_CAM_RELAY_STEP >= SB_CAM_HAND_MS;
}

/* ---- the record on disk ---- */

static void copy_names(const char *file, char *tmp, char *two, size_t cap)
{
    snprintf(tmp, cap, "%s.new", file);
    snprintf(two, cap, "%s.2", file);
}

/* One copy: written whole under another name, then given its name, and
 * counted only once the directory is on the disk too. The old copy stays
 * whole until the new one takes its name. *named: the new name is taken. */
static int put(const sb_disk_t *d, const char *path, const char *tmp, const sb_roster_t *r, int *named)
{
    *named = 0;
    if (d->write_new(d->ctx, tmp, r) != 0 || d->rename(d->ctx, tmp, path) != 0) {
        return -1;
    }
    *named = 1;
    return d->sync_dir(d->ctx, path);
}

int sb_store_save(const sb_disk_t *d, const char *file, const sb_roster_t *r, int *replaced)
{
    sb_roster_t t = *r;
    char tmp[256], two[256];
    int named;
    copy_names(file, tmp, two, sizeof(tmp));
    sb_roster_seal(&t);
    *replaced = 0;
    if (put(d, file, tmp, &t, &named) != 0) {
        *replaced = named;
        return -1;
    }
    *replaced = 1;
    if (put(d, two, tmp, &t, &named) != 0) {
        return named ? SB_SAVE_LATE : -1;
    }
    return 0;
}

int sb_store_shrink(const sb_disk_t *d, const char *file, const sb_roster_t *next, const sb_roster_t *old)
{
    int replaced, rc = sb_store_save(d, file, next, &replaced);
    if (rc < 0 && replaced) {
        int e = errno;
        (void)sb_store_save(d, file, old, &replaced);
        errno = e;
    }
    return rc;
}

int sb_store_give_up(const sb_disk_t *d, const char *file)
{
    char tmp[256], two[256];
    copy_names(file, tmp, two, sizeof(tmp));
    if (d->unlink(d->ctx, file) != 0) {
        return -1;
    }
    (void)d->sync_dir(d->ctx, file);         /* so that a power cut does not bring it back */
    return 0;
}
