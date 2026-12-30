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
#include "k15_lights.h"

#define PANEL_W 240
#define PANEL_H 1020
#define SCR_W   1020
#define SCR_H   240
#define NPIX    (PANEL_W * PANEL_H)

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
#define UI_LOG_PATH  "/usr/data/fiio/log/fiio_ui.log"
#define THEME_PATH   "/usr/data/fiio/theme"
#define FFT_SHM_PATH "/dev/shm/k15-fft.bin"
#define SPEC_ON_FLAG "/tmp/k15-spec.on"
#define FIIO_FONT    "/usr/project/config/fonts/SourceHanSans-Regular.ttc"
#define FALLBACK_FONT "/usr/data/spotify/font-bold.ttf"
#define PC_STATE_PATH "/tmp/k15-pc.state"
#define PC_COVER_PATH "/tmp/k15-pc.jpg"
#define PC_CTL_SOCK   "/tmp/k15-pc-ctl.sock"
#define FFT_MAGIC    0x4B313553u // "K15S"
#define USB_ART_SZ   176

typedef struct {
    uint32_t magic;
    uint32_t seq;
    uint64_t ts_ms;
    float left_db;
    float right_db;
    float bands_l[SRC_BANDS];
    float bands_r[SRC_BANDS];
} k15_fft_shm_t;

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
    // 1: Theme 2 - Tech Gray (matte silver + FiiO cyan + VU needle red)
    { 0x6A727Au, 0xC4CCD4u, 0x58F0F0u,  0x7A5458u, 0xC48286u, 0xE82828u,  0x58F0F0u },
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
static int cur_input_mode = 7; // 1 = USB DAC, 7 = Streaming
static lights_cfg_t g_lcfg;
static uint8_t g_ui_c1[3] = { 0, 140, 255 };
static uint8_t g_ui_c2[3] = { 80, 200, 255 };
static uint64_t last_color_read_ms = 0;

typedef struct {
    char state[32];
    char title[256];
    char artist[256];
    char album[256];
    uint32_t duration_ms;
    uint32_t position_ms;
    uint64_t at_ms;
    int cover;
} pc_state_t;

static pc_state_t g_pc;
static uint32_t g_usb_art[USB_ART_SZ * USB_ART_SZ];
static int g_usb_art_ok = 0;
static time_t g_usb_art_mtime = 0;
static ino_t g_usb_art_ino = 0;
static uint64_t last_pc_read_ms = 0;

static uint32_t canvas[SCR_W * SCR_H];
static uint32_t bg_cache[SCR_W * SCR_H];
static uint32_t page0_snap[SCR_W * SCR_H];
static uint32_t anim_frame[SCR_W * SCR_H];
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

static void refresh_ui_colors(uint64_t now) {
    if (now - last_color_read_ms < 500) return;
    last_color_read_ms = now;
    lights_read_colors(g_ui_c1, g_ui_c2);
}

static int query_fiio_input_mode(void) {
    FILE *p = popen("sqlite3 'file:/usr/data/fiio/db/sysconfig.db?immutable=1' 'select INPUT_MODE from SYSCONFIG;' 2>/dev/null", "r");
    if (!p) return -1;
    char buf[32] = "";
    int val = -1;
    if (fgets(buf, sizeof(buf), p)) val = atoi(buf);
    pclose(p);
    return val;
}

static void send_pc_ctl(const char *cmd) {
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return;
    struct sockaddr_un a;
    memset(&a, 0, sizeof(a));
    a.sun_family = AF_UNIX;
    strncpy(a.sun_path, PC_CTL_SOCK, sizeof(a.sun_path) - 1);
    sendto(fd, cmd, strlen(cmd), 0, (struct sockaddr *)&a, sizeof(a));
    close(fd);
}

static void read_pc_state(uint64_t now) {
    if (now - last_pc_read_ms < 250) return;
    last_pc_read_ms = now;
    memset(&g_pc, 0, sizeof(g_pc));
    strcpy(g_pc.state, "none");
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
            else if (strcmp(k, "title") == 0) strncpy(g_pc.title, v, sizeof(g_pc.title) - 1);
            else if (strcmp(k, "artist") == 0) strncpy(g_pc.artist, v, sizeof(g_pc.artist) - 1);
            else if (strcmp(k, "album") == 0) strncpy(g_pc.album, v, sizeof(g_pc.album) - 1);
            else if (strcmp(k, "duration") == 0) g_pc.duration_ms = (uint32_t)strtoul(v, NULL, 10);
            else if (strcmp(k, "position") == 0) g_pc.position_ms = (uint32_t)strtoul(v, NULL, 10);
            else if (strcmp(k, "at") == 0) g_pc.at_ms = strtoull(v, NULL, 10);
            else if (strcmp(k, "cover") == 0) g_pc.cover = atoi(v);
        }
        fclose(f);
    }

    if (!g_pc.cover) {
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
    int w = 0, h = 0, ch = 0;
    uint8_t *img = stbi_load_from_memory(raw, (int)got, &w, &h, &ch, 3);
    free(raw);
    if (!img || w <= 0 || h <= 0) return;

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
    g_usb_art_mtime = sb.st_mtime;
    g_usb_art_ino = sb.st_ino;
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

static int measure_text(const font_t *f, float px_h, const char *s) {
    if (!f->ok || !s) return 0;
    float scale = stbtt_ScaleForPixelHeight(&f->info, px_h);
    float x = 0.0f;
    for (int prev = 0; *s; prev = (unsigned char)*s++) {
        int cp = (unsigned char)*s;
        if (prev) x += stbtt_GetCodepointKernAdvance(&f->info, prev, cp) * scale;
        int adv = 0, lsb = 0;
        stbtt_GetCodepointHMetrics(&f->info, cp, &adv, &lsb);
        x += adv * scale;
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
    for (int prev = 0; *s; prev = (unsigned char)*s++) {
        int cp = (unsigned char)*s;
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
    }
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

static void fb_present(const uint32_t *src_canvas) {
    if (!fb_mem) return;
    int next = (fb_nbuf > 1) ? (fb_cur ^ 1) : 0;
    uint32_t *out = fb_mem + (size_t)(1 + next) * NPIX;
    for (int sx = 0; sx < SCR_W; sx++) {
        const uint32_t *src = src_canvas + sx;
        for (int sy = SCR_H - 1; sy >= 0; sy--)
            *out++ = src[sy * SCR_W];
    }
    if (fb_pan(1 + next) == 0) fb_cur = next;
}

static void copy_live_fiio_topbar(uint32_t *dst_canvas) {
    if (!fb_mem) return;
    for (int sx = 0; sx < SCR_W; sx++) {
        const uint32_t *col = fb_mem + (size_t)sx * PANEL_W;
        for (int sy = 0; sy < TOPBAR_H; sy++)
            dst_canvas[sy * SCR_W + sx] = col[(PANEL_W - 1) - sy];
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

static void build_bg_cache(int theme_idx, uint32_t bg_rgb) {
    cur_theme_idx = theme_idx;
    cur_bg = bg_rgb;
    const fiio_palette_t *pal = &k_themes[theme_idx];

    int bgr = (bg_rgb >> 16) & 255, bgg = (bg_rgb >> 8) & 255, bgb = bg_rgb & 255;
    int luma = (bgr * 299 + bgg * 587 + bgb * 114) / 1000;
    cur_is_light = (luma > 135);

    uint32_t col_text = cur_is_light ? 0x262A2Eu : 0xD4DCE4u;
    uint32_t col_sub  = cur_is_light ? 0x5C646Cu : 0x8E98A2u;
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
        int w = measure_text(&f_sys, 22.0f, lbl);
        int ly = y - 11;
        if (ly < TOPBAR_H + 2) ly = TOPBAR_H + 2;
        draw_text(bg_cache, &f_sys, 22.0f, PLOT_X - 10 - w, ly, lbl,
                  db == 0 ? pal->accent : col_text, 245);
    }
    draw_text(bg_cache, &f_sys, 17.0f, 14, PLOT_Y + PLOT_H + 9, "dB", col_sub, 235);

    // Clean FiiO SourceHanSans vertical Hz ticks & labels
    static const struct { float hz; const char *lbl; } hz_ticks[] = {
        { 32, "32" }, { 64, "64" }, { 125, "125" }, { 250, "250" },
        { 500, "500" }, { 1000, "1k" }, { 2000, "2k" }, { 4000, "4k" },
        { 8000, "8k" }, { 16000, "16k" }
    };
    for (size_t i = 0; i < sizeof(hz_ticks) / sizeof(hz_ticks[0]); i++) {
        int x = (int)(freq_to_x(hz_ticks[i].hz) + 0.5f);
        fill_rect(bg_cache, x, PLOT_Y, 1, PLOT_H, col_grid, 140);
        int w = measure_text(&f_sys, 21.0f, hz_ticks[i].lbl);
        int lx = x - w / 2;
        if (lx < PLOT_X) lx = PLOT_X;
        if (lx + w > SCR_W - 6) lx = SCR_W - 6 - w;
        draw_text(bg_cache, &f_sys, 21.0f, lx, PLOT_Y + PLOT_H + 8,
                  hz_ticks[i].lbl, col_text, 245);
    }

    // L / R legend matching current theme's bar colors
    fill_rect(bg_cache, 10, 74, 9, 9, pal->l_hi, 255);
    draw_text(bg_cache, &f_sys, 17.0f, 23, 69, "L", col_text, 240);
    fill_rect(bg_cache, 10, 124, 9, 9, pal->r_hot, 255);
    draw_text(bg_cache, &f_sys, 17.0f, 23, 119, "R", col_text, 240);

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

    // Dedicated theme-matched "Lights" pill button in top-right of FFT
    uint32_t pill_bg  = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.08f)
                                     : lerp_rgb(cur_bg, 0xFFFFFFu, 0.12f);
    uint32_t pill_bd  = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.30f)
                                     : lerp_rgb(cur_bg, 0xFFFFFFu, 0.32f);
    uint32_t pill_txt = cur_is_light ? 0x1A1E22u : 0xF0F4F8u;
    fill_rrect(canvas, 874, 46, 132, 38, 12, pill_bg, 235);
    stroke_rrect(canvas, 874, 46, 132, 38, 12, pill_bd, 245);
    uint32_t c1_u32 = rgb_u32(g_ui_c1[0], g_ui_c1[1], g_ui_c1[2]);
    uint32_t c2_u32 = rgb_u32(g_ui_c2[0], g_ui_c2[1], g_ui_c2[2]);
    fill_circle(canvas, 894, 65, 7, c1_u32, 255);
    fill_circle(canvas, 906, 65, 6, c2_u32, 235);
    draw_text(canvas, &f_sys, 22.0f, 922, 53, "Lights", pill_txt, 255);
}

static void draw_centered_text(uint32_t *buf, float px_h, int x, int y, int w, int h,
                               const char *s, uint32_t col, int a) {
    int tw = measure_text(&f_sys, px_h, s);
    int tx = x + (w - tw) / 2;
    int ty = y + (h - (int)px_h) / 2 - 1;
    draw_text(buf, &f_sys, px_h, tx, ty, s, col, a);
}

static void stroke_rrect_thick(uint32_t *buf, int x, int y, int w, int h, int r, uint32_t c, int a) {
    stroke_rrect(buf, x, y, w, h, r, c, a);
    stroke_rrect(buf, x + 1, y + 1, w - 2, h - 2, r > 1 ? r - 1 : 0, c, a);
}

static const char *ip_last_octet(const char *ip) {
    const char *dot = strrchr(ip, '.');
    return dot ? dot : ip;
}

static void render_lights_ui(void) {
    for (int i = 0; i < SCR_W * SCR_H; i++) canvas[i] = cur_bg;
    copy_live_fiio_topbar(canvas);

    const fiio_palette_t *pal = &k_themes[cur_theme_idx];
    uint32_t btn_bg  = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.09f)
                                    : lerp_rgb(cur_bg, 0xFFFFFFu, 0.09f);
    uint32_t border  = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.28f)
                                    : lerp_rgb(cur_bg, 0xFFFFFFu, 0.24f);
    uint32_t col_txt = cur_is_light ? 0x161A1Eu : 0xF2F6FAu;
    uint32_t col_sub = cur_is_light ? 0x4E565Eu : 0xA4AEB8u;
    uint32_t acc     = pal->accent;
    int ar = (acc >> 16) & 255, ag = (acc >> 8) & 255, ab = acc & 255;
    int acc_luma = (ar * 299 + ag * 587 + ab * 114) / 1000;
    uint32_t acc_txt = (acc_luma > 155) ? 0x121416u : 0xFFFFFFu;

    uint32_t c1_u32 = rgb_u32(g_ui_c1[0], g_ui_c1[1], g_ui_c1[2]);
    uint32_t c2_u32 = rgb_u32(g_ui_c2[0], g_ui_c2[1], g_ui_c2[2]);

    // Subtle vertical divider between Left (Knobs) and Right (Govee)
    fill_rect(canvas, 464, 52, 2, 174, border, 150);

    // ================= LEFT SIDE: KNOBS (x=16..456) =================

    // Row 1 (y=48..112, h=64): [< Back] [Knobs: ON] [Live C1/C2 Swatch]
    fill_rrect(canvas, 16, 48, 112, 64, 12, btn_bg, 255);
    stroke_rrect_thick(canvas, 16, 48, 112, 64, 12, border, 255);
    draw_centered_text(canvas, 25.0f, 16, 48, 112, 64,
                       lights_return_usb ? "< USB" : "< FFT", col_txt, 255);

    fill_rrect(canvas, 140, 48, 226, 64, 12, g_lcfg.knob_enable ? acc : btn_bg, 255);
    stroke_rrect_thick(canvas, 140, 48, 226, 64, 12, g_lcfg.knob_enable ? acc : border, 255);
    draw_centered_text(canvas, 26.0f, 140, 48, 226, 64,
                       g_lcfg.knob_enable ? "Knobs: ON" : "Knobs: OFF",
                       g_lcfg.knob_enable ? acc_txt : col_txt, 255);

    // Live song Primary (top) / Accent (bottom) color swatch
    fill_rrect(canvas, 378, 48, 78, 32, 8, c1_u32, 255);
    fill_rrect(canvas, 378, 80, 78, 32, 8, c2_u32, 255);
    fill_rect(canvas, 378, 72, 78, 16, lerp_rgb(c1_u32, c2_u32, 0.5f), 255);
    stroke_rrect_thick(canvas, 378, 48, 78, 64, 10, border, 255);

    // Row 2 (y=124..228, h=104): 3 large Knob Mode tiles with live color preview bar
    static const char *mode_lbl[3] = { "Combined", "Split", "Primary" };
    for (int m = 0; m < 3; m++) {
        int bx = 16 + m * 150;
        int bw = 140, bh = 104;
        int active = g_lcfg.knob_enable && (g_lcfg.knob_mode == m);
        uint32_t bg = active ? lerp_rgb(cur_bg, acc, cur_is_light ? 0.22f : 0.28f) : btn_bg;
        fill_rrect(canvas, bx, 124, bw, bh, 12, bg, 255);
        stroke_rrect_thick(canvas, bx, 124, bw, bh, 12, active ? acc : border, 255);
        draw_centered_text(canvas, 24.0f, bx, 134, bw, 50, mode_lbl[m], col_txt, 255);

        // Mini live LED preview strip (y=194..212, w=108)
        int px = bx + 16, py = 194, pw = 108, ph = 18;
        if (m == KNOB_MODE_COMBINED) {
            for (int k = 0; k < pw; k++) {
                float t = (float)k / (float)(pw - 1);
                fill_rect(canvas, px + k, py, 1, ph, lerp_rgb(c1_u32, c2_u32, t), 255);
            }
        } else if (m == KNOB_MODE_SPLIT) {
            fill_rect(canvas, px, py, pw / 2 - 2, ph, c1_u32, 255);
            fill_rect(canvas, px + pw / 2 + 2, py, pw / 2 - 2, ph, c2_u32, 255);
        } else {
            fill_rect(canvas, px, py, pw, ph, c1_u32, 255);
        }
        stroke_rrect(canvas, px, py, pw, ph, 3, border, 220);
    }

    // ================= RIGHT SIDE: GOVEE (x=476..1004) =================

    // Row 1 (y=48..112, h=64): [Govee: ON] [Scan]
    fill_rrect(canvas, 476, 48, 362, 64, 12, g_lcfg.govee_enable ? acc : btn_bg, 255);
    stroke_rrect_thick(canvas, 476, 48, 362, 64, 12, g_lcfg.govee_enable ? acc : border, 255);
    draw_centered_text(canvas, 26.0f, 476, 48, 362, 64,
                       g_lcfg.govee_enable ? "Govee: ON (if lit)" : "Govee: OFF",
                       g_lcfg.govee_enable ? acc_txt : col_txt, 255);

    fill_rrect(canvas, 850, 48, 154, 64, 12, btn_bg, 255);
    stroke_rrect_thick(canvas, 850, 48, 154, 64, 12, border, 255);
    draw_centered_text(canvas, 25.0f, 850, 48, 154, 64,
                       lights_scanning ? "Scan..." : "Scan", col_txt, 255);

    // Row 2 (y=124..228, h=104): Big Govee device tiles
    if (g_lcfg.govee_count == 0) {
        fill_rrect(canvas, 476, 124, 528, 104, 12, btn_bg, 255);
        stroke_rrect_thick(canvas, 476, 124, 528, 104, 12, border, 255);
        draw_centered_text(canvas, 24.0f, 476, 124, 528, 104,
                           lights_scanning ? "Scanning LAN for Govee..."
                                           : "Tap Scan to find Govee lights",
                           col_sub, 250);
    } else if (g_lcfg.govee_count <= 2) {
        // Large side-by-side cards (huge 30px SKU + clear power dot + SYNCED badge)
        int n = g_lcfg.govee_count;
        int gw = (n == 1) ? 528 : 258;
        int gh = 104;
        for (int i = 0; i < n; i++) {
            int gx = 476 + i * 270;
            int gy = 124;
            const govee_dev_t *g = &g_lcfg.govee[i];
            int sel = g->enabled && g_lcfg.govee_enable;
            uint32_t gbg = sel ? lerp_rgb(cur_bg, acc, cur_is_light ? 0.22f : 0.28f) : btn_bg;

            fill_rrect(canvas, gx, gy, gw, gh, 12, gbg, 255);
            stroke_rrect_thick(canvas, gx, gy, gw, gh, 12, sel ? acc : border, 255);

            // Top: Big SKU (30px) + Power dot & ON/OFF (22px)
            draw_text(canvas, &f_sys, 30.0f, gx + 16, gy + 14, g->sku, col_txt, 255);

            uint32_t dot_col = (g->power_on == 1) ? 0x38E06Cu
                             : (g->power_on == 0 ? 0x7A828Au : 0xD0A838u);
            const char *pwr_lbl = (g->power_on == 1) ? "ON"
                                : (g->power_on == 0 ? "OFF" : "?");
            fill_circle(canvas, gx + gw - 74, gy + 31, 8, dot_col, 255);
            draw_text(canvas, &f_sys, 22.0f, gx + gw - 58, gy + 18, pwr_lbl,
                      (g->power_on == 1) ? 0x38E06Cu : col_sub, 255);

            // Bottom: Big Sync pill + short IP suffix (.72 / .150)
            fill_rrect(canvas, gx + 16, gy + 58, 122, 34, 9,
                       g->enabled ? acc : border, 255);
            draw_centered_text(canvas, 21.0f, gx + 16, gy + 58, 122, 34,
                               g->enabled ? "SYNCED" : "SKIP",
                               g->enabled ? acc_txt : col_txt, 255);

            const char *tail_ip = ip_last_octet(g->ip);
            int iw = measure_text(&f_sys, 21.0f, tail_ip);
            draw_text(canvas, &f_sys, 21.0f, gx + gw - 16 - iw, gy + 64, tail_ip, col_sub, 245);
        }
    } else {
        // 3-4 devices: clean 2x2 grid with 22px SKU + power dot + accent fill
        int show = g_lcfg.govee_count > 4 ? 4 : g_lcfg.govee_count;
        for (int i = 0; i < show; i++) {
            int gx = 476 + (i % 2) * 270;
            int gy = 124 + (i / 2) * 56;
            int gw = 258, gh = 48;
            const govee_dev_t *g = &g_lcfg.govee[i];
            int sel = g->enabled && g_lcfg.govee_enable;
            uint32_t gbg = sel ? acc : btn_bg;

            fill_rrect(canvas, gx, gy, gw, gh, 10, gbg, 255);
            stroke_rrect_thick(canvas, gx, gy, gw, gh, 10, sel ? acc : border, 255);

            uint32_t dot_col = (g->power_on == 1) ? 0x38E06Cu
                             : (g->power_on == 0 ? 0x7A828Au : 0xD0A838u);
            fill_circle(canvas, gx + 18, gy + 24, 7, dot_col, 255);
            draw_text(canvas, &f_sys, 23.0f, gx + 34, gy + 11, g->sku,
                      sel ? acc_txt : col_txt, 255);
            const char *st = g->enabled ? "ON" : "OFF";
            int sw = measure_text(&f_sys, 20.0f, st);
            draw_text(canvas, &f_sys, 20.0f, gx + gw - 14 - sw, gy + 13, st,
                      sel ? acc_txt : col_sub, 250);
        }
    }
}

static int in_box(int x, int y, int bx, int by, int bw, int bh) {
    return (x >= bx && x < bx + bw && y >= by && y < by + bh);
}

static void enter_lights_ui(void) {
    lights_mode = 1;
    lights_load_cfg(&g_lcfg);
    lights_read_colors(g_ui_c1, g_ui_c2);
    if (g_lcfg.govee_count == 0) {
        lights_scanning = 1;
        render_lights_ui();
        fb_present(canvas);
        govee_scan_and_merge(&g_lcfg, 1400);
        lights_save_cfg(&g_lcfg);
        lights_scanning = 0;
    } else {
        render_lights_ui();
        fb_present(canvas);
        govee_query_status(&g_lcfg, 350);
    }
    render_lights_ui();
    fb_present(canvas);
}

static void draw_text_clipped(uint32_t *buf, float px_h, int x, int y, int max_w,
                              const char *s, uint32_t col, int a) {
    if (!s || !*s) return;
    if (measure_text(&f_sys, px_h, s) <= max_w) {
        draw_text(buf, &f_sys, px_h, x, y, s, col, a);
        return;
    }
    char tmp[260];
    strncpy(tmp, s, sizeof(tmp) - 4);
    tmp[sizeof(tmp) - 4] = '\0';
    size_t len = strlen(tmp);
    while (len > 1) {
        tmp[len] = '\0';
        char buf2[264];
        snprintf(buf2, sizeof(buf2), "%s...", tmp);
        if (measure_text(&f_sys, px_h, buf2) <= max_w) {
            draw_text(buf, &f_sys, px_h, x, y, buf2, col, a);
            return;
        }
        len--;
    }
}

static void render_usb_now_playing(uint64_t now) {
    for (int i = 0; i < SCR_W * SCR_H; i++) canvas[i] = cur_bg;
    copy_live_fiio_topbar(canvas);

    const fiio_palette_t *pal = &k_themes[cur_theme_idx];
    uint32_t btn_bg  = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.09f)
                                    : lerp_rgb(cur_bg, 0xFFFFFFu, 0.09f);
    uint32_t border  = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.28f)
                                    : lerp_rgb(cur_bg, 0xFFFFFFu, 0.24f);
    uint32_t col_txt = cur_is_light ? 0x161A1Eu : 0xF2F6FAu;
    uint32_t col_sub = cur_is_light ? 0x4E565Eu : 0xA4AEB8u;
    uint32_t acc     = pal->accent;
    int ar = (acc >> 16) & 255, ag = (acc >> 8) & 255, ab = acc & 255;
    int acc_luma = (ar * 299 + ag * 587 + ab * 114) / 1000;
    uint32_t acc_txt = (acc_luma > 155) ? 0x121416u : 0xFFFFFFu;

    // Left: 176x176 album cover art with subtle rounded corners (x=22..198, y=52..228)
    const int ax = 22, ay = 52, asz = USB_ART_SZ, rad = 12;
    if (g_usb_art_ok) {
        for (int j = 0; j < asz; j++) {
            int dy = (j < rad) ? (rad - j - 1) : ((j >= asz - rad) ? (j - (asz - rad)) : 0);
            int inset = 0;
            if (dy > 0) {
                float dx = sqrtf((float)(rad * rad - dy * dy));
                inset = rad - (int)(dx + 0.5f);
                if (inset < 0) inset = 0;
            }
            for (int i = inset; i < asz - inset; i++) {
                canvas[(ay + j) * SCR_W + (ax + i)] = g_usb_art[j * asz + i];
            }
        }
        stroke_rrect(canvas, ax, ay, asz, asz, rad, border, 200);
    } else {
        fill_rrect(canvas, ax, ay, asz, asz, rad, btn_bg, 255);
        stroke_rrect_thick(canvas, ax, ay, asz, asz, rad, border, 255);
        draw_centered_text(canvas, 24.0f, ax, ay, asz, asz, "USB PC", col_sub, 240);
    }

    // Top-right: Dedicated "Lights" pill button (same hitbox as FFT!)
    uint32_t pill_bg = cur_is_light ? lerp_rgb(cur_bg, 0x000000u, 0.08f)
                                    : lerp_rgb(cur_bg, 0xFFFFFFu, 0.12f);
    fill_rrect(canvas, 874, 46, 132, 38, 12, pill_bg, 235);
    stroke_rrect(canvas, 874, 46, 132, 38, 12, border, 245);
    uint32_t c1_u32 = rgb_u32(g_ui_c1[0], g_ui_c1[1], g_ui_c1[2]);
    uint32_t c2_u32 = rgb_u32(g_ui_c2[0], g_ui_c2[1], g_ui_c2[2]);
    fill_circle(canvas, 894, 65, 7, c1_u32, 255);
    fill_circle(canvas, 906, 65, 6, c2_u32, 235);
    draw_text(canvas, &f_sys, 22.0f, 922, 53, "Lights", col_txt, 255);

    int playing = (strcmp(g_pc.state, "playing") == 0);
    int active  = (playing || strcmp(g_pc.state, "paused") == 0);

    // Track title & artist/album
    const char *title = (active && g_pc.title[0]) ? g_pc.title : "USB DAC (PC)";
    draw_text_clipped(canvas, 30.0f, 220, 50, 640, title, col_txt, 255);

    char sub[540] = "";
    if (active && g_pc.artist[0] && g_pc.album[0] && strcmp(g_pc.artist, g_pc.album) != 0)
        snprintf(sub, sizeof(sub), "%s  -  %s", g_pc.artist, g_pc.album);
    else if (active && g_pc.artist[0])
        snprintf(sub, sizeof(sub), "%s", g_pc.artist);
    else if (active && g_pc.album[0])
        snprintf(sub, sizeof(sub), "%s", g_pc.album);
    else
        snprintf(sub, sizeof(sub), "Waiting for PC playback...");
    draw_text_clipped(canvas, 22.0f, 220, 90, 770, sub, col_sub, 250);

    // Progress bar (x=220..994, y=130..138) + mm:ss timestamps
    uint32_t pos_ms = g_pc.position_ms;
    if (playing && g_pc.at_ms > 0 && now > g_pc.at_ms) {
        uint64_t adv = (uint64_t)pos_ms + (now - g_pc.at_ms);
        pos_ms = (g_pc.duration_ms > 0 && adv > g_pc.duration_ms) ? g_pc.duration_ms : (uint32_t)adv;
    }
    int bar_x = 220, bar_y = 130, bar_w = 774, bar_h = 8;
    fill_rrect(canvas, bar_x, bar_y, bar_w, bar_h, 4, btn_bg, 255);
    if (active && g_pc.duration_ms > 0) {
        float frac = (float)pos_ms / (float)g_pc.duration_ms;
        if (frac < 0.0f) frac = 0.0f;
        if (frac > 1.0f) frac = 1.0f;
        int fw = (int)(frac * (float)bar_w + 0.5f);
        if (fw > 4) fill_rrect(canvas, bar_x, bar_y, fw, bar_h, 4, acc, 255);

        char t_cur[16], t_dur[16];
        unsigned cs = pos_ms / 1000, ds = g_pc.duration_ms / 1000;
        snprintf(t_cur, sizeof(t_cur), "%u:%02u", cs / 60, cs % 60);
        snprintf(t_dur, sizeof(t_dur), "%u:%02u", ds / 60, ds % 60);
        draw_text(canvas, &f_sys, 18.0f, bar_x, 143, t_cur, col_sub, 240);
        int dw = measure_text(&f_sys, 18.0f, t_dur);
        draw_text(canvas, &f_sys, 18.0f, bar_x + bar_w - dw, 143, t_dur, col_sub, 240);
    }

    // Tactile transport buttons (y=172..226, h=54)
    fill_rrect(canvas, 220, 172, 146, 54, 12, btn_bg, 255);
    stroke_rrect_thick(canvas, 220, 172, 146, 54, 12, border, 255);
    draw_centered_text(canvas, 22.0f, 220, 172, 146, 54, "<< Prev", col_txt, 255);

    fill_rrect(canvas, 380, 172, 176, 54, 12, acc, 255);
    stroke_rrect_thick(canvas, 380, 172, 176, 54, 12, acc, 255);
    draw_centered_text(canvas, 24.0f, 380, 172, 176, 54,
                       playing ? "Pause" : "Play", acc_txt, 255);

    fill_rrect(canvas, 570, 172, 146, 54, 12, btn_bg, 255);
    stroke_rrect_thick(canvas, 570, 172, 146, 54, 12, border, 255);
    draw_centered_text(canvas, 22.0f, 570, 172, 146, 54, "Next >>", col_txt, 255);

    draw_text(canvas, &f_sys, 18.0f, 756, 190, "USB PC  |  Swipe to close", col_sub, 220);
}

static void handle_usb_tap(int x, int y) {
    if (in_box(x, y, 864, 42, 152, 50)) {
        lights_return_usb = 1;
        enter_lights_ui();
        return;
    }
    if (in_box(x, y, 214, 166, 158, 66)) {
        send_pc_ctl("b");
        return;
    }
    if (in_box(x, y, 374, 166, 188, 66)) {
        send_pc_ctl("p");
        return;
    }
    if (in_box(x, y, 564, 166, 158, 66)) {
        send_pc_ctl("n");
        return;
    }
}

static void handle_lights_tap(int x, int y) {
    // < Back button (returns to FFT or USB Now Playing)
    if (in_box(x, y, 10, 44, 124, 72)) {
        lights_mode = 0;
        usb_mode = lights_return_usb;
        return;
    }
    // Knobs: ON / OFF
    if (in_box(x, y, 136, 44, 234, 72)) {
        g_lcfg.knob_enable ^= 1;
        lights_save_cfg(&g_lcfg);
        render_lights_ui();
        fb_present(canvas);
        return;
    }
    // 3 large Knob Mode tiles (Combined / Split / Primary)
    for (int m = 0; m < 3; m++) {
        if (in_box(x, y, 14 + m * 150, 120, 144, 112)) {
            g_lcfg.knob_mode = m;
            g_lcfg.knob_enable = 1;
            lights_save_cfg(&g_lcfg);
            render_lights_ui();
            fb_present(canvas);
            return;
        }
    }
    // Govee: ON / OFF master toggle
    if (in_box(x, y, 472, 44, 370, 72)) {
        g_lcfg.govee_enable ^= 1;
        lights_save_cfg(&g_lcfg);
        render_lights_ui();
        fb_present(canvas);
        return;
    }
    // Scan button
    if (in_box(x, y, 846, 44, 162, 72)) {
        lights_scanning = 1;
        render_lights_ui();
        fb_present(canvas);
        govee_scan_and_merge(&g_lcfg, 1600);
        lights_save_cfg(&g_lcfg);
        lights_scanning = 0;
        render_lights_ui();
        fb_present(canvas);
        return;
    }
    // Individual Govee light tiles
    if (g_lcfg.govee_count > 0 && g_lcfg.govee_count <= 2) {
        int n = g_lcfg.govee_count;
        int gw = (n == 1) ? 528 : 258;
        for (int i = 0; i < n; i++) {
            if (in_box(x, y, 476 + i * 270, 122, gw, 108)) {
                g_lcfg.govee[i].enabled ^= 1;
                if (g_lcfg.govee[i].enabled) g_lcfg.govee_enable = 1;
                lights_save_cfg(&g_lcfg);
                render_lights_ui();
                fb_present(canvas);
                return;
            }
        }
    } else if (g_lcfg.govee_count > 2) {
        int show = g_lcfg.govee_count > 4 ? 4 : g_lcfg.govee_count;
        for (int i = 0; i < show; i++) {
            int gx = 476 + (i % 2) * 270;
            int gy = 124 + (i / 2) * 56;
            if (in_box(x, y, gx, gy, 258, 50)) {
                g_lcfg.govee[i].enabled ^= 1;
                if (g_lcfg.govee[i].enabled) g_lcfg.govee_enable = 1;
                lights_save_cfg(&g_lcfg);
                render_lights_ui();
                fb_present(canvas);
                return;
            }
        }
    }
}

static void animate_slide(int opening, int swipe_dir) {
    const int steps = 6;
    const int body_h = SCR_H - TOPBAR_H;
    for (int s = 1; s <= steps; s++) {
        float t = (float)s / (float)steps;
        float ease = 1.0f - (1.0f - t) * (1.0f - t);
        int shift = opening ? (int)((1.0f - ease) * body_h) : (int)(ease * body_h);
        memcpy(anim_frame, canvas, (size_t)TOPBAR_H * SCR_W * 4);
        for (int by = 0; by < body_h; by++) {
            int y = TOPBAR_H + by;
            uint32_t *dst = anim_frame + y * SCR_W;
            if (swipe_dir < 0) {
                if (by >= shift) memcpy(dst, canvas + (TOPBAR_H + by - shift) * SCR_W, SCR_W * 4);
                else             memcpy(dst, page0_snap + y * SCR_W, SCR_W * 4);
            } else {
                int cut = body_h - shift;
                if (by < cut) memcpy(dst, canvas + (TOPBAR_H + by + shift) * SCR_W, SCR_W * 4);
                else          memcpy(dst, page0_snap + y * SCR_W, SCR_W * 4);
            }
        }
        fb_present(anim_frame);
        usleep(11000);
    }
}

typedef struct { FILE *fp; ino_t ino; off_t pos; } log_tail_t;

static void tail_open(log_tail_t *t, int seek_end) {
    if (t->fp) { fclose(t->fp); t->fp = NULL; }
    struct stat sb;
    if (stat(UI_LOG_PATH, &sb) != 0) return;
    t->fp = fopen(UI_LOG_PATH, "r");
    if (!t->fp) return;
    t->ino = sb.st_ino;
    if (seek_end) { fseeko(t->fp, 0, SEEK_END); t->pos = ftello(t->fp); }
    else t->pos = 0;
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

static k15_fft_shm_t *map_fft_shm(void) {
    int fd = open(FFT_SHM_PATH, O_RDONLY);
    if (fd < 0) return NULL;
    struct stat sb;
    if (fstat(fd, &sb) != 0 || sb.st_size < (off_t)sizeof(k15_fft_shm_t)) {
        close(fd);
        return NULL;
    }
    void *m = mmap(NULL, sizeof(k15_fft_shm_t), PROT_READ, MAP_SHARED, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return NULL;
    return (k15_fft_shm_t *)m;
}

static void close_spec(int animate) {
    if (!spec_visible) return;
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
}

static void sample_bands(const float *src, float *dst) {
    for (int i = 0; i < VIS_BANDS; i++) {
        int k0 = i * 2, k1 = k0 + 1;
        dst[i] = (src[k0] > src[k1]) ? src[k0] : src[k1];
    }
}

int main(void) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    set_spec_flag(0);
    if (fb_init() != 0) return 1;
    if (!load_font_mmap(&f_sys, FIIO_FONT))
        load_font_mmap(&f_sys, FALLBACK_FONT);
    build_bg_cache(read_fiio_theme(), 0x1D1E20u);

    key_fd   = open(KEY_DEV,   O_RDONLY | O_NONBLOCK | O_CLOEXEC);
    touch_fd = open(TOUCH_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

    int vu_on = 0;
    uint64_t vu_since_ms = 0;
    seed_vu_state(&vu_on, &vu_since_ms);
    int m_init = query_fiio_input_mode();
    if (m_init >= 0) cur_input_mode = m_init;

    log_tail_t tail = {0};
    tail_open(&tail, 1);

    k15_fft_shm_t *shm = map_fft_shm();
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
    uint64_t last_shm_try = 0;
    uint64_t last_mode_poll = mono_ms();

    while (!g_quit) {
        struct pollfd pfds[2];
        int n = 0, key_i = -1, touch_i = -1;
        if (key_fd >= 0)   { key_i = n;   pfds[n].fd = key_fd;   pfds[n].events = POLLIN; n++; }
        if (touch_fd >= 0) { touch_i = n; pfds[n].fd = touch_fd; pfds[n].events = POLLIN; n++; }

        poll(pfds, (nfds_t)n, spec_visible ? 16 : 60);
        uint64_t now = mono_ms();

        tail_poll_vu(&tail, &vu_on, &vu_since_ms);
        if (now - last_mode_poll >= 2000) {
            last_mode_poll = now;
            int m = query_fiio_input_mode();
            if (m >= 0) cur_input_mode = m;
        }

        if (key_i >= 0 && (pfds[key_i].revents & POLLIN)) {
            struct input_event ev;
            while (read(key_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type == EV_KEY && ev.value == 1 && ev.code == K15_KEY_MENU) close_spec(0);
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
                    if (down && got_abs && raw_x >= 0 && raw_y >= 0) {
                        int sx = raw_y;
                        int sy = (PANEL_W - 1) - raw_x;
                        if (!stroke_started) {
                            stroke_started = 1;
                            start_x = cur_x = sx;
                            start_y = cur_y = min_y = max_y = sy;
                        } else {
                            cur_x = sx; cur_y = sy;
                            if (sy < min_y) min_y = sy;
                            if (sy > max_y) max_y = sy;
                        }
                    } else if (!down && stroke_started) {
                        stroke_started = 0;
                        got_abs = 0;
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
                                        set_spec_flag(0);
                                        last_pc_read_ms = 0;
                                        read_pc_state(now);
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
                                    last_draw_ms = mono_ms();
                                }
                            }
                        } else {
                            if (adx < 24 && ady < 24) {
                                if (lights_mode) {
                                    handle_lights_tap(start_x, start_y);
                                } else if (usb_mode) {
                                    handle_usb_tap(start_x, start_y);
                                } else if (in_box(start_x, start_y, 864, 42, 152, 50)) {
                                    lights_return_usb = 0;
                                    enter_lights_ui();
                                } else {
                                    curve_mode ^= 1;
                                }
                            } else if (ady >= 36 || adx >= 48) {
                                open_swipe_dir = (eff_dy > 0) ? -1 : +1;
                                close_spec(1);
                            }
                        }
                    }
                }
            }
        }

        if (spec_visible) {
            refresh_ui_colors(now);
            if (lights_mode) {
                if (now - last_draw_ms >= 200) {
                    last_draw_ms = now;
                    render_lights_ui();
                    fb_present(canvas);
                }
            } else if (usb_mode) {
                read_pc_state(now);
                if (now - last_draw_ms >= 200) {
                    last_draw_ms = now;
                    render_usb_now_playing(now);
                    fb_present(canvas);
                }
            } else {
                if ((!shm || shm->magic != FFT_MAGIC) && now - last_shm_try >= 300) {
                    last_shm_try = now;
                    if (shm) { munmap(shm, sizeof(k15_fft_shm_t)); shm = NULL; }
                    shm = map_fft_shm();
                }
                if (now - last_draw_ms >= 20) {
                    last_draw_ms = now;
                    int fresh = (shm && shm->magic == FFT_MAGIC && (now - shm->ts_ms) < 400);
                    float tl[VIS_BANDS], tr[VIS_BANDS];
                    if (fresh) {
                        sample_bands(shm->bands_l, tl);
                        sample_bands(shm->bands_r, tr);
                    } else {
                        for (int i = 0; i < VIS_BANDS; i++) tl[i] = tr[i] = DB_MIN;
                    }

                    for (int i = 0; i < VIS_BANDS; i++) {
                        float nl = tl[i] < DB_MIN ? DB_MIN : (tl[i] > DB_MAX ? DB_MAX : tl[i]);
                        float nr = tr[i] < DB_MIN ? DB_MIN : (tr[i] > DB_MAX ? DB_MAX : tr[i]);

                        disp_l[i] = (nl > disp_l[i]) ? nl : (disp_l[i] * 0.60f + nl * 0.40f);
                        disp_r[i] = (nr > disp_r[i]) ? nr : (disp_r[i] * 0.60f + nr * 0.40f);

                        if (disp_l[i] >= peak_l[i]) peak_l[i] = disp_l[i];
                        else { peak_l[i] -= 0.55f; if (peak_l[i] < disp_l[i]) peak_l[i] = disp_l[i]; }

                        if (disp_r[i] >= peak_r[i]) peak_r[i] = disp_r[i];
                        else { peak_r[i] -= 0.55f; if (peak_r[i] < disp_r[i]) peak_r[i] = disp_r[i]; }
                    }
                    render_spectrum(disp_l, peak_l, disp_r, peak_r);
                    fb_present(canvas);
                }
            }
        }
    }

    close_spec(0);
    free_font(&f_sys);
    if (tail.fp) fclose(tail.fp);
    if (shm) munmap(shm, sizeof(k15_fft_shm_t));
    if (key_fd >= 0) close(key_fd);
    if (touch_fd >= 0) close(touch_fd);
    if (fb_mem) munmap(fb_mem, (size_t)(1 + fb_nbuf) * NPIX * 4);
    if (fb_fd >= 0) close(fb_fd);
    return 0;
}
