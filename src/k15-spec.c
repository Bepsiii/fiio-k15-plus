// k15-spec: FiiO-native 50 fps Stereo L/R Split Hz/dB Spectrum Analyzer
// Uses FiiO's exact system font (/usr/project/config/fonts/SourceHanSans-Regular.ttc via mmap),
// live top status bar copied from /dev/fb0 page 0, and automatically follows all 7 FiiO
// system themes (/usr/data/fiio/theme + live background sampling for dark & light themes).
//
// Gestures:
//  - On VU meter screen: Tap anywhere below top bar -> opens FFT immediately.
//  - On FFT screen: Tap -> toggles Stereo Split Bars <-> Stereo Dual Curves.
//                   Swipe (any direction) or Menu key -> slides back to VU meter.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/fb.h>
#include <linux/input.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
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

#define STB_TRUETYPE_IMPLEMENTATION
#include "stb_truetype.h"
#include "k15_common.h"
#include "k15_fft.h"
#include "k15_lights.h"
#include "k15_version.h"

#include "k15_fb.h"

#define TOPBAR_H   42
#define SRC_BANDS  64
#define VIS_BANDS  32     // 32 stereo L|R pairs across 928 px = 29 px/pair
#define F_MIN      28.0f
#define F_MAX      18000.0f
#define DB_MIN     -60.0f
#define DB_MAX     0.0f

#define PLOT_X  72
#define PLOT_Y  50
#define PLOT_W  928
#define PLOT_H  152

#define K15_KEY_MENU 249

#define FB_DEV       "/dev/fb0"
#define KEY_DEV      "/dev/input/event1"
#define TOUCH_DEV    "/dev/input/event2"
#define UI_LOG_PATH     "/usr/data/fiio/log/fiio_ui.log"
#define PLAYER_LOG_PATH "/usr/data/fiio/log/fiio_player.log"
#define THEME_PATH   "/usr/data/fiio/theme"
#define SPEC_ON_FLAG "/tmp/k15-spec.on"
#define FIIO_FONT    "/usr/project/config/fonts/SourceHanSans-Regular.ttc"
#define FALLBACK_FONT "/usr/data/spotify/font-bold.ttf"
#define PC_STATE_PATH  "/tmp/k15-pc.state"
#define PC_COVER_PATH  "/tmp/k15-pc.jpg"
#define PC_LYRICS_PATH "/tmp/k15-pc.lrc"
#define PC_CTL_SOCK   "/tmp/k15-pc-ctl.sock"
#define USB_ART_SZ   240

typedef struct {
    uint8_t *buf;
    size_t map_len;
    int is_mmap;
    stbtt_fontinfo info;
    int ok;
} font_t;

typedef struct {
    uint32_t l_lo, l_hi, l_hot; // Left bar ramp (-60..-10) and hot zone (-10..0)
    uint32_t r_lo, r_hi, r_hot; // Right bar ramp (-60..-10) and hot zone (-10..0)
    uint32_t accent;            // 0 dB line / 0 label accent
} fiio_palette_t;

// Exact palettes sampled from FiiO's vu_chart1..7.png & theam/1..7.png
// Indexed by /usr/data/fiio/theme (0..6)
static const fiio_palette_t k_themes[7] = {
    // 0: Theme 1 - Retro Orange (warm amber + vintage crimson)
    { 0x8A5622u, 0xF0B258u, 0xE02828u,  0x6C381Au, 0xCC7438u, 0xF05820u,  0xE02828u },
    // 1: Theme 2 - Tech Gray (calibrated to measured stock FiiO #C4CBD1 / #61CFCC / #67F9FE / #FF0000)
    { 0x6A727Au, 0xC2C7CCu, 0x67F9FEu,  0x7A5458u, 0xC48286u, 0xE82828u,  0x61CFCCu },
    // 2: Theme 3 - Sky Cyan (crisp white/ice + vibrant sky cyan)
    { 0x4E8E98u, 0xDCEEF2u, 0x38E0E0u,  0x2B6B7Au, 0x68C8D4u, 0x18B4C4u,  0x38E0E0u },
    // 3: Theme 4 - Coral Orange (warm peach + coral orange)
    { 0x8C5038u, 0xF4D4BCu, 0xE85818u,  0x783C28u, 0xD88258u, 0xFF7C28u,  0xE85818u },
    // 4: Theme 5 - Deep Sea Blue (crisp white/steel + sunset coral)
    { 0x5A7298u, 0xDCE8F6u, 0xE86848u,  0x405882u, 0x88A8D8u, 0xF08458u,  0xE86848u },
    // 5: Theme 6 - Glacier Silver (light theme: dark charcoal + glacier teal + red)
    { 0x7A848Eu, 0x30363Cu, 0x20A8A8u,  0x8C96A0u, 0x56626Eu, 0xD83030u,  0x20A8A8u },
    // 6: Theme 7 - Lake Cyan (mint green + warm sunset gold)
    { 0x387860u, 0x60E0A0u, 0xE8A870u,  0x5A5448u, 0xB89468u, 0xE87848u,  0x60E0A0u },
};

static volatile sig_atomic_t g_quit = 0;
static void on_sig(int s) { (void)s; g_quit = 1; }

static int fb_fd = -1;
static uint32_t *fb_mem = NULL;
static int fb_nbuf = 0, fb_cur = 0;
static int touch_fd = -1, key_fd = -1;
static int touch_grabbed = 0;
static int spec_visible = 0;
static int open_swipe_dir = -1;
static int curve_mode = 0;
static int lights_mode = 0;
static int usb_mode = 0;       // 1 = showing USB PC Now Playing screen
static int lights_return_usb = 0;
static int lights_scanning = 0;
static int lights_govee_page = 0;
static int g_scan_pipe_fd = -1;
static pid_t g_scan_pid = -1;
static size_t g_scan_rx_got = 0;
static int cur_input_mode = 7; // 1 = USB DAC, 7 = Streaming
static int g_fft_need_reset = 1;
static lights_cfg_t g_lcfg;
static uint8_t g_ui_c1[3] = { 0, 140, 255 };
static uint8_t g_ui_c2[3] = { 80, 200, 255 };
static uint64_t last_color_read_ms = 0;

typedef struct {
    char state[32];
    char title[256];
    char artist[256];
    char album[256];
    char source[48];
    char format[48];
    uint32_t duration_ms;
    uint32_t position_ms;
    uint32_t rate_milli; // playback speed * 1000 (e.g. 1500 = 1.5x)
    int can_seek;
    uint64_t at_ms;
    int cover;
    int lyrics;
} pc_state_t;

// 3rd metadata row display mode on USB Now Playing (tap row to cycle): 0=Album, 1=Source, 2=Format
static int g_usb_sub_mode = 0;
static int g_usb_minimal = 0; // Tap 240x240 cover art to toggle Simplified Lyrics view
static k15_usb_auto_t g_auto;
static int g_cancel_release = 0;

// In Simplified Lyrics view, metadata & scrub bar stay on the left (x=271..576)
// while synced lyrics fill the right side (x=602..1000) with adaptive two-line wrapping.
static inline int usb_marq_view_w(void) { return g_usb_minimal ? 305 : 336; }
static inline int usb_rail_w(void)      { return 285; }

static k15_lrc_line_t g_lrc[K15_MAX_LYRICS_LINES];
static int g_lrc_count = 0;
static time_t g_lrc_mtime = 0;
static ino_t g_lrc_ino = 0;

// Tiny 32x16 blurred ambient backdrop grid (2 KB RAM) built once per album-art change
#define AMB_W 32
#define AMB_H 16
static uint32_t g_amb_grid[AMB_W * AMB_H];
static int g_amb_ok = 0;
static uint32_t g_amb_bg_base = 0;
static int g_amb_strength = 0;
static uint32_t g_topbar_cache[SCR_W * TOPBAR_H];
static int g_topbar_cache_ok = 0;

static pc_state_t g_pc;
static uint32_t g_usb_art[USB_ART_SZ * USB_ART_SZ];
static uint32_t g_usb_art_prev[USB_ART_SZ * USB_ART_SZ];
static int g_usb_art_ok = 0;
static int g_usb_art_prev_ok = 0;
static uint64_t g_art_fade_start_ms = 0;
#define ART_FADE_MS 240ULL
static time_t g_usb_art_mtime = 0;
static ino_t g_usb_art_ino = 0;
static uint64_t last_pc_read_ms = 0;

// Touch-down immediate visual press state on USB Now Playing (0=none, 1..6=buttons)
static int g_usb_pressed_btn = 0;
static int g_usb_canvas_ready = 0;

// Live volume HUD / Stock FiiO volume handoff state
static int g_vol_val = -1;
static int g_max_vol = 100;
static uint64_t g_vol_event_ms = 0;
static uint64_t g_vol_until_ms = 0;
static int g_vol_dirty = 0;
static int g_vol_panned_page0 = 0;
static int g_vol_tb_ok_cnt = 0;
static int g_vol_pan_retry = 0;
static int g_ui_dirty = 1;
static struct stat g_cfg_stat;

// Optimistic seek hold + live track-locked drag-to-seek preview state
static uint64_t g_seek_hold_until_ms = 0;
static uint64_t g_seek_set_ms = 0;
static uint32_t g_seek_target_ms = 0;
static uint64_t g_seek_track_hash = 0;
static int g_seek_dragging = 0;
static uint32_t g_seek_drag_ms = 0;

static uint64_t pc_track_identity_hash(void) {
    uint64_t h = k15_fnv1a_64(g_pc.title, strlen(g_pc.title) + 1);
    h ^= k15_fnv1a_64(g_pc.artist, strlen(g_pc.artist) + 1) * 1099511628211ULL;
    h ^= (uint64_t)g_pc.duration_ms * 1099511628211ULL;
    h ^= k15_fnv1a_64(g_pc.source, strlen(g_pc.source) + 1) * 16777619ULL;
    return h;
}

// Cached alpha strip for smooth low-CPU scrolling marquee on overflowing USB track titles
#define MARQ_MAX_W 2048
#define MARQ_H     60
#define MARQ_VIEW  336
#define MARQ_GAP   64
static uint8_t g_marq_strip[MARQ_H * MARQ_MAX_W];
static char g_marq_text[256] = "";
static int g_marq_w = 0;
static uint64_t g_marq_accum_ms = 0;
static uint64_t g_marq_last_ms = 0;
static int g_marq_was_playing = 0;

static uint32_t canvas[SCR_W * SCR_H];
static uint32_t bg_cache[SCR_W * SCR_H];
static uint32_t page0_snap[SCR_W * SCR_H];
static font_t f_sys;

// Active theme state (rebuilt dynamically on each open if theme/bg changed)
static int cur_theme_idx = 1;
static uint32_t cur_bg = 0x1D1E20u;
static int cur_is_light = 0;
static uint32_t row_col_l[PLOT_H];
static uint32_t row_col_r[PLOT_H];
static uint32_t col_peak_l = 0xE6EEF4u;
static uint32_t col_peak_r = 0xE89090u;

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static inline uint32_t rgb_u32(int r, int g, int b) {
    if (r < 0) r = 0; else if (r > 255) r = 255;
    if (g < 0) g = 0; else if (g > 255) g = 255;
    if (b < 0) b = 0; else if (b > 255) b = 255;
    return ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

static inline uint32_t lerp_rgb(uint32_t a, uint32_t b, float t) {
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    int ar = (a >> 16) & 255, ag = (a >> 8) & 255, ab = a & 255;
    int br = (b >> 16) & 255, bg = (b >> 8) & 255, bb = b & 255;
    return rgb_u32(ar + (int)((br - ar) * t + 0.5f),
                   ag + (int)((bg - ag) * t + 0.5f),
                   ab + (int)((bb - ab) * t + 0.5f));
}

static inline uint32_t blend_px(uint32_t dst, uint32_t src, int a) {
    if (a <= 0) return dst;
    if (a >= 255) return src;
    int dr = (dst >> 16) & 255, dg = (dst >> 8) & 255, db = dst & 255;
    int sr = (src >> 16) & 255, sg = (src >> 8) & 255, sb = src & 255;
    return rgb_u32(dr + ((sr - dr) * a) / 255,
                   dg + ((sg - dg) * a) / 255,
                   db + ((sb - db) * a) / 255);
}

static inline void put_px(uint32_t *buf, int x, int y, uint32_t c, int a) {
    if ((unsigned)x >= SCR_W || (unsigned)y >= SCR_H || a <= 0) return;
    uint32_t *p = &buf[y * SCR_W + x];
    *p = (a >= 255) ? c : blend_px(*p, c, a);
}

static void fill_rect(uint32_t *buf, int x, int y, int w, int h, uint32_t c, int a) {
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = x + w > SCR_W ? SCR_W : x + w;
    int y1 = y + h > SCR_H ? SCR_H : y + h;
    for (int j = y0; j < y1; j++)
        for (int i = x0; i < x1; i++)
            put_px(buf, i, j, c, a);
}

static void fill_rrect(uint32_t *buf, int x, int y, int w, int h, int r, uint32_t c, int a) {
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int j = 0; j < h; j++) {
        int dy = (j < r) ? (r - j - 1) : ((j >= h - r) ? (j - (h - r)) : 0);
        int inset = 0;
        if (dy > 0) {
            float dx = sqrtf((float)(r * r - dy * dy));
            inset = r - (int)(dx + 0.5f);
            if (inset < 0) inset = 0;
        }
        int py = y + j;
        if ((unsigned)py >= SCR_H) continue;
        int x0 = x + inset;
        int x1 = x + w - inset;
        if (x0 < 0) x0 = 0;
        if (x1 > SCR_W) x1 = SCR_W;
        for (int px = x0; px < x1; px++) put_px(buf, px, py, c, a);
    }
}

static void stroke_rrect(uint32_t *buf, int x, int y, int w, int h, int r, uint32_t c, int a) {
    if (r < 0) r = 0;
    if (r * 2 > w) r = w / 2;
    if (r * 2 > h) r = h / 2;
    for (int j = 0; j < h; j++) {
        int dy = (j < r) ? (r - j - 1) : ((j >= h - r) ? (j - (h - r)) : 0);
        int inset = 0;
        if (dy > 0) {
            float dx = sqrtf((float)(r * r - dy * dy));
            inset = r - (int)(dx + 0.5f);
            if (inset < 0) inset = 0;
        }
        int py = y + j;
        if ((unsigned)py >= SCR_H) continue;
        if (j == 0 || j == h - 1) {
            for (int px = x + inset; px < x + w - inset; px++) put_px(buf, px, py, c, a);
        } else {
            put_px(buf, x + inset, py, c, a);
            put_px(buf, x + w - inset - 1, py, c, a);
        }
    }
}

static void fill_circle(uint32_t *buf, int cx, int cy, int r, uint32_t c, int a) {
    int r2 = r * r;
    for (int dy = -r; dy <= r; dy++) {
        for (int dx = -r; dx <= r; dx++) {
            if (dx * dx + dy * dy <= r2) put_px(buf, cx + dx, cy + dy, c, a);
        }
    }
}

static void draw_line_aa(uint32_t *buf, float x0, float y0, float x1, float y1,
                         float width, uint32_t col, int alpha) {
    float dx = x1 - x0, dy = y1 - y0;
    float len2 = dx * dx + dy * dy;
    float half = width * 0.5f;
    int min_x = (int)floorf((x0 < x1 ? x0 : x1) - half - 2.0f);
    int max_x = (int)ceilf((x0 > x1 ? x0 : x1) + half + 2.0f);
    int min_y = (int)floorf((y0 < y1 ? y0 : y1) - half - 2.0f);
    int max_y = (int)ceilf((y0 > y1 ? y0 : y1) + half + 2.0f);
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= SCR_W) max_x = SCR_W - 1;
    if (max_y >= SCR_H) max_y = SCR_H - 1;
    for (int y = min_y; y <= max_y; y++) {
        for (int x = min_x; x <= max_x; x++) {
            float t = (len2 > 1e-4f) ? (((x - x0) * dx + (y - y0) * dy) / len2) : 0.0f;
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float px = x0 + t * dx, py = y0 + t * dy;
            float d = sqrtf((x - px) * (x - px) + (y - py) * (y - py));
            float cov = (half + 0.6f) - d;
            if (cov > 0.0f) {
                if (cov > 1.0f) cov = 1.0f;
                put_px(buf, x, y, col, (int)(cov * (float)alpha));
            }
        }
    }
}

static void draw_circle_ring_aa(uint32_t *buf, float cx, float cy, float r,
                                float width, uint32_t col, int alpha) {
    float half = width * 0.5f;
    int min_x = (int)floorf(cx - r - half - 2.0f);
    int max_x = (int)ceilf(cx + r + half + 2.0f);
    int min_y = (int)floorf(cy - r - half - 2.0f);
    int max_y = (int)ceilf(cy + r + half + 2.0f);
    if (min_x < 0) min_x = 0;
    if (min_y < 0) min_y = 0;
    if (max_x >= SCR_W) max_x = SCR_W - 1;
    if (max_y >= SCR_H) max_y = SCR_H - 1;
    for (int y = min_y; y <= max_y; y++) {
        for (int x = min_x; x <= max_x; x++) {
            float d = fabsf(sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy)) - r);
            float cov = (half + 0.6f) - d;
            if (cov > 0.0f) {
                if (cov > 1.0f) cov = 1.0f;
                put_px(buf, x, y, col, (int)(cov * (float)alpha));
            }
        }
    }
}

static void fill_triangle_right(uint32_t *buf, int x0, int cy, int w, int h, uint32_t col) {
    int hh = h / 2;
    for (int y = -hh; y <= hh; y++) {
        float frac = 1.0f - (float)abs(y) / (float)(hh + 0.5f);
        int x1 = x0 + (int)(frac * (float)w + 0.5f);
        for (int x = x0; x <= x1; x++) put_px(buf, x, cy + y, col, 255);
    }
}

// Exact FiiO hollow double-triangle Previous icon (matches stock screen.png)
static void draw_fiio_prev(uint32_t *buf, int cx, int cy, uint32_t col) {
    float h = 13.0f, w = 18.0f;
    // Left triangle (points left)
    float lx = (float)cx - 19.0f;
    draw_line_aa(buf, lx, (float)cy, lx + w, (float)cy - h, 2.2f, col, 245);
    draw_line_aa(buf, lx, (float)cy, lx + w, (float)cy + h, 2.2f, col, 245);
    draw_line_aa(buf, lx + w, (float)cy - h, lx + w, (float)cy + h, 2.2f, col, 245);
    // Right triangle (points left)
    float rx = (float)cx + 1.0f;
    draw_line_aa(buf, rx, (float)cy, rx + w, (float)cy - h, 2.2f, col, 245);
    draw_line_aa(buf, rx, (float)cy, rx + w, (float)cy + h, 2.2f, col, 245);
    draw_line_aa(buf, rx + w, (float)cy - h, rx + w, (float)cy + h, 2.2f, col, 245);
}

// Exact FiiO hollow double-triangle Next icon (matches stock screen.png)
static void draw_fiio_next(uint32_t *buf, int cx, int cy, uint32_t col) {
    float h = 13.0f, w = 18.0f;
    // Left triangle (points right)
    float lx = (float)cx - 19.0f;
    draw_line_aa(buf, lx, (float)cy - h, lx + w, (float)cy, 2.2f, col, 245);
    draw_line_aa(buf, lx, (float)cy + h, lx + w, (float)cy, 2.2f, col, 245);
    draw_line_aa(buf, lx, (float)cy - h, lx, (float)cy + h, 2.2f, col, 245);
    // Right triangle (points right)
    float rx = (float)cx + 1.0f;
    draw_line_aa(buf, rx, (float)cy - h, rx + w, (float)cy, 2.2f, col, 245);
    draw_line_aa(buf, rx, (float)cy + h, rx + w, (float)cy, 2.2f, col, 245);
    draw_line_aa(buf, rx, (float)cy - h, rx, (float)cy + h, 2.2f, col, 245);
}

// Exact FiiO solid Play / Pause icon (matches stock screen.png)
static void draw_fiio_play_pause(uint32_t *buf, int cx, int cy, int playing, uint32_t col) {
    if (playing) {
        fill_rrect(buf, cx - 10, cy - 13, 6, 26, 2, col, 250);
        fill_rrect(buf, cx + 4,  cy - 13, 6, 26, 2, col, 250);
    } else {
        fill_triangle_right(buf, cx - 9, cy, 22, 28, col);
    }
}

// Minimalist FiiO-style glowing Sun/Lights icon (matches stroke weight of stock Repeat icon)
static void draw_fiio_lights_icon(uint32_t *buf, int cx, int cy,
                                  uint32_t ring_col, uint32_t c1, uint32_t c2) {
    draw_circle_ring_aa(buf, (float)cx, (float)cy, 8.5f, 2.2f, ring_col, 250);
    // Live dual-color core inside the bulb/sun
    fill_circle(buf, cx - 2, cy, 4, c1, 235);
    fill_circle(buf, cx + 3, cy, 3, c2, 220);
    // 8 crisp radial rays
    for (int k = 0; k < 8; k++) {
        float ang = (float)k * (3.14159265f / 4.0f);
        float c = cosf(ang), s = sinf(ang);
        draw_line_aa(buf, cx + c * 12.5f, cy + s * 12.5f,
                          cx + c * 17.0f, cy + s * 17.0f, 2.1f, ring_col, 240);
    }
}

// Minimalist FiiO-style back/close-to-USB icon (matches stroke weight of stock Shuffle icon)
static void draw_fiio_close_icon(uint32_t *buf, int cx, int cy, uint32_t col) {
    draw_line_aa(buf, cx - 11.0f, cy - 11.0f, cx + 11.0f, cy + 11.0f, 2.2f, col, 230);
    draw_line_aa(buf, cx + 11.0f, cy - 11.0f, cx - 11.0f, cy + 11.0f, 2.2f, col, 230);
}

// Minimalist FiiO-style 5-bar FFT icon (centered at cx, cy)
static void draw_fiio_fft_icon(uint32_t *buf, int cx, int cy, uint32_t col) {
    static const int heights[5] = { 10, 22, 16, 26, 13 };
    int x0 = cx - 16;
    int y_bot = cy + 13;
    for (int i = 0; i < 5; i++) {
        fill_rrect(buf, x0 + i * 7, y_bot - heights[i], 4, heights[i], 2, col, 240);
    }
}

// Minimalist FiiO-style speaker icon for the live volume HUD
static void draw_fiio_speaker(uint32_t *buf, int cx, int cy, int muted, uint32_t col) {
    fill_rrect(buf, cx - 14, cy - 6, 7, 12, 1, col, 245);
    // Cone
    for (int dx = 0; dx <= 8; dx++) {
        int hh = 6 + (dx * 7) / 8;
        fill_rect(buf, cx - 7 + dx, cy - hh, 1, hh * 2, col, 245);
    }
    if (muted) {
        draw_line_aa(buf, cx + 6.0f, cy - 6.0f, cx + 16.0f, cy + 6.0f, 2.2f, 0xE84040u, 250);
        draw_line_aa(buf, cx + 16.0f, cy - 6.0f, cx + 6.0f, cy + 6.0f, 2.2f, 0xE84040u, 250);
    } else {
        // Sound wave arcs
        draw_line_aa(buf, cx + 6.0f, cy - 6.0f, cx + 8.0f, cy, 2.0f, col, 230);
        draw_line_aa(buf, cx + 8.0f, cy, cx + 6.0f, cy + 6.0f, 2.0f, col, 230);
        draw_line_aa(buf, cx + 12.0f, cy - 10.0f, cx + 15.0f, cy, 2.0f, col, 210);
        draw_line_aa(buf, cx + 15.0f, cy, cx + 12.0f, cy + 10.0f, 2.0f, col, 210);
    }
}

static int measure_text(const font_t *f, float px_h, const char *s);
static void draw_text(uint32_t *buf, const font_t *f, float px_h, int x, int y_top,
                      const char *s, uint32_t color, int alpha);

// Floating FiiO-styled translucent Volume HUD (only drawn when vol_style == 1; scales by real MAX_VOL)
static void draw_volume_hud(uint64_t now) {
    if (g_lcfg.vol_style != 1) return;
    if (g_vol_val < 0 || now >= g_vol_until_ms) return;
    const fiio_palette_t *pal = &k_themes[cur_theme_idx];
    uint32_t hud_bg  = cur_is_light ? 0xF2F4F7u : 0x16181Cu;
    uint32_t hud_bd  = cur_is_light ? 0xC6CCD4u : 0x363A42u;
    uint32_t hud_txt = cur_is_light ? 0x181C20u : 0xF0F4F8u;
    uint32_t bar_bg  = cur_is_light ? 0xD2D8E0u : 0x32363Eu;
    uint32_t acc     = pal->accent;
    int maxv = (g_max_vol >= 60 && g_max_vol <= 120) ? g_max_vol : 100;
    int vcl = g_vol_val < 0 ? 0 : (g_vol_val > maxv ? maxv : g_vol_val);

    // In Lights, temporarily replace the header swatch, leaving every switch visible.
    if (lights_mode) {
        char digits[16];
        snprintf(digits, sizeof(digits), "%d", vcl);
        fill_rrect(canvas, 334, 45, 352, 40, 20, hud_bg, 255);
        draw_fiio_speaker(canvas, 364, 65, vcl == 0, hud_txt);
        draw_text(canvas, &f_sys, 30.0f, 390, 49, digits, hud_txt, 255);
        fill_rrect(canvas, 458, 61, 206, 8, 4, bar_bg, 255);
        int filled = (vcl * 206) / maxv;
        if (filled > 0) fill_rrect(canvas, 458, 61, filled, 8, filled < 8 ? filled / 2 : 4, acc, 255);
        return;
    }
    // Leave the entire lyric column visible while the knob is moving.
    int compact = usb_mode && g_usb_minimal;
    const int hx = compact ? 256 : 340, hy = compact ? 48 : 68, hw = compact ? 314 : 340, hh = compact ? 110 : 114;
    fill_rrect(canvas, hx, hy, hw, hh, 16, hud_bg, 249);
    stroke_rrect(canvas, hx, hy, hw, hh, 16, hud_bd, 230);

    draw_fiio_speaker(canvas, hx + 52, hy + 46, vcl == 0, hud_txt);

    char vbuf[16];
    snprintf(vbuf, sizeof(vbuf), "%d", vcl);
    int vw = measure_text(&f_sys, 50.0f, vbuf);
    draw_text(canvas, &f_sys, 50.0f, hx + (hw - vw) / 2 + 12, hy + 18, vbuf, hud_txt, 255);

    // Volume progress bar (0..MAX_VOL, e.g. 0..100 on K15)
    const int bx = hx + 28, by = hy + 86, bw = hw - 56, bh = 8;
    fill_rrect(canvas, bx, by, bw, bh, 4, bar_bg, 255);
    int fw = (vcl * bw) / maxv;
    if (fw > 0) fill_rrect(canvas, bx, by, fw, bh, fw < 8 ? fw / 2 : 4, acc, 255);
}

// Clean FiiO capsule toggle switch
static void draw_fiio_switch(uint32_t *buf, int x, int y, int w, int h, int on,
                             uint32_t acc, uint32_t track_off, uint32_t knob_col) {
    int r = h / 2;
    fill_rrect(buf, x, y, w, h, r, on ? acc : track_off, 255);
    int kr = r - 4;
    int kx = on ? (x + w - r) : (x + r);
    fill_circle(buf, kx, y + r, kr, knob_col, 255);
}

static void refresh_ui_colors(uint64_t now) {
    if (now - last_color_read_ms < 500) return;
    last_color_read_ms = now;
    lights_read_colors(g_ui_c1, g_ui_c2);
}

static int query_fiio_input_mode(int force) {
    static time_t last_mtime = 0;
    static off_t last_size = -1;
    static ino_t last_ino = 0;
    static int cached = -1;
    struct stat sb;
    if (!force && cached >= 0 && stat("/usr/data/fiio/db/sysconfig.db", &sb) == 0 &&
        sb.st_mtime == last_mtime && sb.st_size == last_size && sb.st_ino == last_ino) {
        return cached;
    }
    int val = -1;
    int mv = 100;
    FILE *p = popen("sqlite3 'file:/usr/data/fiio/db/sysconfig.db?immutable=1' 'select INPUT_MODE,MAX_VOL from SYSCONFIG;' 2>/dev/null", "r");
    if (p) {
        char buf[48] = "";
        if (fgets(buf, sizeof(buf), p)) {
            int m = -1, raw_mv = -1;
            int got = sscanf(buf, "%d|%d", &m, &raw_mv);
            if (got >= 1 && m >= 0) {
                val = m;
                if (got == 2 && raw_mv >= 60 && raw_mv <= 120) mv = raw_mv;
            }
        }
        pclose(p);
    }
    if (val < 0) {
        // Fallback if a future firmware changes or drops MAX_VOL column
        p = popen("sqlite3 'file:/usr/data/fiio/db/sysconfig.db?immutable=1' 'select INPUT_MODE from SYSCONFIG;' 2>/dev/null", "r");
        if (p) {
            char buf[32] = "";
            int m = -1;
            if (fgets(buf, sizeof(buf), p) && sscanf(buf, "%d", &m) == 1 && m >= 0) val = m;
            pclose(p);
        }
    }
    if (val >= 0) {
        cached = val;
        g_max_vol = mv;
        if (stat("/usr/data/fiio/db/sysconfig.db", &sb) == 0) {
            last_mtime = sb.st_mtime;
            last_size  = sb.st_size;
            last_ino   = sb.st_ino;
        }
    }
    return val;
}

static void send_pc_ctl(const char *cmd) {
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, PC_CTL_SOCK, sizeof(a.sun_path) - 1);
    sendto(fd, cmd, strlen(cmd), MSG_DONTWAIT, (struct sockaddr *)&a, sizeof(a));
    close(fd);
}

static void load_pc_lyrics(void) {
    if (!g_pc.lyrics || !strcmp(g_pc.state, "stopped") || !strcmp(g_pc.state, "none")) {
        g_lrc_count = 0;
        g_lrc_mtime = 0;
        g_lrc_ino = 0;
        return;
    }
    struct stat sb;
    if (stat(PC_LYRICS_PATH, &sb) != 0 || sb.st_size <= 0 || sb.st_size > 32 * 1024) {
        g_lrc_count = 0;
        g_lrc_mtime = 0;
        g_lrc_ino = 0;
        return;
    }
    if (g_lrc_count > 0 && sb.st_mtime == g_lrc_mtime && sb.st_ino == g_lrc_ino) return;

    FILE *f = fopen(PC_LYRICS_PATH, "r");
    if (!f) {
        g_lrc_count = 0;
        return;
    }
    int n = 0;
    char line[256];
    while (n < K15_MAX_LYRICS_LINES && fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        if (len == sizeof(line) - 1) {
            int ch;
            while ((ch = fgetc(f)) != '\n' && ch != EOF) {}
        }
        if (k15_lrc_parse_row(line, n ? g_lrc[n - 1].ms : 0, &g_lrc[n])) ++n;
    }
    fclose(f);
    g_lrc_count = n;
    g_lrc_mtime = sb.st_mtime;
    g_lrc_ino = sb.st_ino;
}

static void read_pc_state(uint64_t now, int force) {
    static time_t last_st_mtime = 0;
    static off_t last_st_size = -1;
    static ino_t last_st_ino = 0;
    static int have_st = 0;

    if (!force && now - last_pc_read_ms < 250) return;
    last_pc_read_ms = now;

    struct stat st_sb;
    if (stat(PC_STATE_PATH, &st_sb) != 0) {
        if (have_st) {
            have_st = 0;
            memset(&g_pc, 0, sizeof(g_pc));
            strcpy(g_pc.state, "none");
            g_usb_art_ok = 0;
            g_lrc_count = 0;
            g_lrc_mtime = 0;
            g_lrc_ino = 0;
            if (g_seek_dragging) g_cancel_release = 1;
            g_seek_dragging = 0;
            g_seek_hold_until_ms = 0;
        }
        return;
    }
    if (!force && have_st && st_sb.st_mtime == last_st_mtime &&
        st_sb.st_size == last_st_size && st_sb.st_ino == last_st_ino) {
        return;
    }
    last_st_mtime = st_sb.st_mtime;
    last_st_size  = st_sb.st_size;
    last_st_ino   = st_sb.st_ino;
    have_st = 1;

    uint64_t prev_th = pc_track_identity_hash();
    memset(&g_pc, 0, sizeof(g_pc));
    strcpy(g_pc.state, "none");
    g_pc.rate_milli = 1000;
    g_pc.can_seek = 1;
    FILE *f = fopen(PC_STATE_PATH, "r");
    if (f) {
        char line[320];
        while (fgets(line, sizeof(line), f)) {
            size_t len = strlen(line);
            while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
            char *eq = strchr(line, '=');
            if (!eq) continue;
            *eq = '\0';
            const char *k = line, *v = eq + 1;
            if (strcmp(k, "state") == 0) strncpy(g_pc.state, v, sizeof(g_pc.state) - 1);
            else if (strcmp(k, "title") == 0) k15_utf8_copy_trunc(g_pc.title, sizeof(g_pc.title), v);
            else if (strcmp(k, "artist") == 0) k15_utf8_copy_trunc(g_pc.artist, sizeof(g_pc.artist), v);
            else if (strcmp(k, "album") == 0) k15_utf8_copy_trunc(g_pc.album, sizeof(g_pc.album), v);
            else if (strcmp(k, "source") == 0) k15_utf8_copy_trunc(g_pc.source, sizeof(g_pc.source), v);
            else if (strcmp(k, "format") == 0) k15_utf8_copy_trunc(g_pc.format, sizeof(g_pc.format), v);
            else if (strcmp(k, "duration") == 0) g_pc.duration_ms = (uint32_t)strtoul(v, NULL, 10);
            else if (strcmp(k, "position") == 0) g_pc.position_ms = (uint32_t)strtoul(v, NULL, 10);
            else if (strcmp(k, "rate") == 0) {
                uint32_t r = (uint32_t)strtoul(v, NULL, 10);
                g_pc.rate_milli = (r >= 250 && r <= 4000) ? r : 1000;
            }
            else if (strcmp(k, "seek") == 0) g_pc.can_seek = atoi(v) ? 1 : 0;
            else if (strcmp(k, "at") == 0) g_pc.at_ms = strtoull(v, NULL, 10);
            else if (strcmp(k, "cover") == 0) g_pc.cover = atoi(v);
            else if (strcmp(k, "lyrics") == 0) g_pc.lyrics = atoi(v);
        }
        fclose(f);
    }

    load_pc_lyrics();

    uint64_t new_th = pc_track_identity_hash();
    if (!g_pc.can_seek || new_th != prev_th || strcmp(g_pc.state, "none") == 0 || strcmp(g_pc.state, "stopped") == 0) {
        // Track changed or stopped: cancel any active drag-to-seek and drop stale seek hold
        if (g_seek_dragging) g_cancel_release = 1;
        g_seek_dragging = 0;
        g_seek_hold_until_ms = 0;
    } else if (now < g_seek_hold_until_ms && g_pc.at_ms < g_seek_set_ms && new_th == g_seek_track_hash) {
        g_pc.position_ms = g_seek_target_ms;
        g_pc.at_ms = g_seek_set_ms;
    }

    if (!g_pc.cover || !strcmp(g_pc.state, "stopped")) {
        g_usb_art_ok = 0;
        return;
    }
    struct stat sb;
    if (stat(PC_COVER_PATH, &sb) != 0 || sb.st_size <= 0 || sb.st_size > 512 * 1024) {
        g_usb_art_ok = 0;
        return;
    }
    if (g_usb_art_ok && sb.st_mtime == g_usb_art_mtime && sb.st_ino == g_usb_art_ino) return;

    FILE *cf = fopen(PC_COVER_PATH, "rb");
    if (!cf) return;
    uint8_t *raw = malloc((size_t)sb.st_size);
    if (!raw) { fclose(cf); return; }
    size_t got = fread(raw, 1, (size_t)sb.st_size, cf);
    fclose(cf);
    int iw = 0, ih = 0, ic = 0;
    if (got == 0 || !stbi_info_from_memory(raw, (int)got, &iw, &ih, &ic) ||
        iw <= 0 || ih <= 0 || iw > 512 || ih > 512) {
        free(raw);
        return;
    }
    int w = 0, h = 0, ch = 0;
    uint8_t *img = stbi_load_from_memory(raw, (int)got, &w, &h, &ch, 3);
    free(raw);
    if (!img || w <= 0 || h <= 0) return;

    if (g_usb_art_ok) {
        memcpy(g_usb_art_prev, g_usb_art, sizeof(g_usb_art_prev));
        g_usb_art_prev_ok = 1;
        g_art_fade_start_ms = now;
    } else {
        g_usb_art_prev_ok = 0;
        g_art_fade_start_ms = 0;
    }
    for (int y = 0; y < USB_ART_SZ; y++) {
        float fy = ((float)y + 0.5f) * (float)h / (float)USB_ART_SZ - 0.5f;
        if (fy < 0.0f) fy = 0.0f;
        int y0 = (int)fy, y1 = (y0 + 1 < h) ? (y0 + 1) : (h - 1);
        float wy = fy - (float)y0;
        for (int x = 0; x < USB_ART_SZ; x++) {
            float fx = ((float)x + 0.5f) * (float)w / (float)USB_ART_SZ - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            int x0 = (int)fx, x1 = (x0 + 1 < w) ? (x0 + 1) : (w - 1);
            float wx = fx - (float)x0;
            const uint8_t *p00 = img + (y0 * w + x0) * 3;
            const uint8_t *p10 = img + (y0 * w + x1) * 3;
            const uint8_t *p01 = img + (y1 * w + x0) * 3;
            const uint8_t *p11 = img + (y1 * w + x1) * 3;
            int rgbv[3];
            for (int c = 0; c < 3; c++) {
                float top = p00[c] * (1.0f - wx) + p10[c] * wx;
                float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
                rgbv[c] = (int)(top * (1.0f - wy) + bot * wy + 0.5f);
            }
            g_usb_art[y * USB_ART_SZ + x] = rgb_u32(rgbv[0], rgbv[1], rgbv[2]);
        }
    }
    stbi_image_free(img);
    g_usb_art_ok = 1;
    g_amb_ok = 0;
    g_usb_art_mtime = sb.st_mtime;
    g_usb_art_ino = sb.st_ino;
}

static void rebuild_ambient_grid(void) {
    if (!g_usb_art_ok) { g_amb_ok = 0; return; }
    float r0[AMB_W * AMB_H], g0[AMB_W * AMB_H], b0[AMB_W * AMB_H];
    float r1[AMB_W * AMB_H], g1[AMB_W * AMB_H], b1[AMB_W * AMB_H];
    for (int gy = 0; gy < AMB_H; gy++) {
        int y0 = (gy * USB_ART_SZ) / AMB_H;
        int y1 = ((gy + 1) * USB_ART_SZ) / AMB_H;
        for (int gx = 0; gx < AMB_W; gx++) {
            int x0 = (gx * USB_ART_SZ) / AMB_W;
            int x1 = ((gx + 1) * USB_ART_SZ) / AMB_W;
            unsigned sr = 0, sg = 0, sb = 0, cnt = 0;
            for (int y = y0; y < y1; y++) {
                const uint32_t *row = g_usb_art + y * USB_ART_SZ;
                for (int x = x0; x < x1; x++) {
                    uint32_t c = row[x];
                    sr += (c >> 16) & 255u;
                    sg += (c >> 8) & 255u;
                    sb += c & 255u;
                    cnt++;
                }
            }
            int idx = gy * AMB_W + gx;
            float inv = cnt ? (1.0f / (float)cnt) : 0.0f;
            r0[idx] = sr * inv;
            g0[idx] = sg * inv;
            b0[idx] = sb * inv;
        }
    }
    // 2-pass 3x3 box blur for silky ambient gradients with zero banding
    for (int pass = 0; pass < 2; pass++) {
        for (int gy = 0; gy < AMB_H; gy++) {
            for (int gx = 0; gx < AMB_W; gx++) {
                float sr = 0, sg = 0, sb = 0;
                int cnt = 0;
                for (int dy = -1; dy <= 1; dy++) {
                    int ny = gy + dy;
                    if (ny < 0) ny = 0; else if (ny >= AMB_H) ny = AMB_H - 1;
                    for (int dx = -1; dx <= 1; dx++) {
                        int nx = gx + dx;
                        if (nx < 0) nx = 0; else if (nx >= AMB_W) nx = AMB_W - 1;
                        int nidx = ny * AMB_W + nx;
                        sr += r0[nidx]; sg += g0[nidx]; sb += b0[nidx];
                        cnt++;
                    }
                }
                int idx = gy * AMB_W + gx;
                r1[idx] = sr / (float)cnt;
                g1[idx] = sg / (float)cnt;
                b1[idx] = sb / (float)cnt;
            }
        }
        memcpy(r0, r1, sizeof(r0));
        memcpy(g0, g1, sizeof(g0));
        memcpy(b0, b1, sizeof(b0));
    }
    int pct = (g_lcfg.ambient_bg == 1) ? 22 : g_lcfg.ambient_bg;
    if (pct < 5) pct = 5;
    if (pct > 45) pct = 45;
    float tint = ((float)pct / 100.0f) * (cur_is_light ? 0.72f : 1.0f);
    for (int i = 0; i < AMB_W * AMB_H; i++) {
        uint32_t ac = rgb_u32((int)(r0[i] + 0.5f), (int)(g0[i] + 0.5f), (int)(b0[i] + 0.5f));
        g_amb_grid[i] = lerp_rgb(cur_bg, ac, tint);
    }
    g_amb_bg_base = cur_bg;
    g_amb_strength = g_lcfg.ambient_bg;
    g_amb_ok = 1;
}

static inline uint32_t usb_bg_px(int x, int y) {
    if (!g_lcfg.ambient_bg || !g_amb_ok || !g_usb_art_ok) return cur_bg;
    int rx = x - USB_ART_SZ;
    if (rx < 0) rx = 0;
    const int rw = SCR_W - USB_ART_SZ;
    float fx = ((float)rx / (float)(rw - 1)) * (float)(AMB_W - 1);
    float fy = ((float)y / (float)(SCR_H - 1)) * (float)(AMB_H - 1);
    int x0 = (int)fx, y0 = (int)fy;
    int x1 = (x0 + 1 < AMB_W) ? (x0 + 1) : x0;
    int y1 = (y0 + 1 < AMB_H) ? (y0 + 1) : y0;
    float wx = fx - (float)x0, wy = fy - (float)y0;
    uint32_t top = lerp_rgb(g_amb_grid[y0 * AMB_W + x0], g_amb_grid[y0 * AMB_W + x1], wx);
    uint32_t bot = lerp_rgb(g_amb_grid[y1 * AMB_W + x0], g_amb_grid[y1 * AMB_W + x1], wx);
    return lerp_rgb(top, bot, wy);
}

static void usb_fill_bg_rect(uint32_t *buf, int x, int y, int w, int h) {
    if (!g_lcfg.ambient_bg || !g_amb_ok || !g_usb_art_ok) {
        fill_rect(buf, x, y, w, h, cur_bg, 255);
        return;
    }
    int x0 = x < 0 ? 0 : x, y0 = y < 0 ? 0 : y;
    int x1 = (x + w > SCR_W) ? SCR_W : (x + w);
    int y1 = (y + h > SCR_H) ? SCR_H : (y + h);
    for (int py = y0; py < y1; py++) {
        uint32_t *row = buf + py * SCR_W;
        for (int px = x0; px < x1; px++) row[px] = usb_bg_px(px, py);
    }
}

// ---- Font loading via read-only mmap (handles 21 MB SourceHanSans .ttc with ~0 RAM) ----
static int load_font_mmap(font_t *f, const char *path) {
    memset(f, 0, sizeof(*f));
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || sb.st_size <= 0) { close(fd); return 0; }
    void *m = mmap(NULL, (size_t)sb.st_size, PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return 0;
    int off = stbtt_GetFontOffsetForIndex((const unsigned char *)m, 0);
    if (off < 0 || !stbtt_InitFont(&f->info, (const unsigned char *)m, off)) {
        munmap(m, (size_t)sb.st_size);
        return 0;
    }
    f->buf = (uint8_t *)m;
    f->map_len = (size_t)sb.st_size;
    f->is_mmap = 1;
    f->ok = 1;
    return 1;
}

static void free_font(font_t *f) {
    if (f->buf && f->is_mmap) munmap(f->buf, f->map_len);
    f->buf = NULL;
    f->ok = 0;
}

static inline int utf8_next(const char **ps) {
    return k15_utf8_next(ps);
}

static int measure_text(const font_t *f, float px_h, const char *s) {
    if (!f->ok || !s) return 0;
    float scale = stbtt_ScaleForPixelHeight(&f->info, px_h);
    float x = 0.0f;
    int prev = 0;
    const char *p = s;
    while (*p) {
        int cp = utf8_next(&p);
        if (prev) x += stbtt_GetCodepointKernAdvance(&f->info, prev, cp) * scale;
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
        x += adv * scale;
        prev = cp;
    }
    return (int)(x + 0.5f);
}

static void draw_text(uint32_t *buf, const font_t *f, float px_h, int x, int y_top,
                      const char *s, uint32_t color, int alpha) {
    if (!f->ok || !s || !*s) return;
    float scale = stbtt_ScaleForPixelHeight(&f->info, px_h);
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&f->info, &asc, &desc, &gap);
    int baseline = y_top + (int)(asc * scale);
    float cx = (float)x;
    int prev = 0;
    const char *p = s;
    while (*p) {
        int cp = utf8_next(&p);
        if (prev) cx += stbtt_GetCodepointKernAdvance(&f->info, prev, cp) * scale;
        int gw = 0, gh = 0, xoff = 0, yoff = 0, adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
        uint8_t *bmp = stbtt_GetCodepointBitmap(&f->info, scale, scale, cp, &gw, &gh, &xoff, &yoff);
        if (bmp) {
            int xb = (int)(cx + 0.5f);
            for (int j = 0; j < gh; j++)
                for (int i = 0; i < gw; i++) {
                    int a = (bmp[j * gw + i] * alpha) / 255;
                    if (a > 0) put_px(buf, xb + xoff + i, baseline + yoff + j, color, a);
                }
            stbtt_FreeBitmap(bmp, NULL);
        }
        cx += adv * scale;
        prev = cp;
    }
}

static void marq_prepare_title(const char *title, uint64_t now) {
    if (!title) title = "";
    if (strcmp(title, g_marq_text) == 0) return;
    strncpy(g_marq_text, title, sizeof(g_marq_text) - 1);
    g_marq_text[sizeof(g_marq_text) - 1] = '\0';
    g_marq_accum_ms = 0;
    g_marq_last_ms = now;
    g_marq_was_playing = 0;
    g_marq_w = 0;
    memset(g_marq_strip, 0, sizeof(g_marq_strip));
    if (!f_sys.ok || !*title) return;

    const float px_h = 54.0f;
    float scale = stbtt_ScaleForPixelHeight(&f_sys.info, px_h);
    int asc = 0, desc = 0, gap = 0;
    stbtt_GetFontVMetrics(&f_sys.info, &asc, &desc, &gap);
    int baseline = (int)(asc * scale) + 2;
    float cx = 0.0f;
    int prev = 0;
    const char *p = title;
    while (*p) {
        int cp = utf8_next(&p);
        if (prev) cx += stbtt_GetCodepointKernAdvance(&f_sys.info, prev, cp) * scale;
        int gw = 0, gh = 0, xoff = 0, yoff = 0, adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f_sys.info, cp, &adv, &lsb);
        int xb = (int)(cx + 0.5f);
        if (xb >= MARQ_MAX_W) break;
        uint8_t *bmp = stbtt_GetCodepointBitmap(&f_sys.info, scale, scale, cp, &gw, &gh, &xoff, &yoff);
        if (bmp) {
            for (int j = 0; j < gh; j++) {
                int dy = baseline + yoff + j;
                if ((unsigned)dy >= MARQ_H) continue;
                for (int i = 0; i < gw; i++) {
                    int dx = xb + xoff + i;
                    if ((unsigned)dx >= MARQ_MAX_W) continue;
                    uint8_t a = bmp[j * gw + i];
                    if (a > g_marq_strip[dy * MARQ_MAX_W + dx])
                        g_marq_strip[dy * MARQ_MAX_W + dx] = a;
                }
            }
            stbtt_FreeBitmap(bmp, NULL);
        }
        cx += adv * scale;
        prev = cp;
    }
    int tw = (int)(cx + 0.5f);
    if (tw > MARQ_MAX_W) tw = MARQ_MAX_W;
    g_marq_w = tw;
}

// Freeze scroll position smoothly on pause; resume from exact offset without jumping
static int marq_calc_offset(uint64_t now, int playing, int *is_moving) {
    if (is_moving) *is_moving = 0;
    if (g_marq_w <= usb_marq_view_w()) return 0;
    if (playing) {
        if (g_marq_was_playing && now > g_marq_last_ms) {
            uint64_t dt = now - g_marq_last_ms;
            if (dt > 250ULL) dt = 250ULL;
            g_marq_accum_ms += dt;
        }
        g_marq_last_ms = now;
        g_marq_was_playing = 1;
    } else {
        g_marq_last_ms = now;
        g_marq_was_playing = 0;
    }
    uint64_t cycle_w = (uint64_t)(g_marq_w + MARQ_GAP);
    uint64_t scroll_ms = (cycle_w * 1000ULL) / 32ULL; // 32 px/s smooth scroll
    uint64_t period_ms = 2000ULL + scroll_ms;         // 2 s initial pause at start
    uint64_t phase = g_marq_accum_ms % period_ms;
    if (phase < 2000ULL) return 0;
    if (is_moving && playing) *is_moving = 1;
    return (int)(((phase - 2000ULL) * 32ULL) / 1000ULL % cycle_w);
}

// Zero-modulo 2-span blit with soft 14 px edge fades
static void draw_marq_title(uint32_t *buf, int x, int y, uint32_t col, int off) {
    int vw = usb_marq_view_w();
    int cycle_w = g_marq_w + MARQ_GAP;
    int scrolling = (g_marq_w > vw);
    int s0_start = scrolling ? off : 0;
    int s0_len   = scrolling ? (g_marq_w - s0_start) : g_marq_w;
    if (s0_len < 0) s0_len = 0;
    if (s0_len > vw) s0_len = vw;

    int s1_dx0 = scrolling ? (cycle_w - off) : vw;
    int s1_len = 0;
    if (scrolling && s1_dx0 < vw) {
        if (s1_dx0 < 0) s1_dx0 = 0;
        s1_len = vw - s1_dx0;
        if (s1_len > g_marq_w) s1_len = g_marq_w;
    }

    for (int dy = 0; dy < MARQ_H; dy++) {
        int py = y - 2 + dy;
        if ((unsigned)py >= SCR_H) continue;
        const uint8_t *srow = g_marq_strip + dy * MARQ_MAX_W;
        for (int dx = 0; dx < s0_len; dx++) {
            int a = srow[s0_start + dx];
            if (!a) continue;
            if (scrolling) {
                if (off > 0 && dx < 14) a = (a * dx) / 14;
                else if (dx >= vw - 14) a = (a * (vw - 1 - dx)) / 14;
            }
            if (a > 0) put_px(buf, x + dx, py, col, a);
        }
        for (int k = 0; k < s1_len; k++) {
            int dx = s1_dx0 + k;
            int a = srow[k];
            if (!a) continue;
            if (dx < 14) a = (a * dx) / 14;
            else if (dx >= vw - 14) a = (a * (vw - 1 - dx)) / 14;
            if (a > 0) put_px(buf, x + dx, py, col, a);
        }
    }
}

static k15_fb_damage_t g_damage;

static void fb_damage_rect(int x, int y, int w, int h) {
    k15_damage_rect(&g_damage, x, y, w, h);
}

static void fb_damage_full(void) {
    fb_damage_rect(0, 0, SCR_W, SCR_H);
}

static int fb_pan(int page) {
    if (fb_fd < 0) return -1;
    struct fb_var_screeninfo var;
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) < 0) return -1;
    var.yoffset = (uint32_t)(page * PANEL_H);
    return ioctl(fb_fd, FBIOPAN_DISPLAY, &var);
}

static int fb_init(void) {
    fb_fd = open(FB_DEV, O_RDWR | O_CLOEXEC);
    if (fb_fd < 0) { perror("fb0"); return -1; }
    struct fb_var_screeninfo var;
    struct fb_fix_screeninfo fix;
    if (ioctl(fb_fd, FBIOGET_VSCREENINFO, &var) < 0 ||
        ioctl(fb_fd, FBIOGET_FSCREENINFO, &fix) < 0) {
        close(fb_fd); fb_fd = -1; return -1;
    }
    fb_nbuf = (int)(var.yres_virtual / PANEL_H) - 1;
    if (fb_nbuf > 2) fb_nbuf = 2;
    if (fb_nbuf < 1) { close(fb_fd); fb_fd = -1; return -1; }
    fb_mem = mmap(NULL, (size_t)(1 + fb_nbuf) * NPIX * 4, PROT_READ | PROT_WRITE, MAP_SHARED, fb_fd, 0);
    if (fb_mem == MAP_FAILED) { fb_mem = NULL; close(fb_fd); fb_fd = -1; return -1; }
    return 0;
}

static void fb_present_damaged(const uint32_t *src_canvas) {
    k15_present(&g_damage, src_canvas, fb_mem, fb_nbuf, &fb_cur, fb_pan);
}

static void fb_present(const uint32_t *src_canvas) {
    fb_damage_full();
    fb_present_damaged(src_canvas);
}

// Detect whether FiiO's live status bar is currently present on page 0 (0 while FiiO's
// native "Current Volume" screen temporarily occupies page 0).
static int page0_has_topbar(void) {
    if (!fb_mem) return 1;
    int bgr = (cur_bg >> 16) & 255, bgg = (cur_bg >> 8) & 255, bgb = cur_bg & 255;
    int fg = 0;
    for (int sx = 740; sx < 996; sx += 4) {
        const uint32_t *col = fb_mem + (size_t)sx * PANEL_W;
        for (int sy = 12; sy < 34; sy += 2) {
            uint32_t p = col[(PANEL_W - 1) - sy];
            int dr = abs(((int)((p >> 16) & 255)) - bgr);
            int dg = abs(((int)((p >> 8) & 255)) - bgg);
            int db = abs(((int)(p & 255)) - bgb);
            int d = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
            if (d >= 36 && ++fg >= 6) return 1;
        }
    }
    return 0;
}

static void refresh_topbar_cache(void) {
    if (!fb_mem) return;
    if (!page0_has_topbar()) return;
    for (int sx = 0; sx < SCR_W; sx++) {
        const uint32_t *col = fb_mem + (size_t)sx * PANEL_W;
        for (int sy = 0; sy < TOPBAR_H; sy++)
            g_topbar_cache[sy * SCR_W + sx] = col[(PANEL_W - 1) - sy];
    }
    g_topbar_cache_ok = 1;
}

static void copy_live_fiio_topbar(uint32_t *dst_canvas) {
    refresh_topbar_cache();
    if (!g_topbar_cache_ok) return;
    memcpy(dst_canvas, g_topbar_cache, (size_t)SCR_W * TOPBAR_H * 4);
}

// Blend stock FiiO top bar pixel cleanly over the blurred ambient backdrop (removes grey top seam)
static inline uint32_t blend_topbar_over_ambient(uint32_t p, uint32_t bg_amb) {
    int bgr = (cur_bg >> 16) & 255, bgg = (cur_bg >> 8) & 255, bgb = cur_bg & 255;
    int pr = (p >> 16) & 255, pg = (p >> 8) & 255, pb = p & 255;
    int dr = abs(pr - bgr), dg = abs(pg - bgg), db = abs(pb - bgb);
    int d = dr > dg ? (dr > db ? dr : db) : (dg > db ? dg : db);
    if (d <= 10) return bg_amb;
    if (d >= 44) return p;
    int a = ((d - 10) * 255) / 34;
    return blend_px(bg_amb, p, a);
}

// Copy live FiiO top bar shifted right of full-bleed 240x240 album cover (matches stock screen.png)
static void copy_live_fiio_topbar_shifted(uint32_t *dst_canvas) {
    refresh_topbar_cache();
    if (!g_topbar_cache_ok) return;
    int amb = (g_lcfg.ambient_bg && g_amb_ok && g_usb_art_ok);
    if (amb) usb_fill_bg_rect(dst_canvas, USB_ART_SZ, 0, SCR_W - USB_ART_SZ, TOPBAR_H);
    // Shift left status (USB 48K EQ:BYPASS at x=38..370) -> x=254..586
    for (int sx = 38; sx < 370; sx++) {
        int dx = sx + 216;
        if (dx >= SCR_W) break;
        for (int sy = 0; sy < TOPBAR_H; sy++) {
            uint32_t p = g_topbar_cache[sy * SCR_W + sx];
            dst_canvas[sy * SCR_W + dx] = amb ? blend_topbar_over_ambient(p, usb_bg_px(dx, sy)) : p;
        }
    }
    // Copy right status (LAN PRE G:H Vol at x=620..1019) directly
    for (int sx = 620; sx < SCR_W; sx++) {
        for (int sy = 0; sy < TOPBAR_H; sy++) {
            uint32_t p = g_topbar_cache[sy * SCR_W + sx];
            dst_canvas[sy * SCR_W + sx] = amb ? blend_topbar_over_ambient(p, usb_bg_px(sx, sy)) : p;
        }
    }
}

static void snapshot_page0(void) {
    if (!fb_mem) return;
    for (int sx = 0; sx < SCR_W; sx++) {
        const uint32_t *col = fb_mem + (size_t)sx * PANEL_W;
        for (int sy = 0; sy < SCR_H; sy++)
            page0_snap[sy * SCR_W + sx] = col[(PANEL_W - 1) - sy];
    }
}

static void set_touch_grab(int on) {
    if (touch_fd < 0 || touch_grabbed == on) return;
    if (ioctl(touch_fd, EVIOCGRAB, on ? 1 : 0) == 0) touch_grabbed = on;
}

static void set_spec_flag(int on) {
    if (on) {
        int fd = open(SPEC_ON_FLAG, O_WRONLY | O_CREAT | O_TRUNC, 0666);
        if (fd >= 0) close(fd);
    } else {
        unlink(SPEC_ON_FLAG);
    }
}

static float freq_to_x(float hz) {
    float t = logf(hz / F_MIN) / logf(F_MAX / F_MIN);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return (float)PLOT_X + t * (float)PLOT_W;
}

static int db_to_y(float db) {
    float t = (db - DB_MIN) / (DB_MAX - DB_MIN);
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    return PLOT_Y + PLOT_H - (int)(t * (float)PLOT_H + 0.5f);
}

static int read_fiio_theme(void) {
    FILE *f = fopen(THEME_PATH, "r");
    if (!f) return 1;
    int t = 1;
    if (fscanf(f, "%d", &t) != 1) t = 1;
    fclose(f);
    if (t < 0) t = 0;
    if (t > 6) t = 6;
    return t;
}

// Sample the live VU meter's empty background color from page0_snap (just below top bar)
static uint32_t sample_page0_bg(void) {
    // Check 3 quiet spots: center-top below topbar (510, 44), far-left (10, 46), far-right (1010, 46)
    uint32_t c0 = page0_snap[44 * SCR_W + 510] & 0xFFFFFFu;
    uint32_t c1 = page0_snap[46 * SCR_W + 10]  & 0xFFFFFFu;
    uint32_t c2 = page0_snap[46 * SCR_W + 1010] & 0xFFFFFFu;
    if (c1 == c2) return c1;
    return c0;
}

// Store only alpha, so both themes can reuse the labels over live FFT peaks.
static uint8_t fft_label[2][30][80];

static void draw_fft_label(int idx, int x, uint32_t col) {
    for (int y = 0; y < 30; ++y)
        for (int dx = 0; dx < 80; ++dx) {
            int a = fft_label[idx][y][dx];
            if (a) put_px(canvas, x + dx, 49 + y, col, a);
        }
}

static void build_bg_cache(int theme_idx, uint32_t bg_rgb) {
    // Reuse the background buffer before painting the axes.
    for (int i = 0; i < 2; ++i) {
        memset(bg_cache, 0, 30 * SCR_W * sizeof(*bg_cache));
        draw_text(bg_cache, &f_sys, 25.0f, 0, 1, i ? "Lights" : "USB", 0xFFFFFFu, 255);
        for (int y = 0; y < 30; ++y)
            for (int x = 0; x < 80; ++x)
                fft_label[i][y][x] = (uint8_t)bg_cache[y * SCR_W + x];
    }
    cur_theme_idx = theme_idx;
    cur_bg = bg_rgb;
    g_topbar_cache_ok = 0;
    const fiio_palette_t *pal = &k_themes[theme_idx];

    int bgr = (bg_rgb >> 16) & 255, bgg = (bg_rgb >> 8) & 255, bgb = bg_rgb & 255;
    int luma = (bgr * 299 + bgg * 587 + bgb * 114) / 1000;
    cur_is_light = (luma > 135);

    uint32_t col_text = cur_is_light ? 0x262A2Eu : 0xD4DCE4u;
    uint32_t col_sub  = cur_is_light ? 0x424950u : 0xB9C2C9u;
    uint32_t col_grid = cur_is_light ? lerp_rgb(bg_rgb, 0x000000u, 0.16f)
                                     : lerp_rgb(bg_rgb, 0xFFFFFFu, 0.13f);
    uint32_t col_base = cur_is_light ? lerp_rgb(bg_rgb, 0x000000u, 0.30f)
                                     : lerp_rgb(bg_rgb, 0xFFFFFFu, 0.25f);

    for (int i = 0; i < SCR_W * SCR_H; i++) bg_cache[i] = bg_rgb;

    // Clean FiiO SourceHanSans horizontal dB lines (0, 20, 40, 60)
    static const int db_ticks[] = { 0, -20, -40, -60 };
    for (size_t i = 0; i < sizeof(db_ticks) / sizeof(db_ticks[0]); i++) {
        int db = db_ticks[i];
        int y = db_to_y((float)db);
        fill_rect(bg_cache, PLOT_X, y, PLOT_W, 1,
                  db == 0 ? pal->accent : (db == -60 ? col_base : col_grid),
                  db == 0 ? 110 : 255);
        char lbl[12];
        snprintf(lbl, sizeof(lbl), "%d", db == 0 ? 0 : -db);
        int w = measure_text(&f_sys, 24.0f, lbl);
        int ly = y - 12;
        if (ly < TOPBAR_H + 2) ly = TOPBAR_H + 2;
        draw_text(bg_cache, &f_sys, 24.0f, PLOT_X - 10 - w, ly, lbl,
                  db == 0 ? pal->accent : col_text, 245);
    }
    draw_text(bg_cache, &f_sys, 23.0f, 14, PLOT_Y + PLOT_H + 9, "dB", col_sub, 235);

    // Clean FiiO SourceHanSans vertical Hz ticks & labels
    static const struct { float hz; const char *lbl; } hz_ticks[] = {
        { 32, "32" }, { 64, "64" }, { 125, "125" }, { 250, "250" },
        { 500, "500" }, { 1000, "1k" }, { 2000, "2k" }, { 4000, "4k" },
        { 8000, "8k" }, { 16000, "16k" }
    };
    for (size_t i = 0; i < sizeof(hz_ticks) / sizeof(hz_ticks[0]); i++) {
        int x = (int)(freq_to_x(hz_ticks[i].hz) + 0.5f);
        fill_rect(bg_cache, x, PLOT_Y, 1, PLOT_H, col_grid, 140);
        int w = measure_text(&f_sys, 26.0f, hz_ticks[i].lbl);
        int lx = x - w / 2;
        if (lx < PLOT_X) lx = PLOT_X;
        if (lx + w > SCR_W - 6) lx = SCR_W - 6 - w;
        draw_text(bg_cache, &f_sys, 26.0f, lx, PLOT_Y + PLOT_H + 5,
                  hz_ticks[i].lbl, col_text, 245);
    }

    // L / R legend matching current theme's bar colors
    fill_rect(bg_cache, 10, 74, 9, 9, pal->l_hi, 255);
    draw_text(bg_cache, &f_sys, 22.0f, 23, 67, "L", col_text, 240);
    fill_rect(bg_cache, 10, 124, 9, 9, pal->r_hot, 255);
    draw_text(bg_cache, &f_sys, 22.0f, 23, 117, "R", col_text, 240);

    // Precompute vertical L/R color ramps for this theme
    for (int r = 0; r < PLOT_H; r++) {
        float db = DB_MAX - ((float)r / (float)PLOT_H) * (DB_MAX - DB_MIN);
        if (db >= -10.0f) {
            row_col_l[r] = pal->l_hot;
            row_col_r[r] = pal->r_hot;
        } else {
            float t = (db - DB_MIN) / (-10.0f - DB_MIN);
            if (t < 0.0f) t = 0.0f;
            row_col_l[r] = lerp_rgb(pal->l_lo, pal->l_hi, t);
            row_col_r[r] = lerp_rgb(pal->r_lo, pal->r_hi, t);
        }
    }
    col_peak_l = cur_is_light ? pal->l_hi : lerp_rgb(pal->l_hi, 0xFFFFFFu, 0.45f);
    col_peak_r = cur_is_light ? pal->r_hot : lerp_rgb(pal->r_hot, 0xFFFFFFu, 0.30f);
}

static void render_spectrum(const float *disp_l, const float *peak_l,
                            const float *disp_r, const float *peak_r) {
    memcpy(canvas, bg_cache, sizeof(canvas));
    copy_live_fiio_topbar(canvas);
    const fiio_palette_t *pal = &k_themes[cur_theme_idx];

    if (!curve_mode) {
        const int pair_w = PLOT_W / VIS_BANDS; // 29 px
        const int sub_w = 10;
        const int inner_gap = 2;
        const int y_bot = PLOT_Y + PLOT_H;

        for (int b = 0; b < VIS_BANDS; b++) {
            int lx = PLOT_X + b * pair_w + 3;
            int rx = lx + sub_w + inner_gap;

            int yl = db_to_y(disp_l[b]);
            for (int y = yl; y < y_bot; y++) {
                uint32_t col = row_col_l[y - PLOT_Y];
                for (int x = lx; x < lx + sub_w; x++) canvas[y * SCR_W + x] = col;
            }
            if (peak_l[b] > DB_MIN + 1.5f) {
                int yp = db_to_y(peak_l[b]);
                fill_rect(canvas, lx, yp - 2, sub_w, 2,
                          (peak_l[b] >= -10.0f) ? pal->l_hot : col_peak_l, 245);
            }

            int yr = db_to_y(disp_r[b]);
            for (int y = yr; y < y_bot; y++) {
                uint32_t col = row_col_r[y - PLOT_Y];
                for (int x = rx; x < rx + sub_w; x++) canvas[y * SCR_W + x] = col;
            }
            if (peak_r[b] > DB_MIN + 1.5f) {
                int yp = db_to_y(peak_r[b]);
                fill_rect(canvas, rx, yp - 2, sub_w, 2,
                          (peak_r[b] >= -10.0f) ? pal->r_hot : col_peak_r, 245);
            }
        }
    } else {
        int prev_yl = -1, prev_yr = -1;
        const int y_bot = PLOT_Y + PLOT_H;
        for (int px = 0; px < PLOT_W; px++) {
            float pos = ((float)px / (float)(PLOT_W - 1)) * (float)(VIS_BANDS - 1);
            int b0 = (int)pos;
            int b1 = (b0 + 1 < VIS_BANDS) ? (b0 + 1) : b0;
            float frac = pos - (float)b0;

            float dbl = disp_l[b0] * (1.0f - frac) + disp_l[b1] * frac;
            float dbr = disp_r[b0] * (1.0f - frac) + disp_r[b1] * frac;
            int x = PLOT_X + px;
            int yl = db_to_y(dbl);
            int yr = db_to_y(dbr);

            for (int yy = yl; yy < y_bot; yy++) {
                float depth = (float)(yy - yl) / (float)(PLOT_H + 1);
                put_px(canvas, x, yy, row_col_l[yy - PLOT_Y], (int)(55.0f * (1.0f - 0.7f * depth)));
            }
            for (int yy = yr; yy < y_bot; yy++) {
                float depth = (float)(yy - yr) / (float)(PLOT_H + 1);
                put_px(canvas, x, yy, row_col_r[yy - PLOT_Y], (int)(45.0f * (1.0f - 0.7f * depth)));
            }

            int y0 = (prev_yl >= 0) ? prev_yl : yl;
            int lo = y0 < yl ? y0 : yl, hi = y0 > yl ? y0 : yl;
            for (int yy = lo; yy <= hi + 1; yy++)
                put_px(canvas, x, yy, (dbl >= -10.0f) ? pal->l_hot : pal->l_hi, 255);

            y0 = (prev_yr >= 0) ? prev_yr : yr;
            lo = y0 < yr ? y0 : yr; hi = y0 > yr ? y0 : yr;
            for (int yy = lo; yy <= hi + 1; yy++)
                put_px(canvas, x, yy, pal->r_hot, 235);

            prev_yl = yl;
            prev_yr = yr;
        }
    }

    // Sleek borderless FiiO-style "Lights" pill (and "< USB" pill when in USB DAC mode)
    uint32_t pill_bg  = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.08f)
                                     : lerp_rgb(cur_bg, 0xFFFFFFu, 0.09f);
    uint32_t pill_txt = cur_is_light ? 0x202428u : 0xDCE2E8u;
    if (cur_input_mode == 1) {
        fill_rrect(canvas, 766, 46, 102, 36, 18, pill_bg, 225);
        draw_line_aa(canvas, 783.0f, 64.0f, 791.0f, 57.0f, 2.0f, pill_txt, 245);
        draw_line_aa(canvas, 783.0f, 64.0f, 791.0f, 71.0f, 2.0f, pill_txt, 245);
        draw_fft_label(0, 802, pill_txt);
    }
    fill_rrect(canvas, 878, 46, 126, 36, 18, pill_bg, 225);
    uint32_t c1_u32 = rgb_u32(g_ui_c1[0], g_ui_c1[1], g_ui_c1[2]);
    uint32_t c2_u32 = rgb_u32(g_ui_c2[0], g_ui_c2[1], g_ui_c2[2]);
    fill_circle(canvas, 898, 64, 6, c1_u32, 255);
    fill_circle(canvas, 908, 64, 5, c2_u32, 235);
    draw_fft_label(1, 921, pill_txt);
}

static void draw_centered_text(uint32_t *buf, float px_h, int x, int y, int w, int h,
                               const char *s, uint32_t col, int a) {
    int tw = measure_text(&f_sys, px_h, s);
    int tx = x + (w - tw) / 2;
    int ty = y + (h - (int)px_h) / 2 - 1;
    draw_text(buf, &f_sys, px_h, tx, ty, s, col, a);
}

static const char *ip_last_octet(const char *ip) {
    const char *dot = strrchr(ip, '.');
    return dot ? dot : ip;
}

static void draw_text_clipped(uint32_t *buf, float px_h, int x, int y, int max_w,
                              const char *s, uint32_t col, int a);

// Ultra-clean FiiO-native minimalist Lights control panel (flat surfaces, capsule switches, hairline dividers)
static void render_lights_ui(void) {
    for (int i = 0; i < SCR_W * SCR_H; i++) canvas[i] = cur_bg;
    copy_live_fiio_topbar(canvas);

    const fiio_palette_t *pal = &k_themes[cur_theme_idx];
    uint32_t surf    = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.065f)
                                    : lerp_rgb(cur_bg, 0xFFFFFFu, 0.065f);
    uint32_t track   = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.16f)
                                    : lerp_rgb(cur_bg, 0xFFFFFFu, 0.16f);
    uint32_t hairline = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.14f)
                                     : lerp_rgb(cur_bg, 0xFFFFFFu, 0.12f);
    uint32_t col_txt = cur_is_light ? 0x1A1E22u : 0xDCE2E8u;
    uint32_t col_sub = cur_is_light ? 0x424950u : 0xB9C2C9u;
    uint32_t acc     = pal->accent;
    int ar = (acc >> 16) & 255, ag = (acc >> 8) & 255, ab = acc & 255;
    int acc_luma = (ar * 299 + ag * 587 + ab * 114) / 1000;
    uint32_t acc_txt = (acc_luma > 155) ? 0x141618u : 0xFFFFFFu;
    uint32_t knob_c  = 0xF4F6F8u;

    uint32_t c1_u32 = rgb_u32(g_ui_c1[0], g_ui_c1[1], g_ui_c1[2]);
    uint32_t c2_u32 = rgb_u32(g_ui_c2[0], g_ui_c2[1], g_ui_c2[2]);

    // ---- Clean Header Strip (y=44..86) ----
    draw_line_aa(canvas, 34.0f, 65.0f, 45.0f, 55.0f, 2.2f, col_txt, 245);
    draw_line_aa(canvas, 34.0f, 65.0f, 45.0f, 75.0f, 2.2f, col_txt, 245);
    draw_text(canvas, &f_sys, 29.0f, 56, 49, "Lights", col_txt, 250);

    // Sleek centered live song gradient pill (x=420..600, y=59..71)
    for (int k = 0; k < 180; k++) {
        float t = (float)k / 179.0f;
        fill_rect(canvas, 420 + k, 60, 1, 10, lerp_rgb(c1_u32, c2_u32, t), 255);
    }
    fill_circle(canvas, 420, 65, 5, c1_u32, 255);
    fill_circle(canvas, 600, 65, 5, c2_u32, 255);

    // Subtle right-side Scan pill (hidden if user disabled Govee in Web UI)
    if (g_lcfg.govee_ui) {
        fill_rrect(canvas, 876, 48, 116, 34, 17, surf, 255);
        draw_centered_text(canvas, 25.0f, 876, 48, 116, 34,
                           lights_scanning ? "Scanning" : "Scan", acc, 250);
    }

    // Clean horizontal divider (plus vertical center divider only when Govee column is active)
    fill_rect(canvas, 26, 89, 968, 1, hairline, 255);
    if (g_lcfg.govee_ui) fill_rect(canvas, 509, 102, 1, 122, hairline, 255);

    static const char *mode_lbl[3] = { "Gradient", "Split", "Solid" };
    if (!g_lcfg.govee_ui) {
        // Centered Knob Lighting layout using full freed width when Govee is disabled
        draw_text(canvas, &f_sys, 28.0f, 244, 104, "Knob Lighting", col_txt, 250);
        draw_fiio_switch(canvas, 710, 104, 70, 32, g_lcfg.knob_enable, acc, track, knob_c);

        fill_rrect(canvas, 240, 156, 540, 48, 12, surf, 255);
        for (int m = 0; m < 3; m++) {
            int sx = 246 + m * 177;
            int sw = 174;
            int active = g_lcfg.knob_enable && (g_lcfg.knob_mode == m);
            if (active) fill_rrect(canvas, sx, 160, sw, 40, 9, acc, 255);
            draw_centered_text(canvas, 26.0f, sx, 160, sw, 40, mode_lbl[m],
                               active ? acc_txt : col_sub, 255);
        }

        int px = 246, py = 214, pw = 528, ph = 6;
        if (!g_lcfg.knob_enable) {
            fill_rrect(canvas, px, py, pw, ph, 3, track, 180);
        } else if (g_lcfg.knob_mode == KNOB_MODE_COMBINED) {
            for (int k = 0; k < pw; k++) {
                float t = (float)k / (float)(pw - 1);
                fill_rect(canvas, px + k, py, 1, ph, lerp_rgb(c1_u32, c2_u32, t), 245);
            }
        } else if (g_lcfg.knob_mode == KNOB_MODE_SPLIT) {
            fill_rrect(canvas, px, py, pw / 2 - 4, ph, 3, c1_u32, 245);
            fill_rrect(canvas, px + pw / 2 + 4, py, pw / 2 - 4, ph, 3, c2_u32, 245);
        } else {
            fill_rrect(canvas, px, py, pw, ph, 3, c1_u32, 245);
        }
        return;
    }

    // ================= LEFT COLUMN: KNOB LIGHTING (x=28..484) =================
    draw_text(canvas, &f_sys, 28.0f, 30, 104, "Knob Lighting", col_txt, 250);
    draw_fiio_switch(canvas, 412, 104, 70, 32, g_lcfg.knob_enable, acc, track, knob_c);

    // Unified sleek FiiO 3-segment selector (x=28..482, y=156..204)
    fill_rrect(canvas, 28, 156, 454, 48, 12, surf, 255);
    for (int m = 0; m < 3; m++) {
        int sx = 32 + m * 150;
        int sw = 146;
        int active = g_lcfg.knob_enable && (g_lcfg.knob_mode == m);
        if (active) fill_rrect(canvas, sx, 160, sw, 40, 9, acc, 255);
        draw_centered_text(canvas, 26.0f, sx, 160, sw, 40, mode_lbl[m],
                           active ? acc_txt : col_sub, 255);
    }

    // Subtle live preview bar beneath the segmented control (y=214..220)
    int px = 34, py = 214, pw = 442, ph = 6;
    if (!g_lcfg.knob_enable) {
        fill_rrect(canvas, px, py, pw, ph, 3, track, 180);
    } else if (g_lcfg.knob_mode == KNOB_MODE_COMBINED) {
        for (int k = 0; k < pw; k++) {
            float t = (float)k / (float)(pw - 1);
            fill_rect(canvas, px + k, py, 1, ph, lerp_rgb(c1_u32, c2_u32, t), 245);
        }
    } else if (g_lcfg.knob_mode == KNOB_MODE_SPLIT) {
        fill_rrect(canvas, px, py, pw / 2 - 4, ph, 3, c1_u32, 245);
        fill_rrect(canvas, px + pw / 2 + 4, py, pw / 2 - 4, ph, 3, c2_u32, 245);
    } else {
        fill_rrect(canvas, px, py, pw, ph, 3, c1_u32, 245);
    }

    static const char *role_lbl[4] = { "Auto", "Prim", "Acc", "Mix" };
    // ================= RIGHT COLUMN: GOVEE LIGHTING (x=536..992) =================
    draw_text(canvas, &f_sys, 28.0f, 536, 104, "Govee Lighting", col_txt, 250);
    if (g_lcfg.govee_count > 4) {
        if (lights_govee_page > 1) lights_govee_page = 0;
        fill_rrect(canvas, 842, 104, 68, 32, 16, surf, 255);
        draw_centered_text(canvas, 22.0f, 842, 104, 68, 32,
                           lights_govee_page == 0 ? "1 / 2" : "2 / 2", acc, 250);
    } else {
        lights_govee_page = 0;
    }
    draw_fiio_switch(canvas, 922, 104, 70, 32, g_lcfg.govee_enable, acc, track, knob_c);

    if (g_lcfg.govee_count == 0) {
        fill_rrect(canvas, 536, 154, 456, 68, 12, surf, 255);
        draw_centered_text(canvas, 25.0f, 536, 154, 456, 68,
                           lights_scanning ? "Scanning LAN for Govee..."
                                           : "Tap Scan to discover lights",
                           col_sub, 245);
    } else if (g_lcfg.govee_count <= 2) {
        int n = g_lcfg.govee_count;
        int gw = (n == 1) ? 456 : 222;
        int gh = 68;
        for (int i = 0; i < n; i++) {
            int gx = 536 + i * 234;
            int gy = 154;
            const govee_dev_t *g = &g_lcfg.govee[i];
            int sel = g->enabled && g_lcfg.govee_enable;
            uint32_t gbg = sel ? lerp_rgb(cur_bg, acc, cur_is_light ? 0.14f : 0.16f) : surf;

            fill_rrect(canvas, gx, gy, gw, gh, 12, gbg, 255);
            if (sel) fill_rrect(canvas, gx, gy + 12, 4, gh - 24, 2, acc, 255);

            // Top: Friendly alias (or SKU) + sleek mini capsule switch
            const char *disp_name = g->alias[0] ? g->alias : g->sku;
            draw_text_clipped(canvas, 26.0f, gx + 16, gy + 6, gw - 84, disp_name, col_txt, 255);
            draw_fiio_switch(canvas, gx + gw - 62, gy + 12, 48, 24,
                             g->enabled, acc, track, knob_c);

            // Bottom: Live power dot + ON/OFF on left; tappable color role pill on right
            uint32_t dot_col = (g->power_on == 1) ? 0x38D86Cu
                             : (g->power_on == 0 ? 0x767E86u : 0xCFA838u);
            const char *pwr_lbl = (g->power_on == 1) ? "ON"
                                : (g->power_on == 0 ? "OFF" : "Unavail");
            fill_circle(canvas, gx + 22, gy + 51, 5, dot_col, 255);
            draw_text(canvas, &f_sys, 21.0f, gx + 33, gy + 39, pwr_lbl,
                      (g->power_on == 1) ? 0x38D86Cu : col_sub, 250);

            int ridx = g->role;
            uint32_t rcol = ridx == GOVEE_ROLE_PRIMARY ? c1_u32 :
                            ridx == GOVEE_ROLE_ACCENT ? c2_u32 :
                            ridx == GOVEE_ROLE_BLEND ? lerp_rgb(c1_u32, c2_u32, 0.5f) : col_sub;
            fill_rrect(canvas, gx + gw - 83, gy + 38, 74, 27, 13, track, 220);
            fill_circle(canvas, gx + gw - 71, gy + 51, 4, rcol, 255);
            draw_centered_text(canvas, 21.0f, gx + gw - 64, gy + 38, 52, 27,
                               role_lbl[ridx], col_txt, 255);
        }
    } else {
        int start_i = lights_govee_page * 4;
        if (start_i >= g_lcfg.govee_count) { lights_govee_page = 0; start_i = 0; }
        int rem = g_lcfg.govee_count - start_i;
        int show = rem > 4 ? 4 : rem;
        for (int k = 0; k < show; k++) {
            int i = start_i + k;
            int gx = 536 + (k % 2) * 234;
            int gy = 152 + (k / 2) * 38;
            int gw = 222, gh = 33;
            const govee_dev_t *g = &g_lcfg.govee[i];
            int sel = g->enabled && g_lcfg.govee_enable;
            fill_rrect(canvas, gx, gy, gw, gh, 9, sel ? acc : surf, 255);
            uint32_t dot_col = (g->power_on == 1) ? 0x38D86Cu
                             : (g->power_on == 0 ? 0x767E86u : 0xCFA838u);
            fill_circle(canvas, gx + 14, gy + 16, 4, dot_col, 255);
            const char *disp_name = g->alias[0] ? g->alias : g->sku;
            draw_text_clipped(canvas, 22.0f, gx + 24, gy + 4, gw - 92, disp_name,
                              sel ? acc_txt : col_txt, 255);
            fill_rrect(canvas, gx + gw - 62, gy + 3, 58, 27, 12, track, 255);
            draw_centered_text(canvas, 20.0f, gx + gw - 62, gy + 3, 58, 27,
                               role_lbl[g->role], col_txt, 255);
        }
    }
}

static int in_box(int x, int y, int bx, int by, int bw, int bh) {
    return (x >= bx && x < bx + bw && y >= by && y < by + bh);
}

static void cancel_govee_bg_scan(void) {
    if (g_scan_pipe_fd >= 0) {
        close(g_scan_pipe_fd);
        g_scan_pipe_fd = -1;
    }
    if (g_scan_pid > 0) {
        kill(g_scan_pid, SIGTERM);
        g_scan_pid = -1;
    }
    g_scan_rx_got = 0;
    lights_scanning = 0;
}

static void start_govee_bg_job(int full_scan, int wait_ms) {
    cancel_govee_bg_scan();
    if (!g_lcfg.govee_ui) return;
    int pfd[2];
    if (pipe(pfd) != 0) return;
    if (fcntl(pfd[0], F_SETFL, O_NONBLOCK) < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return;
    }
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);

    lights_cfg_t snap = g_lcfg;
    pid_t pid = fork();
    if (pid == 0) {
        // Restore default termination signal so cancel_govee_bg_scan() stops child immediately
        signal(SIGTERM, SIG_DFL);
        signal(SIGINT, SIG_DFL);
        signal(SIGHUP, SIG_IGN);
        for (int fd = 3; fd < 32; fd++) {
            if (fd != pfd[1]) close(fd);
        }
        k15_govee_scan_msg_t msg;
        govee_run_scan_msg(&snap, full_scan, wait_ms, &msg);
        const uint8_t *p = (const uint8_t *)&msg;
        size_t rem = sizeof(msg);
        while (rem > 0) {
            ssize_t w = write(pfd[1], p, rem);
            if (w <= 0) break;
            p += w;
            rem -= (size_t)w;
        }
        close(pfd[1]);
        _exit(0);
    } else if (pid > 0) {
        close(pfd[1]);
        g_scan_pipe_fd = pfd[0];
        g_scan_pid = pid;
        g_scan_rx_got = 0;
        lights_scanning = full_scan ? 1 : 0;
    } else {
        close(pfd[0]);
        close(pfd[1]);
    }
}

static void poll_govee_bg_job(void) {
    if (g_scan_pipe_fd < 0) return;
    static k15_govee_scan_msg_t rx_buf;
    uint8_t *dst = (uint8_t *)&rx_buf;
    for (;;) {
        ssize_t r = read(g_scan_pipe_fd, dst + g_scan_rx_got, sizeof(rx_buf) - g_scan_rx_got);
        if (r > 0) {
            g_scan_rx_got += (size_t)r;
            if (g_scan_rx_got >= sizeof(rx_buf)) {
                int saved = 0;
                govee_apply_scan_msg(&g_lcfg, &rx_buf, &saved);
                if (saved) stat(LIGHTS_CFG_PATH, &g_cfg_stat);
                curve_mode = g_lcfg.fft_curve;
                g_scan_rx_got = 0;
                close(g_scan_pipe_fd);
                g_scan_pipe_fd = -1;
                g_scan_pid = -1;
                lights_scanning = 0;
                g_ui_dirty = 1;
                return;
            }
        } else if (r == 0) {
            g_scan_rx_got = 0;
            close(g_scan_pipe_fd);
            g_scan_pipe_fd = -1;
            g_scan_pid = -1;
            lights_scanning = 0;
            g_ui_dirty = 1;
            return;
        } else {
            if (errno == EAGAIN || errno == EWOULDBLOCK) return;
            g_scan_rx_got = 0;
            close(g_scan_pipe_fd);
            g_scan_pipe_fd = -1;
            g_scan_pid = -1;
            lights_scanning = 0;
            g_ui_dirty = 1;
            return;
        }
    }
}

static void enter_lights_ui(void) {
    lights_mode = 1;
    g_usb_canvas_ready = 0;
    set_spec_flag(0); // Pause FFT capture while Lights panel is open
    lights_load_cfg(&g_lcfg);
    lights_read_colors(g_ui_c1, g_ui_c2);
    // Launch non-blocking background discovery / status query only when Govee is enabled
    if (g_lcfg.govee_ui) {
        if (g_lcfg.govee_count == 0) {
            start_govee_bg_job(1, 1400);
        } else {
            start_govee_bg_job(0, 350);
        }
    }
    g_ui_dirty = 1;
    render_lights_ui();
    fb_present(canvas);
}

// Linear UTF-8-aware ellipsis clipping (no O(N^2) re-measurement, never splits multibyte chars)
static void draw_text_clipped(uint32_t *buf, float px_h, int x, int y, int max_w,
                              const char *s, uint32_t col, int a) {
    if (!f_sys.ok || !s || !*s) return;
    if (measure_text(&f_sys, px_h, s) <= max_w) {
        draw_text(buf, &f_sys, px_h, x, y, s, col, a);
        return;
    }
    int ell_w = measure_text(&f_sys, px_h, "...");
    float limit = (float)(max_w - ell_w);
    if (limit < 0.0f) limit = 0.0f;
    float scale = stbtt_ScaleForPixelHeight(&f_sys.info, px_h);
    float cx = 0.0f;
    int prev = 0;
    const char *p = s;
    const char *cut = s;
    while (*p) {
        const char *before = p;
        int cp = utf8_next(&p);
        float kern = prev ? stbtt_GetCodepointKernAdvance(&f_sys.info, prev, cp) * scale : 0.0f;
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f_sys.info, cp, &adv, &lsb);
        float nx = cx + kern + adv * scale;
        if (nx > limit) { cut = before; break; }
        cx = nx;
        cut = p;
        prev = cp;
    }
    size_t n = (size_t)(cut - s);
    char out[264];
    if (n > sizeof(out) - 4) n = sizeof(out) - 4;
    memcpy(out, s, n);
    memcpy(out + n, "...", 4);
    draw_text(buf, &f_sys, px_h, x, y, out, col, a);
}

// UTF-8 word-wrapping helper (up to 2 lines; clips line 2 gracefully with "..." if needed)
static void draw_text_wrapped_2(uint32_t *buf, float px_h, int x, int y_single,
                                int y_line1, int y_line2, int max_w,
                                const char *s, uint32_t col, int a) {
    if (!f_sys.ok || !s || !*s) return;
    if (measure_text(&f_sys, px_h, s) <= max_w) {
        draw_text(buf, &f_sys, px_h, x, y_single, s, col, a);
        return;
    }
    const float min_px = px_h > 30.0f ? 32.0f : 23.0f;
    const char *rest;
    // Refit only on line changes. At most five smaller sizes are tried.
retry_wrap:
    ;
    float scale = stbtt_ScaleForPixelHeight(&f_sys.info, px_h);
    float cx = 0.0f;
    int prev = 0;
    const char *p = s;
    const char *last_sp = NULL;
    const char *cut = s;
    while (*p) {
        const char *before = p;
        int cp = utf8_next(&p);
        float kern = prev ? stbtt_GetCodepointKernAdvance(&f_sys.info, prev, cp) * scale : 0.0f;
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f_sys.info, cp, &adv, &lsb);
        float nx = cx + kern + adv * scale;
        if (nx > (float)max_w) {
            cut = (last_sp && last_sp > s) ? last_sp : before;
            break;
        }
        if (cp == ' ') last_sp = before;
        cx = nx;
        cut = p;
        prev = cp;
    }
    rest = cut;
    while (*rest == ' ') rest++;
    if (px_h > min_px && measure_text(&f_sys, px_h, rest) > max_w) {
        px_h -= 2.0f;
        goto retry_wrap;
    }
    size_t n1 = (size_t)(cut - s);
    char l1[264];
    if (n1 >= sizeof(l1)) n1 = sizeof(l1) - 1;
    memcpy(l1, s, n1);
    l1[n1] = '\0';
    while (n1 > 0 && l1[n1 - 1] == ' ') l1[--n1] = '\0';
    draw_text(buf, &f_sys, px_h, x, y_line1, l1, col, a);

    if (*rest) {
        draw_text_clipped(buf, px_h, x, y_line2, max_w, rest, col, a);
    }
}

static uint32_t usb_current_pos_ms(uint64_t now) {
    int playing = (strcmp(g_pc.state, "playing") == 0);
    uint32_t pos_ms = g_pc.position_ms;
    if (g_seek_dragging) {
        pos_ms = g_seek_drag_ms;
    } else if (playing && g_pc.at_ms > 0 && now > g_pc.at_ms) {
        uint32_t rate = (g_pc.rate_milli >= 250 && g_pc.rate_milli <= 4000) ? g_pc.rate_milli : 1000u;
        uint64_t adv = (uint64_t)pos_ms + ((now - g_pc.at_ms) * (uint64_t)rate) / 1000ULL;
        pos_ms = (g_pc.duration_ms > 0 && adv > g_pc.duration_ms) ? g_pc.duration_ms : (uint32_t)adv;
    }
    return pos_ms;
}

static void usb_draw_lyrics_region(uint64_t now) {
    if (!g_usb_minimal) return;
    uint32_t hairline = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.14f)
                                     : lerp_rgb(cur_bg, 0xFFFFFFu, 0.12f);
    uint32_t col_cur  = cur_is_light ? 0x14181Cu : 0xF2F6FAu;
    uint32_t col_next = cur_is_light ? 0x444B52u : 0xB9C2CAu;

    usb_fill_bg_rect(canvas, 586, 50, SCR_W - 586, SCR_H - 50);
    fill_rect(canvas, 586, 58, 1, 168, hairline, 255);

    int playing = (strcmp(g_pc.state, "playing") == 0);
    int active  = (playing || strcmp(g_pc.state, "paused") == 0);
    if (!active) {
        fb_damage_rect(586, 50, SCR_W - 586, SCR_H - 50);
        return;
    }

    const int lx = 602;
    const int lw = 398;
    if (g_lrc_count <= 0) {
        draw_text_clipped(canvas, 28.0f, lx, 124, lw, "No synced lyrics", col_next, 240);
        fb_damage_rect(586, 50, SCR_W - 586, SCR_H - 50);
        return;
    }

    uint32_t pos_ms = usb_current_pos_ms(now);
    int idx = k15_lrc_find_idx_offset(g_lrc, g_lrc_count, pos_ms, g_lcfg.lyrics_offset);

    // Keep the active line prominent, reducing size only if the second line would clip.
    if (idx >= 0 && g_lrc[idx].text[0] != '\0') {
        draw_text_wrapped_2(canvas, 42.0f, lx, 80, 56, 100, lw, g_lrc[idx].text, col_cur, 255);
    } else {
        for (int k = 0; k < 3; ++k)
            fill_circle(canvas, lx + 6 + k * 16, 101, 4, col_next, 235);
    }

    // Upcoming next non-empty line preview softly below
    int next_i = (idx < 0) ? 0 : (idx + 1);
    while (next_i < g_lrc_count && g_lrc[next_i].text[0] == '\0') next_i++;
    if (next_i < g_lrc_count) {
        draw_text_wrapped_2(canvas, 27.0f, lx, 169, 155, 185, lw, g_lrc[next_i].text, col_next, 240);
    }

    fb_damage_rect(586, 50, SCR_W - 586, SCR_H - 50);
}

// Pixel-faithful stock-FiiO USB Now Playing region renderers (measured from stock screen.png)
static int usb_art_fading(uint64_t now) {
    return (g_usb_art_ok && g_usb_art_prev_ok && g_art_fade_start_ms > 0 &&
            now >= g_art_fade_start_ms && (now - g_art_fade_start_ms) < ART_FADE_MS);
}

static void usb_draw_art_region(uint64_t now) {
    uint32_t col_dim = cur_is_light ? 0x788088u : 0x98A0A8u;
    if (g_usb_art_ok) {
        if (usb_art_fading(now)) {
            int alpha = (int)(((now - g_art_fade_start_ms) * 255ULL) / ART_FADE_MS);
            if (alpha < 0) alpha = 0; else if (alpha > 255) alpha = 255;
            for (int y = 0; y < USB_ART_SZ; y++) {
                uint32_t *dst = canvas + y * SCR_W;
                const uint32_t *p0 = g_usb_art_prev + y * USB_ART_SZ;
                const uint32_t *p1 = g_usb_art + y * USB_ART_SZ;
                for (int x = 0; x < USB_ART_SZ; x++)
                    dst[x] = blend_px(p0[x], p1[x], alpha);
            }
        } else {
            g_usb_art_prev_ok = 0;
            g_art_fade_start_ms = 0;
            for (int y = 0; y < USB_ART_SZ; y++)
                memcpy(canvas + y * SCR_W, g_usb_art + y * USB_ART_SZ, USB_ART_SZ * 4);
        }
    } else {
        uint32_t ph_bg = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.08f)
                                      : lerp_rgb(cur_bg, 0xFFFFFFu, 0.06f);
        fill_rect(canvas, 0, 0, USB_ART_SZ, USB_ART_SZ, ph_bg, 255);
        draw_circle_ring_aa(canvas, 120.0f, 108.0f, 34.0f, 2.5f, col_dim, 160);
        draw_circle_ring_aa(canvas, 120.0f, 108.0f, 10.0f, 2.0f, col_dim, 160);
        draw_centered_text(canvas, 22.0f, 0, 158, USB_ART_SZ, 30, "USB DAC", col_dim, 220);
    }
    fb_damage_rect(0, 0, USB_ART_SZ, USB_ART_SZ);
}

static void usb_draw_title_region(uint64_t now) {
    uint32_t col_txt = cur_is_light ? 0x1A1E22u : 0xC4CBD1u;
    int playing = (strcmp(g_pc.state, "playing") == 0);
    int active  = (playing || strcmp(g_pc.state, "paused") == 0);
    const char *title = (active && g_pc.title[0]) ? g_pc.title : "USB DAC";
    int vw = usb_marq_view_w();
    usb_fill_bg_rect(canvas, 270, 58, vw, MARQ_H + 2);
    marq_prepare_title(title, now);
    int m_off = marq_calc_offset(now, playing, NULL);
    draw_marq_title(canvas, 270, 60, col_txt, m_off);
    fb_damage_rect(270, 58, vw, MARQ_H + 2);
}

static void usb_draw_progress_region(uint64_t now) {
    const fiio_palette_t *pal = &k_themes[cur_theme_idx];
    uint32_t col_txt  = cur_is_light ? 0x1A1E22u : 0xC4CBD1u;
    uint32_t col_sub  = cur_is_light ? 0x41464Au : 0xC4CBD1u;
    uint32_t rail_col = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.54f)
                                     : 0xC4CBD1u;
    uint32_t acc      = pal->accent;

    int playing = (strcmp(g_pc.state, "playing") == 0);
    int active  = (playing || strcmp(g_pc.state, "paused") == 0);

    // Measured stock FiiO geometry: rail x=271, w=285 in both views, h=4 at y=206
    const int bx = 271, by = 206, bw = usb_rail_w();
    usb_fill_bg_rect(canvas, 264, 194, bw + 20, 44);

    uint32_t pos_ms = usb_current_pos_ms(now);
    fill_rect(canvas, bx, by, bw, 4, rail_col, active && g_pc.can_seek ? 225 : 115);
    if (active && g_pc.duration_ms > 0) {
        float frac = (float)pos_ms / (float)g_pc.duration_ms;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        int fw = (int)(frac * (float)bw + 0.5f);
        if (g_seek_dragging && fw > 0) fill_rect(canvas, bx, by, fw, 4, acc, 255);

        int tw = g_seek_dragging ? 10 : 8;
        int th = g_seek_dragging ? 18 : 12;
        int tx = bx + fw - (tw / 2);
        if (tx < bx) tx = bx;
        if (tx > bx + bw - tw) tx = bx + bw - tw;
        fill_rect(canvas, tx, by + 2 - (th / 2), tw, th, g_seek_dragging ? acc : col_txt, 255);

        char t_cur[16], t_dur[16];
        unsigned cs = pos_ms / 1000, ds = g_pc.duration_ms / 1000;
        snprintf(t_cur, sizeof(t_cur), "%u:%02u", cs / 60, cs % 60);
        snprintf(t_dur, sizeof(t_dur), "%u:%02u", ds / 60, ds % 60);
        draw_text(canvas, &f_sys, 22.0f, bx, 214, t_cur, g_seek_dragging ? acc : col_sub, 245);
        int dw = measure_text(&f_sys, 22.0f, t_dur);
        draw_text(canvas, &f_sys, 22.0f, bx + bw - dw, 214, t_dur, col_sub, 240);
    }
    fb_damage_rect(264, 194, bw + 20, 44);
}

static void usb_draw_buttons_region(void) {
    if (g_usb_minimal) return;
    const fiio_palette_t *pal = &k_themes[cur_theme_idx];
    uint32_t icon_col = cur_is_light ? 0x24282Cu : 0xC4CBD1u;
    uint32_t acc      = pal->accent;
    int playing       = (strcmp(g_pc.state, "playing") == 0);
    uint32_t c1_u32   = rgb_u32(g_ui_c1[0], g_ui_c1[1], g_ui_c1[2]);
    uint32_t c2_u32   = rgb_u32(g_ui_c2[0], g_ui_c2[1], g_ui_c2[2]);

    usb_fill_bg_rect(canvas, 636, 54, 340, 176);

    // Top row aligned to stock screen.png (y=98): Lights sun | 5-bar FFT | Close X
    int dy1 = (g_usb_pressed_btn == 1) ? 1 : 0;
    int dy2 = (g_usb_pressed_btn == 2) ? 1 : 0;
    int dy3 = (g_usb_pressed_btn == 3) ? 1 : 0;
    draw_fiio_lights_icon(canvas, 696, 98 + dy1, (g_usb_pressed_btn == 1) ? 0xFFFFFFu : acc, c1_u32, c2_u32);
    draw_fiio_fft_icon(canvas, 804, 98 + dy2, (g_usb_pressed_btn == 2) ? acc : icon_col);
    draw_fiio_close_icon(canvas, 912, 98 + dy3, (g_usb_pressed_btn == 3) ? acc : icon_col);

    // Bottom transport row (y=184): Hollow Prev | Solid Play/Pause | Hollow Next
    int dy4 = (g_usb_pressed_btn == 4) ? 1 : 0;
    int dy5 = (g_usb_pressed_btn == 5) ? 1 : 0;
    int dy6 = (g_usb_pressed_btn == 6) ? 1 : 0;
    draw_fiio_prev(canvas, 696, 184 + dy4, (g_usb_pressed_btn == 4) ? acc : icon_col);
    draw_fiio_play_pause(canvas, 804, 184 + dy5, playing, (g_usb_pressed_btn == 5) ? acc : icon_col);
    draw_fiio_next(canvas, 912, 184 + dy6, (g_usb_pressed_btn == 6) ? acc : icon_col);

    fb_damage_rect(636, 54, 340, 176);
}

static int usb_hit_button(int x, int y) {
    if (g_usb_minimal) return 0;
    if (in_box(x, y, 636, 48, 114, 92)) return 1; // Lights
    if (in_box(x, y, 750, 48, 108, 92)) return 2; // FFT
    if (in_box(x, y, 858, 48, 114, 92)) return 3; // Close
    if (in_box(x, y, 636, 140, 114, 96)) return 4; // Prev
    if (in_box(x, y, 750, 140, 108, 96)) return 5; // Play/Pause
    if (in_box(x, y, 858, 140, 114, 96)) return 6; // Next
    return 0;
}

static void render_usb_now_playing(uint64_t now) {
    if (g_lcfg.ambient_bg && g_usb_art_ok &&
        (!g_amb_ok || g_amb_bg_base != cur_bg || g_amb_strength != g_lcfg.ambient_bg))
        rebuild_ambient_grid();
    usb_fill_bg_rect(canvas, 0, 0, SCR_W, SCR_H);
    copy_live_fiio_topbar_shifted(canvas);

    uint32_t col_sub = cur_is_light ? 0x4E545Cu : 0xC4CBD1u;
    uint32_t col_dim = cur_is_light ? 0x454A50u : 0xC4CBD1u;

    int playing   = (strcmp(g_pc.state, "playing") == 0);
    int active    = (playing || strcmp(g_pc.state, "paused") == 0);
    int connected = (strcmp(g_pc.state, "none") != 0);
    int text_w    = usb_marq_view_w();

    usb_draw_art_region(now);
    usb_draw_title_region(now);

    const char *artist = (active && g_pc.artist[0]) ? g_pc.artist
                       : (active ? "" : (connected ? "Waiting for PC playback" : "PC companion offline"));
    draw_text_clipped(canvas, 33.0f, 271, 122, text_w, artist, col_sub, 250);

    if (active) {
        const char *row3 = NULL;
        if (g_usb_sub_mode == 1) row3 = g_pc.source[0] ? g_pc.source : "Windows PC";
        else if (g_usb_sub_mode == 2) row3 = g_pc.format[0] ? g_pc.format : "Format unavailable";
        else if (g_pc.album[0]) row3 = g_pc.album;
        else if (g_pc.source[0]) row3 = g_pc.source;
        else if (g_pc.format[0]) row3 = g_pc.format;

        if (row3 && *row3) {
            char subbuf[288];
            if (g_pc.rate_milli != 1000 && g_pc.rate_milli >= 250) {
                snprintf(subbuf, sizeof(subbuf), "%s  ·  %.3gx", row3, (double)g_pc.rate_milli / 1000.0);
                draw_text_clipped(canvas, 31.0f, 271, 162, text_w, subbuf, col_dim, 240);
            } else {
                draw_text_clipped(canvas, 31.0f, 271, 162, text_w, row3, col_dim, 240);
            }
        } else {
            draw_text_clipped(canvas, 31.0f, 271, 162, text_w, "Windows PC", col_dim, 235);
        }
    } else {
        uint32_t dot_col = connected ? 0x38D86Cu : 0x767E86u;
        fill_circle(canvas, 277, 175, 4, dot_col, 235);
        draw_text_clipped(canvas, 20.0f, 289, 164, text_w - 18,
                          connected ? "Windows PC  ·  Connected" : "Windows PC  ·  Not connected",
                          col_dim, 235);
    }

    usb_draw_progress_region(now);
    if (g_usb_minimal) usb_draw_lyrics_region(now);
    else usb_draw_buttons_region();
    fb_damage_full();
    g_usb_canvas_ready = 1;
}

static void close_spec(int animate);

static uint64_t fnv_bytes(uint64_t h, const void *data, size_t len) {
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0; i < len; i++) {
        h ^= p[i];
        h *= 1099511628211ULL;
    }
    return h;
}

static uint64_t fnv_str(uint64_t h, const char *s) {
    return fnv_bytes(h, s, strlen(s) + 1);
}

static uint64_t hash_lights_ui(int vol_active) {
    uint64_t h = 14695981039346656037ULL;
    h = fnv_bytes(h, &g_lcfg, sizeof(g_lcfg));
    h = fnv_bytes(h, g_ui_c1, sizeof(g_ui_c1));
    h = fnv_bytes(h, g_ui_c2, sizeof(g_ui_c2));
    h = fnv_bytes(h, &lights_scanning, sizeof(lights_scanning));
    h = fnv_bytes(h, &lights_govee_page, sizeof(lights_govee_page));
    h = fnv_bytes(h, &vol_active, sizeof(vol_active));
    if (vol_active) h = fnv_bytes(h, &g_vol_val, sizeof(g_vol_val));
    return h;
}

static void handle_usb_tap(int x, int y) {
    // Tap 240x240 album artwork -> toggle Simplified Lyrics
    if (in_box(x, y, 0, 0, USB_ART_SZ, USB_ART_SZ)) {
        g_usb_minimal ^= 1;
        g_marq_accum_ms = 0;
        g_marq_was_playing = 0;
        g_usb_pressed_btn = 0;
        g_ui_dirty = 1;
        return;
    }
    if (k15_usb_row_hit(x, y, usb_marq_view_w())) {
        g_usb_sub_mode = (g_usb_sub_mode + 1) % 3;
        g_ui_dirty = 1;
        return;
    }
    // Both taps and drags on the rail are committed by the touch release path.
    // In Simplified Lyrics view, tapping the right lyrics pane reveals full controls
    if (g_usb_minimal) {
        if (x >= 590 && y >= TOPBAR_H) {
            g_usb_minimal = 0;
            g_marq_accum_ms = 0;
            g_marq_was_playing = 0;
            g_ui_dirty = 1;
        }
        return;
    }
    int btn = usb_hit_button(x, y);
    if (btn == 1) {
        lights_return_usb = 1;
        enter_lights_ui();
        g_ui_dirty = 1;
        return;
    }
    // Top-center icon (x=804, y=98): 50 fps Stereo FFT (via PC WASAPI loopback)
    if (btn == 2) {
        usb_mode = 0;
        lights_mode = 0;
        g_usb_canvas_ready = 0;
        g_fft_need_reset = 1;
        set_spec_flag(1);
        g_ui_dirty = 1;
        return;
    }
    // Top-right icon (x=912, y=98): Close back to stock USB DAC screen
    if (btn == 3) {
        g_auto.dismissed = 1;
        open_swipe_dir = +1;
        close_spec(1);
        return;
    }
    // Bottom transport row (y=140..236): Prev | Play/Pause | Next
    if (btn == 4) {
        send_pc_ctl("b");
        return;
    }
    if (btn == 5) {
        send_pc_ctl("p");
        return;
    }
    if (btn == 6) {
        send_pc_ctl("n");
        return;
    }
}

enum {
    SPEC_MUT_KNOB_TOGGLE = 1,
    SPEC_MUT_KNOB_MODE,
    SPEC_MUT_GOVEE_TOGGLE,
    SPEC_MUT_GOVEE_DEV_TOGGLE,
    SPEC_MUT_GOVEE_DEV_ROLE,
    SPEC_MUT_FFT_CURVE
};

typedef struct {
    int op;
    int val;
    char dev_id[32];
    char dev_ip[24];
} spec_cfg_op_t;

static int spec_cfg_mut(lights_cfg_t *fresh, void *ud) {
    const spec_cfg_op_t *op = (const spec_cfg_op_t *)ud;
    if (op->op == SPEC_MUT_KNOB_TOGGLE) {
        fresh->knob_enable ^= 1;
    } else if (op->op == SPEC_MUT_KNOB_MODE) {
        fresh->knob_mode = op->val;
        fresh->knob_enable = 1;
    } else if (op->op == SPEC_MUT_GOVEE_TOGGLE) {
        if (fresh->govee_ui) fresh->govee_enable ^= 1;
        else fresh->govee_enable = 0;
    } else if (op->op == SPEC_MUT_GOVEE_DEV_TOGGLE) {
        if (!fresh->govee_ui) return 0;
        int idx = govee_find_match_idx(fresh, op->dev_id, op->dev_ip);
        if (idx >= 0) {
            fresh->govee[idx].enabled ^= 1;
            if (fresh->govee[idx].enabled) fresh->govee_enable = 1;
        }
    } else if (op->op == SPEC_MUT_GOVEE_DEV_ROLE) {
        if (!fresh->govee_ui) return 0;
        int idx = govee_find_match_idx(fresh, op->dev_id, op->dev_ip);
        if (idx >= 0) fresh->govee[idx].role = (fresh->govee[idx].role + 1) % 4;
    } else if (op->op == SPEC_MUT_FFT_CURVE) {
        fresh->fft_curve = op->val ? 1 : 0;
    }
    return 0;
}

static void spec_apply_cfg_op(const spec_cfg_op_t *op) {
    int changed = 0;
    if (lights_cfg_transact(&g_lcfg, spec_cfg_mut, (void *)op, &changed) == 0 && changed) {
        stat(LIGHTS_CFG_PATH, &g_cfg_stat);
    }
    curve_mode = g_lcfg.fft_curve ? 1 : 0;
}

static void handle_lights_tap(int x, int y) {
    // Header left "< FFT / Lights" or "< USB / Lights" -> back
    if (in_box(x, y, 16, 42, 240, 48)) {
        lights_mode = 0;
        usb_mode = lights_return_usb;
        if (!usb_mode) g_fft_need_reset = 1;
        set_spec_flag(usb_mode ? 0 : 1);
        g_ui_dirty = 1;
        return;
    }
    // Header right "Scan" (non-blocking background discovery!)
    if (g_lcfg.govee_ui && in_box(x, y, 860, 42, 144, 48)) {
        if (!lights_scanning) {
            start_govee_bg_job(1, 1600);
            g_ui_dirty = 1;
        }
        return;
    }
    // Knob LEDs toggle switch & 3-segment mode bar (centered layout when Govee is hidden)
    int knob_row_x = g_lcfg.govee_ui ? 24 : 236;
    int knob_row_w = g_lcfg.govee_ui ? 468 : 552;
    if (in_box(x, y, knob_row_x, 94, knob_row_w, 52)) {
        spec_cfg_op_t op = { .op = SPEC_MUT_KNOB_TOGGLE };
        spec_apply_cfg_op(&op);
        render_lights_ui();
        fb_present(canvas);
        return;
    }
    int seg_x0 = g_lcfg.govee_ui ? 28 : 240;
    int seg_w  = g_lcfg.govee_ui ? 150 : 180;
    for (int m = 0; m < 3; m++) {
        if (in_box(x, y, seg_x0 + m * seg_w, 152, seg_w, 74)) {
            spec_cfg_op_t op = { .op = SPEC_MUT_KNOB_MODE, .val = m };
            spec_apply_cfg_op(&op);
            render_lights_ui();
            fb_present(canvas);
            return;
        }
    }
    if (!g_lcfg.govee_ui) return;
    // Right row 1: 2-page pill (when >4 lights) or Govee master toggle switch
    if (g_lcfg.govee_count > 4 && in_box(x, y, 836, 96, 80, 48)) {
        lights_govee_page ^= 1;
        g_ui_dirty = 1;
        return;
    }
    if (in_box(x, y, 528, 94, 474, 52)) {
        spec_cfg_op_t op = { .op = SPEC_MUT_GOVEE_TOGGLE };
        spec_apply_cfg_op(&op);
        render_lights_ui();
        fb_present(canvas);
        return;
    }
    // Right row 2: Individual Govee light cards (bottom-right role pill cycles Auto/Prim/Acc/Mix)
    if (g_lcfg.govee_count > 0 && g_lcfg.govee_count <= 2) {
        int n = g_lcfg.govee_count;
        int gw = (n == 1) ? 456 : 222;
        for (int i = 0; i < n; i++) {
            int gx = 536 + i * 234;
            if (in_box(x, y, gx + gw - 88, 190, 88, 36)) {
                spec_cfg_op_t op = { .op = SPEC_MUT_GOVEE_DEV_ROLE };
                strncpy(op.dev_id, g_lcfg.govee[i].id, sizeof(op.dev_id) - 1);
                strncpy(op.dev_ip, g_lcfg.govee[i].ip, sizeof(op.dev_ip) - 1);
                spec_apply_cfg_op(&op);
                render_lights_ui();
                fb_present(canvas);
                return;
            }
            if (in_box(x, y, gx, 150, gw, 76)) {
                spec_cfg_op_t op = { .op = SPEC_MUT_GOVEE_DEV_TOGGLE };
                strncpy(op.dev_id, g_lcfg.govee[i].id, sizeof(op.dev_id) - 1);
                strncpy(op.dev_ip, g_lcfg.govee[i].ip, sizeof(op.dev_ip) - 1);
                spec_apply_cfg_op(&op);
                render_lights_ui();
                fb_present(canvas);
                return;
            }
        }
    } else if (g_lcfg.govee_count > 2) {
        int start_i = lights_govee_page * 4;
        if (start_i >= g_lcfg.govee_count) start_i = 0;
        int rem = g_lcfg.govee_count - start_i;
        int show = rem > 4 ? 4 : rem;
        for (int k = 0; k < show; k++) {
            int i = start_i + k;
            int gx = 536 + (k % 2) * 234;
            int gy = 152 + (k / 2) * 38;
            if (in_box(x, y, gx + 156, gy, 66, 36)) {
                spec_cfg_op_t op = { .op = SPEC_MUT_GOVEE_DEV_ROLE };
                strncpy(op.dev_id, g_lcfg.govee[i].id, sizeof(op.dev_id) - 1);
                strncpy(op.dev_ip, g_lcfg.govee[i].ip, sizeof(op.dev_ip) - 1);
                spec_apply_cfg_op(&op);
                g_ui_dirty = 1;
                return;
            }
            if (in_box(x, y, gx, gy, 156, 36)) {
                spec_cfg_op_t op = { .op = SPEC_MUT_GOVEE_DEV_TOGGLE };
                strncpy(op.dev_id, g_lcfg.govee[i].id, sizeof(op.dev_id) - 1);
                strncpy(op.dev_ip, g_lcfg.govee[i].ip, sizeof(op.dev_ip) - 1);
                spec_apply_cfg_op(&op);
                render_lights_ui();
                fb_present(canvas);
                return;
            }
        }
    }
}

// Zero-extra-RAM slide transition writing directly into the offscreen /dev/fb0 backbuffer
static void animate_slide(int opening, int swipe_dir) {
    if (!fb_mem) return;
    const int steps = 6;
    const int body_h = SCR_H - TOPBAR_H;
    for (int s = 1; s <= steps; s++) {
        float t = (float)s / (float)steps;
        float ease = 1.0f - (1.0f - t) * (1.0f - t);
        int shift = opening ? (int)((1.0f - ease) * body_h) : (int)(ease * body_h);
        int next = (fb_nbuf > 1) ? (fb_cur ^ 1) : 0;
        uint32_t *out = fb_mem + (size_t)(1 + next) * NPIX;
        for (int sy = 0; sy < SCR_H; sy++) {
            const uint32_t *row;
            if (sy < TOPBAR_H) {
                row = canvas + (size_t)sy * SCR_W;
            } else {
                int by = sy - TOPBAR_H;
                if (swipe_dir < 0) {
                    row = (by >= shift) ? (canvas + (size_t)(TOPBAR_H + by - shift) * SCR_W)
                                        : (page0_snap + (size_t)sy * SCR_W);
                } else {
                    int cut = body_h - shift;
                    row = (by < cut) ? (canvas + (size_t)(TOPBAR_H + by + shift) * SCR_W)
                                     : (page0_snap + (size_t)sy * SCR_W);
                }
            }
            int dy = (SCR_H - 1) - sy;
            for (int sx = 0; sx < SCR_W; sx++)
                out[(size_t)sx * PANEL_W + dy] = row[sx];
        }
        if (fb_pan(1 + next) == 0) fb_cur = next;
        usleep(11000);
    }
}

typedef struct { FILE *fp; ino_t ino; off_t pos; } log_tail_t;

static void tail_open_path(log_tail_t *t, const char *path, int seek_end) {
    if (t->fp) { fclose(t->fp); t->fp = NULL; }
    struct stat sb;
    if (stat(path, &sb) != 0) return;
    t->fp = fopen(path, "r");
    if (!t->fp) return;
    t->ino = sb.st_ino;
    if (seek_end) { fseeko(t->fp, 0, SEEK_END); t->pos = ftello(t->fp); }
    else t->pos = 0;
}

static void tail_open(log_tail_t *t, int seek_end) {
    tail_open_path(t, UI_LOG_PATH, seek_end);
}

static void tail_poll_player_vol(log_tail_t *t, uint64_t now) {
    struct stat sb;
    if (stat(PLAYER_LOG_PATH, &sb) != 0) return;
    if (!t->fp || sb.st_ino != t->ino || sb.st_size < t->pos)
        tail_open_path(t, PLAYER_LOG_PATH, t->fp == NULL);
    if (!t->fp) return;
    clearerr(t->fp);
    char line[512];
    while (fgets(line, sizeof(line), t->fp)) {
        t->pos = ftello(t->fp);
        const char *p = strstr(line, "get mcu report volume:");
        if (p) {
            int v = atoi(p + 22);
            if (v >= 0 && v <= 120) {
                g_vol_val = v;
                g_vol_event_ms = now;
                g_vol_until_ms = now + ((g_lcfg.vol_style == 0) ? 3500ULL : 1800ULL);
                g_vol_dirty = 1;
            }
            continue;
        }
        const char *s = strstr(line, "spi send [SET_DEVICE_VOL]:");
        if (s) {
            unsigned b0, b1, b2, b3, b4, b5;
            if (sscanf(s + 26, " %x %x %x %x %x %x", &b0, &b1, &b2, &b3, &b4, &b5) == 6) {
                if (b5 <= 120) {
                    g_vol_val = (int)b5;
                    g_vol_event_ms = now;
                    g_vol_until_ms = now + ((g_lcfg.vol_style == 0) ? 3500ULL : 1800ULL);
                    g_vol_dirty = 1;
                }
            }
            continue;
        }
        const char *im = strstr(line, "input_mode_switch: ");
        if (im) {
            const char *mname = im + 19;
            if (strncmp(mname, "INPUT_MODE_USB", 14) == 0) cur_input_mode = 1;
            else if (strncmp(mname, "INPUT_MODE_MEDIA", 16) == 0) cur_input_mode = 7;
            else if (strncmp(mname, "INPUT_MODE_LOCAL_PLAY", 21) == 0) cur_input_mode = 8;
            else {
                int m = query_fiio_input_mode(1);
                if (m >= 0) cur_input_mode = m;
            }
        }
    }
}

static void tail_poll_vu(log_tail_t *t, int *vu_on, uint64_t *vu_since_ms) {
    struct stat sb;
    if (stat(UI_LOG_PATH, &sb) != 0) return;
    if (!t->fp || sb.st_ino != t->ino || sb.st_size < t->pos) tail_open(t, t->fp == NULL);
    if (!t->fp) return;
    clearerr(t->fp);
    char line[512];
    while (fgets(line, sizeof(line), t->fp)) {
        t->pos = ftello(t->fp);
        if (strstr(line, "[UI SEND]: 0644000C0001")) { *vu_on = 1; *vu_since_ms = mono_ms(); }
        else if (strstr(line, "[UI SEND]: 0644000C0000")) { *vu_on = 0; *vu_since_ms = 0; }
        else if (strstr(line, "[UI SEND]: 0657000C0001")) { cur_input_mode = 1; }
        else if (strstr(line, "[UI SEND]: 0657000C0007")) { cur_input_mode = 7; }
        else if (strstr(line, "[UI SEND]: 0657000C0008")) { cur_input_mode = 8; }
        else if (strstr(line, "[UI SEND]: 0657000C000")) {
            const char *p = strstr(line, "[UI SEND]: 0657000C");
            if (p && strlen(p) >= 23) cur_input_mode = (int)strtol(p + 19, NULL, 16);
        }
    }
}

static void seed_vu_state(int *vu_on, uint64_t *vu_since_ms) {
    FILE *f = fopen(UI_LOG_PATH, "r");
    if (!f) return;
    fseeko(f, 0, SEEK_END);
    off_t sz = ftello(f);
    if (sz > 32768) fseeko(f, sz - 32768, SEEK_SET);
    else fseeko(f, 0, SEEK_SET);
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "[UI SEND]: 0644000C0001")) { *vu_on = 1; *vu_since_ms = 1; }
        else if (strstr(line, "[UI SEND]: 0644000C0000")) { *vu_on = 0; *vu_since_ms = 0; }
    }
    fclose(f);
}

static void close_spec(int animate) {
    if (!spec_visible) return;
    cancel_govee_bg_scan();
    if (animate) {
        snapshot_page0();
        animate_slide(0, open_swipe_dir);
    }
    set_touch_grab(0);
    fb_pan(0);
    set_spec_flag(0);
    spec_visible = 0;
    lights_mode = 0;
    usb_mode = 0;
    g_seek_dragging = 0;
    g_usb_pressed_btn = 0;
    g_usb_canvas_ready = 0;
    g_topbar_cache_ok = 0;
    g_vol_panned_page0 = 0;
    g_vol_tb_ok_cnt = 0;
    g_vol_pan_retry = 0;
    g_vol_until_ms = 0;
    g_fft_need_reset = 1;
}

static void sample_bands(const float *src, float *dst) {
    for (int i = 0; i < VIS_BANDS; i++) {
        int k0 = i * 2, k1 = k0 + 1;
        dst[i] = (src[k0] > src[k1]) ? src[k0] : src[k1];
    }
}

int main(int argc, char **argv) {
    if (argc > 1 && (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-V") == 0)) {
        printf("k15-spec %s\n", K15_PLUS_VERSION);
        return 0;
    }
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGCHLD, SIG_IGN); // auto-reap short-lived background Govee scan workers

    set_spec_flag(0);
    if (fb_init() != 0) return 1;
    if (!load_font_mmap(&f_sys, FIIO_FONT))
        load_font_mmap(&f_sys, FALLBACK_FONT);
    lights_load_cfg(&g_lcfg);
    curve_mode = g_lcfg.fft_curve ? 1 : 0;
    build_bg_cache(read_fiio_theme(), 0x252627u);

    key_fd   = open(KEY_DEV,   O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    touch_fd = open(TOUCH_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

    int vu_on = 0;
    uint64_t vu_since_ms = 0;
    seed_vu_state(&vu_on, &vu_since_ms);
    int m_init = query_fiio_input_mode(1);
    if (m_init >= 0) cur_input_mode = m_init;

    log_tail_t tail = {0};
    tail_open(&tail, 1);
    log_tail_t ptail = {0};
    tail_open_path(&ptail, PLAYER_LOG_PATH, 1);

    const k15_fft_shm_t *shm_spot = k15_fft_open_reader(FFT_SHM_SPOT_PATH);
    const k15_fft_shm_t *shm_usb  = k15_fft_open_reader(FFT_SHM_USB_PATH);
    float disp_l[VIS_BANDS], peak_l[VIS_BANDS], disp_r[VIS_BANDS], peak_r[VIS_BANDS];
    for (int i = 0; i < VIS_BANDS; i++)
        disp_l[i] = peak_l[i] = disp_r[i] = peak_r[i] = DB_MIN;

    int raw_x = -1, raw_y = -1;
    int got_abs = 0, down = 0, stroke_started = 0;
    int start_x = 0, start_y = 0, cur_x = 0, cur_y = 0;
    int min_y = 0, max_y = 0;
    uint64_t last_tap_ms = 0;
    int last_tap_x = 0, last_tap_y = 0;

    uint64_t last_draw_ms = 0;
    uint64_t next_fft_ms = 0;
    uint64_t last_shm_try = 0;
    uint64_t last_mode_poll = mono_ms();
    uint64_t last_lights_hash = 0;
    int prev_vol_active = 0;
    int fft_silent = 0;
    uint64_t last_cfg_poll = 0;
    memset(&g_cfg_stat, 0, sizeof(g_cfg_stat));
    stat(LIGHTS_CFG_PATH, &g_cfg_stat);

    while (!g_quit) {
        struct pollfd pfds[3];
        int n = 0, key_i = -1, touch_i = -1, scan_i = -1;
        if (key_fd >= 0)         { key_i   = n; pfds[n].fd = key_fd;         pfds[n].events = POLLIN; n++; }
        if (touch_fd >= 0)       { touch_i = n; pfds[n].fd = touch_fd;       pfds[n].events = POLLIN; n++; }
        if (g_scan_pipe_fd >= 0) { scan_i  = n; pfds[n].fd = g_scan_pipe_fd; pfds[n].events = POLLIN; n++; }

        uint64_t t_pre = mono_ms();
        int poll_ms = 200; // Closed: touch/key wake poll() with 0 ms latency
        if (spec_visible) {
            if (lights_mode) {
                poll_ms = prev_vol_active ? 30 : 120;
            } else if (usb_mode) {
                int marq_moving = 0;
                if (strcmp(g_pc.state, "playing") == 0 && g_marq_w > usb_marq_view_w())
                    marq_calc_offset(t_pre, 1, &marq_moving);
                int art_fade = usb_art_fading(t_pre);
                int lrc_live = (g_usb_minimal && g_lrc_count > 0 && strcmp(g_pc.state, "playing") == 0);
                poll_ms = (g_seek_dragging || art_fade || prev_vol_active) ? 25
                        : (marq_moving ? 40 : (lrc_live ? 80 : 120));
            } else if (fft_silent && !prev_vol_active) {
                poll_ms = 80;
            } else {
                // Exact monotonic deadline pacing for steady 50.0 fps FFT
                if (next_fft_ms > t_pre) {
                    uint64_t rem = next_fft_ms - t_pre;
                    poll_ms = (rem > 20) ? 20 : (int)rem;
                } else {
                    poll_ms = 1;
                }
            }
            int vol_watch = (g_lcfg.vol_style == 0 &&
                             (g_vol_panned_page0 || g_vol_pan_retry ||
                              (g_vol_val >= 0 && t_pre < g_vol_until_ms)));
            if (vol_watch && poll_ms > 25) poll_ms = 25;
        }
        poll(pfds, (nfds_t)n, poll_ms);
        uint64_t now = mono_ms();
        if (scan_i >= 0 && (pfds[scan_i].revents & (POLLIN | POLLHUP | POLLERR))) {
            poll_govee_bg_job();
        }

        if (now - last_cfg_poll >= 1000) {
            last_cfg_poll = now;
            struct stat sb;
            if (!stat(LIGHTS_CFG_PATH, &sb) &&
                (sb.st_ino != g_cfg_stat.st_ino || sb.st_size != g_cfg_stat.st_size ||
                 sb.st_mtim.tv_sec != g_cfg_stat.st_mtim.tv_sec ||
                 sb.st_mtim.tv_nsec != g_cfg_stat.st_mtim.tv_nsec)) {
                lights_cfg_t cfg;
                if (!lights_load_cfg(&cfg)) {
                    for (int i = 0; i < cfg.govee_count; ++i) {
                        govee_dev_t *g = &cfg.govee[i];
                        int old = govee_find_match_idx(&g_lcfg, g->id, g->ip);
                        if (old >= 0 && !strcmp(g_lcfg.govee[old].ip, g->ip))
                            g->power_on = g_lcfg.govee[old].power_on;
                    }
                    if (!cfg.govee_ui) cancel_govee_bg_scan();
                    if (cfg.auto_usb != g_lcfg.auto_usb) g_auto = (k15_usb_auto_t){0};
                    curve_mode = cfg.fft_curve;
                    g_lcfg = cfg;
                    g_cfg_stat = sb;
                    g_ui_dirty = 1;
                }
            }
        }
        int prev_mode = cur_input_mode;
        tail_poll_vu(&tail, &vu_on, &vu_since_ms);
        tail_poll_player_vol(&ptail, now);
        if (now - last_mode_poll >= 2000) {
            last_mode_poll = now;
            int m = query_fiio_input_mode(0);
            if (m >= 0) cur_input_mode = m;
        }
        // Close entire custom overlay cleanly on ANY input mode change (including Lights entered from FFT)
        if (cur_input_mode != prev_mode) {
            if (stroke_started) g_cancel_release = 1;
            g_auto = (k15_usb_auto_t){0};
            g_topbar_cache_ok = 0;
            last_tap_ms = 0;
            close_spec(0);
        }

        if (key_i >= 0 && (pfds[key_i].revents & POLLIN)) {
            struct input_event ev;
            while (read(key_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_KEY && ev.value == 1 && ev.code == K15_KEY_MENU && spec_visible) {
                    g_vol_panned_page0 = 0;
                    g_vol_tb_ok_cnt = 0;
                    g_vol_pan_retry = 0;
                    g_vol_until_ms = 0;
                    if (cur_input_mode == 1) g_auto.dismissed = 1;
                    close_spec(0);
                }
            }
        }

        if (touch_i >= 0 && (pfds[touch_i].revents & POLLIN)) {
            struct input_event ev;
            while (read(touch_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_ABS) {
                    if (ev.code == ABS_MT_POSITION_X || ev.code == ABS_X) { raw_x = ev.value; got_abs = 1; }
                    else if (ev.code == ABS_MT_POSITION_Y || ev.code == ABS_Y) { raw_y = ev.value; got_abs = 1; }
                    else if (ev.code == ABS_MT_TRACKING_ID) down = (ev.value >= 0);
                } else if (ev.type == EV_KEY && ev.code == BTN_TOUCH) {
                    down = (ev.value != 0);
                } else if (ev.type == EV_SYN && ev.code == SYN_REPORT) {
                    int compact_vol_on = (g_lcfg.vol_style == 1 && g_vol_val >= 0 && now < g_vol_until_ms);
                    if (down && got_abs && raw_x >= 0 && raw_y >= 0) {
                        int sx = raw_y;
                        int sy = (PANEL_W - 1) - raw_x;
                        if (!stroke_started) {
                            stroke_started = 1;
                            if (g_vol_panned_page0 && spec_visible) {
                                // Consume this entire touch stroke strictly to dismiss the stock volume screen
                                g_vol_panned_page0 = 0;
                                g_vol_tb_ok_cnt = 0;
                                g_vol_until_ms = 0;
                                g_seek_dragging = 0;
                                g_usb_pressed_btn = 0;
                                g_cancel_release = 1;
                                if (fb_pan(1 + fb_cur) != 0) g_vol_pan_retry = 1;
                                else g_vol_pan_retry = 0;
                                g_usb_canvas_ready = 0;
                                g_ui_dirty = 1;
                                continue;
                            }
                            start_x = cur_x = sx;
                            start_y = cur_y = min_y = max_y = sy;
                            // Start live track-locked drag-to-seek or immediate button touch-down feedback
                            if (spec_visible && usb_mode && !lights_mode) {
                                int bw = usb_rail_w();
                                if (g_pc.can_seek && g_pc.duration_ms > 0 &&
                                    (strcmp(g_pc.state, "playing") == 0 || strcmp(g_pc.state, "paused") == 0) &&
                                    k15_usb_seek_hit(sx, sy, bw)) {
                                    int px = sx < 271 ? 271 : (sx > 271 + bw ? 271 + bw : sx);
                                    g_seek_dragging = 1;
                                    g_seek_track_hash = pc_track_identity_hash();
                                    g_seek_drag_ms = (uint32_t)(((double)(px - 271) / (double)bw) * (double)g_pc.duration_ms + 0.5);
                                    if (g_seek_drag_ms > g_pc.duration_ms) g_seek_drag_ms = g_pc.duration_ms;
                                    g_ui_dirty = 1;
                                } else {
                                    int btn = usb_hit_button(sx, sy);
                                    if (btn != g_usb_pressed_btn) {
                                        g_usb_pressed_btn = btn;
                                        if (g_usb_canvas_ready && !compact_vol_on) {
                                            usb_draw_buttons_region();
                                            fb_present_damaged(canvas);
                                        }
                                    }
                                }
                            }
                        } else if (!g_cancel_release) {
                            cur_x = sx; cur_y = sy;
                            if (sy < min_y) min_y = sy;
                            if (sy > max_y) max_y = sy;
                            if (g_usb_pressed_btn &&
                                (abs(cur_x - start_x) >= 24 || abs(cur_y - start_y) >= 24 ||
                                 usb_hit_button(cur_x, cur_y) != g_usb_pressed_btn)) {
                                g_usb_pressed_btn = 0;
                                if (g_usb_canvas_ready && !compact_vol_on) {
                                    usb_draw_buttons_region();
                                    fb_present_damaged(canvas);
                                }
                            }
                            if (g_seek_dragging && g_pc.duration_ms > 0) {
                                int bw = usb_rail_w();
                                int px = sx < 271 ? 271 : (sx > 271 + bw ? 271 + bw : sx);
                                uint32_t ms = (uint32_t)(((double)(px - 271) / (double)bw) * (double)g_pc.duration_ms + 0.5);
                                if (ms > g_pc.duration_ms) ms = g_pc.duration_ms;
                                if (ms != g_seek_drag_ms) {
                                    int old_idx = g_usb_minimal
                                        ? k15_lrc_find_idx_offset(g_lrc, g_lrc_count, g_seek_drag_ms, g_lcfg.lyrics_offset) : -1;
                                    g_seek_drag_ms = ms;
                                    if (g_usb_canvas_ready && !compact_vol_on) {
                                        usb_draw_progress_region(now);
                                        if (g_usb_minimal && k15_lrc_find_idx_offset(g_lrc, g_lrc_count, ms, g_lcfg.lyrics_offset) != old_idx)
                                            usb_draw_lyrics_region(now);
                                        fb_present_damaged(canvas);
                                    } else {
                                        g_ui_dirty = 1;
                                    }
                                }
                            }
                        }
                    } else if (!down && stroke_started) {
                        stroke_started = 0;
                        got_abs = 0;
                        int released_btn = g_usb_pressed_btn;
                        if (g_usb_pressed_btn) {
                            g_usb_pressed_btn = 0;
                            if (g_usb_canvas_ready && !compact_vol_on) {
                                usb_draw_buttons_region();
                                fb_present_damaged(canvas);
                            }
                        }
                        if (g_cancel_release) { g_cancel_release = 0; continue; }
                        if (g_seek_dragging) {
                            read_pc_state(now, 1);
                            if (!g_seek_dragging || !g_pc.can_seek) {
                                g_cancel_release = 0;
                                g_ui_dirty = 1;
                                continue;
                            }
                            g_seek_dragging = 0;
                            if (pc_track_identity_hash() == g_seek_track_hash && g_pc.duration_ms > 0) {
                                uint32_t target_ms = g_seek_drag_ms;
                                g_pc.position_ms = target_ms;
                                g_pc.at_ms = now;
                                g_seek_target_ms = target_ms;
                                g_seek_set_ms = now;
                                g_seek_hold_until_ms = now + 1000;
                                char scmd[24];
                                snprintf(scmd, sizeof(scmd), "S%u", target_ms);
                                send_pc_ctl(scmd);
                            }
                            g_ui_dirty = 1;
                            continue;
                        }
                        int dx = cur_x - start_x;
                        int dy = cur_y - start_y;
                        int up_ex = start_y - min_y;
                        int dn_ex = max_y - start_y;
                        int eff_dy = (abs(dy) >= 28) ? dy : (up_ex > dn_ex ? -up_ex : dn_ex);
                        int adx = abs(dx), ady = abs(eff_dy);

                        if (!spec_visible) {
                            if (adx < 24 && ady < 24 && start_y >= TOPBAR_H) {
                                int open_fft = 0, open_usb = 0;
                                if (vu_on && vu_since_ms > 0 && (now - vu_since_ms) >= 200) {
                                    if (cur_input_mode == 1) open_usb = 1;
                                    else open_fft = 1;
                                } else if (cur_input_mode == 1) {
                                    // Double-tap below top bar on stock USB DAC screen -> open USB Now Playing
                                    if (last_tap_ms > 0 && (now - last_tap_ms) <= 480 &&
                                        abs(start_x - last_tap_x) < 70 && abs(start_y - last_tap_y) < 70) {
                                        open_usb = 1;
                                        last_tap_ms = 0;
                                    } else {
                                        last_tap_ms = now;
                                        last_tap_x = start_x;
                                        last_tap_y = start_y;
                                    }
                                }

                                if (open_fft || open_usb) {
                                    open_swipe_dir = -1;
                                    snapshot_page0();
                                    int th = read_fiio_theme();
                                    uint32_t bg = sample_page0_bg();
                                    if (th != cur_theme_idx || bg != cur_bg)
                                        build_bg_cache(th, bg);
                                    set_touch_grab(1);
                                    spec_visible = 1;
                                    lights_mode = 0;
                                    if (open_usb) {
                                        usb_mode = 1;
                                        g_usb_minimal = g_lcfg.simple_default ? 1 : 0;
                                        set_spec_flag(0);
                                        last_pc_read_ms = 0;
                                        read_pc_state(now, 1);
                                        lights_read_colors(g_ui_c1, g_ui_c2);
                                        render_usb_now_playing(now);
                                    } else {
                                        usb_mode = 0;
                                        set_spec_flag(1);
                                        for (int i = 0; i < VIS_BANDS; i++)
                                            disp_l[i] = peak_l[i] = disp_r[i] = peak_r[i] = DB_MIN;
                                        render_spectrum(disp_l, peak_l, disp_r, peak_r);
                                    }
                                    animate_slide(1, open_swipe_dir);
                                    fb_damage_full();
                                    last_draw_ms = mono_ms();
                                    fft_silent = 0;
                                    g_ui_dirty = 1;
                                }
                            }
                        } else {
                            if (adx < 24 && ady < 24) {
                                if (lights_mode) {
                                    handle_lights_tap(start_x, start_y);
                                } else if (usb_mode) {
                                    if (usb_hit_button(start_x, start_y) == released_btn &&
                                        released_btn == usb_hit_button(cur_x, cur_y))
                                        handle_usb_tap(start_x, start_y);
                                } else if (cur_input_mode == 1 && in_box(start_x, start_y, 756, 42, 114, 50)) {
                                    // "< USB" pill on FFT -> return to USB Now Playing & stop PC WASAPI FFT
                                    usb_mode = 1;
                                    set_spec_flag(0);
                                    last_pc_read_ms = 0;
                                    read_pc_state(now, 1);
                                    render_usb_now_playing(now);
                                    draw_volume_hud(now);
                                    fb_present(canvas);
                                    last_draw_ms = now;
                                    g_ui_dirty = 0;
                                } else if (in_box(start_x, start_y, 868, 42, 146, 50)) {
                                    lights_return_usb = 0;
                                    enter_lights_ui();
                                    last_draw_ms = now;
                                    g_ui_dirty = 0;
                                } else {
                                    spec_cfg_op_t op = { .op = SPEC_MUT_FFT_CURVE, .val = curve_mode ^ 1 };
                                    spec_apply_cfg_op(&op);
                                    g_ui_dirty = 1;
                                }
                            } else if (ady >= 36 || adx >= 48) {
                                if (cur_input_mode == 1) g_auto.dismissed = 1;
                                open_swipe_dir = (eff_dy > 0) ? -1 : +1;
                                close_spec(1);
                            }
                        }
                    }
                }
            }
        }

        // Track one playback session across USB, FFT, Lights and the stock screen.
        if (cur_input_mode == 1 && g_lcfg.auto_usb) {
            if (!usb_mode || lights_mode) read_pc_state(now, 0);
            if (k15_auto_open(&g_auto, g_pc.state, g_pc.title[0] != 0, spec_visible,
                              down || stroke_started, now)) {
                open_swipe_dir = -1;
                snapshot_page0();
                int th = read_fiio_theme();
                uint32_t bg = sample_page0_bg();
                if (th != cur_theme_idx || bg != cur_bg) build_bg_cache(th, bg);
                set_touch_grab(1);
                spec_visible = 1;
                lights_mode = 0;
                usb_mode = 1;
                g_usb_minimal = g_lcfg.simple_default ? 1 : 0;
                set_spec_flag(0);
                lights_read_colors(g_ui_c1, g_ui_c2);
                render_usb_now_playing(now);
                animate_slide(1, open_swipe_dir);
                fb_damage_full();
                last_draw_ms = mono_ms();
                g_ui_dirty = 1;
            }
        }

        if (spec_visible) {
            refresh_ui_colors(now);

            if (g_vol_pan_retry) {
                if (fb_pan(1 + fb_cur) == 0) {
                    g_vol_pan_retry = 0;
                    g_usb_canvas_ready = 0;
                    g_ui_dirty = 1;
                }
            }

            // Stock FiiO volume screen handoff (vol_style == 0, default):
            // Let FiiO's real page-0 "Current Volume" screen appear while the knob moves,
            // then snap right back to our custom page once page 0 consistently shows the top bar!
            if (g_lcfg.vol_style == 0) {
                if (g_vol_val >= 0 && now < g_vol_until_ms) {
                    int has_tb = page0_has_topbar();
                    if (!has_tb) {
                        g_vol_tb_ok_cnt = 0;
                        if (!g_vol_panned_page0 && fb_pan(0) == 0) {
                            g_vol_panned_page0 = 1;
                            if (g_seek_dragging) { g_seek_dragging = 0; g_cancel_release = 1; }
                            if (g_usb_pressed_btn) { g_usb_pressed_btn = 0; g_cancel_release = 1; }
                        }
                    } else if (g_vol_panned_page0 && (now - g_vol_event_ms) >= 350) {
                        if (++g_vol_tb_ok_cnt >= 2) {
                            if (fb_pan(1 + fb_cur) == 0) {
                                g_vol_panned_page0 = 0;
                                g_vol_tb_ok_cnt = 0;
                                g_vol_until_ms = 0;
                                g_usb_canvas_ready = 0;
                                g_ui_dirty = 1;
                            }
                        }
                    }
                } else if (g_vol_panned_page0) {
                    if (fb_pan(1 + fb_cur) == 0) {
                        g_vol_panned_page0 = 0;
                        g_vol_tb_ok_cnt = 0;
                        g_usb_canvas_ready = 0;
                        g_ui_dirty = 1;
                    }
                }
                if (g_vol_panned_page0) continue;
            } else if (g_vol_panned_page0) {
                if (fb_pan(1 + fb_cur) == 0) {
                    g_vol_panned_page0 = 0;
                    g_vol_tb_ok_cnt = 0;
                    g_ui_dirty = 1;
                }
            }

            int vol_active = (g_lcfg.vol_style == 1 && g_vol_val >= 0 && now < g_vol_until_ms);
            if (vol_active != prev_vol_active) {
                prev_vol_active = vol_active;
                g_ui_dirty = 1;
            }
            if (lights_mode) {
                uint64_t lh = hash_lights_ui(vol_active);
                if (g_vol_dirty || g_ui_dirty || lh != last_lights_hash ||
                    now - last_draw_ms >= 2000) {
                    g_vol_dirty = 0;
                    g_ui_dirty = 0;
                    last_lights_hash = lh;
                    last_draw_ms = now;
                    render_lights_ui();
                    draw_volume_hud(now);
                    fb_present(canvas);
                }
            } else if (usb_mode) {
                static uint64_t last_static_usb_hash = 0;
                static uint64_t last_topbar_sync_ms = 0;
                static int last_marq_off = -1;
                static uint32_t last_prog_key = 0xFFFFFFFFu;
                static int last_art_fade_step = -1;
                static int last_lrc_idx = -2;

                int seek_expired = (g_seek_hold_until_ms != 0 && now >= g_seek_hold_until_ms);
                if (seek_expired) g_seek_hold_until_ms = 0;
                read_pc_state(now, seek_expired);

                int playing = (strcmp(g_pc.state, "playing") == 0);
                int active  = (playing || strcmp(g_pc.state, "paused") == 0);
                const char *title = (active && g_pc.title[0]) ? g_pc.title : "USB DAC";
                marq_prepare_title(title, now);
                int m_off = marq_calc_offset(now, playing, NULL);

                uint32_t pos_ms = usb_current_pos_ms(now);
                uint32_t prog_key = g_seek_dragging ? (pos_ms / 100u) : (pos_ms / 1000u);
                int lrc_idx = (g_usb_minimal && g_lrc_count > 0)
                            ? k15_lrc_find_idx_offset(g_lrc, g_lrc_count, pos_ms, g_lcfg.lyrics_offset)
                            : -2;

                // Static metadata hash (excludes marquee offset, second tick & lyric line index)
                uint64_t sh = 14695981039346656037ULL;
                sh = fnv_str(sh, g_pc.state);
                sh = fnv_str(sh, g_pc.title);
                sh = fnv_str(sh, g_pc.artist);
                sh = fnv_str(sh, g_pc.album);
                sh = fnv_str(sh, g_pc.source);
                sh = fnv_str(sh, g_pc.format);
                sh = fnv_bytes(sh, &g_pc.rate_milli, sizeof(g_pc.rate_milli));
                sh = fnv_bytes(sh, &g_pc.can_seek, sizeof(g_pc.can_seek));
                sh = fnv_bytes(sh, &g_usb_sub_mode, sizeof(g_usb_sub_mode));
                sh = fnv_bytes(sh, &g_usb_minimal, sizeof(g_usb_minimal));
                sh = fnv_bytes(sh, &g_lcfg.ambient_bg, sizeof(g_lcfg.ambient_bg));
                sh = fnv_bytes(sh, &g_lcfg.lyrics_offset, sizeof(g_lcfg.lyrics_offset));
                sh = fnv_bytes(sh, &g_pc.duration_ms, sizeof(g_pc.duration_ms));
                sh = fnv_bytes(sh, &g_usb_art_ok, sizeof(g_usb_art_ok));
                sh = fnv_bytes(sh, &g_usb_art_ino, sizeof(g_usb_art_ino));
                sh = fnv_bytes(sh, &g_lrc_count, sizeof(g_lrc_count));
                sh = fnv_bytes(sh, &g_lrc_ino, sizeof(g_lrc_ino));
                sh = fnv_bytes(sh, g_ui_c1, sizeof(g_ui_c1));
                sh = fnv_bytes(sh, g_ui_c2, sizeof(g_ui_c2));
                sh = fnv_bytes(sh, &vol_active, sizeof(vol_active));
                if (vol_active) sh = fnv_bytes(sh, &g_vol_val, sizeof(g_vol_val));

                int fade_step = -1;
                if (usb_art_fading(now)) {
                    fade_step = (int)((now - g_art_fade_start_ms) / 24ULL);
                } else if (g_usb_art_prev_ok) {
                    fade_step = 999; // final clean 100% art frame
                }

                if (!g_usb_canvas_ready || g_vol_dirty || g_ui_dirty || sh != last_static_usb_hash) {
                    g_vol_dirty = 0;
                    g_ui_dirty = 0;
                    last_static_usb_hash = sh;
                    last_marq_off = m_off;
                    last_prog_key = prog_key;
                    last_art_fade_step = fade_step;
                    last_lrc_idx = lrc_idx;
                    last_topbar_sync_ms = now;
                    last_draw_ms = now;
                    render_usb_now_playing(now);
                    draw_volume_hud(now);
                    fb_present(canvas);
                } else {
                    // Dirty-region incremental updates (~92% less framebuffer traffic!)
                    int any_dirty = 0;
                    if (fade_step != last_art_fade_step) {
                        last_art_fade_step = fade_step;
                        usb_draw_art_region(now);
                        any_dirty = 1;
                    }
                    // Only the title intersects the compact volume HUD.
                    if (!vol_active && m_off != last_marq_off) {
                        last_marq_off = m_off;
                        usb_draw_title_region(now);
                        any_dirty = 1;
                    }
                    if (g_usb_minimal && lrc_idx != last_lrc_idx) {
                        last_lrc_idx = lrc_idx;
                        usb_draw_lyrics_region(now);
                        any_dirty = 1;
                    }
                    if (prog_key != last_prog_key) {
                        last_prog_key = prog_key;
                        usb_draw_progress_region(now);
                        any_dirty = 1;
                    }
                    if (now - last_topbar_sync_ms >= 2000ULL) {
                        last_topbar_sync_ms = now;
                        copy_live_fiio_topbar_shifted(canvas);
                        fb_damage_rect(254, 0, SCR_W - 254, TOPBAR_H);
                        any_dirty = 1;
                    }
                    if (any_dirty) {
                        last_draw_ms = now;
                        fb_present_damaged(canvas);
                    }
                }
            } else {
                static uint64_t last_fft_anim_ms = 0;
                static uint64_t peak_hold_until[VIS_BANDS * 2];
                if (g_fft_need_reset) {
                    g_fft_need_reset = 0;
                    for (int i = 0; i < VIS_BANDS; i++) {
                        disp_l[i] = peak_l[i] = disp_r[i] = peak_r[i] = DB_MIN;
                        peak_hold_until[i] = peak_hold_until[VIS_BANDS + i] = 0;
                    }
                    next_fft_ms = now;
                    last_fft_anim_ms = now;
                    fft_silent = 0;
                }

                const k15_fft_shm_t **shm_slot = (cur_input_mode == 1) ? &shm_usb : &shm_spot;
                const char *shm_path = (cur_input_mode == 1) ? FFT_SHM_USB_PATH : FFT_SHM_SPOT_PATH;
                if ((!*shm_slot || (*shm_slot)->magic != FFT_MAGIC) && now - last_shm_try >= 300) {
                    last_shm_try = now;
                    if (*shm_slot) { munmap((void *)*shm_slot, sizeof(k15_fft_shm_t)); *shm_slot = NULL; }
                    *shm_slot = k15_fft_open_reader(shm_path);
                }

                k15_fft_shm_t snap;
                int fresh = 0;
                if (*shm_slot && k15_fft_read_snapshot(*shm_slot, &snap) && (now - snap.ts_ms) < 400) {
                    fresh = 1;
                }
                float tl[VIS_BANDS], tr[VIS_BANDS];
                int has_input = 0;
                if (fresh) {
                    sample_bands(snap.bands_l, tl);
                    sample_bands(snap.bands_r, tr);
                    for (int i = 0; i < VIS_BANDS; i++) {
                        if (tl[i] > DB_MIN + 0.25f || tr[i] > DB_MIN + 0.25f) {
                            has_input = 1;
                            break;
                        }
                    }
                } else {
                    for (int i = 0; i < VIS_BANDS; i++) tl[i] = tr[i] = DB_MIN;
                }

                if (has_input) fft_silent = 0;
                uint64_t min_interval = (fft_silent && !vol_active) ? 500ULL : 20ULL;
                int fft_due = (fft_silent && !vol_active)
                            ? (now - last_draw_ms >= min_interval)
                            : (now >= next_fft_ms || now - last_draw_ms >= 20ULL);

                if (fft_due || g_vol_dirty || g_ui_dirty) {
                    // Advance audio animation ONLY on true FFT ticks using real elapsed ms
                    // (Volume HUD redraws never accelerate peak decay or drift next_fft_ms!)
                    if (fft_due) {
                        uint64_t dt_ms = (last_fft_anim_ms > 0 && now > last_fft_anim_ms)
                                       ? (now - last_fft_anim_ms) : 20ULL;
                        if (dt_ms > 100ULL) dt_ms = 100ULL;
                        last_fft_anim_ms = now;
                        float dt_s = (float)dt_ms * 0.001f;
                        float rel_k = expf(-(float)dt_ms / 80.0f); // smooth ~80 ms release constant

                        int any_bar = 0;
                        for (int i = 0; i < VIS_BANDS; i++) {
                            float nl = tl[i] < DB_MIN ? DB_MIN : (tl[i] > DB_MAX ? DB_MAX : tl[i]);
                            float nr = tr[i] < DB_MIN ? DB_MIN : (tr[i] > DB_MAX ? DB_MAX : tr[i]);

                            disp_l[i] = (nl > disp_l[i]) ? nl : (disp_l[i] * rel_k + nl * (1.0f - rel_k));
                            disp_r[i] = (nr > disp_r[i]) ? nr : (disp_r[i] * rel_k + nr * (1.0f - rel_k));

                            // 170 ms peak hold + smooth gravity decay (~28 dB/s)
                            if (disp_l[i] >= peak_l[i]) {
                                peak_l[i] = disp_l[i];
                                peak_hold_until[i] = now + 170ULL;
                            } else if (now >= peak_hold_until[i]) {
                                peak_l[i] -= 28.0f * dt_s;
                                if (peak_l[i] < disp_l[i]) peak_l[i] = disp_l[i];
                            }

                            if (disp_r[i] >= peak_r[i]) {
                                peak_r[i] = disp_r[i];
                                peak_hold_until[VIS_BANDS + i] = now + 170ULL;
                            } else if (now >= peak_hold_until[VIS_BANDS + i]) {
                                peak_r[i] -= 28.0f * dt_s;
                                if (peak_r[i] < disp_r[i]) peak_r[i] = disp_r[i];
                            }

                            if (disp_l[i] > DB_MIN + 0.25f || disp_r[i] > DB_MIN + 0.25f ||
                                peak_l[i] > DB_MIN + 0.25f || peak_r[i] > DB_MIN + 0.25f) {
                                any_bar = 1;
                            }
                        }
                        fft_silent = (!has_input && !any_bar);
                        next_fft_ms = (next_fft_ms == 0 || now > next_fft_ms + 40ULL)
                                    ? (now + 20ULL) : (next_fft_ms + 20ULL);
                        last_draw_ms = now;
                    }
                    g_vol_dirty = 0;
                    g_ui_dirty = 0;
                    render_spectrum(disp_l, peak_l, disp_r, peak_r);
                    draw_volume_hud(now);
                    fb_present(canvas);
                }
            }
        }
    }

    close_spec(0);
    free_font(&f_sys);
    if (tail.fp) fclose(tail.fp);
    if (ptail.fp) fclose(ptail.fp);
    if (shm_spot) munmap((void *)shm_spot, sizeof(k15_fft_shm_t));
    if (shm_usb)  munmap((void *)shm_usb,  sizeof(k15_fft_shm_t));
    if (key_fd >= 0) close(key_fd);
    if (touch_fd >= 0) close(touch_fd);
    if (fb_mem) munmap(fb_mem, (size_t)(1 + fb_nbuf) * NPIX * 4);
    if (fb_fd >= 0) close(fb_fd);
    return 0;
}
