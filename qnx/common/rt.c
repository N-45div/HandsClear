/* rt.c - small real-time helpers shared by the SurgBot processes. */
#include <errno.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#include "surgbot.h"

uint64_t sb_now_ns(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

/* Set the calling thread's scheduling policy and priority. */
int sb_set_prio(int policy, int prio)
{
    struct sched_param sp;
    memset(&sp, 0, sizeof(sp));
    sp.sched_priority = prio;
    int rc = pthread_setschedparam(pthread_self(), policy, &sp);
    if (rc != 0) {
        fprintf(stderr, "pthread_setschedparam(prio %d): %s\n", prio, strerror(rc));
        return -1;
    }
    return 0;
}

/* Seqlock writer side: readers retry while the counter is odd. */
void sb_seq_write_begin(volatile uint32_t *seq)
{
    uint32_t s = __atomic_load_n(seq, __ATOMIC_RELAXED);
    /* A replacement writer may inherit an unfinished (odd) sequence. */
    __atomic_store_n(seq, s + 1u + (s & 1u), __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_RELEASE);
}

void sb_seq_write_end(volatile uint32_t *seq)
{
    uint32_t s = __atomic_load_n(seq, __ATOMIC_RELAXED);
    __atomic_store_n(seq, s + 1, __ATOMIC_RELEASE);
}

int sb_lat_bin(float us)
{
    for (int i = 0; i < SB_LAT_BINS; i++) {
        if (us < sb_lat_edges_us[i]) {
            return i;
        }
    }
    return SB_LAT_BINS - 1;
}
