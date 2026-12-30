// k15-spotbridge: Hardened bridge between librespot <-> FiiO K15 native stock mq_ui + IR remote.
// Zero firmware modification, zero framebuffer drawing, zero touch grabbing.
//
// Safety & stability measures for stock mq_ui (LVGL + TJpgDec):
//  - Re-encodes every album cover to a strict 240x240 Baseline JPEG via stb_image + stb_image_write.
//  - Debounces rapid track skips (350 ms) and cover changes (450 ms) so mq_ui is never hammered mid-decode.
//  - Never stacks a211 right after a202; spaces /ui messages cleanly so LVGL async callbacks don't race.
//  - Waits 1500 ms before clearing on stopped/none to avoid flicker during track transitions.

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <mqueue.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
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

#define STB_IMAGE_WRITE_IMPLEMENTATION
#include "stb_image_write.h"

#define STATE_PATH   "/tmp/k15-spotify.state"
#define COVER_SRC    "/tmp/k15-spotify.state.jpg"
#define COVER_DST    "/usr/data/fiio/cover.jpg"
#define COVER_TMP    "/usr/data/fiio/cover.jpg.tmp"
#define SOCK_PATH    "/tmp/k15-spotify.sock"
#define UI_LOG_PATH       "/usr/data/fiio/log/fiio_ui.log"
#define IR_DEV            "/dev/input/event0"
#define OFFLINE_CACHE_DIR "/tmp/k15-spotify-offline"
#define SPOT_LOG_PATH     "/tmp/k15-spotify.log"
#define CACHE_MAX_AGE_SEC 1800
#define CACHE_MAX_BYTES   (1024 * 1024)
#define SPOT_LOG_MAX_SZ   (256 * 1024)

#define IR_CODE_PLAY 0x00bebb08u
#define IR_CODE_NEXT 0x00bebb09u
#define IR_CODE_PREV 0x00bebb07u

#define COVER_SZ     240

typedef struct {
    char state[32];
    char track[128];
    char title[256];
    char artist[256];
    char album[256];
    uint32_t duration_ms;
    uint32_t position_ms;
    uint64_t at_ms;
    int cover;
} spot_state_t;

static volatile sig_atomic_t g_quit = 0;
static void on_sig(int s) { (void)s; g_quit = 1; }

static uint64_t mono_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000ULL + (uint64_t)(ts.tv_nsec / 1000000L);
}

static int mq_send_str(const char *queue, const char *msg) {
    mqd_t mq = mq_open(queue, O_WRONLY | O_NONBLOCK);
    if (mq == (mqd_t)-1) return -1;
    int rc = mq_send(mq, msg, strlen(msg), 0);
    mq_close(mq);
    return rc;
}

static void send_spot_cmd(const char *cmd) {
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    strncpy(addr.sun_path, SOCK_PATH, sizeof(addr.sun_path) - 1);
    sendto(fd, cmd, strlen(cmd), 0, (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
}

static int query_input_mode(void) {
    FILE *p = popen("sqlite3 'file:/usr/data/fiio/db/sysconfig.db?immutable=1' 'select INPUT_MODE from SYSCONFIG;' 2>/dev/null", "r");
    if (!p) return -1;
    char buf[32] = "";
    int val = -1;
    if (fgets(buf, sizeof(buf), p)) val = atoi(buf);
    pclose(p);
    return val;
}

static void read_state(spot_state_t *st) {
    memset(st, 0, sizeof(*st));
    strcpy(st->state, "none");
    FILE *f = fopen(STATE_PATH, "r");
    if (!f) return;
    char line[320];
    while (fgets(line, sizeof(line), f)) {
        size_t len = strlen(line);
        while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char *k = line, *v = eq + 1;
        if (strcmp(k, "state") == 0) strncpy(st->state, v, sizeof(st->state) - 1);
        else if (strcmp(k, "track") == 0) strncpy(st->track, v, sizeof(st->track) - 1);
        else if (strcmp(k, "title") == 0) strncpy(st->title, v, sizeof(st->title) - 1);
        else if (strcmp(k, "artist") == 0) strncpy(st->artist, v, sizeof(st->artist) - 1);
        else if (strcmp(k, "album") == 0) strncpy(st->album, v, sizeof(st->album) - 1);
        else if (strcmp(k, "duration") == 0) st->duration_ms = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(k, "position") == 0) st->position_ms = (uint32_t)strtoul(v, NULL, 10);
        else if (strcmp(k, "at") == 0) st->at_ms = strtoull(v, NULL, 10);
        else if (strcmp(k, "cover") == 0) st->cover = atoi(v);
    }
    fclose(f);
}

static void json_escape(const char *src, char *dst, size_t dst_sz) {
    size_t o = 0;
    for (; *src && o + 6 < dst_sz; src++) {
        unsigned char c = (unsigned char)*src;
        if (c == '"' || c == '\\') {
            dst[o++] = '\\';
            dst[o++] = (char)c;
        } else if (c < 0x20) {
            dst[o++] = ' ';
        } else {
            dst[o++] = (char)c;
        }
    }
    dst[o] = '\0';
}

static int fiio_state_code(const spot_state_t *st) {
    if (strcmp(st->state, "playing") == 0) return 0; // FiiO: 0 = playing (pause icon)
    if (strcmp(st->state, "paused") == 0)  return 1; // FiiO: 1 = paused  (play icon)
    return 2;                                        // FiiO: 2 = stopped
}

static uint32_t current_pos_ms(const spot_state_t *st, uint64_t now) {
    uint32_t pos = st->position_ms;
    if (strcmp(st->state, "playing") == 0 && st->at_ms > 0 && now > st->at_ms) {
        uint64_t adv = pos + (now - st->at_ms);
        pos = (st->duration_ms > 0 && adv > st->duration_ms) ? st->duration_ms : (uint32_t)adv;
    }
    return pos;
}

static void push_media_info(const spot_state_t *st) {
    char e1_title[512], e1_artist[512], e1_album[512];
    char inner[1800], inner_esc[3200], outer[3600], msg[3800];

    json_escape(st->title[0]  ? st->title  : "Spotify Connect", e1_title,  sizeof(e1_title));
    json_escape(st->artist[0] ? st->artist : "FiiO K15",        e1_artist, sizeof(e1_artist));
    json_escape(st->album,                                      e1_album,  sizeof(e1_album));

    snprintf(inner, sizeof(inner),
        "{\"id\":1,\"pos_id\":1,\"song_name\":\"%s\",\"song_duration_time\":%u,"
        "\"song_file_path\":\"\",\"song_sample_rate\":44100,\"song_encoding_rate\":24,"
        "\"song_bit_rate\":320,\"song_artist_name\":\"%s\",\"song_album_name\":\"%s\","
        "\"song_style_name\":\"\",\"song_track\":1,\"song_channel\":2,"
        "\"is_sacd\":false,\"is_cue\":false,\"is_dsd\":false,\"is_m3u\":false,"
        "\"m3u_file_path\":\"\"}",
        e1_title, st->duration_ms, e1_artist, e1_album);

    json_escape(inner, inner_esc, sizeof(inner_esc));

    int fstate = fiio_state_code(st);
    int n = snprintf(outer, sizeof(outer),
        "{\"song\":\"%s\",\"love\":false,\"playerflag\":1,\"state\":%d,"
        "\"playing_num\":\"1/1\",\"work_mode\":\"ROON\"}",
        inner_esc, fstate);
    if (n <= 0 || (size_t)n >= sizeof(outer)) return;

    snprintf(msg, sizeof(msg), "a202%04X%s", (unsigned)(n + 8), outer);
    mq_send_str("/ui", msg);
}

static void push_progress(uint32_t pos_ms) {
    char msg[32];
    snprintf(msg, sizeof(msg), "a1030010%08X", (unsigned)pos_ms);
    mq_send_str("/ui", msg);
}

// Decode any JPEG/PNG cover and re-encode as a guaranteed 240x240 Baseline JPEG for LVGL TJpgDec
static int transcode_cover_baseline(const char *src, const char *tmp, const char *dst) {
    struct stat sb;
    if (stat(src, &sb) != 0 || sb.st_size <= 0 || sb.st_size > 2 * 1024 * 1024)
        return -1;
    FILE *fp = fopen(src, "rb");
    if (!fp) return -1;
    uint8_t *raw = malloc((size_t)sb.st_size);
    if (!raw) { fclose(fp); return -1; }
    size_t got = fread(raw, 1, (size_t)sb.st_size, fp);
    fclose(fp);
    if ((off_t)got != sb.st_size) { free(raw); return -1; }

    int w = 0, h = 0, ch = 0;
    uint8_t *img = stbi_load_from_memory(raw, (int)got, &w, &h, &ch, 3);
    free(raw);
    if (!img || w <= 0 || h <= 0) return -1;

    static uint8_t resized[COVER_SZ * COVER_SZ * 3];
    for (int y = 0; y < COVER_SZ; y++) {
        float fy = ((float)y + 0.5f) * (float)h / (float)COVER_SZ - 0.5f;
        if (fy < 0.0f) fy = 0.0f;
        int y0 = (int)fy;
        int y1 = (y0 + 1 < h) ? (y0 + 1) : (h - 1);
        float wy = fy - (float)y0;
        for (int x = 0; x < COVER_SZ; x++) {
            float fx = ((float)x + 0.5f) * (float)w / (float)COVER_SZ - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            int x0 = (int)fx;
            int x1 = (x0 + 1 < w) ? (x0 + 1) : (w - 1);
            float wx = fx - (float)x0;
            const uint8_t *p00 = img + (y0 * w + x0) * 3;
            const uint8_t *p10 = img + (y0 * w + x1) * 3;
            const uint8_t *p01 = img + (y1 * w + x0) * 3;
            const uint8_t *p11 = img + (y1 * w + x1) * 3;
            uint8_t *d = resized + (y * COVER_SZ + x) * 3;
            for (int c = 0; c < 3; c++) {
                float top = p00[c] * (1.0f - wx) + p10[c] * wx;
                float bot = p01[c] * (1.0f - wx) + p11[c] * wx;
                int v = (int)(top * (1.0f - wy) + bot * wy + 0.5f);
                d[c] = (uint8_t)(v < 0 ? 0 : (v > 255 ? 255 : v));
            }
        }
    }
    stbi_image_free(img);

    if (!stbi_write_jpg(tmp, COVER_SZ, COVER_SZ, 3, resized, 82)) {
        unlink(tmp);
        return -1;
    }
    return rename(tmp, dst);
}

static void push_cover(int has_cover) {
    if (has_cover) {
        if (transcode_cover_baseline(COVER_SRC, COVER_TMP, COVER_DST) == 0)
            mq_send_str("/ui", "aa05000C0001");
    } else {
        unlink(COVER_DST);
        mq_send_str("/ui", "aa05000C0000");
    }
}

typedef struct {
    FILE *fp;
    ino_t ino;
    off_t pos;
} log_tail_t;

static void tail_open(log_tail_t *t, int seek_end) {
    if (t->fp) { fclose(t->fp); t->fp = NULL; }
    struct stat sb;
    if (stat(UI_LOG_PATH, &sb) != 0) return;
    t->fp = fopen(UI_LOG_PATH, "r");
    if (!t->fp) return;
    t->ino = sb.st_ino;
    if (seek_end) {
        fseeko(t->fp, 0, SEEK_END);
        t->pos = ftello(t->fp);
    } else {
        t->pos = 0;
    }
}

static void handle_ui_log_line(const char *line, const spot_state_t *st,
                               int input_mode, int *want_resync) {
    int active = (strcmp(st->state, "playing") == 0 || strcmp(st->state, "paused") == 0);
    if (!active) return;

    // Seek slider drag on stock UI: "send pick song time msg:01030010<ms:8X>"
    const char *seek_tag = strstr(line, "send pick song time msg:01030010");
    if (seek_tag && input_mode == 7) {
        const char *hex = seek_tag + 32;
        if (strlen(hex) >= 8) {
            char valbuf[9];
            memcpy(valbuf, hex, 8);
            valbuf[8] = '\0';
            uint32_t ms = (uint32_t)strtoul(valbuf, NULL, 16);
            char scmd[32];
            snprintf(scmd, sizeof(scmd), "S%u", ms);
            send_spot_cmd(scmd);
        }
        return;
    }

    const char *tag = strstr(line, "[UI SEND]: ");
    if (!tag) return;
    const char *hex = tag + 11;

    // UI asks for current playing media info when entering Streaming screen
    if (strncmp(hex, "01050008", 8) == 0) {
        *want_resync = 1;
        return;
    }

    if (input_mode != 7) return;

    if (strncmp(hex, "0201000C0000", 12) == 0) {
        send_spot_cmd("p");
    } else if (strncmp(hex, "0201000C0001", 12) == 0) {
        send_spot_cmd("n");
    } else if (strncmp(hex, "0201000C0002", 12) == 0) {
        send_spot_cmd("b");
    }
}

typedef struct {
    char path[256];
    time_t mtime;
    off_t size;
} cache_entry_t;

static int cmp_cache_mtime(const void *a, const void *b) {
    const cache_entry_t *ea = (const cache_entry_t *)a;
    const cache_entry_t *eb = (const cache_entry_t *)b;
    if (ea->mtime < eb->mtime) return -1;
    if (ea->mtime > eb->mtime) return 1;
    return 0;
}

static void scan_cache_dir(const char *dir, time_t cutoff,
                           cache_entry_t *entries, int *count, int max_entries,
                           uint64_t *total_bytes) {
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    char path[256];
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' &&
            (de->d_name[1] == '\0' || (de->d_name[1] == '.' && de->d_name[2] == '\0')))
            continue;
        int n = snprintf(path, sizeof(path), "%s/%s", dir, de->d_name);
        if (n <= 0 || (size_t)n >= sizeof(path)) continue;
        struct stat sb;
        if (lstat(path, &sb) != 0 || !S_ISREG(sb.st_mode)) continue;
        if (cutoff > 0 && sb.st_mtime < cutoff) {
            unlink(path);
            continue;
        }
        *total_bytes += (uint64_t)(sb.st_size > 0 ? sb.st_size : 0);
        if (*count < max_entries) {
            memcpy(entries[*count].path, path, (size_t)n + 1);
            entries[*count].mtime = sb.st_mtime;
            entries[*count].size = sb.st_size;
            (*count)++;
        } else {
            // Overflow safeguard: drop excess files immediately
            unlink(path);
        }
    }
    closedir(d);
}

static void maintenance_tick(void) {
    static cache_entry_t entries[512];
    int count = 0;
    uint64_t total_bytes = 0;
    time_t now_wall = time(NULL);
    time_t cutoff = (now_wall > CACHE_MAX_AGE_SEC) ? (now_wall - CACHE_MAX_AGE_SEC) : 0;

    scan_cache_dir(OFFLINE_CACHE_DIR "/art", cutoff, entries, &count, 512, &total_bytes);
    scan_cache_dir(OFFLINE_CACHE_DIR "/collections", cutoff, entries, &count, 512, &total_bytes);
    scan_cache_dir(OFFLINE_CACHE_DIR, cutoff, entries, &count, 512, &total_bytes);

    if (total_bytes > CACHE_MAX_BYTES && count > 0) {
        qsort(entries, (size_t)count, sizeof(entries[0]), cmp_cache_mtime);
        for (int i = 0; i < count && total_bytes > CACHE_MAX_BYTES; i++) {
            unlink(entries[i].path);
            uint64_t sz = (uint64_t)(entries[i].size > 0 ? entries[i].size : 0);
            total_bytes = (total_bytes > sz) ? (total_bytes - sz) : 0;
        }
    }

    struct stat lsb;
    if (stat(SPOT_LOG_PATH, &lsb) == 0 && lsb.st_size > SPOT_LOG_MAX_SZ) {
        if (truncate(SPOT_LOG_PATH, 0) != 0) { /* ignore */ }
    }
}

static void tail_poll(log_tail_t *t, const spot_state_t *st, int input_mode, int *want_resync) {
    struct stat sb;
    if (stat(UI_LOG_PATH, &sb) != 0) return;
    if (!t->fp || sb.st_ino != t->ino || sb.st_size < t->pos) {
        tail_open(t, t->fp == NULL);
    }
    if (!t->fp) return;
    clearerr(t->fp);
    char line[512];
    while (fgets(line, sizeof(line), t->fp)) {
        t->pos = ftello(t->fp);
        handle_ui_log_line(line, st, input_mode, want_resync);
    }
}

int main(void) {
    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    signal(SIGHUP, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);

    int ir_fd = open(IR_DEV, O_RDONLY | O_NONBLOCK | O_CLOEXEC);

    log_tail_t tail = {0};
    tail_open(&tail, 1);

    spot_state_t st, prev_st, pushed_st;
    memset(&st, 0, sizeof(st));
    memset(&prev_st, 0, sizeof(prev_st));
    memset(&pushed_st, 0, sizeof(pushed_st));
    strcpy(st.state, "none");
    strcpy(pushed_st.state, "none");

    int input_mode = query_input_mode();
    int prev_input_mode = input_mode;
    uint64_t last_input_poll = mono_ms();
    uint64_t last_state_poll = 0;
    uint64_t last_prog_push = 0;
    uint64_t last_maint_ms = 0;
    uint32_t last_prog_sec = 0xFFFFFFFFu;

    // Debounce timers so rapid skips never hammer mq_ui
    uint64_t meta_due_ms = 0;
    uint64_t cover_due_ms = 0;
    uint64_t clear_due_ms = 0;
    uint64_t last_ui_push_ms = 0;
    int ui_showing_spotify = 0;

    time_t last_cover_mtime = 0;
    char last_cover_track[128] = "";

    uint32_t last_ir_code = 0;
    uint64_t last_ir_ms = 0;

    while (!g_quit) {
        struct pollfd pfd;
        if (ir_fd >= 0) {
            pfd.fd = ir_fd;
            pfd.events = POLLIN;
            poll(&pfd, 1, 100);
        } else {
            usleep(100000);
        }

        uint64_t now = mono_ms();
        int active = (strcmp(st.state, "playing") == 0 || strcmp(st.state, "paused") == 0);

        // 1. IR remote control
        if (ir_fd >= 0 && (pfd.revents & POLLIN)) {
            struct input_event ev;
            while (read(ir_fd, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
                if (ev.type != EV_MSC || ev.code != MSC_SCAN) continue;
                uint32_t sc = (uint32_t)ev.value;
                const char *cmd = NULL;
                if (sc == IR_CODE_PLAY) cmd = "p";
                else if (sc == IR_CODE_NEXT) cmd = "n";
                else if (sc == IR_CODE_PREV) cmd = "b";
                if (!cmd) continue;
                if (sc == last_ir_code && (now - last_ir_ms) < 350) {
                    last_ir_ms = now;
                    continue;
                }
                last_ir_code = sc;
                last_ir_ms = now;
                if (active) send_spot_cmd(cmd);
            }
        }

        // 2. Stock touchscreen taps & seek slider via fiio_ui.log
        int want_resync = 0;
        tail_poll(&tail, &st, input_mode, &want_resync);
        if (want_resync && active && input_mode == 7) {
            meta_due_ms = now + 200;
            cover_due_ms = now + 450;
            last_cover_track[0] = '\0';
        }

        // 3. Poll K15 input mode every 1 s
        if (now - last_input_poll >= 1000) {
            last_input_poll = now;
            prev_input_mode = input_mode;
            int m = query_input_mode();
            if (m >= 0) input_mode = m;
            if (input_mode == 7 && prev_input_mode != 7 && active) {
                meta_due_ms = now + 250;
                cover_due_ms = now + 500;
                last_cover_track[0] = '\0';
            }
        }

        // 4. Poll librespot status file every 150 ms
        if (now - last_state_poll >= 150) {
            last_state_poll = now;
            prev_st = st;
            read_state(&st);
            active = (strcmp(st.state, "playing") == 0 || strcmp(st.state, "paused") == 0);

            if (strcmp(st.state, "playing") == 0 && strcmp(prev_st.state, "playing") != 0) {
                int m = query_input_mode();
                if (m >= 0) input_mode = m;
            }

            if (active) {
                clear_due_ms = 0;
                int has_meta = (st.title[0] != '\0');
                int meta_diff_prev = (strcmp(st.track, prev_st.track) != 0 ||
                                      strcmp(st.title, prev_st.title) != 0 ||
                                      strcmp(st.artist, prev_st.artist) != 0 ||
                                      st.duration_ms != prev_st.duration_ms);
                int meta_diff_pushed = (strcmp(st.track, pushed_st.track) != 0 ||
                                        strcmp(st.title, pushed_st.title) != 0 ||
                                        strcmp(st.artist, pushed_st.artist) != 0 ||
                                        st.duration_ms != pushed_st.duration_ms);
                int state_changed = (strcmp(st.state, pushed_st.state) != 0);
                int pos_jumped = (st.position_ms != prev_st.position_ms || st.at_ms != prev_st.at_ms);

                if (has_meta) {
                    if (meta_diff_prev) {
                        // Reset 300 ms debounce only on an actual new track change
                        meta_due_ms = now + 300;
                    } else if (meta_diff_pushed && meta_due_ms == 0) {
                        meta_due_ms = now + 100;
                    } else if (state_changed && meta_due_ms == 0) {
                        meta_due_ms = now + 80;
                    }
                }

                if (st.cover) {
                    struct stat csb;
                    if (stat(COVER_SRC, &csb) == 0 &&
                        (strcmp(last_cover_track, st.track) != 0 || csb.st_mtime != last_cover_mtime)) {
                        if (cover_due_ms == 0) cover_due_ms = now + 450;
                    }
                }

                if (pos_jumped && input_mode == 7 && meta_due_ms == 0 && now - last_ui_push_ms >= 150) {
                    uint32_t p = current_pos_ms(&st, now);
                    push_progress(p);
                    last_prog_sec = p / 1000;
                    last_prog_push = now;
                    last_ui_push_ms = now;
                }
            } else {
                // Grace period of 1500 ms before clearing UI (avoids transition flicker)
                meta_due_ms = 0;
                cover_due_ms = 0;
                if (ui_showing_spotify && clear_due_ms == 0) {
                    clear_due_ms = now + 1500;
                }
            }
        }

        // 5. Execute debounced UI pushes (never closer than 150 ms apart)
        if (input_mode == 7 && (now - last_ui_push_ms) >= 150) {
            if (clear_due_ms != 0 && now >= clear_due_ms) {
                clear_due_ms = 0;
                push_media_info(&st);
                usleep(120000);
                push_cover(0);
                pushed_st = st;
                ui_showing_spotify = 0;
                last_cover_track[0] = '\0';
                last_cover_mtime = 0;
                last_ui_push_ms = mono_ms();
            } else if (meta_due_ms != 0 && now >= meta_due_ms && active) {
                meta_due_ms = 0;
                push_media_info(&st);
                pushed_st = st;
                ui_showing_spotify = 1;
                uint32_t p = current_pos_ms(&st, now);
                usleep(100000);
                push_progress(p);
                last_prog_sec = p / 1000;
                last_prog_push = mono_ms();
                last_ui_push_ms = last_prog_push;
                // Ensure cover update waits at least 250 ms after a202
                if (cover_due_ms != 0 && cover_due_ms < last_ui_push_ms + 250)
                    cover_due_ms = last_ui_push_ms + 250;
            } else if (cover_due_ms != 0 && now >= cover_due_ms && active) {
                cover_due_ms = 0;
                struct stat csb;
                if (st.cover && stat(COVER_SRC, &csb) == 0) {
                    push_cover(1);
                    last_cover_mtime = csb.st_mtime;
                    strncpy(last_cover_track, st.track, sizeof(last_cover_track) - 1);
                    last_cover_track[sizeof(last_cover_track) - 1] = '\0';
                    last_ui_push_ms = mono_ms();
                }
            }
        }

        // 6. Periodic 1-second progress tick while playing on Streaming input
        if (input_mode == 7 && ui_showing_spotify &&
            strcmp(st.state, "playing") == 0 &&
            meta_due_ms == 0 && cover_due_ms == 0 &&
            (now - last_prog_push) >= 900 && (now - last_ui_push_ms) >= 250) {
            uint32_t p = current_pos_ms(&st, now);
            uint32_t sec = p / 1000;
            if (sec != last_prog_sec) {
                push_progress(p);
                last_prog_sec = sec;
                last_prog_push = now;
                last_ui_push_ms = now;
            }
        }

        // 7. Periodic 5-minute maintenance: prune cached offline art/metadata >30 min & cap log
        if (last_maint_ms == 0 || (now - last_maint_ms) >= 300000ULL) {
            last_maint_ms = now;
            maintenance_tick();
        }
    }

    if (tail.fp) fclose(tail.fp);
    if (ir_fd >= 0) close(ir_fd);
    return 0;
}
