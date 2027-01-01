// k15_lights.h: Shared FiiO K15 WS2812 knob LED driver + Govee LAN control + persistent config.
// Used by both k15-spotbridge (color extraction & sync) and k15-spec (touchscreen Lights picker UI).

#ifndef K15_LIGHTS_H
#define K15_LIGHTS_H

#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <netinet/in.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>
#include "k15_common.h"

#define LIGHTS_CFG_PATH   "/usr/data/spotify/lights.conf"
#define LIGHTS_CFG_TMP    "/usr/data/spotify/lights.conf.tmp"
#define LIGHTS_CFG_LOCK   "/tmp/k15-cfg.lock"
#define LIGHTS_STATE_PATH "/tmp/k15-lights.state"
#define LIGHTS_STATE_TMP  "/tmp/k15-lights.state.tmp"
#define GOVEE_LOCK_PATH   "/tmp/k15-govee.lock"
#define GOVEE_GEN_PATH    "/tmp/k15-govee.gen"
#define WS2812_DEV        "/dev/ws2812_pwm"
#define PWM_CFG_PATH      "/sys/devices/platform/ahb2/134c0000.pwm/config"
#define PWM_EN_PATH       "/sys/devices/platform/ahb2/134c0000.pwm/enable"
#define WS2812_IOCTL_SET  0x8004ef03u

#include "k15_govee.h"

static inline int lights_cfg_lock_acquire(void) {
    int fd = open(LIGHTS_CFG_LOCK, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX) < 0) {
        if (errno == EINTR) continue;
        close(fd);
        return -1;
    }
    return fd;
}

static inline void lights_cfg_lock_release(int fd) {
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}

static inline int lights_load_cfg_path(lights_cfg_t *out, const char *path) {
    lights_cfg_t parsed, *cfg = &parsed;
    lights_cfg_defaults(cfg);
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    char line[256];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (line[0] == '\0' || line[0] == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line;
        char *v = eq + 1;
        if (strcmp(k, "knob_enable") == 0) cfg->knob_enable = atoi(v) ? 1 : 0;
        else if (strcmp(k, "knob_mode") == 0) {
            int m = atoi(v);
            cfg->knob_mode = (m >= 0 && m <= 2) ? m : KNOB_MODE_COMBINED;
        } else if (strcmp(k, "govee_enable") == 0) cfg->govee_enable = atoi(v) ? 1 : 0;
        else if (strcmp(k, "govee_ui") == 0) cfg->govee_ui = atoi(v) ? 1 : 0;
        else if (strcmp(k, "fft_curve") == 0) cfg->fft_curve = atoi(v) ? 1 : 0;
        else if (strcmp(k, "auto_usb") == 0) cfg->auto_usb = atoi(v) ? 1 : 0;
        else if (strcmp(k, "ambient_bg") == 0) {
            int a = atoi(v);
            if (a <= 0) cfg->ambient_bg = 0;
            else if (a == 1) cfg->ambient_bg = 22;
            else cfg->ambient_bg = (a < 5) ? 5 : (a > 45 ? 45 : a);
        }
        else if (strcmp(k, "simple_default") == 0) cfg->simple_default = atoi(v) ? 1 : 0;
        else if (strcmp(k, "lyrics_offset") == 0) {
            int o = atoi(v);
            if (o < -2000) o = -2000;
            if (o > 2000) o = 2000;
            cfg->lyrics_offset = o;
        }
        else if (strcmp(k, "vol_style") == 0) {
            int vs = atoi(v);
            cfg->vol_style = (vs >= 0 && vs <= 2) ? vs : 0;
        }
        else if (strcmp(k, "color_mode") == 0) cfg->color_mode = atoi(v) ? 1 : 0;
        else if (strcmp(k, "custom_c1") == 0) {
            unsigned long c = strtoul(v[0] == '#' ? v + 1 : v, NULL, 16);
            cfg->custom_c1 = (uint32_t)(c & 0xFFFFFFu);
        }
        else if (strcmp(k, "custom_c2") == 0) {
            unsigned long c = strtoul(v[0] == '#' ? v + 1 : v, NULL, 16);
            cfg->custom_c2 = (uint32_t)(c & 0xFFFFFFu);
        }
        else if (strcmp(k, "web_enable") == 0) cfg->web_enable = atoi(v) ? 1 : 0;
        else if (strcmp(k, "govee") == 0 && cfg->govee_count < MAX_GOVEE_DEVS) {
            // Backwards-compatible format: ip|sku|enabled[|device_id[|role[|alias]]]
            char *f[6] = { v, NULL, NULL, NULL, NULL, NULL };
            int nf = 1;
            char *cur = v;
            while (nf < 6) {
                char *bar = strchr(cur, '|');
                if (!bar) break;
                *bar = '\0';
                f[nf++] = bar + 1;
                cur = bar + 1;
            }
            if (nf < 2 || f[0][0] == '\0') continue;
            if (strlen(f[0]) >= sizeof(cfg->govee[0].ip) ||
                (nf >= 4 && strlen(f[3]) >= sizeof(cfg->govee[0].id))) continue;
            govee_dev_t *g = &cfg->govee[cfg->govee_count++];
            memset(g, 0, sizeof(*g));
            strncpy(g->ip, f[0], sizeof(g->ip) - 1);
            strncpy(g->sku, (f[1] && f[1][0]) ? f[1] : "Govee", sizeof(g->sku) - 1);
            if (nf >= 3 && f[2]) g->enabled = atoi(f[2]) ? 1 : 0;
            if (nf >= 4 && f[3] && f[3][0]) strncpy(g->id, f[3], sizeof(g->id) - 1);
            if (nf >= 5 && f[4] && f[4][0]) {
                int r = atoi(f[4]);
                g->role = (r >= 0 && r <= 3) ? r : GOVEE_ROLE_AUTO;
            }
            if (nf >= 6 && f[5] && f[5][0]) k15_utf8_copy_trunc(g->alias, sizeof(g->alias), f[5]);
            g->power_on = -1;
        }
    }
    int failed = ferror(f);
    if (fclose(f) != 0 || failed) { errno = EIO; return -1; }
    if (!cfg->govee_ui) cfg->govee_enable = 0;
    *out = parsed;
    return 0;
}

static inline int lights_load_cfg(lights_cfg_t *cfg) {
    return lights_load_cfg_path(cfg, LIGHTS_CFG_PATH);
}

// Atomic save using a PID-unique temporary file (caller holds LIGHTS_CFG_LOCK when needed).
static inline int lights_save_cfg_path_unlocked(const lights_cfg_t *cfg, const char *path) {
    char tmp[320];
    int tn = snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid());
    if (tn <= 0 || (size_t)tn >= sizeof(tmp)) return -1;
    FILE *f = fopen(tmp, "w");
    if (!f) return -1;
    fprintf(f, "knob_enable=%d\n", cfg->knob_enable ? 1 : 0);
    fprintf(f, "knob_mode=%d\n", cfg->knob_mode);
    fprintf(f, "govee_enable=%d\n", (cfg->govee_ui && cfg->govee_enable) ? 1 : 0);
    fprintf(f, "govee_ui=%d\n", cfg->govee_ui ? 1 : 0);
    fprintf(f, "fft_curve=%d\n", cfg->fft_curve ? 1 : 0);
    fprintf(f, "auto_usb=%d\n", cfg->auto_usb ? 1 : 0);
    fprintf(f, "ambient_bg=%d\n", cfg->ambient_bg);
    fprintf(f, "simple_default=%d\n", cfg->simple_default ? 1 : 0);
    fprintf(f, "lyrics_offset=%d\n", cfg->lyrics_offset);
    fprintf(f, "vol_style=%d\n", (cfg->vol_style >= 0 && cfg->vol_style <= 2) ? cfg->vol_style : 0);
    fprintf(f, "color_mode=%d\n", cfg->color_mode ? 1 : 0);
    fprintf(f, "custom_c1=%06x\n", (unsigned)(cfg->custom_c1 & 0xFFFFFFu));
    fprintf(f, "custom_c2=%06x\n", (unsigned)(cfg->custom_c2 & 0xFFFFFFu));
    fprintf(f, "web_enable=%d\n", cfg->web_enable ? 1 : 0);
    for (int i = 0; i < cfg->govee_count && i < MAX_GOVEE_DEVS; i++) {
        const govee_dev_t *g = &cfg->govee[i];
        if (g->alias[0] || g->role != GOVEE_ROLE_AUTO) {
            fprintf(f, "govee=%s|%s|%d|%s|%d|%s\n",
                    g->ip, g->sku, g->enabled ? 1 : 0, g->id, g->role, g->alias);
        } else if (g->id[0]) {
            fprintf(f, "govee=%s|%s|%d|%s\n",
                    g->ip, g->sku, g->enabled ? 1 : 0, g->id);
        } else {
            fprintf(f, "govee=%s|%s|%d\n",
                    g->ip, g->sku, g->enabled ? 1 : 0);
        }
    }
    int err = ferror(f);
    if (fclose(f) != 0 || err) {
        unlink(tmp);
        return -1;
    }
    if (rename(tmp, path) != 0) {
        unlink(tmp);
        return -1;
    }
    return 0;
}

// Initialise only a genuinely missing file, under the same lock as both writers.
static inline int lights_cfg_init(lights_cfg_t *cfg) {
    int fd = lights_cfg_lock_acquire();
    if (fd < 0) return -1;
    int rc = lights_load_cfg(cfg);
    if (rc < 0 && errno == ENOENT) {
        lights_cfg_defaults(cfg);
        rc = lights_save_cfg_path_unlocked(cfg, LIGHTS_CFG_PATH);
    }
    lights_cfg_lock_release(fd);
    return rc;
}

// Record only the revision observed BEFORE a successful load. A concurrent
// atomic rename then causes at most one extra reload, never a missed update.
static inline int lights_cfg_poll(lights_cfg_t *cfg, struct stat *last) {
    struct stat sb;
    if (stat(LIGHTS_CFG_PATH, &sb) < 0 ||
        (sb.st_ino == last->st_ino && sb.st_size == last->st_size &&
         sb.st_mtim.tv_sec == last->st_mtim.tv_sec &&
         sb.st_mtim.tv_nsec == last->st_mtim.tv_nsec)) return 0;
    if (lights_load_cfg(cfg) < 0) return 0;
    *last = sb;
    return 1;
}

// Locked read-modify-write transaction so concurrent writers (K15 touchscreen + Web UI)
// never overwrite unrelated fields. Only writes disk when state actually changes.
static inline int lights_cfg_transact_path(lights_cfg_t *cfg, const char *path,
                                           int (*mut_fn)(lights_cfg_t *fresh, void *ud),
                                           void *ud, int *changed_out) {
    if (changed_out) *changed_out = 0;
    int lfd = lights_cfg_lock_acquire();
    if (lfd < 0) return -1;
    lights_cfg_t fresh;
    if (lights_load_cfg_path(&fresh, path) != 0) {
        if (errno != ENOENT) {
            lights_cfg_lock_release(lfd);
            return -1;
        }
        fresh = *cfg;
    }
    // Preserve caller's runtime power_on readings across reload
    for (int i = 0; i < fresh.govee_count; i++) {
        int oi = govee_find_match_idx(cfg, fresh.govee[i].id, fresh.govee[i].ip);
        if (oi >= 0 && strcmp(cfg->govee[oi].ip, fresh.govee[i].ip) == 0)
            fresh.govee[i].power_on = cfg->govee[oi].power_on;
    }
    lights_cfg_t before = fresh;
    int mrc = mut_fn(&fresh, ud);
    if (mrc < 0) {
        lights_cfg_lock_release(lfd);
        return mrc;
    }
    int changed = (memcmp(&before, &fresh, sizeof(fresh)) != 0);
    if (changed) {
        if (lights_save_cfg_path_unlocked(&fresh, path) != 0) {
            lights_cfg_lock_release(lfd);
            return -1;
        }
    }
    *cfg = fresh;
    if (changed_out) *changed_out = changed;
    lights_cfg_lock_release(lfd);
    return 0;
}

static inline int lights_cfg_transact(lights_cfg_t *cfg,
                                      int (*mut_fn)(lights_cfg_t *fresh, void *ud),
                                      void *ud, int *changed_out) {
    return lights_cfg_transact_path(cfg, LIGHTS_CFG_PATH, mut_fn, ud, changed_out);
}

static inline void lights_write_colors(const uint8_t c1[3], const uint8_t c2[3]) {
    FILE *f = fopen(LIGHTS_STATE_TMP, "w");
    if (!f) return;
    fprintf(f, "c1=%u,%u,%u\nc2=%u,%u,%u\n",
            c1[0], c1[1], c1[2], c2[0], c2[1], c2[2]);
    fclose(f);
    rename(LIGHTS_STATE_TMP, LIGHTS_STATE_PATH);
}

static inline int lights_read_colors(uint8_t c1[3], uint8_t c2[3]) {
    FILE *f = fopen(LIGHTS_STATE_PATH, "r");
    if (!f) return -1;
    int ok = 0;
    char line[64];
    while (fgets(line, sizeof(line), f)) {
        unsigned r, g, b;
        if (sscanf(line, "c1=%u,%u,%u", &r, &g, &b) == 3) {
            c1[0] = (uint8_t)r; c1[1] = (uint8_t)g; c1[2] = (uint8_t)b;
            ok |= 1;
        } else if (sscanf(line, "c2=%u,%u,%u", &r, &g, &b) == 3) {
            c2[0] = (uint8_t)r; c2[1] = (uint8_t)g; c2[2] = (uint8_t)b;
            ok |= 2;
        }
    }
    fclose(f);
    return (ok == 3) ? 0 : -1;
}

// ---------- WS2812 Hardware Driver (6 LEDs across the 2 front knobs) ----------

struct k15_ws2812_cmd {
    uint32_t index;
    uint32_t count;
    uint8_t  r, g, b, pad;
};

static inline void k15_pwm_write20(const char *path, const char *val) {
    char buf[20];
    memset(buf, 0, sizeof(buf));
    strncpy(buf, val, sizeof(buf) - 1);
    int fd = open(path, O_WRONLY);
    if (fd >= 0) {
        if (write(fd, buf, sizeof(buf)) < 0) { /* ignore */ }
        close(fd);
    }
}

static inline int k15_ws2812_set6(const uint8_t rgb[6][3]) {
    int fd = open(WS2812_DEV, O_RDWR);
    if (fd < 0) return -1;
    for (int i = 0; i < 6; i++) {
        struct k15_ws2812_cmd cmd = {
            (uint32_t)i, 1, rgb[i][0], rgb[i][1], rgb[i][2], 0
        };
        if (ioctl(fd, WS2812_IOCTL_SET, &cmd) < 0) {
            close(fd);
            return -1;
        }
    }
    close(fd);
    k15_pwm_write20(PWM_CFG_PATH, "1 2 2");
    k15_pwm_write20(PWM_EN_PATH, "1");
    usleep(5000);
    k15_pwm_write20(PWM_EN_PATH, "0");
    return 0;
}

static inline void k15_ws2812_targets(int mode, int rgb_level,
                                      const uint8_t c1[3], const uint8_t c2[3],
                                      uint8_t out[6][3]) {
    if (rgb_level < 0) rgb_level = 5;
    if (rgb_level > 5) rgb_level = 5;
    float scale = (float)rgb_level / 5.0f;

    static const float grad_t[6] = { 0.00f, 0.20f, 0.40f, 0.60f, 0.80f, 1.00f };
    for (int i = 0; i < 6; i++) {
        float t = 0.0f;
        if (mode == KNOB_MODE_COMBINED) t = grad_t[i];
        else if (mode == KNOB_MODE_SPLIT) t = (i < 3) ? 0.0f : 1.0f;
        else t = 0.0f; // KNOB_MODE_PRIMARY

        for (int c = 0; c < 3; c++) {
            float v = ((float)c1[c] * (1.0f - t) + (float)c2[c] * t) * scale;
            int iv = (int)(v + 0.5f);
            out[i][c] = (uint8_t)(iv < 0 ? 0 : (iv > 255 ? 255 : iv));
        }
    }
}

// ---------- Govee LAN UDP API (Multicast 4001, Replies 4002, Commands 4003) ----------

static inline int govee_lock_acquire(void) {
    int fd = open(GOVEE_LOCK_PATH, O_RDWR | O_CREAT | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    while (flock(fd, LOCK_EX) < 0) {
        if (errno == EINTR) continue;
        close(fd);
        return -1;
    }
    return fd;
}

static inline void govee_lock_release(int fd) {
    if (fd >= 0) {
        flock(fd, LOCK_UN);
        close(fd);
    }
}

static inline uint32_t govee_gen_read(void) {
    FILE *f = fopen(GOVEE_GEN_PATH, "r");
    if (!f) return 0;
    unsigned long v = 0;
    if (fscanf(f, "%lu", &v) != 1) v = 0;
    fclose(f);
    return (uint32_t)v;
}

static inline uint32_t govee_gen_bump(void) {
    uint32_t v = govee_gen_read() + 1u;
    FILE *f = fopen(GOVEE_GEN_PATH ".tmp", "w");
    if (f) {
        fprintf(f, "%u\n", v);
        fclose(f);
        rename(GOVEE_GEN_PATH ".tmp", GOVEE_GEN_PATH);
    }
    return v;
}

static inline int govee_open_rx4002(void) {
    int rx = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (rx < 0) return -1;
    int on = 1;
    setsockopt(rx, SOL_SOCKET, SO_REUSEADDR, &on, sizeof(on));
#ifdef SO_REUSEPORT
    setsockopt(rx, SOL_SOCKET, SO_REUSEPORT, &on, sizeof(on));
#endif
    struct sockaddr_in l;
    memset(&l, 0, sizeof(l));
    l.sin_family = AF_INET;
    l.sin_addr.s_addr = htonl(INADDR_ANY);
    l.sin_port = htons(4002);
    for (int attempt = 0; attempt < 5; attempt++) {
        if (bind(rx, (struct sockaddr *)&l, sizeof(l)) == 0) return rx;
        usleep(80000);
    }
    close(rx);
    return -1;
}

static inline int govee_extract_json_str(const char *json, const char *key, char *out, size_t out_sz) {
    return k15_json_extract_str(json, key, out, out_sz);
}

static inline void govee_query_status_unlocked(lights_cfg_t *cfg, int wait_ms) {
    if (cfg->govee_count <= 0) return;
    for (int i = 0; i < cfg->govee_count; i++) cfg->govee[i].power_on = -1;
    int rx = govee_open_rx4002();
    if (rx < 0) return;
    int tx = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (tx < 0) { close(rx); return; }

    const char *q = "{\"msg\":{\"cmd\":\"devStatus\",\"data\":{}}}";
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < cfg->govee_count; i++) {
            if (cfg->govee[i].power_on != -1 || !govee_unique(cfg, i)) continue;
            struct sockaddr_in d;
            memset(&d, 0, sizeof(d));
            d.sin_family = AF_INET;
            d.sin_port = htons(4003);
            if (inet_aton(cfg->govee[i].ip, &d.sin_addr)) {
                sendto(tx, q, strlen(q), 0, (struct sockaddr *)&d, sizeof(d));
            }
        }
        int slices = (wait_ms / 2) / 25;
        if (slices < 2) slices = 2;
        for (int s = 0; s < slices; s++) {
            int remaining = 0;
            for (int i = 0; i < cfg->govee_count; i++)
                if (cfg->govee[i].power_on == -1 && govee_unique(cfg, i)) remaining++;
            if (remaining == 0) break;

            struct pollfd pfd = { .fd = rx, .events = POLLIN };
            if (poll(&pfd, 1, 25) > 0 && (pfd.revents & POLLIN)) {
                char buf[1024];
                struct sockaddr_in from;
                socklen_t flen = sizeof(from);
                ssize_t n = recvfrom(rx, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &flen);
                if (n <= 0) continue;
                buf[n] = '\0';
                const char *sip = inet_ntoa(from.sin_addr);
                if ((size_t)n >= sizeof(buf) - 1 || memchr(buf, 0, (size_t)n)) continue;
                int onoff = govee_power(buf);
                if (onoff >= 0) {
                    for (int i = 0; i < cfg->govee_count; i++) {
                        if (strcmp(cfg->govee[i].ip, sip) == 0) {
                            cfg->govee[i].power_on = onoff;
                        }
                    }
                }
            }
        }
    }
    close(tx);
    close(rx);
}

static inline void govee_query_status(lights_cfg_t *cfg, int wait_ms) {
    int lfd = govee_lock_acquire();
    if (lfd < 0) return;
    govee_query_status_unlocked(cfg, wait_ms);
    govee_lock_release(lfd);
}

// Raw background discovery payload shared by both k15-spec and k15-spotbridge web worker.
// Keeps freshly discovered LAN devices separate from starting config so forgetting a lamp
// mid-scan can never resurrect it when reconciling in the parent under LIGHTS_CFG_LOCK.
typedef struct {
    int full_scan;
    // Identities at scan start, including legacy IP-only entries.
    int known_count;
    govee_identity_t known[MAX_GOVEE_DEVS];
    int seen_count;
    govee_dev_t seen[MAX_GOVEE_DEVS];
    int pwr_count;
    govee_dev_t pwr[MAX_GOVEE_DEVS];
} k15_govee_scan_msg_t;

// Raw multicast scan returning ONLY freshly observed Govee devices (caller holds govee lock).
static inline int govee_scan_raw_unlocked(govee_dev_t *seen, int max_seen, int wait_ms) {
    int rx = govee_open_rx4002();
    if (rx < 0) return -1;
    int tx = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (tx < 0) { close(rx); return -1; }

    unsigned char ttl = 2;
    setsockopt(tx, IPPROTO_IP, IP_MULTICAST_TTL, &ttl, sizeof(ttl));
    struct sockaddr_in maddr;
    memset(&maddr, 0, sizeof(maddr));
    maddr.sin_family = AF_INET;
    maddr.sin_port = htons(4001);
    inet_aton("239.255.255.250", &maddr.sin_addr);

    const char *scan = "{\"msg\":{\"cmd\":\"scan\",\"data\":{\"account_topic\":\"reserve\"}}}";
    sendto(tx, scan, strlen(scan), 0, (struct sockaddr *)&maddr, sizeof(maddr));
    usleep(120000);
    sendto(tx, scan, strlen(scan), 0, (struct sockaddr *)&maddr, sizeof(maddr));
    close(tx);

    int seen_count = 0;
    int slices = wait_ms / 50;
    if (slices < 4) slices = 4;
    for (int s = 0; s < slices; s++) {
        struct pollfd pfd = { .fd = rx, .events = POLLIN };
        if (poll(&pfd, 1, 50) > 0 && (pfd.revents & POLLIN)) {
            char buf[1024];
            struct sockaddr_in from;
            socklen_t flen = sizeof(from);
            ssize_t n = recvfrom(rx, buf, sizeof(buf) - 1, 0, (struct sockaddr *)&from, &flen);
            if (n <= 0) continue;
            buf[n] = '\0';
            if ((size_t)n >= sizeof(buf) - 1 || memchr(buf, 0, (size_t)n) ||
                !strstr(buf, "\"scan\"")) continue;
            char ip[24] = "", sku[24] = "", dev_id[32] = "";
            if (govee_extract_json_str(buf, "ip", ip, sizeof(ip)) != 0) {
                strncpy(ip, inet_ntoa(from.sin_addr), sizeof(ip) - 1);
            }
            if (govee_extract_json_str(buf, "sku", sku, sizeof(sku)) != 0) {
                strcpy(sku, "Govee");
            }
            if (govee_extract_json_str(buf, "device", dev_id, sizeof(dev_id)) != 0 ||
                strcmp(ip, inet_ntoa(from.sin_addr)) != 0 ||
                strpbrk(dev_id, "|\\\r\n") || strpbrk(sku, "|\\\r\n")) continue;

            int dup = -1;
            for (int i = 0; i < seen_count; i++) {
                if ((dev_id[0] && seen[i].id[0] && strcmp(seen[i].id, dev_id) == 0) ||
                    ((!dev_id[0] || !seen[i].id[0]) && strcmp(seen[i].ip, ip) == 0)) {
                    dup = i;
                    break;
                }
            }
            if (dup < 0 && seen_count < max_seen) {
                govee_dev_t *g = &seen[seen_count++];
                memset(g, 0, sizeof(*g));
                strncpy(g->ip, ip, sizeof(g->ip) - 1);
                strncpy(g->sku, sku, sizeof(g->sku) - 1);
                if (dev_id[0]) strncpy(g->id, dev_id, sizeof(g->id) - 1);
                g->power_on = -1;
            }
        }
    }
    close(rx);
    return seen_count;
}

static inline void govee_run_scan_msg(const lights_cfg_t *known, int full_scan,
                                      int wait_ms, k15_govee_scan_msg_t *out) {
    memset(out, 0, sizeof(*out));
    out->full_scan = full_scan ? 1 : 0;
    out->known_count = known->govee_count;
    for (int i = 0; i < known->govee_count; ++i)
        out->known[i] = govee_identity(&known->govee[i]);
    int lfd = govee_lock_acquire();
    if (lfd < 0) return;

    lights_cfg_t probe = *known;
    if (full_scan) {
        int sc = govee_scan_raw_unlocked(out->seen, MAX_GOVEE_DEVS, wait_ms);
        if (sc > 0) {
            out->seen_count = sc;
            govee_reconcile(&probe, out->seen, out->seen_count);
        }
        govee_query_status_unlocked(&probe, 400);
    } else {
        govee_query_status_unlocked(&probe, wait_ms);
    }
    out->pwr_count = probe.govee_count;
    for (int i = 0; i < probe.govee_count && i < MAX_GOVEE_DEVS; i++) {
        out->pwr[i] = probe.govee[i];
    }
    govee_lock_release(lfd);
}

static inline int govee_apply_scan_mut(lights_cfg_t *fresh, void *ud) {
    const k15_govee_scan_msg_t *msg = (const k15_govee_scan_msg_t *)ud;
    if (!fresh->govee_ui) return 0; // Discard stale results if Govee was disabled mid-scan
    if (msg->full_scan && msg->seen_count > 0) {
        govee_reconcile_scan(fresh, msg->seen, msg->seen_count, msg->known, msg->known_count);
    }
    return 0;
}

// Reconcile raw scan observations once under LIGHTS_CFG_LOCK and apply fresh power_on status.
static inline int govee_apply_scan_msg(lights_cfg_t *cfg, const k15_govee_scan_msg_t *msg,
                                       int *saved_out) {
    if (saved_out) *saved_out = 0;
    if (!cfg->govee_ui) return 0;
    if (msg->full_scan && msg->seen_count > 0) {
        if (lights_cfg_transact(cfg, govee_apply_scan_mut, (void *)msg, saved_out) != 0)
            return -1;
    }
    if (!cfg->govee_ui) return 0;
    for (int i = 0; i < msg->pwr_count && i < MAX_GOVEE_DEVS; i++) {
        int idx = govee_find_match_idx(cfg, msg->pwr[i].id, msg->pwr[i].ip);
        if (idx >= 0 && strcmp(cfg->govee[idx].ip, msg->pwr[i].ip) == 0) {
            cfg->govee[idx].power_on = msg->pwr[i].power_on;
        }
    }
    return 0;
}

// Only sends colorwc to enabled Govee lights whose live devStatus reports onOff == 1,
// coordinated with mandatory flock + generation counter + live config re-check.
static inline void govee_sync_if_on_gen(const lights_cfg_t *cfg_in,
                                        const uint8_t c1[3], const uint8_t c2[3],
                                        uint32_t expected_gen) {
    if (!cfg_in->govee_ui || !cfg_in->govee_enable || cfg_in->govee_count <= 0) return;

    int lfd = govee_lock_acquire();
    if (lfd < 0) return;

    if (expected_gen != 0 && govee_gen_read() != expected_gen) {
        govee_lock_release(lfd);
        return; // Newer color update or cancel superseded this job
    }

    // Re-read live config under lock so disabling Govee / deselecting a light takes effect immediately
    lights_cfg_t latest;
    if (lights_load_cfg(&latest) != 0 || !latest.govee_ui || !latest.govee_enable || latest.govee_count <= 0) {
        govee_lock_release(lfd);
        return;
    }

    lights_cfg_t sub;
    lights_cfg_defaults(&sub);
    for (int i = 0; i < latest.govee_count; i++) {
        if (latest.govee[i].enabled && govee_unique(&latest, i) && sub.govee_count < MAX_GOVEE_DEVS) {
            sub.govee[sub.govee_count++] = latest.govee[i];
        }
    }
    if (sub.govee_count == 0) {
        govee_lock_release(lfd);
        return;
    }

    govee_query_status_unlocked(&sub, 450);

    if (expected_gen != 0 && govee_gen_read() != expected_gen) {
        govee_lock_release(lfd);
        return;
    }

    // Confirm config wasn't disabled while devStatus was in flight
    lights_cfg_t after;
    if (lights_load_cfg(&after) != 0 || !after.govee_ui || !after.govee_enable ||
        after.knob_mode != latest.knob_mode) {
        govee_lock_release(lfd);
        return;
    }

    int tx = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (tx < 0) { govee_lock_release(lfd); return; }

    uint8_t cblend[3] = {
        (uint8_t)(((unsigned)c1[0] + (unsigned)c2[0]) / 2u),
        (uint8_t)(((unsigned)c1[1] + (unsigned)c2[1]) / 2u),
        (uint8_t)(((unsigned)c1[2] + (unsigned)c2[2]) / 2u)
    };
    int on_idx = 0;
    for (int i = 0; i < sub.govee_count; i++) {
        const uint8_t *col = c1;
        int role = sub.govee[i].role;
        if (role == GOVEE_ROLE_PRIMARY) {
            col = c1;
        } else if (role == GOVEE_ROLE_ACCENT) {
            col = c2;
        } else if (role == GOVEE_ROLE_BLEND) {
            col = cblend;
        } else {
            if (latest.knob_mode != KNOB_MODE_PRIMARY && (on_idx % 2) == 1)
                col = c2;
            on_idx++;
        }

        // Assign Auto before checking power, so a dark lamp cannot shift other roles.
        if (!govee_send_allowed(&after, &sub.govee[i])) continue;
        if (expected_gen && govee_gen_read() != expected_gen) break;
        char msg[160];
        snprintf(msg, sizeof(msg),
            "{\"msg\":{\"cmd\":\"colorwc\",\"data\":{\"color\":{\"r\":%u,\"g\":%u,\"b\":%u},\"colorTemInKelvin\":0}}}",
            col[0], col[1], col[2]);

        struct sockaddr_in d;
        memset(&d, 0, sizeof(d));
        d.sin_family = AF_INET;
        d.sin_port = htons(4003);
        if (inet_aton(sub.govee[i].ip, &d.sin_addr)) {
            sendto(tx, msg, strlen(msg), 0, (struct sockaddr *)&d, sizeof(d));
        }
    }
    close(tx);
    govee_lock_release(lfd);
}

static inline void govee_sync_if_on(const lights_cfg_t *cfg_in,
                                    const uint8_t c1[3], const uint8_t c2[3]) {
    govee_sync_if_on_gen(cfg_in, c1, c2, 0);
}

#endif // K15_LIGHTS_H
