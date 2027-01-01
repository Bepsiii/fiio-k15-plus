// k15-spotbridge: Hardened bridge between librespot <-> FiiO K15 native stock mq_ui + IR remote.
// Zero firmware modification, zero framebuffer drawing, zero touch grabbing.
//
// Safety & stability measures for stock mq_ui (LVGL + TJpgDec):
//  - Re-encodes every album cover to a strict 240x240 Baseline JPEG via stb_image + stb_image_write.
//  - Debounces rapid track skips (350 ms) and cover changes (450 ms) so mq_ui is never hammered mid-decode.
//  - Never stacks a211 right after a202; spaces /ui messages cleanly so LVGL async callbacks don't race.
//  - Waits 1500 ms before clearing on stopped/none to avoid flicker during track transitions.

#define _GNU_SOURCE
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <math.h>
#include <mqueue.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include "stb_image.h"

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"
#include "k15_common.h"
#include "k15_fft.h"
#include "k15_lights.h"
#include "k15_version.h"
#include "k15_web.h"

#define STATE_PATH   "/tmp/k15-spotify.state"
#define COVER_SRC    "/tmp/k15-spotify.state.jpg"
#define COVER_DST    "/usr/data/fiio/cover.jpg"
#define COVER_TMP    "/usr/data/spotify/cover.jpg.tmp"
#define SOCK_PATH    "/tmp/k15-spotify.sock"
#define UI_LOG_PATH       "/usr/data/fiio/log/fiio_ui.log"
#define IR_DEV            "/dev/input/event0"
#define OFFLINE_CACHE_DIR "/tmp/k15-spotify-offline"
#define SPOT_LOG_PATH     "/tmp/k15-spotify.log"
#define BR_LOG_PATH       "/tmp/k15-spotbridge.log"
#define SPEC_LOG_PATH     "/tmp/k15-spec.log"
#define PC_STATE_PATH     "/tmp/k15-pc.state"
#define PC_STATE_TMP      "/tmp/k15-pc.state.tmp"
#define PC_COVER_PATH     "/tmp/k15-pc.jpg"
#define PC_COVER_TMP      "/tmp/k15-pc.jpg.tmp"
#define PC_LYRICS_PATH    "/tmp/k15-pc.lrc"
#define PC_LYRICS_TMP     "/tmp/k15-pc.lrc.tmp"
#define PC_CTL_SOCK       "/tmp/k15-pc-ctl.sock"
#define PC_TCP_PORT       15442
#define PC_FFT_UDP_PORT   15443
#define SPEC_ON_FLAG      "/tmp/k15-spec.on"
#define PC_MAX_COVER      (256 * 1024)
#define PC_MAX_LYRICS     (32 * 1024)
#define CACHE_MAX_AGE_SEC 1800
#define CACHE_MAX_BYTES   (1024 * 1024)
#define SPOT_LOG_MAX_SZ   (256 * 1024)

#define IR_CODE_PLAY 0x00bebb08u
#define IR_CODE_NEXT 0x00bebb09u
#define IR_CODE_PREV 0x00bebb07u

#define COVER_SZ     240

typedef struct {
    char state[32];
    char track[128];
    char title[256];
    char artist[256];
    char album[256];
    uint32_t duration_ms;
    uint32_t position_ms;
    uint64_t at_ms;
    int cover;
} spot_state_t;

static volatile sig_atomic_t g_quit = 0;
static void on_sig(int s) { (void)s; g_quit = 1; }

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int mq_send_str(const char *queue, const char *msg) {
    mqd_t mq = mq_open(queue, O_WRONLY | O_NONBLOCK);
    if (mq == (mqd_t)-1) return -1;
    int rc = mq_send(mq, msg, strlen(msg), 0);
    mq_close(mq);
    return rc;
}

static int send_spot_cmd(const char *cmd) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SOCK_PATH, sizeof(addr.sun_path) - 1);
    ssize_t w = sendto(fd, cmd, strlen(cmd), MSG_DONTWAIT, (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return (w >= 0) ? 0 : -1;
}

static int query_sysconfig(int *input_mode, int *rgb_level, int force) {
    static time_t last_mtime = 0;
    static off_t last_size = -1;
    static ino_t last_ino = 0;
    static int cached_mode = 7, cached_lv = 5, has_cache = 0;

    struct stat sb;
    if (!force && has_cache && stat("/usr/data/fiio/db/sysconfig.db", &sb) == 0 &&
        sb.st_mtime == last_mtime && sb.st_size == last_size && sb.st_ino == last_ino) {
        if (input_mode) *input_mode = cached_mode;
        if (rgb_level)  *rgb_level  = cached_lv;
        return 0;
    }

    FILE *p = popen("sqlite3 'file:/usr/data/fiio/db/sysconfig.db?immutable=1' 'select INPUT_MODE, RGB_LEVEL from SYSCONFIG;' 2>/dev/null", "r");
    if (!p) return -1;
    char buf[64] = "";
    int rc = -1;
    if (fgets(buf, sizeof(buf), p)) {
        int m = -1, lv = 5;
        if (sscanf(buf, "%d|%d", &m, &lv) >= 1) {
            if (m >= 0) cached_mode = m;
            if (lv >= 0 && lv <= 5) cached_lv = lv;
            has_cache = 1;
            if (stat("/usr/data/fiio/db/sysconfig.db", &sb) == 0) {
                last_mtime = sb.st_mtime;
                last_size  = sb.st_size;
                last_ino   = sb.st_ino;
            }
            if (input_mode) *input_mode = cached_mode;
            if (rgb_level)  *rgb_level  = cached_lv;
            rc = 0;
        }
    }
    pclose(p);
    return rc;
}

static void read_state(spot_state_t *st) {
    memset(st, 0, sizeof(*st));
    strcpy(st->state, "none");
    FILE *f = fopen(STATE_PATH, "r");
    if (!f) return;
    char line[320];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (strcmp(k, "state") == 0) strncpy(st->state, v, sizeof(st->state) - 1);
        else if (strcmp(k, "track") == 0) strncpy(st->track, v, sizeof(st->track) - 1);
        else if (strcmp(k, "title") == 0) strncpy(st->title, v, sizeof(st->title) - 1);
        else if (strcmp(k, "artist") == 0) strncpy(st->artist, v, sizeof(st->artist) - 1);
        else if (strcmp(k, "album") == 0) strncpy(st->album, v, sizeof(st->album) - 1);
        else if (strcmp(k, "duration") == 0) st->duration_ms = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(k, "position") == 0) st->position_ms = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(k, "at") == 0) st->at_ms = strtoull(v, NULL, 10);
        else if (strcmp(k, "cover") == 0) st->cover = atoi(v);
    }
    fclose(f);
}

static void json_escape(const char *src, char *dst, size_t dst_sz) {
    size_t o = 0;
    for (; *src && o + 6 < dst_sz; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c < 0x20) {
            dst[o++] = ' ';
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

static int fiio_state_code(const spot_state_t *st) {
    if (strcmp(st->state, "playing") == 0) return 0; // FiiO: 0 = playing (pause icon)
    if (strcmp(st->state, "paused") == 0)  return 1; // FiiO: 1 = paused  (play icon)
    return 2;                                        // FiiO: 2 = stopped
}

static uint32_t current_pos_ms(const spot_state_t *st, uint64_t now) {
    uint32_t pos = st->position_ms;
    if (strcmp(st->state, "playing") == 0 && st->at_ms > 0 && now > st->at_ms) {
        uint64_t adv = pos + (now - st->at_ms);
        pos = (st->duration_ms > 0 && adv > st->duration_ms) ? st->duration_ms : (uint32_t)adv;
    }
    return pos;
}

static int push_media_info(const spot_state_t *st) {
    char e1_title[512], e1_artist[512], e1_album[512];
    char inner[1800], inner_esc[3200], outer[3600], msg[3800];

    json_escape(st->title[0]  ? st->title  : "Spotify Connect", e1_title,  sizeof(e1_title));
    json_escape(st->artist[0] ? st->artist : "FiiO K15",        e1_artist, sizeof(e1_artist));
    json_escape(st->album,                                      e1_album,  sizeof(e1_album));

    int in_n = snprintf(inner, sizeof(inner),
        "{\"id\":1,\"pos_id\":1,\"song_name\":\"%s\",\"song_duration_time\":%u,"
        "\"song_file_path\":\"\",\"song_sample_rate\":44100,\"song_encoding_rate\":24,"
        "\"song_bit_rate\":320,\"song_artist_name\":\"%s\",\"song_album_name\":\"%s\","
        "\"song_style_name\":\"\",\"song_track\":1,\"song_channel\":2,"
        "\"is_sacd\":false,\"is_cue\":false,\"is_dsd\":false,\"is_m3u\":false,"
        "\"m3u_file_path\":\"\"}",
        e1_title, st->duration_ms, e1_artist, e1_album);
    if (in_n <= 0 || (size_t)in_n >= sizeof(inner)) return -1;

    json_escape(inner, inner_esc, sizeof(inner_esc));

    int fstate = fiio_state_code(st);
    int n = snprintf(outer, sizeof(outer),
        "{\"song\":\"%s\",\"love\":false,\"playerflag\":1,\"state\":%d,"
        "\"playing_num\":\"1/1\",\"work_mode\":\"ROON\"}",
        inner_esc, fstate);
    if (n <= 0 || (size_t)n >= sizeof(outer)) return -1;

    int mn = snprintf(msg, sizeof(msg), "a202%04X%s", (unsigned)(n + 8), outer);
    if (mn <= 0 || (size_t)mn >= sizeof(msg)) return -1;
    return mq_send_str("/ui", msg);
}

static int push_progress(uint32_t pos_ms) {
    char msg[32];
    int n = snprintf(msg, sizeof(msg), "a1030010%08X", (unsigned)pos_ms);
    if (n <= 0 || (size_t)n >= sizeof(msg)) return -1;
    return mq_send_str("/ui", msg);
}

// Perceptual 2-color vibrant extractor from decoded 240x240 RGB album art
static uint8_t g_spot_c1[3] = { 0, 140, 255 };
static uint8_t g_spot_c2[3] = { 0, 140, 255 };
static int g_spot_colors_valid = 0;
static int g_spot_colors_dirty = 0;

static uint8_t g_pc_c1[3] = { 0, 140, 255 };
static uint8_t g_pc_c2[3] = { 0, 140, 255 };
static int g_pc_colors_valid = 0;
static int g_pc_colors_dirty = 0;

static void rgb_to_hsv(float r, float g, float b, float *h, float *s, float *v) {
    float mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    float mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    float d = mx - mn;
    *v = mx;
    *s = (mx > 1e-5f) ? (d / mx) : 0.0f;
    if (d < 1e-5f) { *h = 0.0f; return; }
    if (mx == r)      *h = 60.0f * fmodf((g - b) / d + 6.0f, 6.0f);
    else if (mx == g) *h = 60.0f * ((b - r) / d + 2.0f);
    else              *h = 60.0f * ((r - g) / d + 4.0f);
}

static void hsv_to_rgb(float h, float s, float v, uint8_t out[3]) {
    h = fmodf(h, 360.0f);
    if (h < 0.0f) h += 360.0f;
    float c = v * s;
    float x = c * (1.0f - fabsf(fmodf(h / 60.0f, 2.0f) - 1.0f));
    float m = v - c;
    float r = 0, g = 0, b = 0;
    if (h < 60.0f)       { r = c; g = x; b = 0; }
    else if (h < 120.0f) { r = x; g = c; b = 0; }
    else if (h < 180.0f) { r = 0; g = c; b = x; }
    else if (h < 240.0f) { r = 0; g = x; b = c; }
    else if (h < 300.0f) { r = x; g = 0; b = c; }
    else                 { r = c; g = 0; b = x; }
    int ri = (int)((r + m) * 255.0f + 0.5f);
    int gi = (int)((g + m) * 255.0f + 0.5f);
    int bi = (int)((b + m) * 255.0f + 0.5f);
    out[0] = (uint8_t)(ri < 0 ? 0 : (ri > 255 ? 255 : ri));
    out[1] = (uint8_t)(gi < 0 ? 0 : (gi > 255 ? 255 : gi));
    out[2] = (uint8_t)(bi < 0 ? 0 : (bi > 255 ? 255 : bi));
}

static void enrich_led_color(float r, float g, float b, uint8_t out[3]) {
    float h, s, v;
    rgb_to_hsv(r, g, b, &h, &s, &v);
    // Boost saturation & luminance gently so LEDs glow vividly without washing out to white
    if (s > 0.14f) {
        s = s * 0.45f + 0.55f;
        if (s > 0.96f) s = 0.96f;
    }
    v = 0.88f + 0.12f * v;
    if (v > 1.0f) v = 1.0f;
    hsv_to_rgb(h, s, v, out);
}

static void extract_album_colors(const uint8_t *rgb, int w, int h, uint8_t c1[3], uint8_t c2[3]) {
    enum { BINS = 24 };
    float wsum[BINS] = {0}, rsum[BINS] = {0}, gsum[BINS] = {0}, bsum[BINS] = {0};
    float all_r = 0, all_b = 0, all_n = 0;

    int step_y = h > 60 ? (h / 60) : 1;
    int step_x = w > 60 ? (w / 60) : 1;
    for (int y = 0; y < h; y += step_y) {
        for (int x = 0; x < w; x += step_x) {
            const uint8_t *p = rgb + (y * w + x) * 3;
            float r = p[0] / 255.0f, g = p[1] / 255.0f, b = p[2] / 255.0f;
            all_r += r; all_b += b; all_n += 1.0f;

            float hh, s, v;
            rgb_to_hsv(r, g, b, &hh, &s, &v);
            if (v < 0.12f || s < 0.16f) continue;

            // Favor vivid, mid-bright album art colors over dark shadows or blown-out whites
            float val_w = 1.0f - fabsf(v - 0.65f) * 0.65f;
            if (val_w < 0.2f) val_w = 0.2f;
            float wt = s * s * v * val_w;
            int bin = (int)(hh / (360.0f / BINS)) % BINS;
            if (bin < 0) bin += BINS;
            wsum[bin] += wt;
            rsum[bin] += r * wt;
            gsum[bin] += g * wt;
            bsum[bin] += b * wt;
        }
    }

    int best1 = -1;
    float best1_w = 0.0f;
    for (int i = 0; i < BINS; i++) {
        // 3-bin smooth score so colors straddling a bucket boundary win cleanly
        float sw = wsum[i] + 0.35f * wsum[(i + BINS - 1) % BINS] + 0.35f * wsum[(i + 1) % BINS];
        if (sw > best1_w) { best1_w = sw; best1 = i; }
    }

    if (best1 < 0 || wsum[best1] < 1.5f) {
        // Monochrome / grayscale cover: warm or cool soft white
        float mr = all_n > 0 ? all_r / all_n : 0.8f;
        float mb = all_n > 0 ? all_b / all_n : 0.8f;
        if (mr > mb + 0.03f) {
            c1[0] = 255; c1[1] = 215; c1[2] = 175;
            c2[0] = 240; c2[1] = 190; c2[2] = 150;
        } else {
            c1[0] = 215; c1[1] = 228; c1[2] = 255;
            c2[0] = 185; c2[1] = 210; c2[2] = 255;
        }
        return;
    }

    // Compute primary color from best1 + neighbors
    float tw1 = 0, rr1 = 0, gg1 = 0, bb1 = 0;
    for (int d = -1; d <= 1; d++) {
        int b = (best1 + d + BINS) % BINS;
        float k = (d == 0) ? 1.0f : 0.4f;
        tw1 += wsum[b] * k;
        rr1 += rsum[b] * k;
        gg1 += gsum[b] * k;
        bb1 += bsum[b] * k;
    }
    enrich_led_color(rr1 / tw1, gg1 / tw1, bb1 / tw1, c1);

    // Secondary accent: strongest distinct hue >= 3 buckets (45 deg) away
    int best2 = -1;
    float best2_w = 0.0f;
    for (int i = 0; i < BINS; i++) {
        int dist = abs(i - best1);
        if (dist > BINS / 2) dist = BINS - dist;
        if (dist < 3) continue;
        float sw = wsum[i] + 0.35f * wsum[(i + BINS - 1) % BINS] + 0.35f * wsum[(i + 1) % BINS];
        if (sw > best2_w) { best2_w = sw; best2 = i; }
    }

    if (best2 >= 0 && best2_w >= best1_w * 0.16f && wsum[best2] >= 0.8f) {
        float tw2 = 0, rr2 = 0, gg2 = 0, bb2 = 0;
        for (int d = -1; d <= 1; d++) {
            int b = (best2 + d + BINS) % BINS;
            float k = (d == 0) ? 1.0f : 0.4f;
            tw2 += wsum[b] * k;
            rr2 += rsum[b] * k;
            gg2 += gsum[b] * k;
            bb2 += bsum[b] * k;
        }
        enrich_led_color(rr2 / tw2, gg2 / tw2, bb2 / tw2, c2);
    } else {
        // Harmonious analogous hue shift (+36 deg) when cover is single-hue
        float h, s, v;
        rgb_to_hsv(c1[0] / 255.0f, c1[1] / 255.0f, c1[2] / 255.0f, &h, &s, &v);
        hsv_to_rgb(h + 36.0f, s, v * 0.92f, c2);
    }
}

static pid_t g_govee_worker_pid = -1;
static int g_govee_pending = 0;
static uint8_t g_govee_pend_c1[3];
static uint8_t g_govee_pend_c2[3];

static void cancel_govee_sync(void) {
    g_govee_pending = 0;
    govee_gen_bump();
}

static void request_govee_sync(const lights_cfg_t *cfg, const uint8_t c1[3], const uint8_t c2[3]) {
    if (!cfg->govee_ui || !cfg->govee_enable || cfg->govee_count <= 0) {
        cancel_govee_sync();
        return;
    }
    int any = 0;
    for (int i = 0; i < cfg->govee_count; i++)
        if (cfg->govee[i].enabled) { any = 1; break; }
    if (!any) {
        cancel_govee_sync();
        return;
    }

    // Bump shared generation so any in-flight worker won't apply stale track colors
    uint32_t gen = govee_gen_bump();
    if (g_govee_worker_pid > 0 && kill(g_govee_worker_pid, 0) == 0) {
        // Coalesce rapid track changes into one pending sync once active worker finishes
        memcpy(g_govee_pend_c1, c1, 3);
        memcpy(g_govee_pend_c2, c2, 3);
        g_govee_pending = 1;
        return;
    }

    g_govee_pending = 0;
    pid_t pid = fork();
    if (pid == 0) {
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        for (int fd = 3; fd < 64; fd++) close(fd);
        govee_sync_if_on_gen(cfg, c1, c2, gen);
        _exit(0);
    } else if (pid > 0) {
        g_govee_worker_pid = pid;
    }
}

static void pump_govee_sync(const lights_cfg_t *cfg) {
    if (g_govee_worker_pid > 0 && kill(g_govee_worker_pid, 0) != 0) {
        g_govee_worker_pid = -1;
    }
    if (g_govee_pending && g_govee_worker_pid < 0) {
        uint8_t c1[3], c2[3];
        memcpy(c1, g_govee_pend_c1, 3);
        memcpy(c2, g_govee_pend_c2, 3);
        g_govee_pending = 0;
        request_govee_sync(cfg, c1, c2);
    }
}

static uint64_t g_last_spot_cover_hash = 0;
static ino_t    g_last_dst_ino = 0;
static off_t    g_last_dst_size = -1;
static time_t   g_last_dst_mtime = 0;

static int check_image_bounds(const uint8_t *buf, size_t len, int max_dim, int max_pixels) {
    if (!buf || len == 0 || len > 4 * 1024 * 1024) return 0;
    int w = 0, h = 0, comp = 0;
    if (!stbi_info_from_memory(buf, (int)len, &w, &h, &comp)) return 0;
    if (w <= 0 || h <= 0 || w > max_dim || h > max_dim) return 0;
    if ((int64_t)w * (int64_t)h > (int64_t)max_pixels) return 0;
    return 1;
}

// Decode any JPEG/PNG cover and re-encode as a guaranteed 240x240 Baseline JPEG for LVGL TJpgDec
static int transcode_cover_baseline(const char *src, const char *tmp, const char *dst) {
    struct stat sb;
    if (stat(src, &sb) != 0 || sb.st_size <= 0 || sb.st_size > 2 * 1024 * 1024)
        return -1;
    FILE *fp = fopen(src, "rb");
    if (!fp) return -1;
    uint8_t *raw = malloc((size_t)sb.st_size);
    if (!raw) { fclose(fp); return -1; }
    size_t got = fread(raw, 1, (size_t)sb.st_size, fp);
    fclose(fp);
    if ((off_t)got != sb.st_size) { free(raw); return -1; }

    // Skip redundant JPEG re-encode & UBIFS write ONLY when destination identity is unchanged
    uint64_t chash = k15_fnv1a_64(raw, got);
    struct stat dsb;
    if (chash != 0 && chash == g_last_spot_cover_hash && g_spot_colors_valid &&
        stat(dst, &dsb) == 0 && dsb.st_ino == g_last_dst_ino &&
        dsb.st_size == g_last_dst_size && dsb.st_mtime == g_last_dst_mtime) {
        free(raw);
        return 0;
    }
    if (!check_image_bounds(raw, got, 2048, 2048 * 2048)) {
        free(raw);
        return -1;
    }

    int w = 0, h = 0, ch = 0;
    uint8_t *img = stbi_load_from_memory(raw, (int)got, &w, &h, &ch, 3);
    free(raw);
    if (!img || w <= 0 || h <= 0) return -1;

    static uint8_t resized[COVER_SZ * COVER_SZ * 3];
    for (int y = 0; y < COVER_SZ; y++) {
        float fy = ((float)y + 0.5f) * (float)h / (float)COVER_SZ - 0.5f;
        if (fy < 0.0f) fy = 0.0f;
        int y0 = (int)fy;
        int y1 = (y0 + 1 < h) ? (y0 + 1) : (h - 1);
        float wy = fy - (float)y0;
        for (int x = 0; x < COVER_SZ; x++) {
            float fx = ((float)x + 0.5f) * (float)w / (float)COVER_SZ - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            int x0 = (int)fx;
            int x1 = (x0 + 1 < w) ? (x0 + 1) : (w - 1);
            float wx = fx - (float)x0;
            const uint8_t *p00 = img + (y0 * w + x0) * 3;
            const uint8_t *p10 = img + (y0 * w + x1) * 3;
            const uint8_t *p01 = img + (y1 * w + x0) * 3;
            const uint8_t *p11 = img + (y1 * w + x1) * 3;
            uint8_t *d = resized + (y * COVER_SZ + x) * 3;
            for (int c = 0; c < 3; c++) {
                float top = p00[c] * (1.0f - wx) + p10[c] * wx;
                float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
                int v = (int)(top * (1.0f - wy) + bot * wy + 0.5f);
                d[c] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            }
        }
    }
    stbi_image_free(img);

    // Extract vibrant primary + accent colors while resized RGB buffer is already in RAM
    extract_album_colors(resized, COVER_SZ, COVER_SZ, g_spot_c1, g_spot_c2);
    g_spot_colors_valid = 1;
    g_spot_colors_dirty = 1;

    if (!stbi_write_jpg(tmp, COVER_SZ, COVER_SZ, 3, resized, 82)) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, dst) != 0) {
        unlink(tmp);
        return -1;
    }
    g_last_spot_cover_hash = chash;
    if (stat(dst, &dsb) == 0) {
        g_last_dst_ino = dsb.st_ino;
        g_last_dst_size = dsb.st_size;
        g_last_dst_mtime = dsb.st_mtime;
    } else {
        g_last_dst_size = -1;
    }
    return 0;
}

static int own_stock_cover(void) {
    struct stat sb;
    return g_last_dst_size >= 0 && !stat(COVER_DST, &sb) &&
           sb.st_ino == g_last_dst_ino && sb.st_size == g_last_dst_size &&
           sb.st_mtime == g_last_dst_mtime;
}

static int push_cover(int has_cover) {
    if (has_cover) {
        if (transcode_cover_baseline(COVER_SRC, COVER_TMP, COVER_DST) == 0)
            return mq_send_str("/ui", "aa05000C0001") == 0 ? 0 : 1;
        return -1;
    } else {
        if (own_stock_cover()) unlink(COVER_DST);
        g_last_spot_cover_hash = 0;
        g_last_dst_size = -1;
        g_spot_colors_valid = 0;
        return mq_send_str("/ui", "aa05000C0000");
    }
}

typedef struct {
    FILE *fp;
    ino_t ino;
    off_t pos;
} log_tail_t;

static void tail_open(log_tail_t *t, int seek_end) {
    if (t->fp) { fclose(t->fp); t->fp = NULL; }
    struct stat sb;
    if (stat(UI_LOG_PATH, &sb) != 0) return;
    t->fp = fopen(UI_LOG_PATH, "r");
    if (!t->fp) return;
    t->ino = sb.st_ino;
    if (seek_end) {
        fseeko(t->fp, 0, SEEK_END);
        t->pos = ftello(t->fp);
    } else {
        t->pos = 0;
    }
}

static void handle_ui_log_line(const char *line, const spot_state_t *st,
                               int input_mode, int *want_resync) {
    int active = (strcmp(st->state, "playing") == 0 || strcmp(st->state, "paused") == 0);
    if (!active) return;

    // Seek slider drag on stock UI: "send pick song time msg:01030010<ms:8X>"
    const char *seek_tag = strstr(line, "send pick song time msg:01030010");
    if (seek_tag && input_mode == 7) {
        const char *hex = seek_tag + 32;
        if (strlen(hex) >= 8) {
            char valbuf[9];
            memcpy(valbuf, hex, 8);
            valbuf[8] = '\0';
            uint32_t ms = (uint32_t)strtoul(valbuf, NULL, 16);
            char scmd[32];
            snprintf(scmd, sizeof(scmd), "S%u", ms);
            send_spot_cmd(scmd);
        }
        return;
    }

    const char *tag = strstr(line, "[UI SEND]: ");
    if (!tag) return;
    const char *hex = tag + 11;

    // UI asks for current playing media info when entering Streaming screen
    if (strncmp(hex, "01050008", 8) == 0) {
        *want_resync = 1;
        return;
    }

    if (input_mode != 7) return;

    if (strncmp(hex, "0201000C0000", 12) == 0) {
        send_spot_cmd("p");
    } else if (strncmp(hex, "0201000C0001", 12) == 0) {
        send_spot_cmd("n");
    } else if (strncmp(hex, "0201000C0002", 12) == 0) {
        send_spot_cmd("b");
    }
}

typedef struct {
    char path[256];
    time_t mtime;
    off_t size;
} cache_entry_t;

static int cmp_cache_mtime(const void *a, const void *b) {
    const cache_entry_t *ea = (const cache_entry_t *)a;
    const cache_entry_t *eb = (const cache_entry_t *)b;
    if (ea->mtime < eb->mtime) return -1;
    if (ea->mtime > eb->mtime) return 1;
    return 0;
}

static void scan_cache_dir(const char *dir, time_t cutoff,
                           cache_entry_t *entries, int *count, int max_entries,
                           uint64_t *total_bytes) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char path[256];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' &&
            (de->d_name[1] == '\0' || (de->d_name[1] == '.' && de->d_name[2] == '\0')))
            continue;
        int n = snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        struct stat sb;
        if (lstat(path, &sb) != 0 || !S_ISREG(sb.st_mode)) continue;
        if (cutoff > 0 && sb.st_mtime < cutoff) {
            unlink(path);
            continue;
        }
        *total_bytes += (uint64_t)(sb.st_size > 0 ? sb.st_size : 0);
        if (*count < max_entries) {
            memcpy(entries[*count].path, path, (size_t)n + 1);
            entries[*count].mtime = sb.st_mtime;
            entries[*count].size = sb.st_size;
            (*count)++;
        } else {
            // Overflow safeguard: drop excess files immediately
            unlink(path);
        }
    }
    closedir(d);
}

static void maintenance_tick(void) {
    static cache_entry_t entries[512];
    int count = 0;
    uint64_t total_bytes = 0;
    time_t now_wall = time(NULL);
    time_t cutoff = (now_wall > CACHE_MAX_AGE_SEC) ? (now_wall - CACHE_MAX_AGE_SEC) : 0;

    scan_cache_dir(OFFLINE_CACHE_DIR "/art", cutoff, entries, &count, 512, &total_bytes);
    scan_cache_dir(OFFLINE_CACHE_DIR "/collections", cutoff, entries, &count, 512, &total_bytes);
    scan_cache_dir(OFFLINE_CACHE_DIR, cutoff, entries, &count, 512, &total_bytes);

    if (total_bytes > CACHE_MAX_BYTES && count > 0) {
        qsort(entries, (size_t)count, sizeof(entries[0]), cmp_cache_mtime);
        for (int i = 0; i < count && total_bytes > CACHE_MAX_BYTES; i++) {
            unlink(entries[i].path);
            uint64_t sz = (uint64_t)(entries[i].size > 0 ? entries[i].size : 0);
            total_bytes = (total_bytes > sz) ? (total_bytes - sz) : 0;
        }
    }

    static const char *logs[] = { SPOT_LOG_PATH, BR_LOG_PATH, SPEC_LOG_PATH };
    for (size_t i = 0; i < sizeof(logs) / sizeof(logs[0]); i++) {
        struct stat lsb;
        if (stat(logs[i], &lsb) == 0 && lsb.st_size > SPOT_LOG_MAX_SZ) {
            if (truncate(logs[i], 0) != 0) { /* ignore */ }
        }
    }
}

static void tail_poll(log_tail_t *t, const spot_state_t *st, int input_mode, int *want_resync) {
    struct stat sb;
    if (stat(UI_LOG_PATH, &sb) != 0) return;
    if (!t->fp || sb.st_ino != t->ino || sb.st_size < t->pos) {
        tail_open(t, t->fp == NULL);
    }
    if (!t->fp) return;
    clearerr(t->fp);
    char line[512];
    while (fgets(line, sizeof(line), t->fp)) {
        t->pos = ftello(t->fp);
        handle_ui_log_line(line, st, input_mode, want_resync);
    }
}

// ---------- PC USB-mode LAN Sync Receiver (TCP :15442 + local /tmp/k15-pc-ctl.sock) ----------

static spot_state_t g_pc_st;
static uint32_t g_pc_rate_milli = 1000;
static int g_pc_can_seek = 1;
static int g_pc_lyrics = 0;
static char g_pc_source[48] = "";
static char g_pc_format[48] = "";
static uint8_t g_pc_jpg_buf[PC_MAX_COVER];
static char g_pc_line_buf[1024];
static size_t g_pc_line_len = 0;
static int g_pc_line_overflow = 0;
static size_t g_pc_bin_expect = 0;
static size_t g_pc_bin_got = 0;
static int g_pc_bin_kind = 0; // 1 = COVER, 2 = LYRICS
static uint64_t g_pc_last_rx_ms = 0;
static int g_pc_fd = -1;
static uint32_t g_pc_peer_ip = 0;

// Non-blocking outgoing TCP queue so EAGAIN never drops CMD or FFT 1/0
static char g_pc_tx_buf[512];
static size_t g_pc_tx_off = 0;
static size_t g_pc_tx_len = 0;

static void pc_write_state_file(void) {
    FILE *f = fopen(PC_STATE_TMP, "w");
    if (!f) return;
    int ok = (fprintf(f,
                      "state=%s\ntitle=%s\nartist=%s\nalbum=%s\nduration=%u\nposition=%u\n"
                      "at=%llu\ncover=%d\nrate=%u\nseek=%d\nsource=%s\nformat=%s\nlyrics=%d\n",
                      g_pc_st.state[0] ? g_pc_st.state : "none",
                      g_pc_st.title, g_pc_st.artist, g_pc_st.album,
                      g_pc_st.duration_ms, g_pc_st.position_ms,
                      (unsigned long long)g_pc_st.at_ms, g_pc_st.cover,
                      g_pc_rate_milli, g_pc_can_seek ? 1 : 0,
                      g_pc_source, g_pc_format, g_pc_lyrics ? 1 : 0) > 0);
    if (fclose(f) != 0 || !ok) {
        unlink(PC_STATE_TMP);
        return;
    }
    rename(PC_STATE_TMP, PC_STATE_PATH);
}

static void pc_clear_state(void) {
    memset(&g_pc_st, 0, sizeof(g_pc_st));
    strcpy(g_pc_st.state, "none");
    g_pc_rate_milli = 1000;
    g_pc_can_seek = 1;
    g_pc_lyrics = 0;
    g_pc_source[0] = '\0';
    g_pc_format[0] = '\0';
    unlink(PC_COVER_PATH);
    unlink(PC_LYRICS_PATH);
    if (g_pc_colors_valid) {
        g_pc_colors_valid = 0;
        g_pc_colors_dirty = 1;
    }
    pc_write_state_file();
}

static void pc_disconnect(void) {
    if (g_pc_fd >= 0) {
        close(g_pc_fd);
        g_pc_fd = -1;
    }
    g_pc_peer_ip = 0;
    g_pc_line_len = 0;
    g_pc_line_overflow = 0;
    g_pc_bin_expect = 0;
    g_pc_bin_got = 0;
    g_pc_bin_kind = 0;
    g_pc_tx_off = 0;
    g_pc_tx_len = 0;
    pc_clear_state();
}

static void pc_tx_flush(void) {
    while (g_pc_fd >= 0 && g_pc_tx_off < g_pc_tx_len) {
        ssize_t w = send(g_pc_fd, g_pc_tx_buf + g_pc_tx_off,
                         g_pc_tx_len - g_pc_tx_off, MSG_NOSIGNAL);
        if (w > 0) {
            g_pc_tx_off += (size_t)w;
            if (g_pc_tx_off >= g_pc_tx_len) {
                g_pc_tx_off = 0;
                g_pc_tx_len = 0;
            }
        } else if (w < 0 && errno == EINTR) {
            continue;
        } else if (w < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
            break;
        } else {
            pc_disconnect();
            return;
        }
    }
}

static int pc_tx_enqueue(const char *data, size_t len) {
    if (g_pc_fd < 0 || !data || len == 0 || len > sizeof(g_pc_tx_buf)) return -1;
    if (g_pc_tx_off > 0 && g_pc_tx_len + len > sizeof(g_pc_tx_buf)) {
        size_t rem = g_pc_tx_len - g_pc_tx_off;
        memmove(g_pc_tx_buf, g_pc_tx_buf + g_pc_tx_off, rem);
        g_pc_tx_off = 0;
        g_pc_tx_len = rem;
    }
    if (g_pc_tx_len + len > sizeof(g_pc_tx_buf)) return -1;
    memcpy(g_pc_tx_buf + g_pc_tx_len, data, len);
    g_pc_tx_len += len;
    pc_tx_flush();
    return (g_pc_fd >= 0) ? 0 : -1;
}

static int pc_send_raw(const char *line) {
    if (!line || !*line) return -1;
    return pc_tx_enqueue(line, strlen(line));
}

static int pc_send_cmd(const char *cmd) {
    if (g_pc_fd < 0 || !k15_is_valid_pc_cmd(cmd)) return -1;
    char out[32];
    int n = snprintf(out, sizeof(out), "CMD %s\n", cmd);
    if (n <= 0 || (size_t)n >= sizeof(out)) return -1;
    return pc_tx_enqueue(out, (size_t)n);
}

static k15_fft_shm_t *g_fft_shm = NULL;

static void pc_fft_shm_ensure(void) {
    if (!g_fft_shm) g_fft_shm = k15_fft_open_writer(FFT_SHM_USB_PATH);
}

static int pc_open_fft_udp(void) {
    int fd = socket(AF_INET, SOCK_DGRAM | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(PC_FFT_UDP_PORT);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static void pc_drain_fft_udp(int ufd, int input_mode, uint64_t now) {
    uint8_t pkt[520];
    int pkts = 0;
    while (pkts++ < 16) {
        struct sockaddr_in from;
        socklen_t flen = sizeof(from);
        ssize_t n = recvfrom(ufd, pkt, sizeof(pkt), 0, (struct sockaddr *)&from, &flen);
        if (n <= 0) break;
        // Filter UDP FFT packets to the active TCP companion peer IP (consistency guard)
        if (g_pc_fd < 0 || g_pc_peer_ip == 0 || from.sin_addr.s_addr != g_pc_peer_ip) continue;
        if (input_mode != 1 || n != (ssize_t)(4 + 64 * 4 + 64 * 4)) continue;
        uint32_t magic = 0;
        memcpy(&magic, pkt, 4);
        if (magic != FFT_MAGIC) continue;
        pc_fft_shm_ensure();
        if (!g_fft_shm) continue;
        float bl[64], br[64];
        memcpy(bl, pkt + 4, sizeof(bl));
        memcpy(br, pkt + 4 + sizeof(bl), sizeof(br));
        for (int i = 0; i < 64; i++) {
            if (!isfinite(bl[i]) || bl[i] < -72.0f) bl[i] = -72.0f;
            else if (bl[i] > 0.0f) bl[i] = 0.0f;
            if (!isfinite(br[i]) || br[i] < -72.0f) br[i] = -72.0f;
            else if (br[i] > 0.0f) br[i] = 0.0f;
        }
        k15_fft_publish(g_fft_shm, now, -100.0f, -100.0f, bl, br);
    }
}

static int pc_open_tcp_listener(void) {
    int fd = socket(AF_INET, SOCK_STREAM | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) return -1;
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
    struct sockaddr_in a;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(PC_TCP_PORT);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0 || listen(fd, 2) < 0) {
        close(fd);
        return -1;
    }
    return fd;
}

static int pc_open_ctl_sock(void) {
    unlink(PC_CTL_SOCK);
    int fd = socket(AF_UNIX, SOCK_DGRAM | O_NONBLOCK | O_CLOEXEC, 0);
    if (fd < 0) return -1;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, PC_CTL_SOCK, sizeof(a.sun_path) - 1);
    if (bind(fd, (struct sockaddr *)&a, sizeof(a)) < 0) {
        close(fd);
        return -1;
    }
    chmod(PC_CTL_SOCK, 0600);
    return fd;
}

static void pc_handle_line(char *line, uint64_t now) {
    if (strcmp(line, "PING") == 0) {
        return;
    } else if (strncmp(line, "STATE ", 6) == 0) {
        const char *s = line + 6;
        if (strcmp(s, "playing") != 0 && strcmp(s, "paused") != 0 && strcmp(s, "stopped") != 0)
            return;
        strncpy(g_pc_st.state, s, sizeof(g_pc_st.state) - 1);
        g_pc_st.state[sizeof(g_pc_st.state) - 1] = '\0';
        g_pc_st.at_ms = now;
        pc_write_state_file();
    } else if (strncmp(line, "META ", 5) == 0) {
        // META dur_ms|pos_ms|title|artist|album
        char *p = line + 5;
        char *f1 = strchr(p, '|'); if (!f1) return; *f1++ = '\0';
        char *f2 = strchr(f1, '|'); if (!f2) return; *f2++ = '\0';
        char *f3 = strchr(f2, '|'); if (!f3) return; *f3++ = '\0';
        char *f4 = strchr(f3, '|'); if (!f4) return; *f4++ = '\0';
        char *e1 = NULL, *e2 = NULL;
        unsigned long dur = strtoul(p, &e1, 10);
        unsigned long pos = strtoul(f1, &e2, 10);
        if (!e1 || *e1 != '\0' || !e2 || *e2 != '\0') return;
        g_pc_st.duration_ms = (uint32_t)dur;
        g_pc_st.position_ms = (uint32_t)pos;
        g_pc_st.at_ms = now;
        k15_utf8_copy_trunc(g_pc_st.title,  sizeof(g_pc_st.title),  f2);
        k15_utf8_copy_trunc(g_pc_st.artist, sizeof(g_pc_st.artist), f3);
        k15_utf8_copy_trunc(g_pc_st.album,  sizeof(g_pc_st.album),  f4);
        pc_write_state_file();
    } else if (strncmp(line, "INFO ", 5) == 0) {
        // INFO rate_milli|can_seek|source|format
        char *p = line + 5;
        char *f1 = strchr(p, '|'); if (!f1) return; *f1++ = '\0';
        char *f2 = strchr(f1, '|'); if (!f2) return; *f2++ = '\0';
        char *f3 = strchr(f2, '|'); if (!f3) return; *f3++ = '\0';
        uint32_t rate;
        int seek;
        if (!k15_parse_info(p, f1, &rate, &seek) || strchr(f3, '|')) return;
        if (g_pc_rate_milli != rate && !strcmp(g_pc_st.state, "playing") &&
            g_pc_st.at_ms && now > g_pc_st.at_ms) {
            uint64_t pos = g_pc_st.position_ms + (now - g_pc_st.at_ms) * g_pc_rate_milli / 1000;
            if (g_pc_st.duration_ms && pos > g_pc_st.duration_ms) pos = g_pc_st.duration_ms;
            g_pc_st.position_ms = (uint32_t)pos;
            g_pc_st.at_ms = now;
        }
        g_pc_rate_milli = rate;
        g_pc_can_seek = seek;
        k15_utf8_copy_trunc(g_pc_source, sizeof(g_pc_source), f2);
        k15_utf8_copy_trunc(g_pc_format, sizeof(g_pc_format), f3);
        pc_write_state_file();
    } else if (strncmp(line, "COVER ", 6) == 0) {
        char *end = NULL;
        unsigned long n = strtoul(line + 6, &end, 10);
        if (!end || *end != '\0') return;
        if (n == 0) {
            g_pc_st.cover = 0;
            unlink(PC_COVER_PATH);
            if (g_pc_colors_valid) {
                g_pc_colors_valid = 0;
                g_pc_colors_dirty = 1;
            }
            pc_write_state_file();
        } else if (n <= PC_MAX_COVER) {
            g_pc_bin_expect = (size_t)n;
            g_pc_bin_got = 0;
            g_pc_bin_kind = 1;
        } else {
            // Unframed oversize cover would desync TCP stream: drop and let client reconnect cleanly
            pc_disconnect();
        }
    } else if (strncmp(line, "LYRICS ", 7) == 0) {
        char *end = NULL;
        unsigned long n = strtoul(line + 7, &end, 10);
        if (!end || *end != '\0') return;
        if (n == 0) {
            g_pc_lyrics = 0;
            unlink(PC_LYRICS_PATH);
            pc_write_state_file();
        } else if (n <= PC_MAX_LYRICS) {
            g_pc_bin_expect = (size_t)n;
            g_pc_bin_got = 0;
            g_pc_bin_kind = 2;
        } else {
            pc_disconnect();
        }
    }
}

static void pc_finish_lyrics(void) {
    size_t len = g_pc_bin_expect;
    g_pc_bin_expect = 0;
    g_pc_bin_got = 0;
    g_pc_bin_kind = 0;

    FILE *f = fopen(PC_LYRICS_TMP, "wb");
    if (!f) return;
    size_t wrote = fwrite(g_pc_jpg_buf, 1, len, f);
    if (fclose(f) != 0 || wrote != len || rename(PC_LYRICS_TMP, PC_LYRICS_PATH) != 0) {
        unlink(PC_LYRICS_TMP);
        return;
    }
    g_pc_lyrics = 1;
    pc_write_state_file();
}

static void pc_finish_cover(void) {
    size_t len = g_pc_bin_expect;
    g_pc_bin_expect = 0;
    g_pc_bin_got = 0;
    g_pc_bin_kind = 0;

    // Validate image bounds and decode BEFORE publishing to disk or advertising cover=1
    if (!check_image_bounds(g_pc_jpg_buf, len, 512, 512 * 512)) return;
    int w = 0, h = 0, ch = 0;
    uint8_t *img = stbi_load_from_memory(g_pc_jpg_buf, (int)len, &w, &h, &ch, 3);
    if (!img || w <= 0 || h <= 0) {
        if (img) stbi_image_free(img);
        return;
    }

    uint8_t tmp_c1[3], tmp_c2[3];
    extract_album_colors(img, w, h, tmp_c1, tmp_c2);
    stbi_image_free(img);

    FILE *f = fopen(PC_COVER_TMP, "wb");
    if (!f) return;
    size_t wrote = fwrite(g_pc_jpg_buf, 1, len, f);
    if (fclose(f) != 0 || wrote != len || rename(PC_COVER_TMP, PC_COVER_PATH) != 0) {
        unlink(PC_COVER_TMP);
        return;
    }

    memcpy(g_pc_c1, tmp_c1, 3);
    memcpy(g_pc_c2, tmp_c2, 3);
    g_pc_colors_valid = 1;
    g_pc_colors_dirty = 1;
    g_pc_st.cover = 1;
    pc_write_state_file();
}

static void pc_drain_socket(uint64_t now) {
    if (g_pc_fd < 0) return;
    uint8_t tmp[4096];
    size_t budget = 65536;
    while (g_pc_fd >= 0 && budget > 0) {
        size_t want = sizeof(tmp) < budget ? sizeof(tmp) : budget;
        ssize_t r = recv(g_pc_fd, tmp, want, 0);
        if (r < 0) {
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) break;
            pc_disconnect();
            return;
        }
        if (r == 0) {
            pc_disconnect();
            return;
        }
        budget -= (size_t)r;
        g_pc_last_rx_ms = now;
        size_t pos = 0;
        while (pos < (size_t)r && g_pc_fd >= 0) {
            if (g_pc_bin_expect > 0) {
                size_t need = g_pc_bin_expect - g_pc_bin_got;
                size_t avail = (size_t)r - pos;
                size_t take = avail < need ? avail : need;
                memcpy(g_pc_jpg_buf + g_pc_bin_got, tmp + pos, take);
                g_pc_bin_got += take;
                pos += take;
                if (g_pc_bin_got >= g_pc_bin_expect) {
                    if (g_pc_bin_kind == 2) pc_finish_lyrics();
                    else pc_finish_cover();
                }
            } else {
                uint8_t ch = tmp[pos++];
                if (ch == '\n') {
                    if (!g_pc_line_overflow) {
                        while (g_pc_line_len > 0 && g_pc_line_buf[g_pc_line_len - 1] == '\r')
                            g_pc_line_len--;
                        g_pc_line_buf[g_pc_line_len] = '\0';
                        pc_handle_line(g_pc_line_buf, now);
                    }
                    g_pc_line_len = 0;
                    g_pc_line_overflow = 0;
                } else if (g_pc_line_len + 1 < sizeof(g_pc_line_buf)) {
                    g_pc_line_buf[g_pc_line_len++] = (char)ch;
                } else {
                    g_pc_line_overflow = 1;
                }
            }
        }
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0)) {
        printf("k15-spotbridge %s\n", K15_PLUS_VERSION);
        return 0;
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN); // auto-reap async Govee UDP sync children

    int ir_fd = open(IR_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    int pc_srv_fd = pc_open_tcp_listener();
    int pc_ctl_fd = pc_open_ctl_sock();
    int pc_fft_fd = pc_open_fft_udp();
    pc_clear_state();
    cancel_govee_sync();
    int pc_fft_sent = 0;

    log_tail_t tail = {0};
    tail_open(&tail, 1);

    // Load or initialize lights.conf
    lights_cfg_t lcfg;
    if (lights_load_cfg(&lcfg) != 0) {
        lights_save_cfg(&lcfg);
    }
    struct stat lcfg_sb;
    time_t lcfg_mtime = 0;
    ino_t lcfg_ino = 0;
    if (stat(LIGHTS_CFG_PATH, &lcfg_sb) == 0) {
        lcfg_mtime = lcfg_sb.st_mtime;
        lcfg_ino = lcfg_sb.st_ino;
    }

    static k15_web_srv_t web_srv;
    k15_web_init(&web_srv, lcfg.web_enable);
    int initial_custom_push = (lcfg.color_mode == 1) ? 1 : 0;

    spot_state_t st, prev_st, pushed_st;
    memset(&st, 0, sizeof(st));
    memset(&prev_st, 0, sizeof(prev_st));
    memset(&pushed_st, 0, sizeof(pushed_st));
    strcpy(st.state, "none");
    strcpy(pushed_st.state, "none");

    int input_mode = 7, rgb_level = 5;
    query_sysconfig(&input_mode, &rgb_level, 1);
    int prev_input_mode = input_mode;
    int prev_rgb_level = rgb_level;
    uint64_t last_input_poll = mono_ms();
    uint64_t last_state_poll = 0;
    uint64_t last_prog_push = 0;
    uint64_t last_maint_ms = 0;
    uint64_t last_lcfg_poll = 0;
    uint32_t last_prog_sec = 0xFFFFFFFFu;

    // Smooth 30 fps WS2812 knob LED crossfade state
    uint8_t led_cur[6][3], led_start[6][3], led_target[6][3];
    static const uint8_t stock_blue[3] = { 0, 140, 255 };
    uint8_t last_state_c1[3] = { 0, 140, 255 };
    uint8_t last_state_c2[3] = { 0, 140, 255 };
    lights_write_colors(stock_blue, stock_blue);
    k15_ws2812_targets(KNOB_MODE_PRIMARY, rgb_level, stock_blue, stock_blue, led_cur);
    memcpy(led_start, led_cur, sizeof(led_cur));
    memcpy(led_target, led_cur, sizeof(led_cur));
    int led_fade_step = 0;
    const int LED_FADE_STEPS = 16;
    uint64_t last_fade_ms = 0;
    int knobs_showing_art = 0;
    int prev_pc_active = 0;

    // Debounce timers so rapid skips never hammer mq_ui (non-blocking scheduled actions)
    uint64_t meta_due_ms = 0;
    uint64_t prog_due_ms = 0;
    uint64_t cover_due_ms = 0;
    uint64_t clear_due_ms = 0;
    uint64_t clear_cover_due_ms = 0;
    uint64_t last_ui_push_ms = 0;
    uint64_t last_sock_retry_ms = 0;
    int ui_showing_spotify = 0;

    time_t last_cover_mtime = 0;
    char last_cover_track[128] = "";
    time_t cover_fail_mtime = 0;
    off_t  cover_fail_size = -1;
    int    cover_fail_count = 0;

    uint32_t last_ir_code = 0;
    uint64_t last_ir_ms = 0;

    while (!g_quit) {
        int has_ui_sched = (prog_due_ms != 0 || clear_cover_due_ms != 0);
        int poll_ms = (led_fade_step > 0 || has_ui_sched) ? 28 : (pc_fft_sent == 1 ? 20 : 100);
        struct pollfd pfds[5 + 2 + K15_WEB_MAX_CLIENTS];
        int nfds = 0, ir_i = -1, srv_i = -1, pc_i = -1, ctl_i = -1, fft_i = -1;
        int web_srv_i = -1, web_scan_i = -1, web_cli_i[K15_WEB_MAX_CLIENTS];
        if (ir_fd >= 0)     { ir_i  = nfds; pfds[nfds].fd = ir_fd;     pfds[nfds].events = POLLIN; nfds++; }
        if (pc_srv_fd >= 0) { srv_i = nfds; pfds[nfds].fd = pc_srv_fd; pfds[nfds].events = POLLIN; nfds++; }
        if (g_pc_fd >= 0)   {
            pc_i  = nfds;
            pfds[nfds].fd = g_pc_fd;
            pfds[nfds].events = POLLIN | ((g_pc_tx_off < g_pc_tx_len) ? POLLOUT : 0);
            nfds++;
        }
        if (pc_ctl_fd >= 0) { ctl_i = nfds; pfds[nfds].fd = pc_ctl_fd; pfds[nfds].events = POLLIN; nfds++; }
        if (pc_fft_fd >= 0) { fft_i = nfds; pfds[nfds].fd = pc_fft_fd; pfds[nfds].events = POLLIN; nfds++; }
        nfds = k15_web_fill_poll(&web_srv, pfds, nfds, &web_srv_i, &web_scan_i, web_cli_i);
        if (nfds > 0) poll(pfds, (nfds_t)nfds, poll_ms);
        else          usleep((useconds_t)poll_ms * 1000u);

        uint64_t now = mono_ms();

        // Retry any optional listener socket that failed to open at startup
        if ((pc_srv_fd < 0 || pc_ctl_fd < 0 || pc_fft_fd < 0 || (lcfg.web_enable && web_srv.srv_fd < 0)) &&
            (now - last_sock_retry_ms >= 5000ULL)) {
            last_sock_retry_ms = now;
            if (pc_srv_fd < 0) pc_srv_fd = pc_open_tcp_listener();
            if (pc_ctl_fd < 0) pc_ctl_fd = pc_open_ctl_sock();
            if (pc_fft_fd < 0) pc_fft_fd = pc_open_fft_udp();
            if (lcfg.web_enable && web_srv.srv_fd < 0) web_srv.srv_fd = k15_web_open_listener();
        }

        // 0. PC LAN sync accept, receive, outgoing flush, UDP FFT, and touchscreen control relay
        if (srv_i >= 0 && (pfds[srv_i].revents & POLLIN)) {
            struct sockaddr_in peer;
            socklen_t plen = sizeof(peer);
            int cfd = accept(pc_srv_fd, (struct sockaddr *)&peer, &plen);
            if (cfd >= 0) {
                int fl = fcntl(cfd, F_GETFL, 0);
                if (fl >= 0) fcntl(cfd, F_SETFL, fl | O_NONBLOCK);
                // Clean handover: reset previous companion session state & queues
                if (g_pc_fd >= 0) pc_disconnect();
                g_pc_fd = cfd;
                g_pc_peer_ip = peer.sin_addr.s_addr;
                g_pc_last_rx_ms = now;
                pc_fft_sent = -1; // force re-sync FFT state on reconnect
            }
        }
        if (pc_i >= 0 && g_pc_fd >= 0 && (pfds[pc_i].revents & POLLOUT)) {
            pc_tx_flush();
        }
        if (pc_i >= 0 && g_pc_fd >= 0 && (pfds[pc_i].revents & (POLLIN | POLLERR | POLLHUP))) {
            pc_drain_socket(now);
        }
        if (fft_i >= 0 && (pfds[fft_i].revents & POLLIN)) {
            pc_drain_fft_udp(pc_fft_fd, input_mode, now);
        }
        if (g_pc_fd >= 0 && (now - g_pc_last_rx_ms) > 25000ULL) {
            pc_disconnect();
        }
        if (g_pc_fd >= 0) {
            int want_fft = (input_mode == 1 && access(SPEC_ON_FLAG, F_OK) == 0) ? 1 : 0;
            if (want_fft != pc_fft_sent) {
                if (pc_send_raw(want_fft ? "FFT 1\n" : "FFT 0\n") == 0) {
                    pc_fft_sent = want_fft;
                }
            }
        } else {
            pc_fft_sent = 0;
        }
        if (ctl_i >= 0 && (pfds[ctl_i].revents & POLLIN)) {
            char cbuf[32];
            ssize_t cn;
            int cnt = 0;
            while (cnt++ < 16 && (cn = recv(pc_ctl_fd, cbuf, sizeof(cbuf) - 1, 0)) > 0) {
                cbuf[cn] = '\0';
                pc_send_cmd(cbuf);
            }
        }

        int active = (strcmp(st.state, "playing") == 0 || strcmp(st.state, "paused") == 0);
        int pc_active = (g_pc_fd >= 0 &&
                         (strcmp(g_pc_st.state, "playing") == 0 || strcmp(g_pc_st.state, "paused") == 0));

        // 1. IR remote control (Streaming -> Spotify Connect; USB DAC -> Windows PC)
        if (ir_i >= 0 && (pfds[ir_i].revents & POLLIN)) {
            struct input_event ev;
            while (read(ir_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type != EV_MSC || ev.code != MSC_SCAN) continue;
                uint32_t sc = (uint32_t)ev.value;
                const char *cmd = NULL;
                if (sc == IR_CODE_PLAY) cmd = "p";
                else if (sc == IR_CODE_NEXT) cmd = "n";
                else if (sc == IR_CODE_PREV) cmd = "b";
                if (!cmd) continue;
                if (sc == last_ir_code && (now - last_ir_ms) < 350) {
                    last_ir_ms = now;
                    continue;
                }
                last_ir_code = sc;
                last_ir_ms = now;
                if (input_mode == 1 && g_pc_fd >= 0) pc_send_cmd(cmd);
                else if (input_mode == 7 && active) send_spot_cmd(cmd);
            }
        }

        // 2. Stock touchscreen taps & seek slider via fiio_ui.log
        int want_resync = 0;
        tail_poll(&tail, &st, input_mode, &want_resync);
        if (want_resync && active && input_mode == 7) {
            meta_due_ms = now + 200;
            cover_due_ms = now + 450;
            last_cover_track[0] = '\0';
        }

        // 3. Poll K15 input mode & LED brightness every 1 s
        int want_led_refresh = 0;
        int want_govee_refresh = 0;
        if (pc_active != prev_pc_active) {
            prev_pc_active = pc_active;
            if (input_mode == 1 && !lcfg.color_mode) {
                want_led_refresh = 1;
                if (pc_active) want_govee_refresh = 1;
                else cancel_govee_sync();
            }
        }
        if (now - last_input_poll >= 1000) {
            last_input_poll = now;
            prev_input_mode = input_mode;
            prev_rgb_level = rgb_level;
            query_sysconfig(&input_mode, &rgb_level, 0);
            if (input_mode == 7 && prev_input_mode != 7 && active) {
                meta_due_ms = now + 250;
                cover_due_ms = now + 500;
                last_cover_track[0] = '\0';
                if (!lcfg.color_mode) {
                    want_led_refresh = 1;
                    want_govee_refresh = 1;
                }
            } else if (input_mode != prev_input_mode) {
                if (!lcfg.color_mode) {
                    want_led_refresh = 1;
                    if (input_mode == 1 && pc_active) want_govee_refresh = 1;
                    else cancel_govee_sync();
                }
            }
            if (rgb_level != prev_rgb_level && knobs_showing_art) {
                want_led_refresh = 1;
            }
        }

        // 3b. Poll lights.conf mtime/inode every 200 ms (ignore unrelated fft_curve-only edits!)
        if (now - last_lcfg_poll >= 200) {
            last_lcfg_poll = now;
            struct stat sb;
            if (stat(LIGHTS_CFG_PATH, &sb) == 0 && (sb.st_mtime != lcfg_mtime || sb.st_ino != lcfg_ino)) {
                lcfg_mtime = sb.st_mtime;
                lcfg_ino = sb.st_ino;
                lights_cfg_t prev_lcfg = lcfg;
                lights_load_cfg(&lcfg);
                int color_changed = (lcfg.color_mode != prev_lcfg.color_mode ||
                                     lcfg.custom_c1 != prev_lcfg.custom_c1 ||
                                     lcfg.custom_c2 != prev_lcfg.custom_c2);
                int knob_changed = (lcfg.knob_enable != prev_lcfg.knob_enable ||
                                    lcfg.knob_mode != prev_lcfg.knob_mode || color_changed);
                int govee_changed = (lcfg.govee_ui != prev_lcfg.govee_ui ||
                                     lcfg.govee_enable != prev_lcfg.govee_enable ||
                                     lcfg.knob_mode != prev_lcfg.knob_mode ||
                                     color_changed ||
                                     lcfg.govee_count != prev_lcfg.govee_count ||
                                     memcmp(lcfg.govee, prev_lcfg.govee, sizeof(lcfg.govee)) != 0);
                if (!lcfg.govee_ui && prev_lcfg.govee_ui) {
                    k15_web_cancel_scan(&web_srv);
                    web_srv.govee_pwr_n = 0;
                    cancel_govee_sync();
                }
                if (knob_changed) want_led_refresh = 1;
                if (govee_changed) {
                    if (!lcfg.govee_ui || !lcfg.govee_enable) cancel_govee_sync();
                    else want_govee_refresh = 1;
                }
                if (lcfg.web_enable != prev_lcfg.web_enable) {
                    k15_web_set_enabled(&web_srv, lcfg.web_enable);
                }
            }
        }

        // 3c. Embedded zero-overhead HTTP configurator (TCP :15444)
        {
            uint8_t cust_c1[3] = {
                (uint8_t)((lcfg.custom_c1 >> 16) & 255u),
                (uint8_t)((lcfg.custom_c1 >> 8) & 255u),
                (uint8_t)(lcfg.custom_c1 & 255u)
            };
            uint8_t cust_c2[3] = {
                (uint8_t)((lcfg.custom_c2 >> 16) & 255u),
                (uint8_t)((lcfg.custom_c2 >> 8) & 255u),
                (uint8_t)(lcfg.custom_c2 & 255u)
            };
            k15_web_ctx_t wctx;
            memset(&wctx, 0, sizeof(wctx));
            wctx.input_mode = input_mode;
            wctx.pc_connected = (g_pc_fd >= 0);
            wctx.spot_active = active;
            if (input_mode == 1) {
                wctx.np_source = g_pc_source[0] ? g_pc_source : "Windows PC";
                wctx.np_state  = g_pc_st.state;
                wctx.np_title  = g_pc_st.title;
                wctx.np_artist = g_pc_st.artist;
                wctx.np_album  = g_pc_st.album;
                wctx.np_format = g_pc_format;
                wctx.np_rate_milli = g_pc_rate_milli;
                wctx.np_lyrics = g_pc_lyrics;
            } else {
                wctx.np_source = "Spotify Connect";
                wctx.np_state  = st.state;
                wctx.np_title  = st.title;
                wctx.np_artist = st.artist;
                wctx.np_album  = st.album;
                wctx.np_format = "44.1kHz / 24-bit";
                wctx.np_rate_milli = 1000;
                wctx.np_lyrics = 0;
            }
            const uint8_t *art1 = stock_blue, *art2 = stock_blue;
            if (input_mode == 7 && active && g_spot_colors_valid) { art1 = g_spot_c1; art2 = g_spot_c2; }
            else if (input_mode == 1 && pc_active && g_pc_colors_valid) { art1 = g_pc_c1; art2 = g_pc_c2; }
            memcpy(wctx.art_c1, art1, 3);
            memcpy(wctx.art_c2, art2, 3);
            const uint8_t *wc1 = lcfg.color_mode ? cust_c1 : art1;
            const uint8_t *wc2 = lcfg.color_mode ? cust_c2 : art2;
            memcpy(wctx.c1, wc1, 3);
            memcpy(wctx.c2, wc2, 3);

            k15_web_act_t wact;
            k15_web_service(&web_srv, pfds, web_srv_i, web_scan_i, web_cli_i, now, &lcfg, &wctx, &wact);
            if (wact.cfg_changed) {
                struct stat nsb;
                if (stat(LIGHTS_CFG_PATH, &nsb) == 0) {
                    lcfg_mtime = nsb.st_mtime;
                    lcfg_ino = nsb.st_ino;
                }
            }
            if (wact.want_led_refresh) want_led_refresh = 1;
            if (wact.want_govee_cancel) cancel_govee_sync();
            if (wact.want_govee_refresh) want_govee_refresh = 1;
            for (int ci = 0; ci < wact.ctl_n; ci++) {
                char cstr[2] = { wact.ctl_cmds[ci], '\0' };
                if (input_mode == 1 && g_pc_fd >= 0) pc_send_cmd(cstr);
                else if (input_mode == 7 && active) send_spot_cmd(cstr);
            }
        }

        // 4. Poll librespot status file every 150 ms
        if (now - last_state_poll >= 150) {
            last_state_poll = now;
            prev_st = st;
            read_state(&st);
            active = (strcmp(st.state, "playing") == 0 || strcmp(st.state, "paused") == 0);

            if (strcmp(st.state, "playing") == 0 && strcmp(prev_st.state, "playing") != 0) {
                int before = input_mode;
                query_sysconfig(&input_mode, &rgb_level, 1);
                if (before != input_mode && !lcfg.color_mode) {
                    want_led_refresh = want_govee_refresh = 1;
                    cancel_govee_sync();
                }
                if (g_spot_colors_valid && !lcfg.color_mode) want_led_refresh = 1;
            }

            if (active) {
                if (input_mode == 7 && !lcfg.color_mode && clear_due_ms && g_spot_colors_valid &&
                    st.cover && st.track[0] && !strcmp(last_cover_track, st.track))
                    want_govee_refresh = 1;
                clear_due_ms = 0;
                int has_meta = (st.title[0] != '\0');
                int meta_diff_prev = (strcmp(st.track, prev_st.track) != 0 ||
                                      strcmp(st.title, prev_st.title) != 0 ||
                                      strcmp(st.artist, prev_st.artist) != 0 ||
                                      st.duration_ms != prev_st.duration_ms);
                int meta_diff_pushed = (strcmp(st.track, pushed_st.track) != 0 ||
                                        strcmp(st.title, pushed_st.title) != 0 ||
                                        strcmp(st.artist, pushed_st.artist) != 0 ||
                                        st.duration_ms != pushed_st.duration_ms);
                int state_changed = (strcmp(st.state, pushed_st.state) != 0);
                int pos_jumped = (st.position_ms != prev_st.position_ms || st.at_ms != prev_st.at_ms);

                if (has_meta) {
                    if (meta_diff_prev) {
                        // Reset 300 ms debounce only on an actual new track change
                        meta_due_ms = now + 300;
                    } else if (meta_diff_pushed && meta_due_ms == 0) {
                        meta_due_ms = now + 100;
                    } else if (state_changed && meta_due_ms == 0) {
                        meta_due_ms = now + 80;
                    }
                }

                if (st.cover) {
                    struct stat csb;
                    if (stat(COVER_SRC, &csb) == 0 &&
                        (strcmp(last_cover_track, st.track) != 0 || csb.st_mtime != last_cover_mtime)) {
                        if (cover_due_ms == 0) cover_due_ms = now + 450;
                    }
                }

                if (pos_jumped && input_mode == 7 && meta_due_ms == 0 && now - last_ui_push_ms >= 150) {
                    uint32_t p = current_pos_ms(&st, now);
                    push_progress(p);
                    last_prog_sec = p / 1000;
                    last_prog_push = now;
                    last_ui_push_ms = now;
                }
            } else {
                if (!strcmp(prev_st.state, "playing") || !strcmp(prev_st.state, "paused")) {
                    if (input_mode == 7 && !lcfg.color_mode) cancel_govee_sync();
                    // Keep the cached colours until the debounced cover clear.
                    // A short gap can resume the same track without a new JPEG.
                }
                // Grace period of 1500 ms before clearing UI (avoids transition flicker)
                meta_due_ms = 0;
                cover_due_ms = 0;
                if (ui_showing_spotify && clear_due_ms == 0) {
                    clear_due_ms = now + 1500;
                }
            }
        }

        // 5. Execute debounced UI pushes (non-blocking scheduled actions, checked delivery + retry)
        if (input_mode == 7 && (now - last_ui_push_ms) >= 120) {
            if (clear_cover_due_ms != 0 && now >= clear_cover_due_ms) {
                if (push_cover(0) == 0) {
                    clear_cover_due_ms = 0;
                    last_ui_push_ms = now;
                } else {
                    clear_cover_due_ms = now + 200;
                }
            } else if (prog_due_ms != 0 && now >= prog_due_ms && active) {
                uint32_t p = current_pos_ms(&st, now);
                if (push_progress(p) == 0) {
                    prog_due_ms = 0;
                    last_prog_sec = p / 1000;
                    last_prog_push = now;
                    last_ui_push_ms = now;
                } else {
                    prog_due_ms = now + 200;
                }
            } else if (clear_due_ms != 0 && now >= clear_due_ms) {
                if (push_media_info(&st) == 0) {
                    clear_due_ms = 0;
                    clear_cover_due_ms = now + 120;
                    prog_due_ms = 0;
                    pushed_st = st;
                    ui_showing_spotify = 0;
                    last_cover_track[0] = '\0';
                    last_cover_mtime = 0;
                    last_ui_push_ms = now;
                    if (knobs_showing_art && !lcfg.color_mode) {
                        // Restore stock blue softly when Spotify stops
                        memcpy(led_start, led_cur, sizeof(led_cur));
                        k15_ws2812_targets(KNOB_MODE_PRIMARY, rgb_level, stock_blue, stock_blue, led_target);
                        led_fade_step = 1;
                        last_fade_ms = 0;
                        knobs_showing_art = 0;
                    }
                } else {
                    clear_due_ms = now + 200;
                }
            } else if (meta_due_ms != 0 && now >= meta_due_ms && active) {
                if (push_media_info(&st) == 0) {
                    meta_due_ms = 0;
                    clear_cover_due_ms = 0;
                    pushed_st = st;
                    ui_showing_spotify = 1;
                    prog_due_ms = now + 120;
                    last_ui_push_ms = now;
                    // Ensure cover update waits at least 260 ms after a202
                    if (cover_due_ms != 0 && cover_due_ms < now + 260)
                        cover_due_ms = now + 260;
                } else {
                    meta_due_ms = now + 200;
                }
            } else if (cover_due_ms != 0 && now >= cover_due_ms && active) {
                struct stat csb;
                if (st.cover && stat(COVER_SRC, &csb) == 0) {
                    if (csb.st_mtime != cover_fail_mtime || csb.st_size != cover_fail_size) {
                        cover_fail_mtime = csb.st_mtime;
                        cover_fail_size = csb.st_size;
                        cover_fail_count = 0;
                    }
                    int cover_result = push_cover(1);
                    if (cover_result == 0) {
                        cover_due_ms = 0;
                        cover_fail_count = 0;
                        last_cover_mtime = csb.st_mtime;
                        strncpy(last_cover_track, st.track, sizeof(last_cover_track) - 1);
                        last_cover_track[sizeof(last_cover_track) - 1] = '\0';
                        last_ui_push_ms = now;
                    } else if (cover_result > 0) {
                        // The JPEG was published. Retry notification without rejecting its source.
                        cover_due_ms = now + 1000;
                    } else if (++cover_fail_count <= 2) {
                        cover_due_ms = now + 350;
                    } else {
                        // Give up on unchanged invalid cover until source file changes
                        cover_due_ms = 0;
                        last_cover_mtime = csb.st_mtime;
                        strncpy(last_cover_track, st.track, sizeof(last_cover_track) - 1);
                        last_cover_track[sizeof(last_cover_track) - 1] = '\0';
                    }
                } else {
                    cover_due_ms = 0;
                }
            }
        }

        // 6. Periodic 1-second progress tick while playing on Streaming input (never blocked by cover retry!)
        if (input_mode == 7 && ui_showing_spotify &&
            strcmp(st.state, "playing") == 0 &&
            meta_due_ms == 0 && prog_due_ms == 0 &&
            (now - last_prog_push) >= 900 && (now - last_ui_push_ms) >= 250) {
            uint32_t p = current_pos_ms(&st, now);
            uint32_t sec = p / 1000;
            if (sec != last_prog_sec) {
                if (push_progress(p) == 0) {
                    last_prog_sec = sec;
                    last_prog_push = now;
                    last_ui_push_ms = now;
                }
            }
        }

        // 7. Apply album-art (or custom static) colors to K15 knob LEDs & Govee LAN (ON-only)
        //    Supports BOTH Streaming (INPUT_MODE=7 -> Spotify) and USB DAC (INPUT_MODE=1 -> PC)
        if (initial_custom_push) {
            initial_custom_push = 0;
            want_led_refresh = 1;
            if (lcfg.govee_ui && lcfg.govee_enable) want_govee_refresh = 1;
        }
        if (g_spot_colors_dirty) {
            g_spot_colors_dirty = 0;
            if (!lcfg.color_mode && input_mode == 7) { want_led_refresh = 1; want_govee_refresh = 1; }
        }
        if (g_pc_colors_dirty) {
            g_pc_colors_dirty = 0;
            if (!lcfg.color_mode && input_mode == 1) { want_led_refresh = 1; want_govee_refresh = 1; }
        }

        uint8_t custom_c1_rgb[3] = {
            (uint8_t)((lcfg.custom_c1 >> 16) & 255u),
            (uint8_t)((lcfg.custom_c1 >> 8) & 255u),
            (uint8_t)(lcfg.custom_c1 & 255u)
        };
        uint8_t custom_c2_rgb[3] = {
            (uint8_t)((lcfg.custom_c2 >> 16) & 255u),
            (uint8_t)((lcfg.custom_c2 >> 8) & 255u),
            (uint8_t)(lcfg.custom_c2 & 255u)
        };
        const uint8_t *act_c1 = NULL, *act_c2 = NULL;
        if (lcfg.color_mode) {
            act_c1 = custom_c1_rgb; act_c2 = custom_c2_rgb;
        } else if (input_mode == 7 && active && g_spot_colors_valid) {
            act_c1 = g_spot_c1; act_c2 = g_spot_c2;
        } else if (input_mode == 1 && pc_active && g_pc_colors_valid) {
            act_c1 = g_pc_c1; act_c2 = g_pc_c2;
        }

        // Keep /tmp/k15-lights.state synced with actual displayed palette for k15-spec previews
        {
            const uint8_t *eff_c1 = (act_c1 && (lcfg.knob_enable || (lcfg.govee_ui && lcfg.govee_enable)))
                                  ? act_c1 : stock_blue;
            const uint8_t *eff_c2 = (act_c2 && (lcfg.knob_enable || (lcfg.govee_ui && lcfg.govee_enable)))
                                  ? act_c2 : stock_blue;
            if (memcmp(eff_c1, last_state_c1, 3) != 0 || memcmp(eff_c2, last_state_c2, 3) != 0) {
                memcpy(last_state_c1, eff_c1, 3);
                memcpy(last_state_c2, eff_c2, 3);
                lights_write_colors(eff_c1, eff_c2);
            }
        }

        if (want_led_refresh) {
            if (act_c1 && lcfg.knob_enable) {
                memcpy(led_start, led_cur, sizeof(led_cur));
                k15_ws2812_targets(lcfg.knob_mode, rgb_level, act_c1, act_c2, led_target);
                led_fade_step = 1;
                last_fade_ms = 0;
                knobs_showing_art = 1;
            } else if (knobs_showing_art) {
                memcpy(led_start, led_cur, sizeof(led_cur));
                k15_ws2812_targets(KNOB_MODE_PRIMARY, rgb_level, stock_blue, stock_blue, led_target);
                led_fade_step = 1;
                last_fade_ms = 0;
                knobs_showing_art = 0;
            }
        }
        if (want_govee_refresh) {
            if (act_c1 && lcfg.govee_ui && lcfg.govee_enable) {
                request_govee_sync(&lcfg, act_c1, act_c2);
            } else {
                cancel_govee_sync();
            }
        }
        pump_govee_sync(&lcfg);

        // Advance smooth knob LED crossfade (~30 fps, 16 steps = ~480 ms)
        if (led_fade_step > 0 && (now - last_fade_ms) >= 28) {
            last_fade_ms = now;
            float t = (float)led_fade_step / (float)LED_FADE_STEPS;
            // Smooth ease-out curve
            float e = 1.0f - (1.0f - t) * (1.0f - t);
            for (int i = 0; i < 6; i++) {
                for (int c = 0; c < 3; c++) {
                    float v = (float)led_start[i][c] + ((float)led_target[i][c] - (float)led_start[i][c]) * e;
                    int iv = (int)(v + 0.5f);
                    led_cur[i][c] = (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
                }
            }
            k15_ws2812_set6(led_cur);
            led_fade_step++;
            if (led_fade_step > LED_FADE_STEPS) led_fade_step = 0;
        }

        // 8. Periodic 5-minute maintenance: prune cached offline art/metadata >30 min & cap log
        if (last_maint_ms == 0 || (now - last_maint_ms) >= 300000ULL) {
            last_maint_ms = now;
            maintenance_tick();
        }
    }

    k15_web_shutdown(&web_srv);
    cancel_govee_sync();
    if (tail.fp) fclose(tail.fp);
    if (ir_fd >= 0) close(ir_fd);
    if (g_pc_fd >= 0) close(g_pc_fd);
    if (pc_srv_fd >= 0) close(pc_srv_fd);
    if (pc_ctl_fd >= 0) close(pc_ctl_fd);
    if (pc_fft_fd >= 0) close(pc_fft_fd);
    if (g_fft_shm) munmap(g_fft_shm, sizeof(k15_fft_shm_t));
    unlink(PC_CTL_SOCK);
    return 0;
}
