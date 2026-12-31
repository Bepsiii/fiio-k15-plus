// Host-side regression tests exercising REAL production helpers from src/k15_common.h
// (and real seqlock logic from src/k15_fft.h on POSIX hosts).
// Build & run: zig cc -O2 -Wall -Wextra -Isrc -o out/test_k15 tests/test_k15.c -lm && ./out/test_k15

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "k15_common.h"
#ifndef _WIN32
#include "k15_fft.h"
#include "k15_lights.h"
#endif

#define CHECK(cond) do { \
    if (!(cond)) { \
        fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
        exit(1); \
    } \
} while (0)

static void test_s24le(void) {
    uint8_t zero[3] = { 0x00, 0x00, 0x00 };
    uint8_t maxp[3] = { 0xFF, 0xFF, 0x7F };
    uint8_t neg1[3] = { 0xFF, 0xFF, 0xFF };
    uint8_t minv[3] = { 0x00, 0x00, 0x80 };
    CHECK(k15_read_s24le(zero) == 0);
    CHECK(k15_read_s24le(maxp) == 8388607);
    CHECK(k15_read_s24le(neg1) == -1);
    CHECK(k15_read_s24le(minv) == -8388608);
}

static void test_pc_cmd_validation(void) {
    CHECK(k15_is_valid_pc_cmd("p") == 1);
    CHECK(k15_is_valid_pc_cmd("n") == 1);
    CHECK(k15_is_valid_pc_cmd("b") == 1);
    CHECK(k15_is_valid_pc_cmd("S0") == 1);
    CHECK(k15_is_valid_pc_cmd("S180000") == 1);
    CHECK(k15_is_valid_pc_cmd("") == 0);
    CHECK(k15_is_valid_pc_cmd("S") == 0);
    CHECK(k15_is_valid_pc_cmd("S-10") == 0);
    CHECK(k15_is_valid_pc_cmd("S12345678901") == 0);
    CHECK(k15_is_valid_pc_cmd("p\nFFT 1") == 0);
    CHECK(k15_is_valid_pc_cmd("x") == 0);
}

static void test_utf8_decoding_and_trunc(void) {
    const char *s = "Beyonc\xC3\xA9 \xE5\x9D\x82\xE6\x9C\xAC \xE2\x80\x94 \xF0\x9F\x8E\xB5";
    const char *p = s;
    CHECK(k15_utf8_next(&p) == 'B');
    for (int i = 0; i < 5; i++) k15_utf8_next(&p);
    CHECK(k15_utf8_next(&p) == 0x00E9); // é
    CHECK(k15_utf8_next(&p) == ' ');
    CHECK(k15_utf8_next(&p) == 0x5742); // 坂
    CHECK(k15_utf8_next(&p) == 0x672C); // 本
    CHECK(k15_utf8_next(&p) == ' ');
    CHECK(k15_utf8_next(&p) == 0x2014); // —
    CHECK(k15_utf8_next(&p) == ' ');
    CHECK(k15_utf8_next(&p) == 0x1F3B5); // musical note
    CHECK(k15_utf8_next(&p) == 0);

    // Invalid overlong, surrogate (U+D800), and lone continuation byte -> U+FFFD
    const char *bad = "\xC0\xAF\xED\xA0\x80\x80";
    p = bad;
    CHECK(k15_utf8_next(&p) == 0xFFFD);
    CHECK(k15_utf8_next(&p) == 0xFFFD);
    CHECK(k15_utf8_next(&p) == 0xFFFD);

    // UTF-8 safe truncation must NEVER split a 3-byte character at buffer end
    char trunc[6]; // fits 5 bytes + NUL; "ab" (2) + "坂" (3) = 5 bytes; "ab坂本" must stop cleanly after "坂"
    k15_utf8_copy_trunc(trunc, sizeof(trunc), "ab\xE5\x9D\x82\xE6\x9C\xAC");
    CHECK(strcmp(trunc, "ab\xE5\x9D\x82") == 0);

    char trunc2[5]; // fits 4 bytes + NUL -> cannot fit 3-byte "坂" after "ab", must cut cleanly to "ab"
    k15_utf8_copy_trunc(trunc2, sizeof(trunc2), "ab\xE5\x9D\x82");
    CHECK(strcmp(trunc2, "ab") == 0);
}

static void test_govee_json(void) {
    const char *scan = "{\"msg\":{\"cmd\":\"scan\",\"data\":{\"ip\":\"10.0.0.5\",\"device\":\"AA:BB:CC:DD:EE:FF\",\"sku\":\"H0000\"}}}";
    char ip[24], id[32], sku[24];
    CHECK(k15_json_extract_str(scan, "ip", ip, sizeof(ip)) == 0 && strcmp(ip, "10.0.0.5") == 0);
    CHECK(k15_json_extract_str(scan, "device", id, sizeof(id)) == 0 && strcmp(id, "AA:BB:CC:DD:EE:FF") == 0);
    CHECK(k15_json_extract_str(scan, "sku", sku, sizeof(sku)) == 0 && strcmp(sku, "H0000") == 0);

    int onoff = -1;
    CHECK(k15_json_extract_int("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":0}}}", "onOff", &onoff) == 0 && onoff == 0);
    CHECK(k15_json_extract_int("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":1}}}", "onOff", &onoff) == 0 && onoff == 1);
}

#ifndef _WIN32
static void test_real_seqlock_fft(void) {
    k15_fft_shm_t shm;
    memset(&shm, 0, sizeof(shm));
    float bl[FFT_BANDS], br[FFT_BANDS];
    for (int i = 0; i < FFT_BANDS; i++) { bl[i] = -20.0f; br[i] = -35.0f; }
    bl[0] = NAN;
    bl[1] = 12.0f;
    br[2] = -INFINITY;

    k15_fft_publish(&shm, 123456789ULL, -12.0f, -15.0f, bl, br);
    CHECK((shm.seq & 1u) == 0);

    k15_fft_shm_t snap;
    CHECK(k15_fft_read_snapshot(&shm, &snap) == 1);
    CHECK(snap.ts_ms == 123456789ULL);
    CHECK(snap.bands_l[0] == -72.0f);
    CHECK(snap.bands_l[1] == 0.0f);
    CHECK(snap.bands_r[2] == -72.0f);
    CHECK(snap.bands_r[3] == -35.0f);

    shm.seq |= 1u;
    CHECK(k15_fft_read_snapshot(&shm, &snap) == 0);
}

static void test_real_govee_id_matching(void) {
    lights_cfg_t cfg;
    lights_cfg_defaults(&cfg);
    cfg.govee_count = 2;
    strcpy(cfg.govee[0].ip, "10.0.0.10");
    strcpy(cfg.govee[0].id, "ID-A");
    cfg.govee[0].enabled = 1;
    strcpy(cfg.govee[1].ip, "10.0.0.20");
    strcpy(cfg.govee[1].id, ""); // legacy entry without ID

    // Same ID moved to new DHCP IP -> matches index 0
    CHECK(govee_find_match_idx(&cfg, "ID-A", "10.0.0.99") == 0);
    // DIFFERENT ID reusing 10.0.0.10 -> must NOT match index 0!
    CHECK(govee_find_match_idx(&cfg, "ID-B", "10.0.0.10") == -1);
    // Legacy entry lacking ID at 10.0.0.20 -> safely migrates on IP match
    CHECK(govee_find_match_idx(&cfg, "ID-C", "10.0.0.20") == 1);
}
#endif

int main(void) {
    test_s24le();
    test_pc_cmd_validation();
    test_utf8_decoding_and_trunc();
    test_govee_json();
#ifndef _WIN32
    test_real_seqlock_fft();
    test_real_govee_id_matching();
#endif
    printf("All K15+ C regression tests passed (testing real production headers)!\n");
    return 0;
}
