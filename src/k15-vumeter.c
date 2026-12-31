// k15-vumeter: Bit-perfect S24_3LE stereo PCM passthrough + real-time VU meter (a644)
// + on-demand 50 fps STEREO 1024-pt Hann-windowed radix-2 FFT (L & R 64 log bands, 28 Hz..18 kHz)
// into /dev/shm/k15-fft.bin. Audio bytes are forwarded 100% unmodified to aplay.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <mqueue.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
#include "k15_common.h"
#include "k15_fft.h"
#include "k15_version.h"

#define FRAME_BYTES     6          // 2 channels * 3 bytes (S24_3LE)
#define FFT_N           1024       // 43.07 Hz bin spacing @ 44.1 kHz
#define READ_FRAMES     512        // ~11.6 ms read chunks
#define CHUNK_BYTES     (READ_FRAMES * FRAME_BYTES)
#define VU_INTERVAL_MS  55         // ~18 fps for analog VU needles
#define FFT_HOP_FRAMES  882        // Exact 50.0 Hz hop @ 44.1 kHz (882 / 44100 = 20.0 ms)
#define SPEC_BANDS      FFT_BANDS
#define SAMPLE_RATE     44100.0f
#define F_MIN           28.0f
#define F_MAX           18000.0f

#define SPEC_ON_FLAG    "/tmp/k15-spec.on"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static mqd_t g_ui_mq = (mqd_t)-1;
static volatile sig_atomic_t g_stop = 0;
static pid_t g_child = -1;

static float hann_win[FFT_N];
static float fft_re[FFT_N];
static float fft_im[FFT_N];
static float band_lo_bin[SPEC_BANDS];
static float band_hi_bin[SPEC_BANDS];
static float band_tilt_db[SPEC_BANDS];

static void on_term(int sig) {
    (void)sig;
    g_stop = 1;
    if (g_child > 0) kill(g_child, SIGTERM);
}

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static void init_fft_tables(void) {
    for (int i = 0; i < FFT_N; i++)
        hann_win[i] = 0.5f * (1.0f - cosf((float)(2.0 * M_PI * i / (FFT_N - 1))));

    float ratio = powf(F_MAX / F_MIN, 1.0f / (float)SPEC_BANDS);
    float bin_hz = SAMPLE_RATE / (float)FFT_N;
    for (int b = 0; b < SPEC_BANDS; b++) {
        float fl = F_MIN * powf(ratio, (float)b);
        float fh = fl * ratio;
        float fc = sqrtf(fl * fh);
        band_lo_bin[b] = fl / bin_hz;
        band_hi_bin[b] = fh / bin_hz;
        // Subtle pink-noise tilt (+2.8 dB/octave above 180 Hz) + 8 dB headroom offset
        // so bass, mids, and highs all sit naturally across the -60..0 dB display range.
        float oct = (fc > 180.0f) ? log2f(fc / 180.0f) : 0.0f;
        band_tilt_db[b] = 8.0f + oct * 2.8f;
    }
}

static void fft_1024(float *re, float *im) {
    for (int i = 1, j = 0; i < FFT_N; i++) {
        int bit = FFT_N >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) {
            float tr = re[i]; re[i] = re[j]; re[j] = tr;
            float ti = im[i]; im[i] = im[j]; im[j] = ti;
        }
    }
    for (int len = 2; len <= FFT_N; len <<= 1) {
        float ang = (float)(-2.0 * M_PI / (double)len);
        float wlen_r = cosf(ang), wlen_i = sinf(ang);
        int half = len >> 1;
        for (int i = 0; i < FFT_N; i += len) {
            float wr = 1.0f, wi = 0.0f;
            for (int j = 0; j < half; j++) {
                int u = i + j, v = u + half;
                float vr = re[v] * wr - im[v] * wi;
                float vi = re[v] * wi + im[v] * wr;
                re[v] = re[u] - vr;
                im[v] = im[u] - vi;
                re[u] += vr;
                im[u] += vi;
                float nwr = wr * wlen_r - wi * wlen_i;
                wi = wr * wlen_i + wi * wlen_r;
                wr = nwr;
            }
        }
    }
}

// Compute BOTH L and R FFTs in a SINGLE complex FFT call!
// Put L in real part and R in imaginary part -> unpack Hermitian symmetry:
//   X_L[k] = 0.5 * (Z[k] + conj(Z[N-k]))
//   X_R[k] = -0.5j * (Z[k] - conj(Z[N-k]))
// 2x faster than running two separate FFTs!
static void compute_stereo_fft_bands(const float *ring_l, const float *ring_r, int ring_pos,
                                     float *out_l, float *out_r) {
    for (int i = 0; i < FFT_N; i++) {
        int idx = (ring_pos + i) & (FFT_N - 1);
        float w = hann_win[i];
        fft_re[i] = ring_l[idx] * w;
        fft_im[i] = ring_r[idx] * w;
    }
    fft_1024(fft_re, fft_im);

    static float mag2_l[FFT_N / 2 + 1];
    static float mag2_r[FFT_N / 2 + 1];
    const float inv_norm = 4.0f / (float)FFT_N;
    const float inv_norm2 = inv_norm * inv_norm;

    mag2_l[0] = (fft_re[0] * fft_re[0]) * inv_norm2;
    mag2_r[0] = (fft_im[0] * fft_im[0]) * inv_norm2;
    for (int k = 1; k < FFT_N / 2; k++) {
        int nk = FFT_N - k;
        float lr = 0.5f * (fft_re[k] + fft_re[nk]);
        float li = 0.5f * (fft_im[k] - fft_im[nk]);
        float rr = 0.5f * (fft_im[k] + fft_im[nk]);
        float ri = 0.5f * (fft_re[nk] - fft_re[k]);
        mag2_l[k] = (lr * lr + li * li) * inv_norm2;
        mag2_r[k] = (rr * rr + ri * ri) * inv_norm2;
    }
    mag2_l[FFT_N / 2] = (fft_re[FFT_N / 2] * fft_re[FFT_N / 2]) * inv_norm2;
    mag2_r[FFT_N / 2] = (fft_im[FFT_N / 2] * fft_im[FFT_N / 2]) * inv_norm2;

    for (int ch = 0; ch < 2; ch++) {
        const float *m2 = (ch == 0) ? mag2_l : mag2_r;
        float *out = (ch == 0) ? out_l : out_r;
        for (int b = 0; b < SPEC_BANDS; b++) {
            float lo = band_lo_bin[b];
            float hi = band_hi_bin[b];
            int k0 = (int)floorf(lo);
            int k1 = (int)ceilf(hi);
            if (k0 < 1) k0 = 1;
            if (k1 > FFT_N / 2) k1 = FFT_N / 2;

            float pwr = 0.0f;
            if (hi - lo < 1.0f) {
                float mid = 0.5f * (lo + hi);
                int km = (int)floorf(mid);
                float frac = mid - (float)km;
                if (km < 1) { km = 1; frac = 0.0f; }
                if (km >= FFT_N / 2) { km = FFT_N / 2 - 1; frac = 1.0f; }
                pwr = m2[km] * (1.0f - frac) + m2[km + 1] * frac;
            } else {
                float sum = 0.0f, mx = 0.0f;
                int cnt = 0;
                for (int k = k0; k <= k1; k++) {
                    sum += m2[k];
                    if (m2[k] > mx) mx = m2[k];
                    cnt++;
                }
                float avg = cnt > 0 ? (sum / (float)cnt) : 0.0f;
                pwr = avg * 0.45f + mx * 0.55f;
            }
            float db = (pwr > 1e-8f) ? (10.0f * log10f(pwr) + band_tilt_db[b]) : -80.0f;
            if (db < -72.0f) db = -72.0f;
            if (db > 0.0f) db = 0.0f;
            out[b] = db;
        }
    }
}

static void send_vu(int l_db, int r_db) {
    if (g_ui_mq == (mqd_t)-1) {
        g_ui_mq = mq_open("/ui", O_WRONLY | O_NONBLOCK);
        if (g_ui_mq == (mqd_t)-1) return;
    }
    char body[64], msg[96];
    int n = snprintf(body, sizeof(body), "{\"left_db\":%d,\"right_db\":%d}", l_db, r_db);
    if (n <= 0 || (size_t)n >= sizeof(body)) return;
    snprintf(msg, sizeof(msg), "a644%04X0000%s", (unsigned)(n + 12), body);
    if (mq_send(g_ui_mq, msg, strlen(msg), 0) != 0 && errno != EAGAIN) {
        mq_close(g_ui_mq);
        g_ui_mq = (mqd_t)-1;
    }
}

static int write_all(int fd, const uint8_t *buf, size_t len) {
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            return -1;
        }
        off += (size_t)w;
    }
    return 0;
}

static inline int32_t read_s24le(const uint8_t *p) {
    return k15_read_s24le(p);
}

static float rms_to_db(double sum_sq, uint64_t count) {
    if (count == 0 || sum_sq <= 0.0) return -100.0f;
    double rms = sqrt(sum_sq / (double)count) / 8388608.0;
    if (rms < 1e-5) return -100.0f;
    float db = (float)(20.0 * log10(rms));
    if (db > 0.0f) db = 0.0f;
    if (db < -100.0f) db = -100.0f;
    return db;
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0)) {
        printf("k15-vumeter %s\n", K15_PLUS_VERSION);
        return 0;
    }
    if (argc < 2) {
        fprintf(stderr, "usage: %s <aplay> [args...]\n", argv[0]);
        return 2;
    }
    signal(SIGPIPE, SIG_IGN);
    signal(SIGTERM, on_term);
    signal(SIGINT, on_term);
    signal(SIGHUP, on_term);

    init_fft_tables();
    k15_fft_shm_t *shm = k15_fft_open_writer(FFT_SHM_SPOT_PATH);

    int pfd[2];
    if (pipe(pfd) != 0) { perror("pipe"); return 1; }

    pid_t child = fork();
    if (child < 0) { perror("fork"); return 1; }
    if (child == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_DFL);
        dup2(pfd[0], STDIN_FILENO);
        close(pfd[0]);
        close(pfd[1]);
        execvp(argv[1], &argv[1]);
        perror("execvp");
        _exit(127);
    }
    g_child = child;
    close(pfd[0]);
    int out_fd = pfd[1];

    uint8_t buf[CHUNK_BYTES];
    static float ring_l[FFT_N], ring_r[FFT_N];
    memset(ring_l, 0, sizeof(ring_l));
    memset(ring_r, 0, sizeof(ring_r));
    int ring_pos = 0;

    size_t carry = 0;
    double sum_l = 0.0, sum_r = 0.0;
    uint64_t samples = 0;
    float smooth_l = -100.0f, smooth_r = -100.0f;
    int last_sent_l = -100, last_sent_r = -100;
    uint64_t last_vu_send = mono_ms();
    uint64_t last_spec_check = 0;
    size_t fft_hop_frames = 0;
    int spec_enabled = 0;

    int write_err = 0;
    int read_err = 0;
    while (!g_stop) {
        ssize_t r = read(STDIN_FILENO, buf + carry, sizeof(buf) - carry);
        if (r < 0) {
            if (errno == EINTR) continue;
            read_err = 1;
            break;
        }
        if (r == 0) break;

        size_t total = carry + (size_t)r;
        size_t aligned = (total / FRAME_BYTES) * FRAME_BYTES;

        if (aligned > 0 && write_all(out_fd, buf, aligned) != 0) {
            write_err = 1;
            break;
        }

        uint64_t now = mono_ms();
        if (now - last_spec_check >= 100) {
            last_spec_check = now;
            int prev_spec = spec_enabled;
            spec_enabled = (access(SPEC_ON_FLAG, F_OK) == 0);
            if (spec_enabled && !prev_spec) {
                // Fresh FFT session: clear stale audio ring history from any prior session
                memset(ring_l, 0, sizeof(ring_l));
                memset(ring_r, 0, sizeof(ring_r));
                ring_pos = 0;
                fft_hop_frames = 0;
            }
        }

        const float inv_fs = 1.0f / 8388608.0f;
        for (size_t i = 0; i < aligned; i += FRAME_BYTES) {
            int32_t li = read_s24le(buf + i);
            int32_t ri = read_s24le(buf + i + 3);
            double l = (double)li;
            double rs = (double)ri;
            sum_l += l * l;
            sum_r += rs * rs;
            samples++;
            if (spec_enabled) {
                ring_l[ring_pos] = (float)li * inv_fs;
                ring_r[ring_pos] = (float)ri * inv_fs;
                ring_pos = (ring_pos + 1) & (FFT_N - 1);
                fft_hop_frames++;
                if (shm && fft_hop_frames >= FFT_HOP_FRAMES) {
                    fft_hop_frames = 0;
                    float bl[SPEC_BANDS], br[SPEC_BANDS];
                    compute_stereo_fft_bands(ring_l, ring_r, ring_pos, bl, br);
                    k15_fft_publish(shm, mono_ms(), smooth_l, smooth_r, bl, br);
                }
            } else {
                fft_hop_frames = 0;
            }
        }

        carry = total - aligned;
        if (carry > 0) memmove(buf, buf + aligned, carry);

        if (now - last_vu_send >= VU_INTERVAL_MS && samples > 0) {
            float db_l = rms_to_db(sum_l, samples);
            float db_r = rms_to_db(sum_r, samples);
            sum_l = 0.0;
            sum_r = 0.0;
            samples = 0;

            smooth_l = (db_l > smooth_l) ? (smooth_l * 0.30f + db_l * 0.70f)
                                         : (smooth_l * 0.65f + db_l * 0.35f);
            smooth_r = (db_r > smooth_r) ? (smooth_r * 0.30f + db_r * 0.70f)
                                         : (smooth_r * 0.65f + db_r * 0.35f);

            int il = (int)lrintf(smooth_l);
            int ir = (int)lrintf(smooth_r);
            if (il < -100) il = -100; else if (il > 0) il = 0;
            if (ir < -100) ir = -100; else if (ir > 0) ir = 0;

            if (il != last_sent_l || ir != last_sent_r || (now - last_vu_send) >= 250) {
                send_vu(il, ir);
                last_sent_l = il;
                last_sent_r = ir;
            }
            last_vu_send = now;
        }

    }

    send_vu(-100, -100);
    if (shm) {
        float floor_b[SPEC_BANDS];
        for (int b = 0; b < SPEC_BANDS; b++) floor_b[b] = -72.0f;
        k15_fft_publish(shm, mono_ms(), -100.0f, -100.0f, floor_b, floor_b);
        munmap(shm, sizeof(k15_fft_shm_t));
    }
    if (g_ui_mq != (mqd_t)-1) mq_close(g_ui_mq);

    close(out_fd);
    int status = 0;
    pid_t wr;
    do {
        wr = waitpid(child, &status, 0);
    } while (wr < 0 && errno == EINTR);

    if (g_stop) return 0;
    if (wr < 0) return 1;
    if (WIFEXITED(status)) {
        int code = WEXITSTATUS(status);
        if (code != 0) return code;
        return (write_err || read_err) ? 1 : 0;
    }
    if (WIFSIGNALED(status)) return 128 + WTERMSIG(status);
    return (write_err || read_err) ? 1 : 0;
}
