/* lease.c - controller ownership and the safety-release lease (see lease.h). */
#include <stddef.h>

#include "lease.h"

int sb_lease_xchg(sb_lease_t *l, const void *h, int pid)
{
    if (l->ctl != NULL && l->ctl != h) {
        return -1;
    }
    l->ctl = h;
    l->ctl_pid = pid;
    return 0;
}

void sb_lease_hold(sb_lease_t *l, int safety_bit)
{
    if (safety_bit) {
        l->safety = NULL;
        l->safety_pid = 0;
    }
}

void sb_lease_release(sb_lease_t *l, const void *h, int pid, int safety_bit)
{
    if (safety_bit) {
        l->safety = h;
        l->safety_pid = pid;
    }
}

unsigned sb_lease_close(sb_lease_t *l, const void *h)
{
    unsigned lost = 0;
    if (h == NULL) {
        return 0;
    }
    if (l->ctl == h) {
        l->ctl = NULL;
        l->ctl_pid = 0;
        lost |= SB_LEASE_CTL_LOST;
    }
    if (l->safety == h) {
        l->safety = NULL;
        l->safety_pid = 0;
        lost |= SB_LEASE_SAFETY_LOST;
    }
    return lost;
}
