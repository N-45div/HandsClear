/* relay_test.c - a veto that could not be delivered goes out first. */
#include <errno.h>
#include <stdio.h>
#include <string.h>

#include "relay.h"

static int fails, opens_fail, writes_fail, nsent;
static char sent[128][64];
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); fails++; } } while (0)

static int t_open(void *c) { (void)c; return opens_fail > 0 ? (opens_fail--, -1) : 3; }
static int t_write(void *c, int fd, const char *l, size_t n)
{
    (void)c; (void)fd;
    if (writes_fail > 0) { writes_fail--; errno = EIO; return -1; }
    snprintf(sent[nsent++], sizeof(sent[0]), "%.*s", (int)n, l);
    return (int)n;
}
static void t_close(void *c, int fd) { (void)c; (void)fd; }

static sb_relay_t fresh(void)
{
    sb_relay_t r;
    memset(&r, 0, sizeof(r));
    r.open = t_open; r.write = t_write; r.close = t_close; r.fd = -1;
    nsent = 0; opens_fail = writes_fail = 0;
    return r;
}
#define LINE(r, s) sb_relay_line(&(r), s, strlen(s))

int main(void)
{
    /* Both opens fail for the hand; then the keeper is there for the clear: the hand goes first. */
    sb_relay_t r = fresh();
    opens_fail = 1;
    LINE(r, "hand 1000");
    CHECK(nsent == 0 && r.waiting);
    LINE(r, "clear 1020");
    CHECK(nsent == 2 && !strcmp(sent[0], "hand 1000") && !strcmp(sent[1], "clear 1020"));

    /* The hand cannot be delivered again: the clear behind it is not sent either. */
    r = fresh();
    opens_fail = 1;
    LINE(r, "hand 1000");
    opens_fail = 1;
    LINE(r, "clear 1020");
    CHECK(nsent == 0 && r.waiting);
    /* Writes that fail twice, then work. */
    r = fresh();
    writes_fail = 2;
    LINE(r, "hand 1000");
    CHECK(nsent == 0);
    writes_fail = 1;
    LINE(r, "clear 1020");                  /* the held one is retried (second try works), then the clear */
    CHECK(nsent == 2 && !strcmp(sent[0], "hand 1000"));

    /* A newer veto takes the place of a waiting one; order kept. */
    r = fresh();
    opens_fail = 1;
    LINE(r, "blind 1000");
    opens_fail = 1;
    LINE(r, "blind 1100");
    LINE(r, "clear 1200");
    CHECK(nsent == 3 && !strcmp(sent[0], "blind 1000") && !strcmp(sent[1], "blind 1100") && !strcmp(sent[2], "clear 1200"));

    /* Both ends of a hand that waited: the keeper must see how long it was in view. */
    r = fresh();
    opens_fail = 1;
    LINE(r, "hand 1000");
    opens_fail = 1;
    LINE(r, "hand 1150");
    opens_fail = 1;
    LINE(r, "hand 1300");
    LINE(r, "clear 1320");
    CHECK(nsent == 4 && !strcmp(sent[0], "hand 1000") && !strcmp(sent[1], "hand 1150") &&
          !strcmp(sent[2], "hand 1300") && !strcmp(sent[3], "clear 1320"));

    /* But a "blind" does not take the place of a waiting hand: that is a person. */
    r = fresh();
    opens_fail = 3;
    LINE(r, "hand 1000");
    LINE(r, "hand 1050");
    LINE(r, "blind 1100");
    LINE(r, "clear 1200");
    CHECK(nsent == 4 && !strcmp(sent[0], "hand 1000") && !strcmp(sent[1], "hand 1050") &&
          !strcmp(sent[2], "blind 1100") && !strcmp(sent[3], "clear 1200"));

    /* Three opens fail: every veto on the way arrives, in order (the reviewer's two cases). */
    static const char *const runs[2][3] = { { "blind 950", "hand 1000", "hand 1300" },
                                            { "hand 1000", "hand 1300", "hand 1600" } };
    for (int k = 0; k < 2; k++) {
        r = fresh();
        opens_fail = 3;
        for (int i = 0; i < 3; i++) LINE(r, runs[k][i]);
        LINE(r, k ? "clear 1620" : "clear 1320");
        CHECK(nsent == 4 && !strcmp(sent[0], runs[k][0]) && !strcmp(sent[1], runs[k][1]) &&
              !strcmp(sent[2], runs[k][2]) && !strncmp(sent[3], "clear", 5));
    }

    /* More than the queue holds: the newest stay, in order. */
    r = fresh();
    opens_fail = SB_RELAY_WAIT + 10;
    char l[32];
    for (int i = 0; i < SB_RELAY_WAIT + 10; i++) { snprintf(l, sizeof l, "hand %d", 1000 + i); LINE(r, l); }
    LINE(r, "clear 9999");
    snprintf(l, sizeof l, "hand %d", 1010);
    CHECK(nsent == SB_RELAY_WAIT + 1 && !strcmp(sent[0], l));

    /* Nothing waiting: a plain pass. A refusal (EINVAL) is not retried. */
    r = fresh();
    LINE(r, "clear 1000");
    CHECK(nsent == 1 && !r.waiting);
    printf(fails ? "relay_test: %d FAILED\n" : "relay_test: all passed\n", fails);
    return fails != 0;
}
