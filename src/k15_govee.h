// Portable device reconciliation and dispatch rules. No network or filesystem access.
#ifndef K15_GOVEE_H
#define K15_GOVEE_H
#include "k15_common.h"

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
    int govee_ui;       // 1 = show/use Govee LAN lights (default), 0 = completely hidden/disabled
    int fft_curve;
    int auto_usb;       // 0 = manual double-tap, 1 = auto-open USB Now Playing on playback
    int ambient_bg;     // 0 = plain stock grey, 1 = default 22%, 5..45 = blurred backdrop % strength
    int simple_default; // 0 = full USB controls on open, 1 = start in Simple Lyrics view
    int lyrics_offset;  // -2000..+2000 ms timing fine-tune for synced lyrics
    int vol_style;      // 0 = Stock FiiO volume screen, 1 = Compact HUD, 2 = Top Bar Only
    int color_mode;     // 0 = Album Art colors, 1 = Custom static colors (custom_c1/c2)
    uint32_t custom_c1; // Custom Primary RGB (0xRRGGBB)
    uint32_t custom_c2; // Custom Accent RGB (0xRRGGBB)
    int web_enable;     // 1 = embedded LAN web configurator on :15444 (default), 0 = disabled
    int govee_count;
    govee_dev_t govee[MAX_GOVEE_DEVS];
} lights_cfg_t;

static inline void lights_cfg_defaults(lights_cfg_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->knob_enable = 1;
    cfg->knob_mode = KNOB_MODE_COMBINED;
    cfg->govee_enable = 1;
    cfg->govee_ui = 1;
    cfg->vol_style = 0;
    cfg->color_mode = 0;
    cfg->custom_c1 = 0x008CFFu;
    cfg->custom_c2 = 0x61CFCCu;
    cfg->web_enable = 1;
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

// Validate a complete devStatus envelope before treating a lamp as powered.
// The device protocol uses simple ASCII keys, integer fields and nested objects.
// Fail closed on unsupported fields, duplicate keys or truncated datagrams.
typedef struct { int cmd, data, power; } govee_status_t;

static inline const char *govee_skip_space(const char *s) {
    return s + strspn(s, " \t\r\n");
}

static inline const char *govee_object(const char *s, int depth, int level, govee_status_t *st) {
    if (depth > 6 || *s != '{') return NULL;
    s = govee_skip_space(s + 1);
    if (*s == '}') return s + 1;
    for (;;) {
        if (*s != '"') return NULL;
        const char *key = ++s;
        s += strcspn(s, "\"\\\r\n");
        if (*s != '"') return NULL;
        size_t len = (size_t)(s - key);
        s = govee_skip_space(s + 1);
        if (*s != ':') return NULL;
        s = govee_skip_space(s + 1);
        int child = -1;
        if (level == 0 && len == 3 && !memcmp(key, "msg", 3)) {
            if (*s != '{' || st->cmd || st->data) return NULL;
            child = 1;
        } else if (level == 1 && len == 4 && !memcmp(key, "data", 4)) {
            if (st->data || *s != '{') return NULL;
            st->data = 1;
            child = 2;
        } else if (level == 1 && len == 3 && !memcmp(key, "cmd", 3)) {
            if (st->cmd || strncmp(s, "\"devStatus\"", 11)) return NULL;
            st->cmd = 1;
        } else if (level == 2 && len == 5 && !memcmp(key, "onOff", 5)) {
            if (st->power != -1 || (*s != '0' && *s != '1') || isdigit((unsigned char)s[1])) return NULL;
            st->power = *s - '0';
        }
        if (*s == '{') {
            s = govee_object(s, depth + 1, child, st);
            if (!s) return NULL;
        } else if (*s == '"') {
            ++s;
            s += strcspn(s, "\"\\\r\n");
            if (*s != '"') return NULL;
            ++s;
        } else {
            if (*s == '-') ++s;
            if (!isdigit((unsigned char)*s)) return NULL;
            s += strspn(s, "0123456789");
        }
        s = govee_skip_space(s);
        if (*s == '}') return s + 1;
        if (*s != ',') return NULL;
        s = govee_skip_space(s + 1);
    }
}

static inline int govee_power(const char *json) {
    govee_status_t st = {0, 0, -1};
    const char *end = govee_object(govee_skip_space(json), 0, 0, &st);
    return end && !*govee_skip_space(end) && st.cmd && st.data ? st.power : -1;
}

// Keep the slot, selection and role while its old address is owned by a different ID.
static inline int govee_resolved(const govee_dev_t *g) {
    return g->ip[0] && strcmp(g->ip, "-") != 0;
}

typedef struct {
    char id[sizeof(((govee_dev_t *)0)->id)];
    char ip[sizeof(((govee_dev_t *)0)->ip)];
} govee_identity_t;

static inline govee_identity_t govee_identity(const govee_dev_t *dev) {
    govee_identity_t key;
    memcpy(key.id, dev->id, sizeof(key.id));
    memcpy(key.ip, dev->ip, sizeof(key.ip));
    return key;
}

static inline int govee_reconcile_scan(lights_cfg_t *cfg, const govee_dev_t *seen, int count,
                                       const govee_identity_t *known, int known_count) {
    int changed = 0;
    // Invalidate all conflicts before assigning new addresses, including a full table.
    for (int i = 0; i < cfg->govee_count; ++i) {
        govee_dev_t *g = &cfg->govee[i];
        for (int j = 0; j < count; ++j) {
            if (g->id[0] && seen[j].id[0] && !strcmp(g->ip, seen[j].ip) &&
                strcmp(g->id, seen[j].id)) {
                strcpy(g->ip, "-");
                g->power_on = -1;
                changed = 1;
                break;
            }
        }
    }
    for (int j = 0; j < count; ++j) {
        const govee_dev_t *d = &seen[j];
        if (!govee_resolved(d) || !d->id[0]) continue;
        int idx = govee_find_match_idx(cfg, d->id, d->ip);
        if (idx < 0) {
            // Still invalidate conflicts above, but never reinsert a lamp
            // forgotten while this scan was running. A later scan may add it.
            int removed = 0;
            for (int k = 0; k < known_count; ++k) {
                if (known[k].id[0] ? !strcmp(known[k].id, d->id) : !strcmp(known[k].ip, d->ip)) {
                    removed = 1;
                    break;
                }
            }
            if (removed || cfg->govee_count == MAX_GOVEE_DEVS) continue;
            idx = cfg->govee_count++;
            memset(&cfg->govee[idx], 0, sizeof(govee_dev_t));
        }
        govee_dev_t *g = &cfg->govee[idx];
        if (strcmp(g->ip, d->ip) || strcmp(g->id, d->id) || strcmp(g->sku, d->sku)) {
            k15_utf8_copy_trunc(g->ip, sizeof(g->ip), d->ip);
            k15_utf8_copy_trunc(g->id, sizeof(g->id), d->id);
            k15_utf8_copy_trunc(g->sku, sizeof(g->sku), d->sku);
            g->power_on = -1;
            changed = 1;
        }
    }
    return changed;
}

static inline int govee_reconcile(lights_cfg_t *cfg, const govee_dev_t *seen, int count) {
    return govee_reconcile_scan(cfg, seen, count, NULL, 0);
}

// Compare only settings that affect hardware. Status polls and alias edits
// must not start another lighting worker.
typedef struct { int led, govee, close_web; } lights_effects_t;
static inline lights_effects_t lights_effects(const lights_cfg_t *prev, const lights_cfg_t *next,
                                              int listening) {
    int palette = prev->knob_mode != next->knob_mode || prev->color_mode != next->color_mode ||
                  prev->custom_c1 != next->custom_c1 || prev->custom_c2 != next->custom_c2;
    int sync = palette || prev->govee_enable != next->govee_enable ||
               prev->govee_ui != next->govee_ui || prev->govee_count != next->govee_count;
    for (int i = 0; !sync && i < next->govee_count; ++i) {
        const govee_dev_t *a = &prev->govee[i], *b = &next->govee[i];
        sync = a->enabled != b->enabled || a->role != b->role ||
               strcmp(a->id, b->id) || strcmp(a->ip, b->ip);
    }
    return (lights_effects_t){palette || prev->knob_enable != next->knob_enable,
                              sync, listening && !next->web_enable};
}

static inline int govee_unique(const lights_cfg_t *cfg, int i) {
    const govee_dev_t *g = &cfg->govee[i];
    if (!govee_resolved(g)) return 0;
    for (int j = 0; j < cfg->govee_count; ++j) {
        if (i == j) continue;
        if (!strcmp(cfg->govee[j].ip, g->ip) ||
            (g->id[0] && !strcmp(cfg->govee[j].id, g->id))) return 0;
    }
    return 1;
}

static inline int govee_send_allowed(const lights_cfg_t *cfg, const govee_dev_t *queried) {
    if (!cfg->govee_ui || !cfg->govee_enable || queried->power_on != 1 || !queried->enabled) return 0;
    int i = govee_find_match_idx(cfg, queried->id, queried->ip);
    if (i < 0 || !govee_unique(cfg, i)) return 0;
    const govee_dev_t *g = &cfg->govee[i];
    return g->enabled && !strcmp(g->id, queried->id) && !strcmp(g->ip, queried->ip) &&
           g->role == queried->role;
}

static inline int govee_remove_idx(lights_cfg_t *cfg, int idx) {
    if (!cfg || idx < 0 || idx >= cfg->govee_count) return 0;
    for (int i = idx; i + 1 < cfg->govee_count; i++) {
        cfg->govee[i] = cfg->govee[i + 1];
    }
    cfg->govee_count--;
    memset(&cfg->govee[cfg->govee_count], 0, sizeof(govee_dev_t));
    return 1;
}
#endif
