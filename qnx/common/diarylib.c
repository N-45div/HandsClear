/* diarylib.c - the event ring, the history file and the words. See diarylib.h. */
#include <stdio.h>
#include <string.h>

#include "surgbot.h"
#include "diarylib.h"

#define HIST_MAGIC   0x53424448u    /* "SBDH" */
#define HIST_VERSION 1u

/* ---- the ring ---- */

void sb_ering_init(sb_ering_t *r, uint32_t instance)
{
    memset(r, 0, sizeof(*r));
    r->instance = instance ? instance : 1u;
    r->next = 1;
}

void sb_ering_add(sb_ering_t *r, const sb_event_t *e)
{
    sb_event_t *slot = &r->ev[r->next % SB_EV_RING];
    *slot = *e;
    slot->seq = r->next;
    r->next++;
}

void sb_ering_read(const sb_ering_t *r, const sb_events_req_t *req, sb_events_rep_t *rep)
{
    memset(rep, 0, sizeof(*rep));
    rep->instance = r->instance;
    uint32_t total = r->next - 1;                       /* events made so far */
    uint32_t first = total > SB_EV_RING ? total - SB_EV_RING + 1 : 1;
    uint32_t from = first;
    if (req->instance == r->instance) {
        from = req->last_seq + 1;
        if (from < first) {
            rep->lost = first - from;
            from = first;
        }
    }
    if (from > r->next) {
        from = r->next;                                 /* the reader is ahead: nothing to give */
    }
    uint32_t left = r->next - from;
    uint32_t n = left < SB_EV_PER_CALL ? left : SB_EV_PER_CALL;
    for (uint32_t i = 0; i < n; i++) {
        rep->ev[i] = r->ev[(from + i) % SB_EV_RING];
    }
    rep->n = n;
    rep->more = left - n;
}

/* ---- the file ---- */

uint32_t sb_crc32(const void *data, size_t len)
{
    const uint8_t *p = data;
    uint32_t c = 0xffffffffu;
    while (len--) {
        c ^= *p++;
        for (int k = 0; k < 8; k++) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

void sb_hist_init(sb_hist_file_t *h)
{
    memset(h, 0, sizeof(*h));
    h->magic = HIST_MAGIC;
    h->version = HIST_VERSION;
    h->next_n = 1;
}

void sb_hist_seal(sb_hist_file_t *h)
{
    h->crc = sb_crc32(h, offsetof(sb_hist_file_t, crc));
}

int sb_hist_check(sb_hist_file_t *h, const void *buf, size_t len)
{
    sb_hist_file_t t;
    if (len != sizeof(t)) {
        return -1;
    }
    memcpy(&t, buf, sizeof(t));
    if (t.magic != HIST_MAGIC || t.version != HIST_VERSION || t.count > SB_HIST_MAX ||
        t.mirror_n > SB_MIRROR_MAX || t.crc != sb_crc32(&t, offsetof(sb_hist_file_t, crc))) {
        return -1;
    }
    /* Text and names are text: always closed, whatever the file says. */
    for (uint32_t i = 0; i < t.count; i++) {
        t.e[i].text[SB_HIST_TEXT - 1] = '\0';
    }
    for (int i = 0; i < SB_MIRROR_MAX; i++) {
        t.mirror[i][SB_EV_NAME - 1] = '\0';
    }
    *h = t;
    return 0;
}

int sb_hist_pick(const sb_hist_file_t *a, int ok0, const sb_hist_file_t *b, int ok1)
{
    if (ok0 && ok1) {
        return (int32_t)(b->gen - a->gen) > 0 ? 1 : 0;
    }
    return ok0 ? 0 : ok1 ? 1 : -1;
}

int sb_hist_slot(int newest)
{
    return newest == 0 ? 1 : 0;
}

uint32_t sb_hist_add(sb_hist_file_t *h, uint32_t boot, uint64_t ms, uint32_t kind, uint32_t hold,
                     uint32_t flags, const char *text)
{
    if (h->count == SB_HIST_MAX) {
        memmove(&h->e[0], &h->e[1], sizeof(h->e[0]) * (SB_HIST_MAX - 1));
        h->count--;
    }
    sb_hist_entry_t *e = &h->e[h->count++];
    memset(e, 0, sizeof(*e));
    e->n = h->next_n++;
    e->boot = boot;
    e->ms = ms;
    e->kind = kind;
    e->hold = hold;
    e->flags = flags;
    snprintf(e->text, sizeof(e->text), "%s", text);
    return e->n;
}

size_t sb_hist_text(const sb_hist_file_t *h, uint64_t now_ms, int state, char *out, size_t cap)
{
    size_t n = 0;
#define PUT(...) do { \
        int k_ = snprintf(out + n, cap - n, __VA_ARGS__); \
        if (k_ > 0) { n = (n + (size_t)k_ < cap) ? n + (size_t)k_ : cap - 1; } \
    } while (0)
    if (cap == 0) {
        return 0;
    }
    PUT("history  %s\n", state == 1 ? "saved" : state == 2 ? "saving" : "NOT SAVED, trying again");
    PUT("now      %llu boot %u\n", (unsigned long long)now_ms, h->boot);
    for (uint32_t i = 0; i < h->count; i++) {
        const sb_hist_entry_t *e = &h->e[i];
        PUT("%u %u %llu %u %s %x %s\n", e->n, e->boot, (unsigned long long)e->ms,
            (e->flags & SB_HF_BAD) ? 1u : 0u, sb_kind_name(e->kind), e->hold, e->text);
    }
#undef PUT
    return n;
}

size_t sb_hist_accept(sb_hist_file_t *h, int src, const sb_events_rep_t *rep, int contacted,
                      uint64_t now_ms, sb_event_t *out, size_t cap)
{
    static const char *const label[2] = { "arm driver", "people list" };
    size_t n = 0;
    uint64_t when = rep->n ? rep->ev[0].ms : now_ms;
    uint32_t gap = 0;
    if (src < 0 || src > 1) {
        return 0;
    }
    if (rep->instance != h->src_instance[src]) {
        gap = h->src_instance[src] != 0 && contacted ? 2u : 0u;
        h->src_instance[src] = rep->instance;
        h->src_seq[src] = 0;
    } else if (rep->lost) {
        gap = 1;
    }
    if (gap && n < cap) {
        memset(&out[n], 0, sizeof(out[n]));
        out[n].kind = SB_EV_GAP;
        out[n].arg = gap;
        out[n].ms = when;
        snprintf(out[n].name, sizeof(out[n].name), "%s", label[src]);
        n++;
    }
    for (uint32_t i = 0; i < rep->n && n < cap; i++) {
        if (rep->ev[i].seq <= h->src_seq[src]) {
            continue;                       /* seen already */
        }
        h->src_seq[src] = rep->ev[i].seq;
        out[n++] = rep->ev[i];
    }
    return n;
}

uint32_t sb_hist_event(sb_hist_file_t *h, uint32_t boot, const sb_event_t *e)
{
    char names[96], text[SB_HIST_TEXT];
    sb_mirror_apply(h, e);
    sb_mirror_names(h, names, sizeof(names));
    uint32_t flags = sb_event_text(e, names, text, sizeof(text));
    return sb_hist_add(h, boot, e->ms, e->kind, e->hold, flags, text);
}

/* ---- who was on the list ---- */

static void mirror_remove(sb_hist_file_t *h, const char *name)
{
    for (uint32_t i = 0; i < h->mirror_n; i++) {
        if (!strcmp(h->mirror[i], name)) {
            memmove(h->mirror[i], h->mirror[i + 1], (h->mirror_n - i - 1) * SB_EV_NAME);
            h->mirror_n--;
            memset(h->mirror[h->mirror_n], 0, SB_EV_NAME);
            return;
        }
    }
}

static void mirror_add(sb_hist_file_t *h, const char *name)
{
    for (uint32_t i = 0; i < h->mirror_n; i++) {
        if (!strcmp(h->mirror[i], name)) {
            return;
        }
    }
    if (h->mirror_n < SB_MIRROR_MAX && name[0]) {
        snprintf(h->mirror[h->mirror_n++], SB_EV_NAME, "%s", name);
    }
}

void sb_mirror_apply(sb_hist_file_t *h, const sb_event_t *e)
{
    char name[SB_EV_NAME];
    snprintf(name, sizeof(name), "%.*s", SB_EV_NAME - 1, e->name);
    switch (e->kind) {
    case SB_EV_CELL_START:
        memset(h->mirror, 0, sizeof(h->mirror));
        h->mirror_n = 0;
        break;
    case SB_EV_LISTED:
    case SB_EV_SIGNED_IN:
        mirror_add(h, name);
        break;
    case SB_EV_MADE_UNKNOWN:
        mirror_add(h, "unknown");
        break;
    case SB_EV_SIGNED_OUT:
    case SB_EV_OVERRIDE:
        mirror_remove(h, name);
        break;
    default:
        break;
    }
}

static void cap_name(const char *in, char *out, size_t cap)
{
    snprintf(out, cap, "%s", in);
    if (!strcmp(in, "unknown")) {
        snprintf(out, cap, "Somebody unknown");
    } else if (out[0] >= 'a' && out[0] <= 'z') {
        out[0] = (char)(out[0] - 'a' + 'A');
    }
}

void sb_mirror_names(const sb_hist_file_t *h, char *out, size_t cap)
{
    size_t n = 0;
    out[0] = '\0';
    for (uint32_t i = 0; i < h->mirror_n && n + 1 < cap; i++) {
        char nm[SB_EV_NAME + 20];
        cap_name(h->mirror[i], nm, sizeof(nm));
        int k = snprintf(out + n, cap - n, "%s%s", i ? ", " : "", nm);
        if (k > 0) {
            n = (n + (size_t)k < cap) ? n + (size_t)k : cap - 1;
        }
    }
}

/* ---- the words ---- */

const char *sb_kind_name(uint32_t kind)
{
    switch (kind) {
    case SB_EV_DRV_START:       return "driver";
    case SB_EV_START_OK:        return "started";
    case SB_EV_START_REFUSED:   return "refused";
    case SB_EV_HOLD_ADDED:      return "held";
    case SB_EV_HOLDS_GONE:      return "released";
    case SB_EV_CTL_LOST:
    case SB_EV_SAFETY_LOST:
    case SB_EV_KEEPER_LOST:     return "lost";
    case SB_EV_CELL_START:      return "keeper";
    case SB_EV_LISTED:          return "listed";
    case SB_EV_SIGNED_IN:       return "in";
    case SB_EV_SIGNED_OUT:      return "out";
    case SB_EV_OVERRIDE:        return "override";
    case SB_EV_SAVE_FAILED:     return "unsaved";
    case SB_EV_SAVE_OK:         return "saved";
    case SB_EV_MADE_UNKNOWN:    return "unknown";
    case SB_EV_CAM_VETO:        return "camera";
    case SB_EV_CAM_CLEAR:       return "clear";
    case SB_EV_DIARY_START:     return "diary";
    case SB_EV_GAP:             return "missed";
    case SB_EV_FILE_BAD:        return "damaged";
    default:                    return "event";
    }
}

/* What each bit is called when something holds the arm. */
static void hold_words(uint32_t hold, const char *names, char *out, size_t cap)
{
    size_t n = 0;
    char who[96];
    out[0] = '\0';
    if (names && names[0]) {
        snprintf(who, sizeof(who), "%s %s on the list", names, strchr(names, ',') ? "are" : "is");
    } else {
        snprintf(who, sizeof(who), "somebody is on the list");
    }
    static const struct { uint32_t bit; const char *word; } w[] = {
        { SB_HOLD_ESTOP,  "stop" },
        { SB_HOLD_SAFETY, "the safety monitor" },
        { SB_HOLD_LINK,   "no link to the arm board" },
        { SB_HOLD_CAMERA, "the camera does not say clear" },
    };
    int first = 1;
#define ADD(s) do { \
        int k_ = snprintf(out + n, cap - n, "%s%s", first ? "" : ", ", (s)); \
        if (k_ > 0) { n = (n + (size_t)k_ < cap) ? n + (size_t)k_ : cap - 1; } \
        first = 0; \
    } while (0)
    if (hold & SB_HOLD_PEOPLE) {
        ADD(who);
    }
    for (size_t i = 0; i < sizeof(w) / sizeof(w[0]); i++) {
        if (hold & w[i].bit) {
            ADD(w[i].word);
        }
    }
#undef ADD
}

uint32_t sb_event_text(const sb_event_t *e, const char *names, char *out, size_t cap)
{
    char nm[SB_EV_NAME + 20], name[SB_EV_NAME], why[200];
    snprintf(name, sizeof(name), "%.*s", SB_EV_NAME - 1, e->name);
    cap_name(name, nm, sizeof(nm));
    uint32_t bad = 0;

    switch (e->kind) {
    case SB_EV_DRV_START:
        snprintf(out, cap, "Arm driver started.");
        break;
    case SB_EV_START_OK:
        snprintf(out, cap, "Start accepted.");
        break;
    case SB_EV_START_REFUSED:
        hold_words(e->hold & ~SB_HOLD_REARM, names, why, sizeof(why));
        if (why[0]) {
            snprintf(out, cap, "Start refused: %s.", why);
        } else if (!e->arg) {
            snprintf(out, cap, "Start refused: no controller is connected.");
        } else {
            snprintf(out, cap, "Start button pressed, not accepted.");
        }
        bad = SB_HF_BAD;
        break;
    case SB_EV_HOLD_ADDED: {
        hold_words(e->hold & ~SB_HOLD_REARM, names, why, sizeof(why));
        char grip[48] = "";
        if (e->arg) {       /* a controller was connected: this was its command */
            snprintf(grip, sizeof(grip), " Gripper commanded %s.", e->grip >= 0.5f ? "closed" : "open");
        }
        if (why[0]) {
            snprintf(out, cap, "Arm held: %s.%s", why, grip);
        } else {
            snprintf(out, cap, "Arm held until start is pressed.%s", grip);
        }
        bad = SB_HF_BAD;
        break;
    }
    case SB_EV_HOLDS_GONE:
        snprintf(out, cap, "Nothing holds the arm now but the start button.");
        break;
    case SB_EV_CTL_LOST:
        snprintf(out, cap, "Controller connection lost.");
        bad = SB_HF_BAD;
        break;
    case SB_EV_SAFETY_LOST:
        snprintf(out, cap, "Safety monitor connection lost.");
        bad = SB_HF_BAD;
        break;
    case SB_EV_KEEPER_LOST:
        snprintf(out, cap, "People list connection lost.");
        bad = SB_HF_BAD;
        break;
    case SB_EV_CELL_START:
        if (!(e->hold & 1u)) {
            snprintf(out, cap, "People list started with no valid record. Somebody may be inside.");
            bad = SB_HF_BAD;
        } else if (e->arg == 0) {
            snprintf(out, cap, "People list started. The saved list is empty.");
        } else {
            snprintf(out, cap, "People list started. %u on the saved list.", e->arg);
        }
        break;
    case SB_EV_LISTED:
        snprintf(out, cap, "%s is on the saved list.", nm);
        break;
    case SB_EV_SIGNED_IN:
        snprintf(out, cap, "%s signed in.", nm);
        break;
    case SB_EV_SIGNED_OUT:
        snprintf(out, cap, "%s signed out.", nm);
        break;
    case SB_EV_OVERRIDE:
        snprintf(out, cap, "%s was taken off the list by a supervisor.", nm);
        bad = SB_HF_BAD;
        break;
    case SB_EV_SAVE_FAILED:
        if (e->arg == 1) {
            snprintf(out, cap, "%s is on the list, but the list could not be saved.", nm);
        } else if (e->arg == 2) {
            snprintf(out, cap, "%s stays on the list: the list could not be saved.", nm);
        } else {
            snprintf(out, cap, "The list could not be saved.");
        }
        bad = SB_HF_BAD;
        break;
    case SB_EV_SAVE_OK:
        snprintf(out, cap, "The list was saved again.");
        break;
    case SB_EV_MADE_UNKNOWN:
        snprintf(out, cap, "The camera saw a hand and nobody was signed in. Somebody unknown is on the list.");
        bad = SB_HF_BAD;
        break;
    case SB_EV_CAM_VETO:
        snprintf(out, cap, e->arg == 2 ? "Camera: a hand is seen." :
                 e->arg == 3 ? "Camera: it cannot see the cell." : "Camera: no report.");
        bad = SB_HF_BAD;
        break;
    case SB_EV_CAM_CLEAR:
        snprintf(out, cap, "Camera says clear.");
        break;
    case SB_EV_DIARY_START:
        snprintf(out, cap, "History program started.");
        break;
    case SB_EV_GAP:
        snprintf(out, cap, e->arg == 2 ? "Some events may be missing: the %s restarted." :
                 "Some events from the %s were missed.", e->name[0] ? e->name : "source");
        bad = SB_HF_BAD;
        break;
    case SB_EV_FILE_BAD:
        snprintf(out, cap, "The saved history was damaged. Some entries are missing.");
        bad = SB_HF_BAD;
        break;
    default:
        snprintf(out, cap, "Something happened.");
        break;
    }
    return bad;
}
