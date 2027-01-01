// k15_web_proto.h: Portable, zero-dependency HTTP/form/JSON helpers for K15+ web configurator.
// Single-sourced between k15-spotbridge and host regression tests (no OS/socket headers).

#ifndef K15_WEB_PROTO_H
#define K15_WEB_PROTO_H

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "k15_common.h"

#define K15_WEB_MAX_HDR   1536u
#define K15_WEB_MAX_BODY  1024u

typedef struct {
    int is_post;          // 0 = GET, 1 = POST
    char path[64];
    int has_csrf_hdr;     // 1 if "X-K15: 1" header present
    size_t content_len;
    const char *body;
} k15_http_req_t;

static inline int k15_ascii_casecmp_n(const char *a, const char *b, size_t n) {
    for (size_t i = 0; i < n; i++) {
        int ca = tolower((unsigned char)a[i]);
        int cb = tolower((unsigned char)b[i]);
        if (ca != cb) return ca - cb;
    }
    return 0;
}

// Parse a bounded HTTP/1.x GET or POST request from buf[0..len).
// Returns:
//   1    : complete valid request parsed into *out
//   0    : incomplete (wait for more bytes)
//  -400  : malformed or ambiguous request framing
//  -403  : POST missing X-K15: 1 header (CSRF guard)
//  -405  : unsupported HTTP method
//  -413  : header or body exceeds strict bounds
//  -415  : POST with non-form Content-Type
static inline int k15_http_parse(const char *buf, size_t len, k15_http_req_t *out) {
    if (!buf || !out) return -400;
    memset(out, 0, sizeof(*out));

    // Locate end of headers ("\r\n\r\n")
    size_t hdr_end = 0;
    int found = 0;
    for (size_t i = 0; i + 3 < len; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' && buf[i + 3] == '\n') {
            hdr_end = i + 4;
            found = 1;
            break;
        }
    }
    if (!found) {
        return (len >= K15_WEB_MAX_HDR) ? -413 : 0;
    }
    if (hdr_end > K15_WEB_MAX_HDR) return -413;

    // Parse request line: METHOD SP PATH SP HTTP/1.[0|1] CRLF
    const char *eol = NULL;
    for (size_t i = 0; i + 1 < hdr_end; i++) {
        if (buf[i] == '\r' && buf[i + 1] == '\n') { eol = buf + i; break; }
    }
    if (!eol || eol == buf) return -400;

    const char *sp1 = (const char *)memchr(buf, ' ', (size_t)(eol - buf));
    if (!sp1) return -400;
    size_t mlen = (size_t)(sp1 - buf);
    if (mlen == 3 && memcmp(buf, "GET", 3) == 0) out->is_post = 0;
    else if (mlen == 4 && memcmp(buf, "POST", 4) == 0) out->is_post = 1;
    else return -405;

    const char *pstart = sp1 + 1;
    const char *sp2 = (const char *)memchr(pstart, ' ', (size_t)(eol - pstart));
    if (!sp2 || sp2 == pstart) return -400;
    size_t vlen_http = (size_t)(eol - (sp2 + 1));
    if (vlen_http != 8 ||
        (memcmp(sp2 + 1, "HTTP/1.1", 8) != 0 && memcmp(sp2 + 1, "HTTP/1.0", 8) != 0))
        return -400;

    // Extract clean path (drop optional ?query), reject traversal/control bytes
    const char *pend = sp2;
    const char *q = (const char *)memchr(pstart, '?', (size_t)(sp2 - pstart));
    if (q) pend = q;
    size_t plen = (size_t)(pend - pstart);
    if (plen == 0 || plen >= sizeof(out->path) || pstart[0] != '/') return -400;
    for (size_t i = 0; i < plen; i++) {
        unsigned char c = (unsigned char)pstart[i];
        if (c < 0x21 || c == 0x7F) return -400;
        if (i + 1 < plen && pstart[i] == '.' && pstart[i + 1] == '.') return -400;
    }
    memcpy(out->path, pstart, plen);
    out->path[plen] = '\0';

    // Walk headers (reject duplicate Content-Length and any Transfer-Encoding per RFC 9112)
    int seen_cl = 0;
    int seen_ct = 0;
    int form_ct_ok = 0;
    const char *line = eol + 2;
    const char *hdr_stop = buf + hdr_end - 2; // points at final "\r\n"
    while (line < hdr_stop) {
        const char *next = NULL;
        for (const char *c = line; c + 1 < buf + hdr_end; c++) {
            if (c[0] == '\r' && c[1] == '\n') { next = c; break; }
        }
        if (!next) return -400;
        const char *colon = (const char *)memchr(line, ':', (size_t)(next - line));
        if (!colon || colon == line) return -400;
        size_t klen = (size_t)(colon - line);
        for (size_t i = 0; i < klen; ++i)
            if ((unsigned char)line[i] <= ' ' || (unsigned char)line[i] >= 127) return -400;
        const char *val = colon + 1;
        while (val < next && (*val == ' ' || *val == '\t')) val++;
        const char *vend = next;
        while (vend > val && (vend[-1] == ' ' || vend[-1] == '\t')) vend--;
        size_t vlen = (size_t)(vend - val);

        if (klen == 14 && k15_ascii_casecmp_n(line, "Content-Length", 14) == 0) {
            if (seen_cl || vlen == 0 || vlen > 6) return -400;
            seen_cl = 1;
            size_t cl = 0;
            for (size_t i = 0; i < vlen; i++) {
                if (!isdigit((unsigned char)val[i])) return -400;
                cl = cl * 10u + (size_t)(val[i] - '0');
            }
            if (cl > K15_WEB_MAX_BODY) return -413;
            out->content_len = cl;
        } else if (klen == 17 && k15_ascii_casecmp_n(line, "Transfer-Encoding", 17) == 0) {
            return -400; // Reject chunked / ambiguous framing
        } else if (klen == 12 && k15_ascii_casecmp_n(line, "Content-Type", 12) == 0) {
            if (seen_ct) return -400;
            seen_ct = 1;
            const char *end = memchr(val, ';', vlen);
            if (!end) end = vend;
            while (end > val && (end[-1] == ' ' || end[-1] == '\t')) --end;
            static const char form[] = "application/x-www-form-urlencoded";
            form_ct_ok = (size_t)(end - val) == sizeof(form) - 1 &&
                         !k15_ascii_casecmp_n(val, form, sizeof(form) - 1);
        } else if (klen == 5 && k15_ascii_casecmp_n(line, "X-K15", 5) == 0) {
            if (vlen == 1 && val[0] == '1') out->has_csrf_hdr = 1;
        }
        line = next + 2;
    }

    if (out->is_post && !out->has_csrf_hdr) return -403;
    if (out->is_post && out->content_len > 0 && !form_ct_ok) return -415;
    if (!out->is_post && out->content_len > 0) return -400;
    if (len < hdr_end + out->content_len) return 0;

    out->body = buf + hdr_end;
    return 1;
}

static inline int k15_hex_val(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

// Extract and strictly URL-decode a single key from application/x-www-form-urlencoded body.
// Returns: 1 = found and valid, 0 = not present, -1 = invalid encoding, embedded NUL or oversized field.
static inline int k15_form_get_checked(const char *body, size_t body_len,
                                       const char *key, char *out, size_t out_sz) {
    if (!body || !key || !out || out_sz == 0) return 0;
    out[0] = '\0';
    size_t klen = strlen(key);
    size_t pos = 0;
    while (pos < body_len) {
        size_t amp = pos;
        while (amp < body_len && body[amp] != '&') amp++;
        size_t eq = pos;
        while (eq < amp && body[eq] != '=') eq++;
        if (eq < amp && (eq - pos) == klen && memcmp(body + pos, key, klen) == 0) {
            size_t o = 0;
            for (size_t i = eq + 1; i < amp; i++) {
                char c = body[i];
                unsigned char decoded;
                if (c == '+') {
                    decoded = ' ';
                } else if (c == '%') {
                    if (i + 2 >= amp) return -1;
                    int hi = k15_hex_val(body[i + 1]);
                    int lo = k15_hex_val(body[i + 2]);
                    if (hi < 0 || lo < 0) return -1;
                    decoded = (unsigned char)((hi << 4) | lo);
                    if (decoded == 0) return -1;
                    i += 2;
                } else {
                    if (c == 0) return -1;
                    decoded = (unsigned char)c;
                }
                if (o + 1 >= out_sz) { out[0] = '\0'; return -1; }
                out[o++] = (char)decoded;
            }
            out[o] = '\0';
            return 1;
        }
        pos = (amp < body_len) ? (amp + 1) : body_len;
    }
    return 0;
}

static inline int k15_form_get(const char *body, size_t body_len,
                               const char *key, char *out, size_t out_sz) {
    return k15_form_get_checked(body, body_len, key, out, out_sz) == 1;
}

// Strict signed decimal integer parser within [min_v, max_v] (rejects trailing junk).
static inline int k15_parse_int_range(const char *s, int min_v, int max_v, int *out) {
    if (!s || !*s || !out) return 0;
    const char *p = s;
    if (*p == '-' || *p == '+') p++;
    if (!isdigit((unsigned char)*p)) return 0;
    while (*p) {
        if (!isdigit((unsigned char)*p)) return 0;
        p++;
    }
    char *end = NULL;
    long v = strtol(s, &end, 10);
    if (!end || *end != '\0' || v < (long)min_v || v > (long)max_v) return 0;
    *out = (int)v;
    return 1;
}

// Parse a strict 6-digit hex RGB string ("#61cfcc" or "61cfcc") into 0xRRGGBB.
static inline int k15_parse_hex_rgb(const char *s, uint32_t *out) {
    if (!s || !out) return 0;
    if (*s == '#') s++;
    if (strlen(s) != 6) return 0;
    uint32_t v = 0;
    for (int i = 0; i < 6; i++) {
        int d = k15_hex_val(s[i]);
        if (d < 0) return 0;
        v = (v << 4) | (uint32_t)d;
    }
    *out = v;
    return 1;
}

// Sanitize a user-supplied Govee friendly alias for safe storage in pipe-delimited lights.conf.
static inline void k15_sanitize_alias(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return;
    dst[0] = '\0';
    if (!src) return;
    char tmp[64];
    size_t n = 0;
    for (const unsigned char *p = (const unsigned char *)src; *p && n + 1 < sizeof(tmp); p++) {
        if (*p < 0x20 || *p == 0x7F || *p == '|') continue;
        tmp[n++] = (char)*p;
    }
    tmp[n] = '\0';
    const char *start = tmp;
    while (*start == ' ') start++;
    size_t len = strlen(start);
    while (len > 0 && start[len - 1] == ' ') len--;
    char trimmed[64];
    if (len >= sizeof(trimmed)) len = sizeof(trimmed) - 1;
    memcpy(trimmed, start, len);
    trimmed[len] = '\0';
    k15_utf8_copy_trunc(dst, dst_sz, trimmed);
}

// Escape UTF-8 string into a JSON-safe buffer (never overflows dst_sz).
static inline size_t k15_json_escape(char *dst, size_t dst_sz, const char *src) {
    if (!dst || dst_sz == 0) return 0;
    size_t o = 0;
    if (!src) { dst[0] = '\0'; return 0; }
    for (const unsigned char *p = (const unsigned char *)src; *p; p++) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            if (o + 2 >= dst_sz) break;
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c == '\n') {
            if (o + 2 >= dst_sz) break;
            dst[o++] = '\\'; dst[o++] = 'n';
        } else if (c == '\r') {
            if (o + 2 >= dst_sz) break;
            dst[o++] = '\\'; dst[o++] = 'r';
        } else if (c == '\t') {
            if (o + 2 >= dst_sz) break;
            dst[o++] = '\\'; dst[o++] = 't';
        } else if (c < 0x20) {
            if (o + 6 >= dst_sz) break;
            o += (size_t)snprintf(dst + o, dst_sz - o, "\\u%04x", (unsigned)c);
        } else {
            if (o + 1 >= dst_sz) break;
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
    return o;
}

#endif // K15_WEB_PROTO_H
