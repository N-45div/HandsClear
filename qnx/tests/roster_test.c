/* roster_test.c - the who-is-inside rules. Runs on the build machine too. */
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
    for (int i = 0; i < SB_ROSTER_MAX; i++) {
        char name[4] = { 'p', (char)('0' + i), 0 };
        CHECK(sb_roster_enter(&r, name, "1234") == SB_R_OK);
    }
    CHECK(sb_roster_enter(&r, "late", "1234") == SB_R_FULL && r.n == SB_ROSTER_MAX);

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

int main(void)
{
    not_knowing_is_occupied();
    own_code_only();
    survives_storage();
    bad_input();
    unknown_person();
    camera();
    camera_order();
    printf(fails ? "roster_test: %d FAILED\n" : "roster_test: all passed\n", fails);
    return fails != 0;
}
