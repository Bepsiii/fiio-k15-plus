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
#define LIGHTS_STATE_PATH "/tmp/k15-lights.state"
#define LIGHTS_STATE_TMP  "/tmp/k15-lights.state.tmp"
#define GOVEE_LOCK_PATH   "/tmp/k15-govee.lock"
#define GOVEE_GEN_PATH    "/tmp/k15-govee.gen"
#define WS2812_DEV        "/dev/ws2812_pwm"
#define PWM_CFG_PATH      "/sys/devices/platform/ahb2/134c0000.pwm/config"
#define PWM_EN_PATH       "/sys/devices/platform/ahb2/134c0000.pwm/enable"
#define WS2812_IOCTL_SET  0x8004ef03u

#define KNOB_MODE_COMBINED 0  // Smooth 6-LED gradient: Primary -> Accent across both knobs
#define KNOB_MODE_SPLIT    1  // Knob 1 (0..2) = Primary, Knob 2 (3..5) = Accent
#define KNOB_MODE_PRIMARY  2  // All 6 LEDs = Primary

#define GOVEE_ROLE_AUTO    0  // Alternates Primary/Accent (or Primary in Solid knob mode)
#define GOVEE_ROLE_PRIMARY 1  // Always receives album Primary color
#define GOVEE_ROLE_ACCENT  2  // Always receives album Accent color
#define GOVEE_ROLE_BLEND   3  // Always receives 50/50 midpoint blend of Primary & Accent

#define MAX_GOVEE_DEVS     8

typedef struct {
    char ip[24];
    char sku[24];
    char id[32];    // Stable Govee LAN hardware device ID (survives DHCP IP changes)
    char alias[24]; // Optional local friendly name in lights.conf (shown in UI if non-empty)
    int role;       // GOVEE_ROLE_AUTO / PRIMARY / ACCENT / BLEND
    int enabled;    // 1 = synced with song art, 0 = ignored
    int power_on;   // runtime only: 1 = ON, 0 = OFF, -1 = unknown
} govee_dev_t;

typedef struct {
    int knob_enable;
    int knob_mode;
    int govee_enable;
    int fft_curve;
    int auto_usb;      // 0 = manual double-tap, 1 = auto-open USB Now Playing on playback
    int ambient_bg;    // 0 = stock solid grey, 1 = subtle blurred artwork ambient backdrop
    int govee_count;
    govee_dev_t govee[MAX_GOVEE_DEVS];
} lights_cfg_t;

static inline void lights_cfg_defaults(lights_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->knob_enable = 1;
    cfg->knob_mode = KNOB_MODE_COMBINED;
    cfg->govee_enable = 1;
}

static inline int lights_load_cfg(lights_cfg_t *cfg) {
    lights_cfg_defaults(cfg);
    FILE *f = fopen(LIGHTS_CFG_PATH, "r");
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
        else if (strcmp(k, "fft_curve") == 0) cfg->fft_curve = atoi(v) ? 1 : 0;
        else if (strcmp(k, "auto_usb") == 0) cfg->auto_usb = atoi(v) ? 1 : 0;
        else if (strcmp(k, "ambient_bg") == 0) cfg->ambient_bg = atoi(v) ? 1 : 0;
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
            if (nf >= 6 && f[5] && f[5][0]) strncpy(g->alias, f[5], sizeof(g->alias) - 1);
            g->power_on = -1;
        }
    }
    fclose(f);
    return 0;
}

static inline int lights_save_cfg(const lights_cfg_t *cfg) {
    FILE *f = fopen(LIGHTS_CFG_TMP, "w");
    if (!f) return -1;
    fprintf(f, "knob_enable=%d\n", cfg->knob_enable ? 1 : 0);
    fprintf(f, "knob_mode=%d\n", cfg->knob_mode);
    fprintf(f, "govee_enable=%d\n", cfg->govee_enable ? 1 : 0);
    fprintf(f, "fft_curve=%d\n", cfg->fft_curve ? 1 : 0);
    fprintf(f, "auto_usb=%d\n", cfg->auto_usb ? 1 : 0);
    fprintf(f, "ambient_bg=%d\n", cfg->ambient_bg ? 1 : 0);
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
    if (fclose(f) != 0) {
        unlink(LIGHTS_CFG_TMP);
        return -1;
    }
    return rename(LIGHTS_CFG_TMP, LIGHTS_CFG_PATH);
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

static inline int govee_extract_json_int(const char *json, const char *key, int *out) {
    return k15_json_extract_int(json, key, out);
}

// Strict shared matcher: never merge two distinct non-empty hardware IDs even if they reuse a DHCP IP
static inline int govee_find_match_idx(const lights_cfg_t *cfg, const char *dev_id, const char *ip) {
    if (dev_id && dev_id[0]) {
        for (int i = 0; i < cfg->govee_count; i++) {
            if (cfg->govee[i].id[0] && strcmp(cfg->govee[i].id, dev_id) == 0)
                return i;
        }
    }
    if (ip && ip[0]) {
        for (int i = 0; i < cfg->govee_count; i++) {
            if (strcmp(cfg->govee[i].ip, ip) == 0) {
                // Only match by IP if at least one side is a legacy entry lacking a hardware ID
                if (!dev_id || !dev_id[0] || !cfg->govee[i].id[0])
                    return i;
            }
        }
    }
    return -1;
}

static inline void govee_query_status_unlocked(lights_cfg_t *cfg, int wait_ms) {
    if (cfg->govee_count <= 0) return;
    int rx = govee_open_rx4002();
    if (rx < 0) return;
    int tx = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (tx < 0) { close(rx); return; }

    for (int i = 0; i < cfg->govee_count; i++) cfg->govee[i].power_on = -1;

    const char *q = "{\"msg\":{\"cmd\":\"devStatus\",\"data\":{}}}";
    for (int pass = 0; pass < 2; pass++) {
        for (int i = 0; i < cfg->govee_count; i++) {
            if (cfg->govee[i].power_on != -1) continue;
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
                if (cfg->govee[i].power_on == -1) remaining++;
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
                int onoff = -1;
                if (govee_extract_json_int(buf, "onOff", &onoff) == 0 && (onoff == 0 || onoff == 1)) {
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

// Returns >0 if any device was added or its IP/SKU/ID changed, 0 if unchanged, <0 on error
static inline int govee_scan_and_merge(lights_cfg_t *cfg, int wait_ms) {
    int lfd = govee_lock_acquire();
    if (lfd < 0) return -1;
    int rx = govee_open_rx4002();
    if (rx < 0) { govee_lock_release(lfd); return -1; }
    int tx = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (tx < 0) { close(rx); govee_lock_release(lfd); return -1; }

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

    // Stage discovered responses first so two devices swapping DHCP IPs reconcile cleanly
    govee_dev_t seen[MAX_GOVEE_DEVS];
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
            if (!strstr(buf, "\"scan\"")) continue;
            char ip[24] = "", sku[24] = "", dev_id[32] = "";
            if (govee_extract_json_str(buf, "ip", ip, sizeof(ip)) != 0) {
                strncpy(ip, inet_ntoa(from.sin_addr), sizeof(ip) - 1);
            }
            if (govee_extract_json_str(buf, "sku", sku, sizeof(sku)) != 0) {
                strcpy(sku, "Govee");
            }
            govee_extract_json_str(buf, "device", dev_id, sizeof(dev_id));

            int dup = -1;
            for (int i = 0; i < seen_count; i++) {
                if ((dev_id[0] && seen[i].id[0] && strcmp(seen[i].id, dev_id) == 0) ||
                    ((!dev_id[0] || !seen[i].id[0]) && strcmp(seen[i].ip, ip) == 0)) {
                    dup = i;
                    break;
                }
            }
            if (dup < 0 && seen_count < MAX_GOVEE_DEVS) {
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

    int changed = 0;
    for (int s = 0; s < seen_count; s++) {
        const govee_dev_t *d = &seen[s];
        int found = govee_find_match_idx(cfg, d->id, d->ip);
        if (found >= 0) {
            govee_dev_t *g = &cfg->govee[found];
            if (strcmp(g->ip, d->ip) != 0) {
                strncpy(g->ip, d->ip, sizeof(g->ip) - 1);
                g->ip[sizeof(g->ip) - 1] = '\0';
                changed++;
            }
            if (strcmp(g->sku, d->sku) != 0) {
                strncpy(g->sku, d->sku, sizeof(g->sku) - 1);
                g->sku[sizeof(g->sku) - 1] = '\0';
                changed++;
            }
            if (d->id[0] && strcmp(g->id, d->id) != 0) {
                strncpy(g->id, d->id, sizeof(g->id) - 1);
                g->id[sizeof(g->id) - 1] = '\0';
                changed++;
            }
        } else if (cfg->govee_count < MAX_GOVEE_DEVS) {
            govee_dev_t *g = &cfg->govee[cfg->govee_count++];
            *g = *d;
            g->enabled = 0; // user explicitly selects lights in K15 UI
            g->power_on = -1;
            changed++;
        }
    }

    govee_query_status_unlocked(cfg, 400);
    govee_lock_release(lfd);
    return changed;
}

// Only sends colorwc to enabled Govee lights whose live devStatus reports onOff == 1,
// coordinated with mandatory flock + generation counter + live config re-check.
static inline void govee_sync_if_on_gen(const lights_cfg_t *cfg_in,
                                        const uint8_t c1[3], const uint8_t c2[3],
                                        uint32_t expected_gen) {
    if (!cfg_in->govee_enable || cfg_in->govee_count <= 0) return;

    int lfd = govee_lock_acquire();
    if (lfd < 0) return;

    if (expected_gen != 0 && govee_gen_read() != expected_gen) {
        govee_lock_release(lfd);
        return; // Newer color update or cancel superseded this job
    }

    // Re-read live config under lock so disabling Govee / deselecting a light takes effect immediately
    lights_cfg_t latest;
    if (lights_load_cfg(&latest) != 0) latest = *cfg_in;
    if (!latest.govee_enable || latest.govee_count <= 0) {
        govee_lock_release(lfd);
        return;
    }

    lights_cfg_t sub;
    lights_cfg_defaults(&sub);
    for (int i = 0; i < latest.govee_count; i++) {
        if (latest.govee[i].enabled && sub.govee_count < MAX_GOVEE_DEVS) {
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
    if (lights_load_cfg(&after) == 0 && !after.govee_enable) {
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
        if (sub.govee[i].power_on != 1) continue; // STRICT: never touch OFF/unreachable lights!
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
