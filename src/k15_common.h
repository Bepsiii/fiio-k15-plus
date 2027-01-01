// k15_common.h: Shared portable helpers used by both K15+ daemons and host regression tests.
// Keeps production logic single-sourced with zero OS-specific dependencies.

#ifndef K15_COMMON_H
#define K15_COMMON_H

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

// Defined-behavior 24-bit signed little-endian PCM decoder (zero UB on negative shift)
static inline int32_t k15_read_s24le(const uint8_t *p) {
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    if (v & 0x00800000u) v |= 0xFF000000u;
    return (int32_t)v;
}

// 64-bit FNV-1a byte hash
static inline uint64_t k15_fnv1a_64(const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    uint64_t h = 14695981039346656037ULL;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

// Strict allowlist for PC USB companion commands forwarded over TCP :15442
static inline int k15_is_valid_pc_cmd(const char *cmd) {
    if (!cmd || !*cmd) return 0;
    if ((cmd[0] == 'p' || cmd[0] == 'n' || cmd[0] == 'b') && cmd[1] == '\0') return 1;
    if (cmd[0] == 'S' && isdigit((unsigned char)cmd[1])) {
        size_t digits = 0;
        for (const char *p = cmd + 1; *p; p++) {
            if (!isdigit((unsigned char)*p) || ++digits > 10) return 0;
        }
        return 1;
    }
    return 0;
}

// Decode one UTF-8 codepoint (rejecting overlongs, out-of-range, and UTF-16 surrogates)
static inline int k15_utf8_next(const char **ps) {
    const unsigned char *s = (const unsigned char *)*ps;
    if (!*s) return 0;
    unsigned char c0 = s[0];
    if (c0 < 0x80) {
        *ps += 1;
        return c0;
    }
    if ((c0 & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        int cp = ((c0 & 0x1F) << 6) | (s[1] & 0x3F);
        *ps += 2;
        return (cp >= 0x80) ? cp : 0xFFFD;
    }
    if ((c0 & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        int cp = ((c0 & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        *ps += 3;
        return (cp >= 0x800 && !(cp >= 0xD800 && cp <= 0xDFFF)) ? cp : 0xFFFD;
    }
    if ((c0 & 0xF8) == 0xF0 && (s[1] & 0xC0) == 0x80 &&
        (s[2] & 0xC0) == 0x80 && (s[3] & 0xC0) == 0x80) {
        int cp = ((c0 & 0x07) << 18) | ((s[1] & 0x3F) << 12) |
                 ((s[2] & 0x3F) << 6) | (s[3] & 0x3F);
        *ps += 4;
        return (cp >= 0x10000 && cp <= 0x10FFFF) ? cp : 0xFFFD;
    }
    *ps += 1;
    return 0xFFFD;
}

// Copy a UTF-8 string into dst without ever splitting a multibyte codepoint at the boundary
static inline void k15_utf8_copy_trunc(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    if (!src) { dst[0] = '\0'; return; }
    size_t out = 0;
    const char *p = src;
    while (*p) {
        const char *before = p;
        (void)k15_utf8_next(&p);
        size_t clen = (size_t)(p - before);
        if (out + clen >= dst_sz) break;
        memcpy(dst + out, before, clen);
        out += clen;
    }
    dst[out] = '\0';
}

// Lightweight JSON extractors for Govee LAN UDP responses
static inline int k15_json_extract_str(const char *json, const char *key, char *out, size_t out_sz) {
    if (!json || !key || !out || out_sz == 0) return -1;
    char pat[48];
    int n = snprintf(pat, sizeof(pat), "\"%s\"", key);
    if (n <= 0 || (size_t)n >= sizeof(pat)) return -1;
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p = strchr(p + n, ':');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return -1;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_sz) out[i++] = *p++;
    out[i] = '\0';
    return (i > 0 && *p == '"') ? 0 : -1;
}

static inline int k15_parse_info(const char *rate, const char *seek, uint32_t *out, int *enabled) {
    size_t n = strlen(rate);
    if (n < 3 || n > 4 || strspn(rate, "0123456789") != n ||
        (strcmp(seek, "0") && strcmp(seek, "1"))) return 0;
    unsigned long r = strtoul(rate, NULL, 10);
    if (r < 250 || r > 4000) return 0;
    *out = (uint32_t)r;
    *enabled = *seek == '1';
    return 1;
}

typedef struct {
    int dismissed, playing;
    uint64_t inactive_since;
} k15_usb_auto_t;

// Observe playback even while a custom screen is visible. Brief disconnects and
// pauses are part of the same session. Only a sustained stop rearms dismissal.
static inline int k15_auto_open(k15_usb_auto_t *a, const char *state, int titled,
                                int visible, int touching, uint64_t now) {
    if (!strcmp(state, "paused") || !strcmp(state, "playing")) {
        a->inactive_since = 0;
        if (!strcmp(state, "paused") || !titled || touching) return 0;
        int open = !visible && !a->playing && !a->dismissed;
        a->playing = 1;
        return open;
    }
    if (!a->inactive_since) a->inactive_since = now;
    if (now - a->inactive_since >= 1500) {
        a->dismissed = 0;
        a->playing = 0;
    }
    return 0;
}

static inline int k15_usb_row_hit(int x, int y, int width) {
    return x >= 270 && x < 270 + width && y >= 154 && y < 191;
}

static inline int k15_usb_seek_hit(int x, int y, int width) {
    return x >= 258 && x < 258 + width + 25 && y >= 191 && y < 238;
}

#define K15_MAX_LYRICS_LINES 256
#define K15_LYRIC_TEXT_MAX   160

typedef struct {
    uint32_t ms;
    char text[K15_LYRIC_TEXT_MAX];
} k15_lrc_line_t;

// Keep timestamps ordered for binary search, including duplicate cues.
static inline int k15_lrc_parse_row(const char *row, uint32_t last_ms, k15_lrc_line_t *out) {
    size_t n = strspn(row, "0123456789");
    if (!n || n > 10 || row[n] != '\t') return 0;
    unsigned long long ms = strtoull(row, NULL, 10);
    if (ms > UINT32_MAX || ms < last_ms || strchr(row + n + 1, '\t')) return 0;
    out->ms = (uint32_t)ms;
    k15_utf8_copy_trunc(out->text, sizeof(out->text), row + n + 1);
    return 1;
}

// Find the active synced lyric index for pos_ms with a 150 ms vocal downbeat lead
// plus an optional signed user offset (-2000..+2000 ms). Returns -1 before line 0.
static inline int k15_lrc_find_idx_offset(const k15_lrc_line_t *lines, int count,
                                          uint32_t pos_ms, int offset_ms) {
    if (!lines || count <= 0) return -1;
    int64_t t64 = (int64_t)pos_ms + 150 + (int64_t)offset_ms;
    if (t64 < 0) t64 = 0;
    if (t64 > (int64_t)UINT32_MAX) t64 = (int64_t)UINT32_MAX;
    uint32_t t = (uint32_t)t64;
    if (t < lines[0].ms) return -1;
    int lo = 0, hi = count - 1, ans = 0;
    while (lo <= hi) {
        int mid = lo + (hi - lo) / 2;
        if (lines[mid].ms <= t) {
            ans = mid;
            lo = mid + 1;
        } else {
            hi = mid - 1;
        }
    }
    return ans;
}

static inline int k15_lrc_find_idx(const k15_lrc_line_t *lines, int count, uint32_t pos_ms) {
    return k15_lrc_find_idx_offset(lines, count, pos_ms, 0);
}

#endif // K15_COMMON_H
