/*
 * lease_test.c - self-test for the controller ownership and safety-release
 * lease that devarm ties to its clients' connections (common/lease.c).
 * Plain C: runs on the QNX target and builds with any host gcc as well.
 *
 *   1. one controller at a time; the next one gets in once the first closed
 *   2. the safety release is a lease: closing that handle brings the hold back
 *   3. a hold set in the meantime ends the lease (nothing left to hand back)
 *   4. unrelated handles closing change nothing
 */
#include <stdio.h>
#include <string.h>

#include "lease.h"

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
    sb_lease_t l;
    /* stand-ins for OCBs: only their addresses matter */
    int armctl = 0, armctl2 = 0, safetymon = 0, safetymon2 = 0, telemetry = 0;

    /* 1. controller ownership */
    memset(&l, 0, sizeof l);
    check(sb_lease_xchg(&l, &armctl, 100) == 0, "first controller is accepted");
    check(sb_lease_xchg(&l, &armctl, 100) == 0, "and stays accepted on every cycle");
    check(sb_lease_xchg(&l, &armctl2, 101) == -1, "a second controller is refused");
    check(l.ctl == &armctl && l.ctl_pid == 100, "the refused one did not take over");
    check(sb_lease_close(&l, &armctl2) == 0, "the refused one closing loses nothing");
    check(sb_lease_close(&l, &armctl) == SB_LEASE_CTL_LOST, "controller closing: command lost");
    check(l.ctl == NULL, "no controller afterwards");
    check(sb_lease_xchg(&l, &armctl2, 101) == 0, "a restarted controller is accepted");
    check(sb_lease_close(&l, &armctl) == 0, "a stale close of the old handle loses nothing");

    /* 2. safety lease */
    memset(&l, 0, sizeof l);
    check(sb_lease_close(&l, &safetymon) == 0, "no release yet: closing loses nothing");
    sb_lease_release(&l, &safetymon, 200, 0);
    check(l.safety == NULL, "releasing other hold bits takes no lease");
    sb_lease_release(&l, &safetymon, 200, 1);
    check(l.safety == &safetymon && l.safety_pid == 200, "releasing the safety hold takes the lease");
    check(sb_lease_close(&l, &telemetry) == 0, "another client closing keeps the lease");
    check(sb_lease_close(&l, &safetymon) == SB_LEASE_SAFETY_LOST,
          "the safety monitor's handle closing: hold comes back");
    check(sb_lease_close(&l, &safetymon) == 0, "only once");

    /* 3. a hold ends the lease */
    memset(&l, 0, sizeof l);
    sb_lease_release(&l, &safetymon, 200, 1);
    sb_lease_hold(&l, 0);
    check(l.safety == &safetymon, "an E-stop hold leaves the lease alone");
    sb_lease_hold(&l, 1);
    check(l.safety == NULL, "a safety hold ends the lease");
    check(sb_lease_close(&l, &safetymon) == 0, "closing after that loses nothing");

    /* the newest release carries the lease */
    sb_lease_release(&l, &safetymon, 200, 1);
    sb_lease_release(&l, &safetymon2, 201, 1);
    check(sb_lease_close(&l, &safetymon) == 0, "an older releaser closing keeps the arm free");
    check(sb_lease_close(&l, &safetymon2) == SB_LEASE_SAFETY_LOST, "the newest releaser closing holds it");

    /* 4. one handle can hold both rights (devarm tested on its own) */
    memset(&l, 0, sizeof l);
    sb_lease_xchg(&l, &armctl, 100);
    sb_lease_release(&l, &armctl, 100, 1);
    check(sb_lease_close(&l, &armctl) == (SB_LEASE_CTL_LOST | SB_LEASE_SAFETY_LOST),
          "a handle with both rights loses both");
    check(sb_lease_close(&l, NULL) == 0, "NULL handle is ignored");

    printf("%s\n", fails ? "LEASE TEST FAILED" : "lease test passed");
    return fails ? 1 : 0;
}
