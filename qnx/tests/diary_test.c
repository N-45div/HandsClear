/*
 * diary_test.c - self-test for the action diary's ring, file and words
 * (common/diarylib.c). Plain C: runs on the QNX target and on any host.
 *
 *   1. the ring only copies; a reader gets what is after its last number
 *   2. a ring that ran over, or a source that restarted, is said so
 *   3. the file: the last 50, a torn file, both bad, the numbers go on
 *   4. the words say only what is known, and old events keep their old names
 *   5. nothing the diary writes is long enough to hurt the packet
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "surgbot.h"
#include "diarylib.h"

static int fails;

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        fails++;
    }
}

static void add(sb_ering_t *r, uint32_t kind, uint32_t arg)
{
    sb_event_t e;
    memset(&e, 0, sizeof(e));
    e.kind = kind;
    e.arg = arg;
    e.ms = 1000u + r->next;
    sb_ering_add(r, &e);
}

static void ev_name(sb_event_t *e, uint32_t kind, const char *name, uint64_t ms)
{
    memset(e, 0, sizeof(*e));
    e->kind = kind;
    e->ms = ms;
    snprintf(e->name, sizeof(e->name), "%s", name);
}

static sb_ering_t ring;
static sb_hist_file_t hf[2], hn;

int main(void)
{
    sb_events_req_t req;
    sb_events_rep_t rep;

    /* 1. the ring */
    sb_ering_init(&ring, 77);
    for (int i = 0; i < 5; i++) {
        add(&ring, SB_EV_START_REFUSED, 1);
    }
    sb_ering_t before = ring;
    req.instance = 0;
    req.last_seq = 0;
    sb_ering_read(&ring, &req, &rep);
    check(rep.n == 5 && rep.instance == 77 && rep.lost == 0 && rep.more == 0, "a new reader gets everything");
    check(rep.ev[0].seq == 1 && rep.ev[4].seq == 5, "numbered 1 to 5, oldest first");
    check(memcmp(&before, &ring, sizeof(ring)) == 0, "reading changes nothing");
    req.instance = 77;
    req.last_seq = 3;
    sb_ering_read(&ring, &req, &rep);
    check(rep.n == 2 && rep.ev[0].seq == 4, "a reader with number 3 gets 4 and 5");
    req.last_seq = 5;
    sb_ering_read(&ring, &req, &rep);
    check(rep.n == 0 && rep.lost == 0, "and nothing twice");
    req.last_seq = 99;
    sb_ering_read(&ring, &req, &rep);
    check(rep.n == 0 && rep.lost == 0, "a reader ahead of the ring gets nothing");

    for (int i = 0; i < 40; i++) {
        add(&ring, SB_EV_HOLD_ADDED, 0);
    }
    req.instance = 77;
    req.last_seq = 0;
    sb_ering_read(&ring, &req, &rep);
    check(rep.lost == 0 && rep.n == SB_EV_PER_CALL && rep.more == 45 - SB_EV_PER_CALL, "45 events, 16 at a time");
    for (int i = 0; i < 40; i++) {
        add(&ring, SB_EV_HOLD_ADDED, 0);
    }
    req.last_seq = 10;                  /* 85 events were made, the ring has 22..85 */
    sb_ering_read(&ring, &req, &rep);
    check(rep.lost == 11 && rep.ev[0].seq == 22, "a ring that ran over says how many it lost");
    req.instance = 5;                   /* another instance: the source restarted */
    req.last_seq = 70;
    sb_ering_read(&ring, &req, &rep);
    check(rep.instance == 77 && rep.lost == 0 && rep.ev[0].seq == 22, "a new instance: everything, and the instance says why");

    /* 2. positions and gaps */
    sb_hist_init(&hn);
    sb_event_t out[64];
    req.instance = 0;
    req.last_seq = 0;
    sb_ering_init(&ring, 11);
    for (int i = 0; i < 3; i++) {
        add(&ring, SB_EV_START_REFUSED, 1);
    }
    sb_ering_read(&ring, &req, &rep);
    size_t n = sb_hist_accept(&hn, 0, &rep, 0, 5000, out, 64);
    check(n == 3 && hn.src_instance[0] == 11 && hn.src_seq[0] == 3, "first contact: three events, position 3");
    sb_ering_read(&ring, &(sb_events_req_t){ 11, 3 }, &rep);
    n = sb_hist_accept(&hn, 0, &rep, 1, 5000, out, 64);
    check(n == 0, "nothing new, nothing written");
    sb_ering_read(&ring, &(sb_events_req_t){ 11, 1 }, &rep);
    n = sb_hist_accept(&hn, 0, &rep, 1, 5000, out, 64);
    check(n == 0 && hn.src_seq[0] == 3, "the same events again are not written again");
    sb_ering_init(&ring, 22);
    add(&ring, SB_EV_DRV_START, 0);
    sb_ering_read(&ring, &(sb_events_req_t){ 11, 3 }, &rep);
    n = sb_hist_accept(&hn, 0, &rep, 1, 5000, out, 64);
    check(n == 2 && out[0].kind == SB_EV_GAP && out[0].arg == 2 && out[1].kind == SB_EV_DRV_START,
          "a source that restarted while we watched: a gap, then its first event");
    sb_hist_init(&hn);
    hn.src_instance[0] = 11;
    hn.src_seq[0] = 3;
    sb_ering_read(&ring, &(sb_events_req_t){ 11, 3 }, &rep);
    n = sb_hist_accept(&hn, 0, &rep, 0, 5000, out, 64);
    check(n == 1 && out[0].kind == SB_EV_DRV_START, "a restart before the diary looked is no gap");
    for (int i = 0; i < 90; i++) {
        add(&ring, SB_EV_HOLD_ADDED, 0);
    }
    sb_ering_read(&ring, &(sb_events_req_t){ 22, 2 }, &rep);
    n = sb_hist_accept(&hn, 0, &rep, 1, 5000, out, 64);
    check(n >= 1 && out[0].kind == SB_EV_GAP && out[0].arg == 1, "a ring that ran over is an entry of its own");

    /* 3. the file */
    sb_hist_init(&hf[0]);
    for (int i = 0; i < 60; i++) {
        char t[32];
        snprintf(t, sizeof(t), "entry %d", i);
        sb_hist_add(&hf[0], 3, 100u + (uint64_t)i, SB_EV_SIGNED_IN, 0, 0, t);
    }
    check(hf[0].count == SB_HIST_MAX && hf[0].e[0].n == 11 && hf[0].e[49].n == 60, "the last 50 of 60, numbers 11 to 60");
    hf[0].gen = 4;
    hf[0].boot = 3;
    sb_hist_seal(&hf[0]);
    hf[1] = hf[0];
    sb_hist_add(&hf[1], 3, 200, SB_EV_SIGNED_OUT, 0, 0, "newer");
    hf[1].gen = 5;
    sb_hist_seal(&hf[1]);

    sb_hist_file_t a, b;
    int ok0 = sb_hist_check(&a, &hf[0], sizeof(hf[0])) == 0;
    int ok1 = sb_hist_check(&b, &hf[1], sizeof(hf[1])) == 0;
    check(ok0 && ok1, "both files are good");
    check(sb_hist_pick(&a, ok0, &b, ok1) == 1, "the higher generation counts");
    check(sb_hist_slot(1) == 0 && sb_hist_slot(0) == 1, "the next write goes to the other file");

    /* a torn file: cut short, or one flipped bit */
    ok1 = sb_hist_check(&b, &hf[1], sizeof(hf[1]) - 7) == 0;
    check(!ok1, "a file cut short is refused");
    sb_hist_file_t torn = hf[1];
    torn.e[10].text[2] ^= 0x10;
    ok1 = sb_hist_check(&b, &torn, sizeof(torn)) == 0;
    check(!ok1, "a file with one changed byte is refused");
    check(sb_hist_pick(&a, ok0, &b, ok1) == 0, "torn newer file: the older one is used");
    uint32_t next = a.next_n;
    uint32_t got = sb_hist_add(&a, 4, 10, SB_EV_DIARY_START, 0, 0, "again");
    check(got == next && got == 61, "and the numbers go on from there");

    int ok_a = 0;
    sb_hist_file_t zero;
    memset(&zero, 0, sizeof(zero));
    check(sb_hist_check(&zero, &zero, sizeof(zero)) != 0, "a file of zeros is refused");
    check(sb_hist_pick(&a, ok_a, &b, 0) == -1, "both bad: neither counts");

    /* the text */
    static char text[16384];
    size_t len = sb_hist_text(&hf[1], 9000, 1, text, sizeof(text));
    int lines = 0;
    for (size_t i = 0; i < len; i++) {
        lines += text[i] == '\n';
    }
    check(lines == 2 + SB_HIST_MAX && !strncmp(text, "history  saved\n", 15), "the text: two lines of state, 50 entries");
    check(strstr(text, "\n12 3 111 0 in 0 entry 11\n") != NULL, "an entry is a line: number, boot, time, bad, kind, hold, text");
    check(strstr(text, "entry 11\n") < strstr(text, "newer\n"), "oldest first");
    sb_hist_text(&hf[1], 9000, 0, text, sizeof(text));
    check(!strncmp(text, "history  NOT SAVED", 18), "when it is not on the disk it says so");
    sb_hist_text(&hf[1], 9000, 2, text, sizeof(text));
    check(!strncmp(text, "history  saving\n", 16), "and while it is being written, that");
    len = sb_hist_text(&hf[1], 9000, 1, text, 100);
    check(len < 100, "a small buffer is not overrun");

    /* 4. the words */
    sb_hist_init(&hn);
    sb_event_t e;
    ev_name(&e, SB_EV_CELL_START, "", 10);
    e.hold = 1;
    e.arg = 1;
    sb_hist_event(&hn, 1, &e);
    ev_name(&e, SB_EV_LISTED, "maya", 11);
    sb_hist_event(&hn, 1, &e);
    ev_name(&e, SB_EV_START_REFUSED, "", 12);
    e.hold = SB_HOLD_PEOPLE | SB_HOLD_REARM;
    e.arg = 1;
    sb_hist_event(&hn, 1, &e);
    check(strstr(hn.e[2].text, "Maya is on the list") != NULL && (hn.e[2].flags & SB_HF_BAD), "a refusal says who was on the list");
    ev_name(&e, SB_EV_SIGNED_OUT, "maya", 13);
    sb_hist_event(&hn, 1, &e);
    ev_name(&e, SB_EV_SIGNED_IN, "tom", 14);
    sb_hist_event(&hn, 1, &e);
    check(strstr(hn.e[2].text, "Maya") != NULL && strstr(hn.e[2].text, "Tom") == NULL, "the old refusal keeps its old names");
    char names[64];
    sb_mirror_names(&hn, names, sizeof(names));
    check(!strcmp(names, "Tom"), "the names now are Tom");
    ev_name(&e, SB_EV_CELL_START, "", 20);
    e.hold = 0;
    e.arg = 1;
    sb_hist_event(&hn, 2, &e);
    sb_mirror_names(&hn, names, sizeof(names));
    check(names[0] == '\0' && strstr(hn.e[hn.count - 1].text, "no valid record"), "a keeper without a record starts the list again");
    ev_name(&e, SB_EV_START_REFUSED, "", 21);
    e.hold = SB_HOLD_REARM;
    e.arg = 0;
    sb_hist_event(&hn, 2, &e);
    check(strstr(hn.e[hn.count - 1].text, "no controller") != NULL, "no hold and no controller: it says that");
    ev_name(&e, SB_EV_HOLD_ADDED, "", 22);
    e.hold = SB_HOLD_ESTOP | SB_HOLD_REARM;
    e.arg = 1;
    e.grip = 1.0f;
    sb_hist_event(&hn, 2, &e);
    check(strstr(hn.e[hn.count - 1].text, "Gripper commanded closed") != NULL, "a hold: the gripper was commanded closed");
    e.grip = 0.0f;
    sb_hist_event(&hn, 2, &e);
    check(strstr(hn.e[hn.count - 1].text, "Gripper commanded open") != NULL, "or open");
    e.arg = 0;
    sb_hist_event(&hn, 2, &e);
    check(strstr(hn.e[hn.count - 1].text, "Gripper") == NULL, "no controller was connected: no claim about the gripper");

    /* No kind may say what is not known. */
    int clean = 1, fit = 1;
    for (uint32_t k = 0; k < SB_EV_LAST; k++) {
        char t[400];
        sb_event_t x;
        ev_name(&x, k, "maya", 1);
        x.hold = 0xff;
        x.arg = 2;
        x.grip = 1.0f;
        sb_event_text(&x, "Maya, Tom, Somebody unknown", t, sizeof(t));
        clean &= !strstr(t, "carr") && !strstr(t, "died") && !strstr(t, "crash") && !strstr(t, "killed");
        fit &= strlen(t) < SB_HIST_TEXT;
    }
    check(clean, "no text says carrying, died, crashed or killed");
    check(fit, "every text fits its place in the file");

    printf("%s\n", fails ? "FAILED" : "all ok");
    return fails != 0;
}
