/* roster.c - see roster.h. */
#include "roster.h"

#include <stdio.h>
#include <string.h>

#define ROSTER_MAGIC    0x4d4f4f52u
#define ROSTER_VERSION  1u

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

static void set(sb_person_t *p, const char *name, const char *code)
{
    memset(p, 0, sizeof(*p));
    snprintf(p->name, sizeof(p->name), "%s", name);
    snprintf(p->code, sizeof(p->code), "%s", code);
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
    set(&r->who[0], SB_UNKNOWN, "");
    sb_roster_seal(r);
}

int sb_roster_load(sb_roster_t *r, const void *buf, size_t len)
{
    sb_roster_t t;
    if (len == sizeof(t)) {
        memcpy(&t, buf, sizeof(t));
        int ok = t.magic == ROSTER_MAGIC && t.version == ROSTER_VERSION &&
                 t.n <= SB_ROSTER_MAX && t.crc == crc32(&t, offsetof(sb_roster_t, crc));
        for (uint32_t i = 0; ok && i < t.n; i++) {
            /* The checksum catches damage; this keeps a file written by
             * something else from leaving text without an end. */
            ok = name_ok(t.who[i].name) &&
                 (code_ok(t.who[i].code) || !strcmp(t.who[i].name, SB_UNKNOWN));
        }
        if (ok) {
            *r = t;
            return 0;
        }
    }
    sb_roster_init_unknown(r);
    return -1;
}

int sb_roster_enter(sb_roster_t *r, const char *name, const char *code)
{
    if (!name_ok(name) || !code_ok(code) || !strcmp(name, SB_UNKNOWN)) {
        return SB_R_FORMAT;
    }
    if (find(r, name) >= 0) {
        return SB_R_ALREADY;
    }
    if (r->n >= SB_ROSTER_MAX) {
        return SB_R_FULL;
    }
    set(&r->who[r->n++], name, code);
    r->seq++;
    return SB_R_OK;
}

int sb_roster_leave(sb_roster_t *r, const char *name, const char *code)
{
    if (!name_ok(name) || !code_ok(code)) {
        return SB_R_FORMAT;
    }
    int i = find(r, name);
    if (i < 0) {
        return SB_R_NOT_IN;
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
    set(&r->who[r->n++], SB_UNKNOWN, "");
    r->seq++;
    return 1;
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
            /* The hand run is every stamp that follows the one before it
             * within SB_CAM_GONE_MS, in whatever order they arrive. */
            if (!c->hand_since_ms || t > c->hand_last_ms + SB_CAM_GONE_MS) {
                c->hand_since_ms = c->hand_last_ms = t;
            } else if (t + SB_CAM_GONE_MS >= c->hand_since_ms) {
                if (t < c->hand_since_ms) {
                    c->hand_since_ms = t;
                }
                if (t > c->hand_last_ms) {
                    c->hand_last_ms = t;
                }
            }       /* else: older than the run and apart from it */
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
    return sb_cam_now(c, now_ms) == SB_CAM_HAND &&
           c->hand_last_ms - c->hand_since_ms >= SB_CAM_HAND_MS;
}
