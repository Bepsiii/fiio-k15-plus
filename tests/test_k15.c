// Host-side regression tests for K15+ core DSP, UTF-8, seqlock SHM, command validation, and Govee JSON parsing.
// Build & run: zig cc -O2 -Wall -Wextra -Isrc -o tests/test_k15 tests/test_k15.c -lm && ./tests/test_k15

#include <ctype.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

// Portable inline copies/includes of the core pure logic tested on host (Linux & Windows)
#define FFT_BANDS 64
#define FFT_MAGIC 0x4B313553u

typedef struct {
    uint32_t magic;
    volatile uint32_t seq;
    uint64_t ts_ms;
    float left_db;
    float right_db;
    float bands_l[FFT_BANDS];
    float bands_r[FFT_BANDS];
} test_fft_shm_t;

static void test_fft_publish(test_fft_shm_t *shm, uint64_t ts_ms,
                             float left_db, float right_db,
                             const float *bl, const float *br) {
    uint32_t s = (shm->seq + 1u) | 1u;
    shm->seq = s;
    __sync_synchronize();
    shm->magic = FFT_MAGIC;
    shm->ts_ms = ts_ms;
    shm->left_db = left_db;
    shm->right_db = right_db;
    memcpy(shm->bands_l, bl, sizeof(shm->bands_l));
    memcpy(shm->bands_r, br, sizeof(shm->bands_r));
    __sync_synchronize();
    shm->seq = s + 1u;
}

static int test_fft_read_snapshot(const test_fft_shm_t *shm, test_fft_shm_t *out) {
    for (int attempt = 0; attempt < 4; attempt++) {
        uint32_t s1 = shm->seq;
        if (s1 & 1u) continue;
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

static inline int32_t read_s24le(const uint8_t *p) {
    uint32_t v = (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16);
    if (v & 0x00800000u) v |= 0xFF000000u;
    return (int32_t)v;
}

static int is_valid_pc_cmd(const char *cmd) {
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

static int utf8_next(const char **ps) {
    const unsigned char *s = (const unsigned char *)*ps;
    if (!*s) return 0;
    unsigned char c0 = s[0];
    if (c0 < 0x80) { *ps += 1; return c0; }
    if ((c0 & 0xE0) == 0xC0 && (s[1] & 0xC0) == 0x80) {
        int cp = ((c0 & 0x1F) << 6) | (s[1] & 0x3F);
        *ps += 2;
        return (cp >= 0x80) ? cp : 0xFFFD;
    }
    if ((c0 & 0xF0) == 0xE0 && (s[1] & 0xC0) == 0x80 && (s[2] & 0xC0) == 0x80) {
        int cp = ((c0 & 0x0F) << 12) | ((s[1] & 0x3F) << 6) | (s[2] & 0x3F);
        *ps += 3;
        return (cp >= 0x800) ? cp : 0xFFFD;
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

static int extract_json_str(const char *json, const char *key, char *out, size_t out_sz) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p = strchr(p + strlen(pat), ':');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '"') return -1;
    p++;
    size_t i = 0;
    while (*p && *p != '"' && i + 1 < out_sz) out[i++] = *p++;
    out[i] = '\0';
    return (i > 0) ? 0 : -1;
}

static int extract_json_int(const char *json, const char *key, int *out) {
    char pat[48];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    const char *p = strstr(json, pat);
    if (!p) return -1;
    p = strchr(p + strlen(pat), ':');
    if (!p) return -1;
    p++;
    while (*p == ' ' || *p == '\t') p++;
    if (*p != '-' && (*p < '0' || *p > '9')) return -1;
    *out = atoi(p);
    return 0;
}

static void test_s24le(void) {
    uint8_t zero[3] = { 0x00, 0x00, 0x00 };
    uint8_t maxp[3] = { 0xFF, 0xFF, 0x7F };
    uint8_t neg1[3] = { 0xFF, 0xFF, 0xFF };
    uint8_t minv[3] = { 0x00, 0x00, 0x80 };
    CHECK(read_s24le(zero) == 0);
    CHECK(read_s24le(maxp) == 8388607);
    CHECK(read_s24le(neg1) == -1);
    CHECK(read_s24le(minv) == -8388608);
}

static void test_seqlock_fft(void) {
    test_fft_shm_t shm;
    memset(&shm, 0, sizeof(shm));
    float bl[FFT_BANDS], br[FFT_BANDS];
    for (int i = 0; i < FFT_BANDS; i++) { bl[i] = -20.0f; br[i] = -35.0f; }
    bl[0] = NAN;
    bl[1] = 12.0f;
    br[2] = -INFINITY;

    test_fft_publish(&shm, 123456789ULL, -12.0f, -15.0f, bl, br);
    CHECK((shm.seq & 1u) == 0);

    test_fft_shm_t snap;
    CHECK(test_fft_read_snapshot(&shm, &snap) == 1);
    CHECK(snap.ts_ms == 123456789ULL);
    CHECK(snap.bands_l[0] == -72.0f);
    CHECK(snap.bands_l[1] == 0.0f);
    CHECK(snap.bands_r[2] == -72.0f);
    CHECK(snap.bands_r[3] == -35.0f);

    // Odd sequence means writer in progress -> reader must reject
    shm.seq |= 1u;
    CHECK(test_fft_read_snapshot(&shm, &snap) == 0);
}

static void test_pc_cmd_validation(void) {
    CHECK(is_valid_pc_cmd("p") == 1);
    CHECK(is_valid_pc_cmd("n") == 1);
    CHECK(is_valid_pc_cmd("b") == 1);
    CHECK(is_valid_pc_cmd("S0") == 1);
    CHECK(is_valid_pc_cmd("S180000") == 1);
    CHECK(is_valid_pc_cmd("") == 0);
    CHECK(is_valid_pc_cmd("S") == 0);
    CHECK(is_valid_pc_cmd("S-10") == 0);
    CHECK(is_valid_pc_cmd("S12345678901") == 0);
    CHECK(is_valid_pc_cmd("p\nFFT 1") == 0);
    CHECK(is_valid_pc_cmd("x") == 0);
}

static void test_utf8_decoding(void) {
    const char *s = "Beyonc\xC3\xA9 \xE5\x9D\x82\xE6\x9C\xAC \xE2\x80\x94 \xF0\x9F\x8E\xB5";
    const char *p = s;
    CHECK(utf8_next(&p) == 'B');
    for (int i = 0; i < 5; i++) utf8_next(&p);
    CHECK(utf8_next(&p) == 0x00E9); // é
    CHECK(utf8_next(&p) == ' ');
    CHECK(utf8_next(&p) == 0x5742); // 坂
    CHECK(utf8_next(&p) == 0x672C); // 本
    CHECK(utf8_next(&p) == ' ');
    CHECK(utf8_next(&p) == 0x2014); // —
    CHECK(utf8_next(&p) == ' ');
    CHECK(utf8_next(&p) == 0x1F3B5); // musical note
    CHECK(utf8_next(&p) == 0);

    // Invalid overlong / lone continuation byte -> U+FFFD
    const char *bad = "\xC0\xAF\x80";
    p = bad;
    CHECK(utf8_next(&p) == 0xFFFD);
    CHECK(utf8_next(&p) == 0xFFFD);
}

static void test_govee_json(void) {
    const char *scan = "{\"msg\":{\"cmd\":\"scan\",\"data\":{\"ip\":\"10.0.0.5\",\"device\":\"AA:BB:CC:DD:EE:FF\",\"sku\":\"H0000\"}}}";
    char ip[24], id[32], sku[24];
    CHECK(extract_json_str(scan, "ip", ip, sizeof(ip)) == 0 && strcmp(ip, "10.0.0.5") == 0);
    CHECK(extract_json_str(scan, "device", id, sizeof(id)) == 0 && strcmp(id, "AA:BB:CC:DD:EE:FF") == 0);
    CHECK(extract_json_str(scan, "sku", sku, sizeof(sku)) == 0 && strcmp(sku, "H0000") == 0);

    int onoff = -1;
    CHECK(extract_json_int("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":0}}}", "onOff", &onoff) == 0 && onoff == 0);
    CHECK(extract_json_int("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":1}}}", "onOff", &onoff) == 0 && onoff == 1);
}

int main(void) {
    test_s24le();
    test_seqlock_fft();
    test_pc_cmd_validation();
    test_utf8_decoding();
    test_govee_json();
    printf("All K15+ C regression tests passed!\n");
    return 0;
}
