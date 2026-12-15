/*
 * aiload.c - best-effort "AI vision" workload.
 *
 * Each worker runs a small convolutional network (3x3 conv with 8 filters,
 * ReLU, 2x2 max-pool, fully connected layer) over a synthetic 96x96 frame,
 * as a stand-in for on-target surgical-scene inference. Workers run at
 * SB_PRIO_AI with round-robin scheduling, so they soak up every idle CPU
 * cycle but can never delay the controller or the safety monitor.
 *
 * The number of active workers is set from the dashboard (shm->cmd_ai_threads).
 */
#include <math.h>
#include <pthread.h>
#include <sched.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <sys/mman.h>

#include "surgbot.h"

#define MAX_WORKERS 8
#define IMG   96
#define NF    8
#define POOL  (IMG / 2)
#define NOUT  10

static const sb_shm_t *shm;
static sb_ai_shm_t *ai_shm;
static float conv_w[NF][3][3];
static float fc_w[NOUT][NF * POOL * POOL];

typedef struct {
    int   idx;
    float frame[IMG][IMG];
    float fmap[NF][IMG][IMG];
    float pooled[NF * POOL * POOL];
} worker_t;

static worker_t workers[MAX_WORKERS];

static void make_frame(worker_t *w, unsigned seed)
{
    /* Synthetic scene: smooth gradient with a bright moving blob. */
    float cx = (float)(seed % IMG), cy = (float)((seed * 7u) % IMG);
    for (int y = 0; y < IMG; y++) {
        for (int x = 0; x < IMG; x++) {
            float dx = (float)x - cx, dy = (float)y - cy;
            w->frame[y][x] = 0.2f * (float)x / IMG + expf(-(dx * dx + dy * dy) / 120.0f);
        }
    }
}

static int infer(worker_t *w)
{
    for (int f = 0; f < NF; f++) {
        for (int y = 1; y < IMG - 1; y++) {
            for (int x = 1; x < IMG - 1; x++) {
                float s = 0.0f;
                for (int ky = -1; ky <= 1; ky++) {
                    for (int kx = -1; kx <= 1; kx++) {
                        s += conv_w[f][ky + 1][kx + 1] * w->frame[y + ky][x + kx];
                    }
                }
                w->fmap[f][y][x] = s > 0.0f ? s : 0.0f;
            }
        }
    }
    int k = 0;
    for (int f = 0; f < NF; f++) {
        for (int y = 0; y < POOL; y++) {
            for (int x = 0; x < POOL; x++) {
                float a = w->fmap[f][2 * y][2 * x], b = w->fmap[f][2 * y][2 * x + 1];
                float c = w->fmap[f][2 * y + 1][2 * x], d = w->fmap[f][2 * y + 1][2 * x + 1];
                float m = a > b ? a : b;
                m = m > c ? m : c;
                w->pooled[k++] = m > d ? m : d;
            }
        }
    }
    int best = 0;
    float best_v = -1e30f;
    for (int o = 0; o < NOUT; o++) {
        float s = 0.0f;
        for (int i = 0; i < NF * POOL * POOL; i++) {
            s += fc_w[o][i] * w->pooled[i];
        }
        if (s > best_v) {
            best_v = s;
            best = o;
        }
    }
    return best;
}

static void *worker_main(void *arg)
{
    worker_t *w = arg;
    char name[32];
    snprintf(name, sizeof(name), "ai-worker-%d", w->idx);
    sb_thread_name(name);
    sb_set_prio(SCHED_RR, SB_PRIO_AI);
    unsigned frame_no = (unsigned)w->idx * 13u;
    volatile int sink = 0;
    for (;;) {
        if (w->idx < shm->cmd_ai_threads) {
            make_frame(w, frame_no++);
            sink += infer(w);
            __atomic_add_fetch(&ai_shm->ai_inferences, 1, __ATOMIC_RELAXED);
        } else {
            usleep(20000);
        }
    }
    return NULL;
}

int main(void)
{
    sb_log_init("aiload");
    sb_thread_name("ai-main");

    shm = sb_shm_open_ro();
    ai_shm = sb_ai_shm_open(1);
    if (shm == NULL || ai_shm == NULL) {
        return 1;
    }
    /* Fault in and lock all worker buffers now, so switching the AI on later
     * does not page-fault megabytes at once while the controller runs. */
    if (mlockall(MCL_CURRENT | MCL_FUTURE) == -1) {
        perror("aiload: mlockall (continuing)");
    }
    unsigned s = 1u;
    for (int f = 0; f < NF; f++) {
        for (int i = 0; i < 9; i++) {
            s = s * 1103515245u + 12345u;
            conv_w[f][i / 3][i % 3] = ((float)(s >> 16 & 0x7fff) / 16384.0f) - 1.0f;
        }
    }
    for (int o = 0; o < NOUT; o++) {
        for (int i = 0; i < NF * POOL * POOL; i++) {
            s = s * 1103515245u + 12345u;
            fc_w[o][i] = (((float)(s >> 16 & 0x7fff) / 16384.0f) - 1.0f) * 0.01f;
        }
    }

    for (int i = 0; i < MAX_WORKERS; i++) {
        workers[i].idx = i;
        pthread_t t;
        if (pthread_create(&t, NULL, worker_main, &workers[i]) != 0) {
            perror("pthread_create");
            return 1;
        }
    }
    sb_set_prio(SCHED_RR, SB_PRIO_AI);
    sb_log(SLOG2_INFO, "%d workers ready at priority %d (round-robin)", MAX_WORKERS, SB_PRIO_AI);

    uint32_t active = 0;
    for (;;) {
        int n = shm->cmd_ai_threads;
        uint32_t want = (uint32_t)(n < 0 ? 0 : (n > MAX_WORKERS ? MAX_WORKERS : n));
        __atomic_store_n(&ai_shm->ai_threads, want, __ATOMIC_RELAXED);
        if (want != active) {
            active = want;
            sb_log(SLOG2_INFO, "%u of %d workers running", active, MAX_WORKERS);
        }
        usleep(100000);
    }
}
