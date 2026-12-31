// k15_fft.h: Shared seqlock FFT shared-memory format for FiiO K15+
// Separate single-writer buffers avoid producer contention between Spotify and USB DAC modes.

#ifndef K15_FFT_H
#define K15_FFT_H

#include <fcntl.h>
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#define FFT_SHM_SPOT_PATH "/dev/shm/k15-fft.bin"
#define FFT_SHM_USB_PATH  "/dev/shm/k15-fft-usb.bin"
#define FFT_BANDS         64
#define FFT_MAGIC         0x4B313553u // "K15S"

typedef struct {
    uint32_t magic;
    volatile uint32_t seq; // Even = stable, Odd = writer updating
    uint64_t ts_ms;
    float left_db;
    float right_db;
    float bands_l[FFT_BANDS];
    float bands_r[FFT_BANDS];
} k15_fft_shm_t;

static inline k15_fft_shm_t *k15_fft_open_writer(const char *path) {
    int fd = open(path, O_RDWR | O_CREAT | O_CLOEXEC, 0644);
    if (fd < 0) return NULL;
    if (ftruncate(fd, (off_t)sizeof(k15_fft_shm_t)) != 0) {
        close(fd);
        return NULL;
    }
    void *m = mmap(NULL, sizeof(k15_fft_shm_t), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return NULL;
    k15_fft_shm_t *shm = (k15_fft_shm_t *)m;
    if (shm->magic != FFT_MAGIC) {
        memset(shm, 0, sizeof(*shm));
        for (int i = 0; i < FFT_BANDS; i++) {
            shm->bands_l[i] = -72.0f;
            shm->bands_r[i] = -72.0f;
        }
        shm->left_db = -100.0f;
        shm->right_db = -100.0f;
        __sync_synchronize();
        shm->magic = FFT_MAGIC;
    }
    return shm;
}

static inline const k15_fft_shm_t *k15_fft_open_reader(const char *path) {
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return NULL;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || sb.st_size < (off_t)sizeof(k15_fft_shm_t)) {
        close(fd);
        return NULL;
    }
    void *m = mmap(NULL, sizeof(k15_fft_shm_t), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return NULL;
    return (const k15_fft_shm_t *)m;
}

static inline void k15_fft_publish(k15_fft_shm_t *shm, uint64_t ts_ms,
                                   float left_db, float right_db,
                                   const float *bl, const float *br) {
    if (!shm) return;
    uint32_t s = (shm->seq + 1u) | 1u; // odd = writing
    shm->seq = s;
    __sync_synchronize();
    shm->magic = FFT_MAGIC;
    shm->ts_ms = ts_ms;
    shm->left_db = left_db;
    shm->right_db = right_db;
    memcpy(shm->bands_l, bl, sizeof(shm->bands_l));
    memcpy(shm->bands_r, br, sizeof(shm->bands_r));
    __sync_synchronize();
    shm->seq = s + 1u; // even = consistent
}

static inline int k15_fft_read_snapshot(const k15_fft_shm_t *shm, k15_fft_shm_t *out) {
    if (!shm || !out) return 0;
    for (int attempt = 0; attempt < 4; attempt++) {
        uint32_t s1 = shm->seq;
        if (s1 & 1u) continue; // writer in progress
        __sync_synchronize();
        memcpy(out, shm, sizeof(*out));
        __sync_synchronize();
        uint32_t s2 = shm->seq;
        if (s1 == s2 && out->magic == FFT_MAGIC) {
            for (int i = 0; i < FFT_BANDS; i++) {
                if (!isfinite(out->bands_l[i]) || out->bands_l[i] < -72.0f) out->bands_l[i] = -72.0f;
                else if (out->bands_l[i] > 0.0f) out->bands_l[i] = 0.0f;
                if (!isfinite(out->bands_r[i]) || out->bands_r[i] < -72.0f) out->bands_r[i] = -72.0f;
                else if (out->bands_r[i] > 0.0f) out->bands_r[i] = 0.0f;
            }
            return 1;
        }
    }
    return 0;
}

#endif // K15_FFT_H
