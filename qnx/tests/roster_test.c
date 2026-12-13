/* roster_test.c - the who-is-inside rules. Runs on the build machine too. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "roster.h"

static int fails;
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static sb_roster_t empty(void)
{
    sb_roster_t r;
    sb_roster_init_unknown(&r);
    sb_roster_override(&r, SB_UNKNOWN);
    return r;
}

static void not_knowing_is_occupied(void)
{
    sb_roster_t r, e = empty();
    CHECK(e.n == 0);
    sb_roster_seal(&e);
    CHECK(sb_roster_load(&r, &e, sizeof(e)) == 0 && r.n == 0);

    CHECK(sb_roster_load(&r, &e, 0) == -1 && r.n == 1);                 /* empty file */
    CHECK(sb_roster_load(&r, &e, sizeof(e) - 1) == -1 && r.n == 1);     /* cut short */
    static const char zero[sizeof(sb_roster_t)];
    CHECK(sb_roster_load(&r, zero, sizeof(zero)) == -1 && r.n == 1);
    CHECK(!strcmp(r.who[0].name, SB_UNKNOWN));

    /* Any single damaged bit in the record of one person inside. */
    sb_roster_enter(&e, "maya", "1234");
    sb_roster_seal(&e);
    int wrong = 0;
    for (size_t bit = 0; bit < sizeof(e) * 8; bit++) {
        sb_roster_t t = e;
        ((unsigned char *)&t)[bit / 8] ^= (unsigned char)(1u << (bit % 8));
        if (sb_roster_load(&r, &t, sizeof(t)) != -1 || r.n == 0) {
            wrong++;
        }
    }
    CHECK(wrong == 0);
}

static void own_code_only(void)
{
    sb_roster_t r = empty();
    CHECK(sb_roster_enter(&r, "maya", "1234") == SB_R_OK);
    CHECK(sb_roster_enter(&r, "maya", "9999") == SB_R_ALREADY);   /* cannot change her code */
    CHECK(sb_roster_enter(&r, "ravi", "5678") == SB_R_OK && r.n == 2);
    CHECK(sb_roster_leave(&r, "maya", "5678") == SB_R_CODE && r.n == 2);
    CHECK(sb_roster_leave(&r, "zoe", "1234") == SB_R_NOT_IN);
    CHECK(sb_roster_leave(&r, "maya", "1234") == SB_R_OK && r.n == 1);
    CHECK(!strcmp(r.who[0].name, "ravi"));
    CHECK(sb_roster_leave(&r, "ravi", "5678") == SB_R_OK && r.n == 0);
}

static void survives_storage(void)
{
    sb_roster_t r = empty(), back;
    sb_roster_enter(&r, "maya", "1234");
    sb_roster_seal(&r);
    CHECK(sb_roster_load(&back, &r, sizeof(r)) == 0 && back.n == 1);
    CHECK(sb_roster_leave(&back, "maya", "1234") == SB_R_OK);
}

static void bad_input(void)
{
    sb_roster_t r = empty();
    CHECK(sb_roster_enter(&r, "", "1234") == SB_R_FORMAT);
    CHECK(sb_roster_enter(&r, "a name", "1234") == SB_R_FORMAT);
    CHECK(sb_roster_enter(&r, "sixteen_letters_", "1234") == SB_R_FORMAT);
    CHECK(sb_roster_enter(&r, "maya", "123") == SB_R_FORMAT);
    CHECK(sb_roster_enter(&r, "maya", "123456789") == SB_R_FORMAT);
    CHECK(sb_roster_enter(&r, "maya", "12a4") == SB_R_FORMAT);
    CHECK(sb_roster_enter(&r, SB_UNKNOWN, "1234") == SB_R_FORMAT);
    CHECK(r.n == 0);
    for (int i = 0; i < SB_ROSTER_MAX - 1; i++) {
        char name[4] = { 'p', (char)('0' + i), 0 };
        CHECK(sb_roster_enter(&r, name, "1234") == SB_R_OK);
    }
    /* The last place stays free: "unknown" must always fit. */
    CHECK(sb_roster_enter(&r, "late", "1234") == SB_R_FULL && r.n == SB_ROSTER_MAX - 1);
    sb_roster_add_unknown(&r);
    CHECK(r.n == SB_ROSTER_MAX && !strcmp(r.who[SB_ROSTER_MAX - 1].name, SB_UNKNOWN));
    r.n = SB_ROSTER_MAX - 1;                      /* as it was, for what follows */

    /* Records with a good checksum but nonsense inside. */
    sb_roster_t back;
    r.n = SB_ROSTER_MAX + 1;
    sb_roster_seal(&r);
    CHECK(sb_roster_load(&back, &r, sizeof(r)) == -1 && back.n == 1 && !strcmp(back.who[0].name, SB_UNKNOWN));
    r.n = 1;
    memset(r.who[0].name, 'x', SB_NAME_MAX);
    sb_roster_seal(&r);
    CHECK(sb_roster_load(&back, &r, sizeof(r)) == -1 && back.n == 1 && !strcmp(back.who[0].name, SB_UNKNOWN));
    sb_roster_t nocode = empty();
    sb_roster_enter(&nocode, "maya", "1234");
    nocode.who[0].code[0] = 0;
    sb_roster_seal(&nocode);
    CHECK(sb_roster_load(&back, &nocode, sizeof(nocode)) == -1 && back.n == 1 && !strcmp(back.who[0].name, SB_UNKNOWN));
}

static void unknown_person(void)
{
    sb_roster_t r = empty();
    CHECK(sb_roster_seen(&r) == 1 && r.n == 1);
    CHECK(sb_roster_seen(&r) == 0 && r.n == 1);
    /* Nobody can talk "unknown" off the list: not by leaving, not by coming. */
    CHECK(sb_roster_leave(&r, SB_UNKNOWN, "0000") == SB_R_CODE && r.n == 1);
    CHECK(sb_roster_enter(&r, "maya", "1234") == SB_R_OK && r.n == 2);
    CHECK(sb_roster_leave(&r, "maya", "1234") == SB_R_OK && r.n == 1);
    CHECK(!strcmp(r.who[0].name, SB_UNKNOWN));
    CHECK(sb_roster_override(&r, SB_UNKNOWN) == SB_R_OK && r.n == 0);

    /* Somebody on the list already: the hand is taken to be theirs. */
    sb_roster_enter(&r, "maya", "1234");
    CHECK(sb_roster_seen(&r) == 0 && r.n == 1);
}

static void camera(void)
{
    sb_cam_t c = { 0 };
    CHECK(sb_cam_now(&c, 1000) == SB_CAM_SILENT);
    CHECK(sb_cam_report(&c, "clear 1000", 1050) == 0);
    CHECK(sb_cam_now(&c, 1050) == SB_CAM_CLEAR);
    CHECK(sb_cam_now(&c, 1000 + SB_CAM_FRESH_MS) == SB_CAM_CLEAR);
    CHECK(sb_cam_now(&c, 1001 + SB_CAM_FRESH_MS) == SB_CAM_SILENT);

    CHECK(sb_cam_report(&c, "clear 1000", 1060) == -1);    /* repeated */
    CHECK(sb_cam_report(&c, "clear 990", 1060) == -1);     /* older */
    CHECK(sb_cam_report(&c, "clear 5000", 1060) == -1);    /* from the future */
    CHECK(sb_cam_report(&c, "clear 1010", 1011 + SB_CAM_FRESH_MS) == -1);    /* too late */
    CHECK(sb_cam_report(&c, "clear", 1060) == -1);
    CHECK(sb_cam_report(&c, "clear 1055x", 1060) == -1);
    CHECK(sb_cam_report(&c, "clear 1055\nhand 1056", 1060) == -1);
    CHECK(sb_cam_report(&c, "release 1055", 1060) == -1);
    CHECK(c.rejected == 8);
    CHECK(sb_cam_report(&c, "blind 1055\n", 1060) == 0 && sb_cam_now(&c, 1060) == SB_CAM_BLIND);

    /* A hand is a veto at once and a person after SB_CAM_HAND_MS. */
    CHECK(sb_cam_report(&c, "hand 2000", 2010) == 0 && sb_cam_now(&c, 2010) == SB_CAM_HAND);
    CHECK(!sb_cam_person(&c, 2010));
    CHECK(sb_cam_report(&c, "hand 2200", 2210) == 0 && !sb_cam_person(&c, 2210));
    CHECK(sb_cam_report(&c, "hand 2300", 2310) == 0 && sb_cam_person(&c, 2310));
    /* A "clear" right after it is not believed yet, then it is. */
    CHECK(sb_cam_report(&c, "clear 2400", 2410) == 0 && sb_cam_now(&c, 2410) == SB_CAM_HAND);
    CHECK(sb_cam_report(&c, "clear 2720", 2730) == 0 && sb_cam_now(&c, 2730) == SB_CAM_CLEAR);
    CHECK(!sb_cam_person(&c, 2730));
    /* One picture without it changes nothing; gone for longer does. */
    CHECK(sb_cam_report(&c, "hand 2740", 2750) == 0 && sb_cam_person(&c, 2750));
    CHECK(sb_cam_report(&c, "hand 4000", 4010) == 0 && !sb_cam_person(&c, 4010));
    /* Nothing more from the camera: silence, never the last good word. */
    CHECK(sb_cam_now(&c, 4011 + SB_CAM_FRESH_MS) == SB_CAM_SILENT);

    /* A faster second sender says "clear" all the time. The hand still wins. */
    sb_cam_t two = { 0 };
    int clear = 0, person = 0;
    for (uint64_t t = 10000; t < 15000; t += 10) {
        char line[32];
        snprintf(line, sizeof(line), "clear %llu", (unsigned long long)(t - 5));
        CHECK(sb_cam_report(&two, line, t) == 0);
        if (t % 200 == 0) {
            snprintf(line, sizeof(line), "hand %llu", (unsigned long long)(t - 150));
            CHECK(sb_cam_report(&two, line, t) == 0);
        }
        if (t >= 10000) {
            clear += sb_cam_now(&two, t) == SB_CAM_CLEAR;
            person |= sb_cam_person(&two, t);
            if (t >= 10600) {
                CHECK(sb_cam_person(&two, t));      /* and it stays so */
            }
        }
    }
    CHECK(clear == 0 && person);
}

static void camera_order(void)
{
    /* Reports can arrive out of order. A hand seen from 5000 to 5300 is a
     * person whichever stamp came first. */
    sb_cam_t c = { 0 };
    CHECK(sb_cam_report(&c, "hand 5300", 5310) == 0 && !sb_cam_person(&c, 5310));
    CHECK(sb_cam_report(&c, "hand 5000", 5320) == 0 && sb_cam_person(&c, 5320));
    /* Older and apart from the run: not a part of it. */
    sb_cam_t d = { 0 };
    CHECK(sb_cam_report(&d, "hand 6000", 6010) == 0);
    CHECK(sb_cam_report(&d, "hand 5400", 6020) == 0 && !sb_cam_person(&d, 6020));
    CHECK(sb_cam_report(&d, "hand 6300", 6310) == 0 && sb_cam_person(&d, 6310));

    /* The word is the newest stamp's, not the last to arrive. */
    sb_cam_t e = { 0 };
    CHECK(sb_cam_report(&e, "hand 7000", 7010) == 0);
    CHECK(sb_cam_report(&e, "blind 7100", 7110) == 0 && sb_cam_now(&e, 7110) == SB_CAM_BLIND);
    CHECK(sb_cam_report(&e, "hand 7050", 7120) == 0 && sb_cam_now(&e, 7120) == SB_CAM_BLIND);
    CHECK(!sb_cam_person(&e, 7120));
    /* Same stamp: the hand wins, in either order. */
    sb_cam_t f = { 0 }, g = { 0 };
    CHECK(sb_cam_report(&f, "blind 7200", 7210) == 0 && sb_cam_report(&f, "hand 7200", 7210) == 0);
    CHECK(sb_cam_report(&g, "hand 7200", 7210) == 0 && sb_cam_report(&g, "blind 7200", 7210) == 0);
    CHECK(sb_cam_now(&f, 7210) == SB_CAM_HAND && sb_cam_now(&g, 7210) == SB_CAM_HAND);

    /* The wait before a "clear" counts from the arrival of any veto, an old
     * one included. */
    sb_cam_t h = { 0 };
    CHECK(sb_cam_report(&h, "hand 8000", 8010) == 0);
    CHECK(sb_cam_report(&h, "clear 8100", 8110) == 0);
    CHECK(sb_cam_now(&h, 8010 + SB_CAM_VETO_MS) == SB_CAM_HAND);
    CHECK(sb_cam_now(&h, 8011 + SB_CAM_VETO_MS) == SB_CAM_CLEAR);
    CHECK(sb_cam_report(&h, "blind 8000", 8300) == 0);              /* an old one, arriving late */
    CHECK(sb_cam_now(&h, 8300 + SB_CAM_VETO_MS) == SB_CAM_HAND);    /* the word of the newest stamp */
    CHECK(sb_cam_now(&h, 8301 + SB_CAM_VETO_MS) == SB_CAM_CLEAR);

    /* A veto goes stale like everything else, one millisecond after the limit. */
    sb_cam_t k = { 0 };
    CHECK(sb_cam_report(&k, "hand 9000", 9000) == 0);
    CHECK(sb_cam_now(&k, 9000 + SB_CAM_FRESH_MS) == SB_CAM_HAND);
    CHECK(sb_cam_now(&k, 9001 + SB_CAM_FRESH_MS) == SB_CAM_SILENT);
}

static void visits(void)
{
    sb_roster_t r = empty();
    CHECK(sb_roster_enter_v(&r, "maya", "1234", "0a1b2c3d") == SB_R_OK);
    CHECK(sb_roster_enter_v(&r, "ravi", "5678", "") == SB_R_OK);
    CHECK(sb_roster_enter_v(&r, "zoe", "1111", "0A1B2C3D") == SB_R_FORMAT);   /* lower case only */
    CHECK(sb_roster_enter_v(&r, "zoe", "1111", "0a1b2c3") == SB_R_FORMAT);
    CHECK(sb_roster_enter_v(&r, "zoe", "1111", "0a1b2c3dd") == SB_R_FORMAT);
    CHECK(sb_roster_enter_v(&r, "zoe", "1111", "0a1b2c3g") == SB_R_FORMAT && r.n == 2);
    /* Out with an id works for that visit only, even with the right code. */
    CHECK(sb_roster_leave_v(&r, "maya", "1234", "ffffffff") == SB_R_NOT_IN && r.n == 2);
    CHECK(sb_roster_leave_v(&r, "ravi", "5678", "0a1b2c3d") == SB_R_NOT_IN && r.n == 2);
    CHECK(sb_roster_leave_v(&r, "maya", "9999", "0a1b2c3d") == SB_R_CODE && r.n == 2);
    CHECK(sb_roster_leave_v(&r, "maya", "1234", "0a1b2c3d") == SB_R_OK && r.n == 1);
    /* Without an id, name and code are enough, as before. */
    CHECK(sb_roster_enter_v(&r, "maya", "4321", "11112222") == SB_R_OK);
    CHECK(sb_roster_leave(&r, "maya", "4321") == SB_R_OK && sb_roster_leave_v(&r, "ravi", "5678", NULL) == SB_R_OK);
    CHECK(r.n == 0);
    /* The id is in the record. */
    sb_roster_t back;
    sb_roster_enter_v(&r, "maya", "1234", "0a1b2c3d");
    sb_roster_seal(&r);
    CHECK(sb_roster_load(&back, &r, sizeof(r)) == 0 && !strcmp(back.who[0].visit, "0a1b2c3d"));
    r.who[0].visit[3] = 'Z';                      /* damaged id, good checksum */
    sb_roster_seal(&r);
    CHECK(sb_roster_load(&back, &r, sizeof(r)) == -1 && back.n == 1 && !strcmp(back.who[0].name, SB_UNKNOWN));
}

/* A record written before visits: 16 bytes, 8 x (name 16, code 9), crc. */
static uint32_t crc_of(const void *data, size_t len)
{
    const unsigned char *p = data;
    uint32_t c = 0xffffffffu;
    while (len--) {
        c ^= *p++;
        for (int i = 0; i < 8; i++) {
            c = (c >> 1) ^ (0xedb88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

static void old_files(void)
{
    unsigned char old[220];
    memset(old, 0, sizeof(old));
    uint32_t head[4] = { 0x4d4f4f52u, 1u, 7u, 2u };
    memcpy(old, head, sizeof(head));
    memcpy(old + 16, "maya", 4);
    memcpy(old + 16 + 16, "1234", 4);
    memcpy(old + 16 + 25, "ravi", 4);
    memcpy(old + 16 + 25 + 16, "5678", 4);
    uint32_t crc = crc_of(old, 216);
    memcpy(old + 216, &crc, 4);
    sb_roster_t r;
    CHECK(sb_roster_load(&r, old, sizeof(old)) == 0 && r.n == 2);
    CHECK(!strcmp(r.who[0].name, "maya") && !strcmp(r.who[1].code, "5678") && !r.who[0].visit[0]);
    CHECK(sb_roster_leave(&r, "maya", "1234") == SB_R_OK && r.n == 1);
    old[20] ^= 1;                                   /* a damaged old one is still unknown */
    CHECK(sb_roster_load(&r, old, sizeof(old)) == -1 && r.n == 1 && !strcmp(r.who[0].name, SB_UNKNOWN));
    CHECK(sb_roster_load(&r, old, sizeof(old) - 1) == -1);
}

static void two_copies(void)
{
    sb_roster_t a = empty(), b = empty(), out;
    sb_roster_enter_v(&a, "maya", "1234", "0a1b2c3d");
    sb_roster_enter_v(&a, "ravi", "5678", "");
    b = a;
    /* Same twice, or one only (its names and unknown: the other may have
     * held more), or none. */
    CHECK(sb_roster_merge(&out, &a, 1, &b, 1) == 0 && sb_roster_same(&out, &a));
    CHECK(sb_roster_merge(&out, &a, 1, &b, 0) == 2 && out.n == 3 && !strcmp(out.who[0].name, "maya") &&
          !strcmp(out.who[1].name, "ravi") && !strcmp(out.who[2].name, SB_UNKNOWN));
    CHECK(sb_roster_merge(&out, &a, 0, &b, 1) == 2 && out.n == 3 && !strcmp(out.who[2].name, SB_UNKNOWN));
    sb_roster_t back1;
    CHECK(sb_roster_load(&back1, &out, sizeof(out)) == 0 && back1.n == 3);      /* sealed */
    sb_roster_t one = empty();
    sb_roster_add_unknown(&one);
    CHECK(sb_roster_merge(&out, &one, 1, &b, 0) == 2 && out.n == 1);            /* not twice */
    sb_roster_add_unknown(&one);
    CHECK(one.n == 1);
    sb_roster_t fullone = empty();
    for (int i = 0; i < SB_ROSTER_MAX; i++) {
        char nm[4] = { 'p', (char)('0' + i), 0 };
        sb_roster_enter(&fullone, nm, "1234");
    }
    sb_roster_add_unknown(&fullone);                  /* seven names: the last place is for it */
    CHECK(fullone.n == SB_ROSTER_MAX && !strcmp(fullone.who[0].name, "p0") &&
          !strcmp(fullone.who[SB_ROSTER_MAX - 1].name, SB_UNKNOWN));
    CHECK(sb_roster_merge(&out, &a, 0, &b, 0) == -1 && out.n == 1 && !strcmp(out.who[0].name, SB_UNKNOWN));
    /* They differ: a person too many is safe, one too few is not. */
    CHECK(sb_roster_leave(&b, "ravi", "5678") == SB_R_OK);
    CHECK(sb_roster_merge(&out, &b, 1, &a, 1) == 1 && out.n == 2);
    CHECK(sb_roster_merge(&out, &a, 1, &b, 1) == 1 && out.n == 2);
    CHECK(!strcmp(out.who[0].name, "maya") || !strcmp(out.who[1].name, "maya"));
    CHECK(!strcmp(out.who[0].name, "ravi") || !strcmp(out.who[1].name, "ravi"));
    /* The union can be written and loaded. */
    sb_roster_t back;
    CHECK(sb_roster_load(&back, &out, sizeof(out)) == 0 && back.n == 2);
    /* Too many for one list: somebody. */
    sb_roster_t full = empty(), other = empty();
    for (int i = 0; i < SB_ROSTER_MAX; i++) {
        char n1[4] = { 'p', (char)('0' + i), 0 }, n2[4] = { 'q', (char)('0' + i), 0 };
        sb_roster_enter(&full, n1, "1234");
        sb_roster_enter(&other, n2, "1234");
    }
    CHECK(sb_roster_merge(&out, &full, 1, &other, 1) == 1 && out.n == 1 && !strcmp(out.who[0].name, SB_UNKNOWN));
    /* The same name with other codes: the first copy's person stays, no second one. */
    sb_roster_t c = empty(), d = empty();
    sb_roster_enter_v(&c, "maya", "1234", "0a1b2c3d");
    sb_roster_enter_v(&d, "maya", "4321", "11112222");
    CHECK(sb_roster_merge(&out, &c, 1, &d, 1) == 1 && out.n == 1 && !strcmp(out.who[0].code, "1234"));
}

static void camera_sequences(void)
{
    /* Stamps 1600, 1000, 1400 arriving around 1700: 600 ms of hand. */
    sb_cam_t a = { 0 };
    CHECK(sb_cam_report(&a, "hand 1600", 1650) == 0 && !sb_cam_person(&a, 1650));
    CHECK(sb_cam_report(&a, "hand 1000", 1700) == 0 && !sb_cam_person(&a, 1700));  /* 600 apart: two hands */
    CHECK(sb_cam_report(&a, "hand 1400", 1710) == 0 && sb_cam_person(&a, 1710));
    CHECK(sb_cam_now(&a, 1710) == SB_CAM_HAND);
    /* A hand, a newer blind, then an older hand between: still 300 ms of hand. */
    sb_cam_t b = { 0 };
    CHECK(sb_cam_report(&b, "hand 1000", 1450) == 0);
    CHECK(sb_cam_report(&b, "blind 1400", 1455) == 0 && !sb_cam_person(&b, 1455));
    CHECK(sb_cam_report(&b, "hand 1300", 1460) == 0);
    CHECK(sb_cam_now(&b, 1460) == SB_CAM_BLIND && sb_cam_person(&b, 1460));
    /* Eleven reports, all out of order, 30 ms apart in their stamps. */
    sb_cam_t c = { 0 };
    static const int order[] = { 5, 2, 9, 0, 7, 3, 10, 1, 8, 4, 6 };
    for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
        char line[32];
        snprintf(line, sizeof(line), "hand %d", 3000 + 30 * order[i]);
        CHECK(sb_cam_report(&c, line, 3350 + i) == 0);
    }
    CHECK(sb_cam_person(&c, 3360));
    /* Gaps over SB_CAM_GONE_MS are not one hand, in any order. */
    sb_cam_t d = { 0 };
    CHECK(sb_cam_report(&d, "hand 5800", 5850) == 0 && sb_cam_report(&d, "hand 5100", 5860) == 0);
    CHECK(sb_cam_report(&d, "hand 5450", 5870) == 0 && sb_cam_person(&d, 5870));    /* 350 each: joined */
    sb_cam_t e = { 0 };
    CHECK(sb_cam_report(&e, "hand 5900", 5950) == 0 && sb_cam_report(&e, "hand 5300", 5960) == 0);
    CHECK(!sb_cam_person(&e, 5960));                                                /* 600 apart: separate */
    /* A hand of the past does not make a person of a clear picture. */
    CHECK(sb_cam_report(&e, "clear 5990", 6000) == 0 && !sb_cam_person(&e, 6401));
    /* Equal stamps: after the hold time the hand still wins, in both orders. */
    sb_cam_t f = { 0 }, g = { 0 };
    CHECK(sb_cam_report(&f, "hand 7000", 7010) == 0 && sb_cam_report(&f, "clear 7000", 7020) == 0);
    CHECK(sb_cam_report(&g, "clear 7000", 7010) == 0 && sb_cam_report(&g, "hand 7000", 7020) == 0);
    CHECK(sb_cam_now(&f, 7010 + SB_CAM_VETO_MS + 1) == SB_CAM_HAND);
    CHECK(sb_cam_now(&g, 7020 + SB_CAM_VETO_MS + 1) == SB_CAM_HAND);
    /* One millisecond later in its stamp, the clear wins after the hold time. */
    sb_cam_t h = { 0 };
    CHECK(sb_cam_report(&h, "hand 7000", 7010) == 0 && sb_cam_report(&h, "clear 7001", 7020) == 0);
    CHECK(sb_cam_now(&h, 7010 + SB_CAM_VETO_MS) == SB_CAM_HAND);
    CHECK(sb_cam_now(&h, 7010 + SB_CAM_VETO_MS + 1) == SB_CAM_CLEAR);
}

/* ---- the record on disk, with a failure at every step ---- */

/* A disk in memory. Each file has what is there now (live) and what a power
 * cut would leave (durable): a rename or an unlink is durable only after the
 * directory is synced. Operation number FAIL_AT fails, and with FROM_ON all
 * the ones after it. */
#define NFILES 4
static struct disk {
    struct { char path[32]; int live_ok, dur_ok; sb_roster_t live, dur; } f[NFILES];
    int op, fail_at, from_on;
} dk;

static int file_of(const char *path, int make)
{
    for (int i = 0; i < NFILES; i++) {
        if (!strcmp(dk.f[i].path, path)) {
            return i;
        }
    }
    for (int i = 0; make && i < NFILES; i++) {
        if (!dk.f[i].path[0]) {
            snprintf(dk.f[i].path, sizeof(dk.f[i].path), "%s", path);
            return i;
        }
    }
    return -1;
}

static int fault(void)
{
    int n = dk.op++;
    return n == dk.fail_at || (dk.from_on && n > dk.fail_at);
}

static int m_write(void *ctx, const char *path, const sb_roster_t *r)
{
    (void)ctx;
    int i = file_of(path, 1);
    if (fault()) {
        memset(&dk.f[i].live, 0xa5, sizeof(dk.f[i].live));      /* a torn file */
        dk.f[i].live_ok = 0;
        return -1;
    }
    dk.f[i].live = *r;
    dk.f[i].live_ok = 1;
    return 0;
}

static int m_rename(void *ctx, const char *from, const char *to)
{
    (void)ctx;
    int a = file_of(from, 0), b = file_of(to, 1);
    if (fault() || a < 0) {
        return -1;
    }
    dk.f[b].live = dk.f[a].live;
    dk.f[b].live_ok = dk.f[a].live_ok;
    dk.f[a].live_ok = 0;
    return 0;
}

static int m_sync(void *ctx, const char *path)
{
    (void)ctx; (void)path;
    if (fault()) {
        return -1;
    }
    for (int i = 0; i < NFILES; i++) {
        dk.f[i].dur = dk.f[i].live;
        dk.f[i].dur_ok = dk.f[i].live_ok;
    }
    return 0;
}

static int m_unlink(void *ctx, const char *path)
{
    (void)ctx;
    int i = file_of(path, 0);
    if (fault()) {
        return -1;
    }
    if (i >= 0) {
        dk.f[i].live_ok = 0;
    }
    return 0;
}

static const sb_disk_t mdisk = { m_write, m_rename, m_sync, m_unlink, NULL };

static void put_both(const sb_roster_t *r)
{
    memset(&dk, 0, sizeof(dk));
    sb_roster_t t = *r;
    sb_roster_seal(&t);
    for (int i = 0; i < 2; i++) {
        snprintf(dk.f[i].path, sizeof(dk.f[i].path), i ? "r.2" : "r");
        dk.f[i].live = dk.f[i].dur = t;
        dk.f[i].live_ok = dk.f[i].dur_ok = 1;
    }
    dk.fail_at = -1;
}

/* What a restart reads: live files; after a power cut: durable ones. With the
 * note of an unsaved record, unknown too, as cell.c load() does. */
static sb_roster_t reload(int power_cut, int note)
{
    sb_roster_t c[2], out;
    int ok[2];
    for (int i = 0; i < 2; i++) {
        int k = file_of(i ? "r.2" : "r", 0);
        ok[i] = k >= 0 && (power_cut ? dk.f[k].dur_ok : dk.f[k].live_ok);
        if (ok[i]) {
            const sb_roster_t *p = power_cut ? &dk.f[k].dur : &dk.f[k].live;
            ok[i] = sb_roster_load(&c[i], p, sizeof(*p)) == 0;
        }
    }
    sb_roster_merge(&out, &c[0], ok[0], &c[1], ok[1]);
    if (note) {
        sb_roster_add_unknown(&out);
    }
    return out;
}

static int has(const sb_roster_t *r, const char *name)
{
    for (uint32_t i = 0; i < r->n; i++) {
        if (!strcmp(r->who[i].name, name)) {
            return 1;
        }
    }
    return 0;
}

static void on_disk(void)
{
    sb_roster_t both = empty(), only = empty(), more = empty();
    sb_roster_enter(&both, "maya", "1234");
    sb_roster_enter(&both, "ravi", "5678");
    sb_roster_enter(&only, "ravi", "5678");
    more = both;
    sb_roster_enter(&more, "zoe", "1357");
    int replaced;

    /* Nothing fails: all agree, with and without a power cut. */
    put_both(&both);
    CHECK(sb_store_save(&mdisk, "r", &more, &replaced) == 0 && dk.op == 6 && replaced);
    for (int cut = 0; cut < 2; cut++) {
        sb_roster_t r = reload(cut, 0);
        CHECK(r.n == 3 && has(&r, "zoe"));
    }

    /* Maya signs out, and one step fails: the failing one, or all from there
     * on. Told "stays inside" (negative): both are still on the list after a
     * restart and after a power cut. Told "out" (not negative): ravi is. */
    for (int from_on = 0; from_on < 2; from_on++) {
        for (int step = 0; step < 12; step++) {
            put_both(&both);
            dk.fail_at = step;
            dk.from_on = from_on;
            int rc = sb_store_shrink(&mdisk, "r", &only, &both);
            dk.fail_at = -1;
            for (int cut = 0; cut < 2; cut++) {
                sb_roster_t r = reload(cut, 0);
                if (rc < 0 && (!has(&r, "maya") || !has(&r, "ravi"))) {
                    printf("FAIL maya vanished: step %d from_on %d cut %d rc %d\n", step, from_on, cut, rc);
                    fails++;
                }
                if (!has(&r, "ravi")) {
                    printf("FAIL ravi vanished: step %d from_on %d cut %d\n", step, from_on, cut);
                    fails++;
                }
            }
            if (step >= 6 && !from_on) {
                CHECK(rc == 0);         /* the failure came after, in the write-back: not needed */
            }
            if (step == 5 && !from_on) {
                CHECK(rc == SB_SAVE_LATE);      /* only the last directory sync failed: out */
            }
            if (step == 4) {
                CHECK(rc < 0);          /* the second rename failed */
            }
        }
    }

    /* Zoe comes in and the write fails: strict, any step; then the keeper
     * gives up one copy. Everybody told "inside" before is still there, and
     * unknown with them, with or without the note and after a power cut. */
    for (int from_on = 0; from_on < 2; from_on++) {
        for (int step = 0; step < 6; step++) {
            for (int give_up_fails = 0; give_up_fails < 2; give_up_fails++) {
                put_both(&both);
                dk.fail_at = step;
                dk.from_on = from_on;
                int rc = sb_store_save(&mdisk, "r", &more, &replaced);
                CHECK(rc != 0);
                dk.fail_at = give_up_fails ? dk.op : -1;     /* the unlink fails, too */
                dk.from_on = 0;
                int ul = sb_store_give_up(&mdisk, "r");
                CHECK((ul != 0) == give_up_fails);
                dk.fail_at = -1;
                for (int cut = 0; cut < 2; cut++) {
                    for (int note = 0; note < 2; note++) {
                        sb_roster_t r = reload(cut, note);
                        if (!has(&r, "maya") || !has(&r, "ravi")) {
                            printf("FAIL names lost: step %d from_on %d cut %d note %d\n", step, from_on, cut, note);
                            fails++;
                        }
                        if (!give_up_fails && !has(&r, SB_UNKNOWN)) {
                            printf("FAIL no unknown: step %d from_on %d cut %d note %d\n", step, from_on, cut, note);
                            fails++;
                        }
                    }
                }
                /* A later good write makes everything equal again. */
                CHECK(sb_store_save(&mdisk, "r", &more, &replaced) == 0);
                sb_roster_t r = reload(1, 0);
                CHECK(r.n == 3 && !has(&r, SB_UNKNOWN));
            }
        }
    }
}

/* Astra's two stories, with failures at every step of every request. */
static void two_stories(void)
{
    sb_roster_t seven = empty(), maya_ravi = empty(), only = empty(), more = empty();
    for (int i = 0; i < SB_ROSTER_MAX - 1; i++) {
        char nm[4] = { 'p', (char)('0' + i), 0 };
        sb_roster_enter(&seven, nm, "1234");
    }
    CHECK(sb_roster_enter(&seven, "eighth", "1234") == SB_R_FULL);      /* never admitted */
    sb_roster_enter(&maya_ravi, "maya", "1234");
    sb_roster_enter(&maya_ravi, "ravi", "5678");
    sb_roster_enter(&only, "ravi", "5678");
    more = maya_ravi;
    sb_roster_enter(&more, "zoe", "1357");
    int replaced;

    /* 1: seven inside, a request fails at any step (the eighth cannot come in, the
     * unknown of a camera can): nothing is lost, and unknown is there. */
    sb_roster_t eight = seven;
    sb_roster_seen(&eight);                               /* no-op: somebody is on the list */
    sb_roster_add_unknown(&eight);
    for (int step = 0; step < 6; step++) {
        put_both(&seven);
        dk.fail_at = step;
        dk.from_on = 1;
        CHECK(sb_store_save(&mdisk, "r", &eight, &replaced) != 0);
        dk.fail_at = -1;
        dk.from_on = 0;
        CHECK(sb_store_give_up(&mdisk, "r") == 0);
        for (int cut = 0; cut < 2; cut++) {
            sb_roster_t r = reload(cut, 1);
            CHECK(r.n == SB_ROSTER_MAX && has(&r, "p0") && has(&r, "p6") && has(&r, SB_UNKNOWN));
        }
    }

    /* 2: maya signs out and it fails after the first copy took its name; the
     * write-back fails too; then zoe's sign-in fails. maya is still there. */
    for (int step = 3; step < 5; step++) {         /* before the second rename */
        put_both(&maya_ravi);
        dk.fail_at = step;
        dk.from_on = 1;
        CHECK(sb_store_shrink(&mdisk, "r", &only, &maya_ravi) < 0);
        CHECK(sb_store_save(&mdisk, "r", &more, &replaced) < 0);
        dk.fail_at = -1;
        dk.from_on = 0;
        CHECK(sb_store_give_up(&mdisk, "r") == 0);
        for (int cut = 0; cut < 2; cut++) {
            for (int note = 0; note < 2; note++) {
                sb_roster_t r = reload(cut, note);
                CHECK(has(&r, "maya") && has(&r, "ravi"));
            }
        }
    }
}

static void camera_ring(void)
{
    /* The thinning loses 1000 (it is within 25 ms of 1016, which came first):
     * the run 1000..1300 is still 300 ms of hand. */
    sb_cam_t t3 = { 0 };
    CHECK(sb_cam_report(&t3, "hand 1016", 1320) == 0 && sb_cam_report(&t3, "hand 1000", 1320) == 0);
    CHECK(sb_cam_report(&t3, "hand 1300", 1320) == 0 && sb_cam_person(&t3, 1320));
    /* ...and so are 255 ms (what is left of 300 after both thinnings), but 250 ms are not. */
    sb_cam_t t4 = { 0 };
    CHECK(sb_cam_report(&t4, "hand 1000", 1280) == 0 && sb_cam_report(&t4, "hand 1255", 1280) == 0);
    CHECK(sb_cam_person(&t4, 1280));
    sb_cam_t t5 = { 0 };
    CHECK(sb_cam_report(&t5, "hand 1000", 1280) == 0 && sb_cam_report(&t5, "hand 1250", 1280) == 0);
    CHECK(!sb_cam_person(&t5, 1280));

    /* The reviewer's case through both: hand 1000, 1015, 1020, 1030, 1300 wait in vision's queue
     * until 1818, then a clear. 1000 and 1015 are too old by then; what is left counts. */
    sb_cam_t t6 = { 0 };
    CHECK(sb_cam_report(&t6, "hand 1030", 1818) == 0 && sb_cam_report(&t6, "hand 1300", 1818) == 0);
    CHECK(sb_cam_person(&t6, 1818));

    /* A hand in view for 944 ms, one report every 16 ms (the ring held 16
     * stamps, 240 ms, and never saw it), and at every rate down to one per ms. */
    for (int every = 1; every <= 16; every += 5) {
        sb_cam_t c = { 0 };
        int seen = 0;
        for (uint64_t t = 20000; t <= 20944; t += (uint64_t)every) {
            char line[32];
            snprintf(line, sizeof(line), "hand %llu", (unsigned long long)t);
            CHECK(sb_cam_report(&c, line, t + 5) == 0);
            seen |= sb_cam_person(&c, t + 5);
            if (t >= 20000 + SB_CAM_HAND_MS + SB_CAM_HAND_STEP) {
                CHECK(sb_cam_person(&c, t + 5));
            }
        }
        CHECK(seen);
    }
    /* Run, then 500 ms without a hand, then one picture: still one hand run. */
    sb_cam_t d = { 0 };
    for (uint64_t t = 30000; t <= 30250; t += 2) {
        char line[32];
        snprintf(line, sizeof(line), "hand %llu", (unsigned long long)t);
        sb_cam_report(&d, line, t + 1);
    }
    CHECK(sb_cam_report(&d, "hand 30750", 30751) == 0 && sb_cam_person(&d, 30751));
    CHECK(!sb_cam_person(&d, 30751 + SB_CAM_FRESH_MS));
    /* The ring is not larger than it needs to be: 33 stamps. */
    CHECK(SB_CAM_RING == 33);
    /* Reports in any order, close together: the newest and the first count. */
    sb_cam_t e = { 0 };
    for (int i = 0; i < 400; i++) {
        char line[32];
        snprintf(line, sizeof(line), "hand %d", 40000 + ((i * 37) % 400));
        sb_cam_report(&e, line, 40400);
    }
    CHECK(sb_cam_person(&e, 40400));
}

int main(void)
{
    not_knowing_is_occupied();
    own_code_only();
    survives_storage();
    bad_input();
    unknown_person();
    camera();
    camera_order();
    camera_sequences();
    visits();
    old_files();
    on_disk();
    two_stories();
    camera_ring();
    two_copies();
    printf(fails ? "roster_test: %d FAILED\n" : "roster_test: all passed\n", fails);
    return fails != 0;
}
