// Host-side regression tests exercising REAL production helpers from src/k15_common.h
// (and real seqlock logic from src/k15_fft.h on POSIX hosts).
// Build & run: zig cc -O2 -Wall -Wextra -Isrc -o out/test_k15 tests/test_k15.c -lm && ./out/test_k15

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "k15_common.h"
#include "k15_fb.h"
#include "k15_govee.h"
#include "k15_web_proto.h"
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
    char id[24];
    CHECK(k15_json_extract_str("{\"device\":\"unit-a\"}", "device", id, sizeof(id)) == 0);
    CHECK(!strcmp(id, "unit-a"));
    CHECK(k15_json_extract_str("{\"device\":\"unfinished", "device", id, sizeof(id)) < 0);
    CHECK(k15_json_extract_str("{\"device\":\"toolong\"}", "device", id, 4) < 0);
    CHECK(govee_power("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":0}}}") == 0);
    CHECK(govee_power("{\"msg\":{\"data\":{\"onOff\":1,\"color\":{\"r\":4}}, \"cmd\":\"devStatus\"}}\n") == 1);
    CHECK(govee_power("{\"msg\":{\"cmd\":\"scan\",\"data\":{\"onOff\":1}}}") < 0);
    CHECK(govee_power("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":10}}}") < 0);
    CHECK(govee_power("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":1}}") < 0);
    CHECK(govee_power("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":1,\"onOff\":0}}}") < 0);
    CHECK(govee_power("{\"msg\":{\"cmd\":\"devStatus\",\"data\":{\"onOff\":1.5}}}") < 0);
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

#endif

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

static void test_lamp_policy(void) {
    lights_cfg_t cfg;
    lights_cfg_defaults(&cfg);
    cfg.govee_count = 1;
    cfg.govee[0] = (govee_dev_t){.id="a", .ip="first", .role=GOVEE_ROLE_ACCENT, .alias="Desk", .enabled=1};
    govee_dev_t seen[] = {{.id="b", .ip="first"}, {.id="a", .ip="second"}};
    CHECK(govee_reconcile(&cfg, seen, 1));
    CHECK(!govee_resolved(&cfg.govee[0]) && !cfg.govee[1].enabled);
    CHECK(govee_reconcile(&cfg, seen, 2));
    strcpy(seen[0].ip, "second");
    strcpy(seen[1].ip, "first");
    CHECK(govee_reconcile(&cfg, seen, 2));
    CHECK(!strcmp(cfg.govee[0].alias, "Desk") && cfg.govee[0].role == GOVEE_ROLE_ACCENT);
    CHECK(!strcmp(cfg.govee[0].ip, "first") && !strcmp(cfg.govee[1].ip, "second"));
    govee_dev_t q = cfg.govee[0];
    CHECK(!govee_send_allowed(&cfg, &q));
    q.power_on = 0;
    CHECK(!govee_send_allowed(&cfg, &q));
    q.power_on = 1;
    CHECK(govee_send_allowed(&cfg, &q));
    cfg.govee[0].enabled = 0;
    CHECK(!govee_send_allowed(&cfg, &q));
    cfg.govee[0].enabled = 1;
    strcpy(cfg.govee[1].ip, q.ip);
    CHECK(!govee_send_allowed(&cfg, &q));
}

static void test_usb_policy(void) {
    uint32_t rate = 0;
    int seek = 0;
    CHECK(k15_parse_info("1250", "1", &rate, &seek) && rate == 1250 && seek);
    CHECK(!k15_parse_info("1250x", "1", &rate, &seek));
    CHECK(!k15_parse_info("1000", "2", &rate, &seek));
    CHECK(!k15_parse_info("4001", "1", &rate, &seek));
    k15_usb_auto_t a = {0};
    CHECK(!k15_auto_open(&a, "playing", 1, 0, 1, 10));
    CHECK(k15_auto_open(&a, "playing", 1, 0, 0, 20));
    a.dismissed = 1;
    CHECK(!k15_auto_open(&a, "paused", 1, 0, 0, 200));
    CHECK(!k15_auto_open(&a, "playing", 1, 0, 0, 300));
    CHECK(!k15_auto_open(&a, "none", 0, 0, 0, 400));
    CHECK(!k15_auto_open(&a, "playing", 1, 0, 0, 600));
    CHECK(!k15_auto_open(&a, "stopped", 0, 0, 0, 700));
    CHECK(!k15_auto_open(&a, "stopped", 0, 0, 0, 2200));
    CHECK(k15_auto_open(&a, "playing", 1, 0, 0, 2400));
    CHECK(k15_usb_row_hit(574, 180, 305));
    CHECK(!k15_usb_row_hit(575, 180, 305));
    CHECK(!k15_usb_seek_hit(602, 206, 285));
    CHECK(!k15_usb_row_hit(900, 180, 336));
    for (int y = 0; y < 240; ++y)
        CHECK(!(k15_usb_row_hit(300, y, 305) && k15_usb_seek_hit(300, y, 285)));

    k15_lrc_line_t row;
    CHECK(k15_lrc_parse_row("4294967295\t", 0, &row) && row.ms == UINT32_MAX);
    CHECK(!k15_lrc_parse_row("4294967296\ttext", 0, &row));
    CHECK(!k15_lrc_parse_row("-1\ttext", 0, &row));
    CHECK(!k15_lrc_parse_row("9\ttext", 10, &row));
    CHECK(!k15_lrc_parse_row("\ttext", 0, &row));
    CHECK(k15_lrc_parse_row("10\ttext", 10, &row) && !strcmp(row.text, "text"));

    // Synced lyrics binary-search lookup (150 ms vocal downbeat lead)
    k15_lrc_line_t lrc[3] = {
        { 10000u, "First line" },
        { 15000u, "Second line" },
        { 22500u, "Final line" },
    };
    CHECK(k15_lrc_find_idx(lrc, 0, 12000u) == -1);
    CHECK(k15_lrc_find_idx(lrc, 3, 9800u) == -1);
    CHECK(k15_lrc_find_idx(lrc, 3, 9900u) == 0);   // 9900 + 150 >= 10000
    CHECK(k15_lrc_find_idx(lrc, 3, 14800u) == 0);
    CHECK(k15_lrc_find_idx(lrc, 3, 14900u) == 1);  // 14900 + 150 >= 15000
    CHECK(k15_lrc_find_idx(lrc, 3, 60000u) == 2);
    CHECK(k15_lrc_find_idx(lrc, 3, UINT32_MAX) == 2);
    lrc[1].ms = lrc[0].ms;
    CHECK(k15_lrc_find_idx(lrc, 3, 9850u) == 1);
}

static int pan_result, pan_page;
static int test_pan(int page) {
    pan_page = page;
    return pan_result;
}

// Compare every displayed pixel against the logical canvas, including the frame
// after a failed pan. A page must retain changes since its own previous turn.
static void test_framebuffer(void) {
    static uint32_t pages[3 * NPIX], image[NPIX];
    static const int rects[][4] = {
        {0,0,1020,240}, {0,0,240,240}, {270,58,305,62}, {586,50,434,190},
        {264,194,305,44}, {256,48,314,110}, {254,0,766,42}, {636,54,340,176},
        {-2,-3,7,10}, {1015,235,20,15}
    };
    for (int nbuf = 1; nbuf <= 2; ++nbuf) {
        k15_fb_damage_t dmg = {0};
        int cur = 0;
        memset(pages, 0, sizeof(pages));
        for (int frame = 0; frame < 60; ++frame) {
            const int *r = rects[frame % 10];
            k15_damage_rect(&dmg, r[0], r[1], r[2], r[3]);
            for (int y = r[1]; y < r[1]+r[3]; ++y)
                for (int x = r[0]; x < r[0]+r[2]; ++x)
                    if ((unsigned)x < SCR_W && (unsigned)y < SCR_H)
                        image[y*SCR_W+x] = (uint32_t)(frame*NPIX+y*SCR_W+x+1);
            int last = cur;
            pan_result = frame == 13 ? -1 : 0;
            k15_present(&dmg, image, pages, nbuf, &cur, test_pan);
            CHECK(pan_page == (nbuf == 2 ? 2-last : 1));
            if (pan_result) {
                CHECK(cur == last && dmg.damage[0].any && dmg.damage[1].any);
                continue;
            }
            CHECK(cur == pan_page-1);
            for (int x = 0; x < SCR_W; ++x)
                for (int y = 0; y < SCR_H; ++y)
                    CHECK(pages[pan_page*NPIX+x*240+239-y] == image[y*SCR_W+x]);
        }
        for (int i = 0; i < NPIX; i++) CHECK(pages[i] == 0);
    }
}

static void test_web_proto(void) {
    k15_http_req_t req;
    const char *get_req = "GET /api/status?ts=42 HTTP/1.1\r\nHost: 192.0.2.10:15444\r\n\r\n";
    CHECK(k15_http_parse(get_req, strlen(get_req), &req) == 1);
    CHECK(!req.is_post && strcmp(req.path, "/api/status") == 0 && req.content_len == 0);

    // Partial request waits cleanly
    CHECK(k15_http_parse(get_req, 15, &req) == 0);

    // Path traversal & unsupported method rejected
    const char *trav = "GET /../etc/passwd HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(k15_http_parse(trav, strlen(trav), &req) == -400);
    const char *del = "DELETE /api/config HTTP/1.1\r\nHost: x\r\n\r\n";
    CHECK(k15_http_parse(del, strlen(del), &req) == -405);

    // POST without X-K15: 1 rejected (CSRF protection)
    const char *no_csrf = "POST /api/config HTTP/1.1\r\nContent-Length: 10\r\n\r\nauto_usb=1";
    CHECK(k15_http_parse(no_csrf, strlen(no_csrf), &req) == -403);

    // Valid POST with X-K15: 1 + partial body handling
    const char *post_ok =
        "POST /api/govee HTTP/1.1\r\nx-k15: 1\r\nContent-Length: 43\r\n\r\n"
        "idx=0&role=3&alias=Desk+Strip+%26+Wall%7CNo";
    CHECK(k15_http_parse(post_ok, strlen(post_ok) - 5, &req) == 0);
    CHECK(k15_http_parse(post_ok, strlen(post_ok), &req) == 1);
    CHECK(req.is_post && strcmp(req.path, "/api/govee") == 0 && req.content_len == 43);

    char val[64];
    CHECK(k15_form_get(req.body, req.content_len, "role", val, sizeof(val)) && strcmp(val, "3") == 0);
    CHECK(k15_form_get(req.body, req.content_len, "alias", val, sizeof(val)));
    CHECK(strcmp(val, "Desk Strip & Wall|No") == 0);

    char clean[24];
    k15_sanitize_alias(clean, sizeof(clean), "  Desk Strip | \n\tWall  ");
    CHECK(strcmp(clean, "Desk Strip  Wall") == 0);

    // Oversize Content-Length rejected
    const char *big = "POST /api/config HTTP/1.1\r\nX-K15: 1\r\nContent-Length: 9999\r\n\r\n";
    CHECK(k15_http_parse(big, strlen(big), &req) == -413);

    // Strict int range parser
    int iv = 0;
    CHECK(k15_parse_int_range("-2000", -2000, 2000, &iv) && iv == -2000);
    CHECK(k15_parse_int_range("2000", -2000, 2000, &iv) && iv == 2000);
    CHECK(!k15_parse_int_range("-2001", -2000, 2000, &iv));
    CHECK(!k15_parse_int_range("50ms", -2000, 2000, &iv));

    // Strict hex RGB parser
    uint32_t hx = 0;
    CHECK(k15_parse_hex_rgb("#61cfcc", &hx) && hx == 0x61CFCCu);
    CHECK(k15_parse_hex_rgb("008CFF", &hx) && hx == 0x008CFFu);
    CHECK(!k15_parse_hex_rgb("#12345", &hx));
    CHECK(!k15_parse_hex_rgb("#12345g", &hx));

    // JSON escaping
    char jbuf[64];
    k15_json_escape(jbuf, sizeof(jbuf), "A\"B\\C\nD");
    CHECK(strcmp(jbuf, "A\\\"B\\\\C\\nD") == 0);

    // Lyrics signed offset
    k15_lrc_line_t lrc[2] = { { 10000u, "A" }, { 15000u, "B" } };
    CHECK(k15_lrc_find_idx_offset(lrc, 2, 10000u, -500) == -1);
    CHECK(k15_lrc_find_idx_offset(lrc, 2, 9400u, 500) == 0);

    // Govee removal shifts cleanly
    lights_cfg_t cfg;
    lights_cfg_defaults(&cfg);
    cfg.govee_count = 2;
    strcpy(cfg.govee[0].id, "ID-A");
    strcpy(cfg.govee[1].id, "ID-B");
    CHECK(govee_remove_idx(&cfg, 0));
    CHECK(cfg.govee_count == 1 && strcmp(cfg.govee[0].id, "ID-B") == 0);
    CHECK(!govee_remove_idx(&cfg, 1));
}

int main(void) {
    test_framebuffer();
    test_s24le();
    test_pc_cmd_validation();
    test_utf8_decoding_and_trunc();
    test_govee_json();
#ifndef _WIN32
    test_real_seqlock_fft();
#endif
    test_real_govee_id_matching();
    test_lamp_policy();
    test_usb_policy();
    test_web_proto();
    printf("All K15+ C regression tests passed (testing real production headers)!\n");
    return 0;
}
