/*
 * vcpu_spin.c - keep virtual CPUs awake (virtual machines only).
 *
 * On a nested virtual machine (QNX in QEMU/KVM inside WSL2, on Hyper-V) an
 * idle CPU executes HLT, and waking it for the next timer interrupt has to go
 * through two hypervisors. That adds a large, host-dependent delay to every
 * wake-up and has nothing to do with QNX itself.
 *
 * This starts one thread per CPU, each pinned to its CPU with a runmask, at
 * priority 1 (the lowest a user thread can have). Every other SurgBot thread
 * preempts it instantly, so it only ever runs instead of the idle thread.
 *
 * Do NOT run this on real hardware: there the idle thread is the right thing
 * and spinning only burns power.
 *
 * usage: vcpu_spin [-n ncpus]
 */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/neutrino.h>
#include <sys/syspage.h>

static inline void cpu_relax(void)
{
#if defined(__x86_64__)
    __asm__ volatile("pause");
#elif defined(__aarch64__)
    __asm__ volatile("yield");
#endif
}

static void *spin(void *arg)
{
    unsigned cpu = (unsigned)(uintptr_t)arg;
    if (ThreadCtl(_NTO_TCTL_RUNMASK, (void *)(uintptr_t)(1u << cpu)) == -1) {
        fprintf(stderr, "vcpu_spin: runmask cpu %u: %s\n", cpu, strerror(errno));
    }
    for (;;) {
        cpu_relax();
    }
    return NULL;
}

int main(int argc, char **argv)
{
    unsigned ncpu = _syspage_ptr->num_cpu;
    int opt;
    while ((opt = getopt(argc, argv, "n:")) != -1) {
        switch (opt) {
        case 'n': {
            unsigned n = (unsigned)atoi(optarg);
            if (n >= 1 && n < ncpu) {
                ncpu = n;
            }
            break;
        }
        default:
            fprintf(stderr, "usage: %s [-n ncpus]\n", argv[0]);
            return 1;
        }
    }
    if (ncpu > 32) {
        ncpu = 32;
    }

    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setinheritsched(&attr, PTHREAD_EXPLICIT_SCHED);
    pthread_attr_setschedpolicy(&attr, SCHED_FIFO);
    struct sched_param sp = { .sched_priority = 1 };
    pthread_attr_setschedparam(&attr, &sp);

    for (unsigned i = 0; i < ncpu; i++) {
        pthread_t t;
        int rc = pthread_create(&t, &attr, spin, (void *)(uintptr_t)i);
        if (rc != 0) {
            fprintf(stderr, "vcpu_spin: thread %u: %s\n", i, strerror(rc));
            return 1;
        }
    }
    printf("vcpu_spin: keeping %u CPU(s) awake at priority 1\n", ncpu);
    fflush(stdout);
    pause();
    return 0;
}
