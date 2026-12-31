// v159 framebuffer geometry and per-page damage. Page zero belongs to FiiO.
#ifndef K15_FB_H
#define K15_FB_H
#include <stdint.h>
#include <stddef.h>

#define PANEL_W 240
#define PANEL_H 1020
#define SCR_W   1020
#define SCR_H   240
#define NPIX    (PANEL_W * PANEL_H)

typedef struct {
    int x0, y0, x1, y1;
    int any;
} fb_damage_t;

typedef struct {
    fb_damage_t damage[2];
} k15_fb_damage_t;

static inline void k15_damage_rect(k15_fb_damage_t *state, int x, int y, int w, int h) {
    if (w <= 0 || h <= 0) return;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = (x + w > SCR_W) ? SCR_W : (x + w);
    int y1 = (y + h > SCR_H) ? SCR_H : (y + h);
    if (x0 >= x1 || y0 >= y1) return;
    for (int p = 0; p < 2; p++) {
        if (!state->damage[p].any) {
            state->damage[p].x0 = x0; state->damage[p].y0 = y0;
            state->damage[p].x1 = x1; state->damage[p].y1 = y1;
            state->damage[p].any = 1;
        } else {
            if (x0 < state->damage[p].x0) state->damage[p].x0 = x0;
            if (y0 < state->damage[p].y0) state->damage[p].y0 = y0;
            if (x1 > state->damage[p].x1) state->damage[p].x1 = x1;
            if (y1 > state->damage[p].y1) state->damage[p].y1 = y1;
        }
    }
}

// Per-page double-buffered dirty-region 16x16 tiled 90-deg CCW rotation into /dev/fb0
static inline void k15_present(k15_fb_damage_t *state, const uint32_t *src_canvas,
                               uint32_t *fb_mem, int fb_nbuf, int *fb_cur,
                               int (*fb_pan)(int)) {
    if (!fb_mem || fb_nbuf < 1) return;
    int next = (fb_nbuf > 1) ? (*fb_cur ^ 1) : 0;
    fb_damage_t d = state->damage[next];
    if (!d.any) return;
    uint32_t *out = fb_mem + (size_t)(1 + next) * NPIX;
    const int TILE = 16;
    for (int tx = d.x0; tx < d.x1; tx += TILE) {
        int x_end = (tx + TILE < d.x1) ? (tx + TILE) : d.x1;
        for (int ty = d.y0; ty < d.y1; ty += TILE) {
            int y_end = (ty + TILE < d.y1) ? (ty + TILE) : d.y1;
            for (int sy = ty; sy < y_end; sy++) {
                const uint32_t *row = src_canvas + (size_t)sy * SCR_W;
                int dy = (SCR_H - 1) - sy;
                for (int sx = tx; sx < x_end; sx++) {
                    out[(size_t)sx * PANEL_W + dy] = row[sx];
                }
            }
        }
    }
    if (fb_pan(1 + next) == 0) {
        *fb_cur = next;
        state->damage[next].any = 0;
    } else {
        k15_damage_rect(state, 0, 0, SCR_W, SCR_H);
    }
}

#endif
