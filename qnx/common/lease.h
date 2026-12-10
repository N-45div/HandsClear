/*
 * lease.h - who may move the arm, tied to each client's open connection.
 *
 * A QNX resource manager is told by the kernel when a client's connection
 * closes, whether the client called close() or simply died. devarm uses
 * that to bind two rights to the open handle (OCB) of the process holding
 * them:
 *
 *   controller  the handle that sends joint commands (DCMD_SB_XCHG). Only one
 *               handle at a time; a second process is refused. When the handle
 *               closes, the command is frozen at the measured position.
 *   safety      the handle that released SB_HOLD_SAFETY. The release is a
 *               lease: when that handle closes, the hold comes back, so the
 *               arm does not stay free once its safety monitor is gone.
 *               (QNX cleans up a killed process at the priority of whoever
 *               sent the signal, so that is how urgently the close arrives.)
 *
 * Plain C with no QNX calls, so tests/lease_test.c runs anywhere.
 */
#ifndef SB_LEASE_H
#define SB_LEASE_H

typedef struct {
    const void *ctl;         /* handle that owns the command stream, or NULL */
    int         ctl_pid;
    const void *safety;      /* handle that released the safety hold, or NULL */
    int         safety_pid;
} sb_lease_t;

/* What sb_lease_close() tells the driver to do. */
#define SB_LEASE_CTL_LOST     0x1u   /* freeze the command */
#define SB_LEASE_SAFETY_LOST  0x2u   /* put the safety hold back */

/* A joint command arrived on handle h. Returns 0 if h is (or now becomes)
 * the controller, -1 if another open handle already is. */
int sb_lease_xchg(sb_lease_t *l, const void *h, int pid);

/* Somebody set hold bits. If the safety hold is among them the lease is over:
 * the arm is already held, nothing is left to hand back. */
void sb_lease_hold(sb_lease_t *l, int safety_bit);

/* Handle h cleared hold bits. If the safety hold is among them, h now
 * carries the lease. */
void sb_lease_release(sb_lease_t *l, const void *h, int pid, int safety_bit);

/* Handle h closed. Returns SB_LEASE_* bits for what was lost with it. */
unsigned sb_lease_close(sb_lease_t *l, const void *h);

#endif /* SB_LEASE_H */
