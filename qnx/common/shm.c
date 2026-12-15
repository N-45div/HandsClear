/* shm.c - open (and on first use, initialise) the SurgBot shared memory. */
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include "surgbot.h"

const float sb_lat_edges_us[SB_LAT_BINS] = {
    5, 10, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000, 1e30f
};

sb_shm_t *sb_shm_open(void)
{
    int fd = shm_open(SB_SHM_NAME, O_RDWR | O_CREAT, 0666);
    if (fd == -1) {
        perror("shm_open " SB_SHM_NAME);
        return NULL;
    }

    struct stat st;
    if (fstat(fd, &st) == -1) {
        perror("fstat shm");
        close(fd);
        return NULL;
    }
    if ((size_t)st.st_size < sizeof(sb_shm_t)) {
        if (ftruncate(fd, sizeof(sb_shm_t)) == -1) {
            perror("ftruncate shm");
            close(fd);
            return NULL;
        }
    }

    sb_shm_t *shm = mmap(NULL, sizeof(sb_shm_t), PROT_READ | PROT_WRITE,
                         MAP_SHARED, fd, 0);
    close(fd);
    if (shm == MAP_FAILED) {
        perror("mmap shm");
        return NULL;
    }

    /* First process to arrive sets the defaults. A benign race at startup is
     * fine: every racer writes the same values. */
    if (shm->magic != SB_MAGIC || shm->version != SB_VERSION) {
        memset(shm, 0, sizeof(*shm));
        shm->cmd_filter_on = 1;
        shm->cmd_scale_pct = 20;
        shm->cmd_ai_threads = 0;
        shm->version = SB_VERSION;
        __atomic_store_n(&shm->magic, SB_MAGIC, __ATOMIC_RELEASE);
    }
    return shm;
}

const sb_shm_t *sb_shm_open_ro(void)
{
    for (int i = 0; i < 250; i++) {
        int fd = shm_open(SB_SHM_NAME, O_RDONLY, 0);
        if (fd != -1) {
            struct stat st;
            if (fstat(fd, &st) == 0 && (size_t)st.st_size >= sizeof(sb_shm_t)) {
                const sb_shm_t *shm = mmap(NULL, sizeof(sb_shm_t), PROT_READ,
                                           MAP_SHARED, fd, 0);
                close(fd);
                if (shm == MAP_FAILED) {
                    perror("mmap ro shm");
                    return NULL;
                }
                return shm;
            }
            close(fd);
        }
        usleep(20000);
    }
    fprintf(stderr, "shm_open ro %s: not ready\n", SB_SHM_NAME);
    return NULL;
}

sb_ai_shm_t *sb_ai_shm_open(int rw)
{
    int fd = rw ? shm_open(SB_AI_SHM_NAME, O_RDWR | O_CREAT, 0640)
                : shm_open(SB_AI_SHM_NAME, O_RDONLY, 0);
    if (fd == -1) {
        if (rw) {
            perror("shm_open " SB_AI_SHM_NAME);
        }
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) == -1) {
        if (rw) {
            perror("fstat ai shm");
        }
        close(fd);
        return NULL;
    }
    if ((size_t)st.st_size < sizeof(sb_ai_shm_t)) {
        if (!rw || ftruncate(fd, sizeof(sb_ai_shm_t)) == -1) {
            if (rw) {
                perror("ftruncate ai shm");
            }
            close(fd);
            return NULL;
        }
    }
    sb_ai_shm_t *ai = mmap(NULL, sizeof(sb_ai_shm_t),
                           rw ? (PROT_READ | PROT_WRITE) : PROT_READ,
                           MAP_SHARED, fd, 0);
    close(fd);
    if (ai == MAP_FAILED) {
        if (rw) {
            perror("mmap ai shm");
        }
        return NULL;
    }
    return ai;
}

sb_sim_shm_t *sb_sim_shm_open(void)
{
    int fd = shm_open(SB_SIM_SHM_NAME, O_RDWR | O_CREAT, 0600);
    if (fd == -1) {
        perror("shm_open " SB_SIM_SHM_NAME);
        return NULL;
    }
    struct stat st;
    if (fstat(fd, &st) == -1) {
        perror("fstat sim shm");
        close(fd);
        return NULL;
    }
    if ((size_t)st.st_size < sizeof(sb_sim_shm_t)) {
        if (ftruncate(fd, sizeof(sb_sim_shm_t)) == -1) {
            perror("ftruncate sim shm");
            close(fd);
            return NULL;
        }
    }
    sb_sim_shm_t *sim = mmap(NULL, sizeof(sb_sim_shm_t), PROT_READ | PROT_WRITE,
                             MAP_SHARED, fd, 0);
    close(fd);
    if (sim == MAP_FAILED) {
        perror("mmap sim shm");
        return NULL;
    }
    return sim;
}
