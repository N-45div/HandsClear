/*
 * proto_test.c - self-test for the arm serial protocol (sbproto.h).
 * Plain C: runs on the QNX target and builds with any host gcc as well.
 *
 *   1. J lines are built with a valid checksum and parse back exactly
 *   2. a known vector matches host/tools/armlink.py byte for byte
 *   3. corrupted, truncated and oversized lines are rejected
 *   4. S frames parse into the right fields
 */
#include <stdio.h>
#include <string.h>

#include "sbproto.h"

static int fails;

static void check(int ok, const char *what)
{
    printf("%s  %s\n", ok ? "ok  " : "FAIL", what);
    if (!ok) {
        fails++;
    }
}

int main(void)
{
    char buf[SBP_LINE_MAX];
    long v[8];

    /* 1. build and parse back a J line */
    int16_t s[SBP_NSERVO] = { 900, 1234, 0, 1800 };
    size_t n = sbp_make_j(buf, sizeof buf, 70001u, s);   /* seq wraps to 16 bits */
    int body = n ? sbp_check(buf, n - 1) : -1;
    check(n > 0 && buf[n - 1] == '\n' && body > 0, "J line built with a valid checksum");
    int k = body > 0 ? sbp_ints(buf, (size_t)body, v, 8) : -1;
    check(k == 5 && v[0] == 70001 % 65536 && v[1] == 900 && v[2] == 1234 && v[3] == 0 &&
          v[4] == 1800, "J fields parse back exactly");

    /* 2. known vector, shared with armlink.py selftest */
    int16_t c[SBP_NSERVO] = { 900, 900, 900, 900 };
    n = sbp_make_j(buf, sizeof buf, 1, c);
    printf("      vector: %s", buf);
    check(strcmp(buf, "J,1,900,900,900,900*57\n") == 0, "known vector J,1,900,900,900,900*57");

    /* 3. rejects */
    char bad[SBP_LINE_MAX];
    memcpy(bad, buf, n + 1);
    bad[4] = '8';                                   /* 900 -> 800 in servo 1 */
    check(sbp_check(bad, n - 1) < 0, "one changed digit is rejected");
    check(sbp_check("J,1,900*", 8) < 0, "truncated checksum is rejected");
    check(sbp_check("J,1,900,900,900,900", 19) < 0, "line without checksum is rejected");
    check(sbp_check("J,1,900,900,900,900*57\r", 23) > 0, "CRLF line ending accepted");
    char big[200];
    memset(big, '1', sizeof big);
    big[0] = 'J';
    check(sbp_check(big, sizeof big) < 0, "oversized line is rejected");
    check(sbp_ints("J,1,,3", 6, v, 8) < 0, "empty field is rejected");
    check(sbp_ints("J,1,2x", 6, v, 8) < 0, "non-digit field is rejected");
    check(sbp_ints("J,1,2,3", 7, v, 2) < 0, "too many fields is rejected");
    check(sbp_make_j(buf, 10, 1, c) == 0, "short buffer: J line not built");

    /* 4. S frame */
    const char *sl = "S,12,3456,900,880,910,1500,-1000,0,25,1000,1,66,11,2";
    size_t sn = strlen(sl);
    char line[SBP_LINE_MAX];
    memcpy(line, sl, sn);
    size_t ln = sbp_finish(line, sn, sizeof line);
    sbp_status_t st;
    body = ln ? sbp_check(line, ln - 1) : -1;
    check(body == (int)sn && sbp_parse_status(line, (size_t)body, &st) == 0,
          "S frame checks and parses");
    check(st.seq == 12 && st.ms == 3456 && st.servo[0] == 900 && st.servo[3] == 1500 &&
          st.joy[0] == -1000 && st.joy[3] == 1000 && st.btn == 1 &&
          st.flags == (SBP_F_LATCHED | SBP_F_WAITING) && st.jseq == 11 && st.bad == 2,
          "S fields land in the right place");
    check(sbp_parse_status("S,1,2,3", 7, &st) < 0, "short S frame is rejected");

    printf("%s\n", fails ? "PROTO TEST FAILED" : "proto test passed");
    return fails ? 1 : 0;
}
