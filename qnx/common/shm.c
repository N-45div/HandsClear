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
