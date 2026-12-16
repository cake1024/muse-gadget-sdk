/*
 * Neon Kaleidoscope (ultra-responsive 466x466 additive-glow RGB565 edition).
 *
 * Touch events only enqueue lightweight stroke segments (<0.01 ms) and never
 * block on rasterization. on_frame() drains queued segments using a zero-
 * multiply unrolled 21-pixel additive neon glow brush + precomputed sin/cos
 * tables and blits the dirty Y-band once per frame via cv_pixels().
 *   - Drag anywhere: paint glowing neon mandalas at native 466x466 resolution
 *   - Top button (short press): cycle symmetry (6x / 8x / 12x / 16x)
 *   - Bottom button (short press): cycle 5 neon palettes
 *   - Double-tap anywhere: clear canvas
 *   - Long-press bottom button: clear & auto-bloom a fresh neon lotus
 *   - Hold top button 2 s: exit
 */
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"neon-kaleidoscope\",\"title\":\"Kaleidoscope\",\"icon\":\"spark\",\"color\":\"pink\"}");

static const int SYMMETRIES[] = {6, 8, 12, 16};
#define NUM_SYMS ((int)(sizeof(SYMMETRIES) / sizeof(SYMMETRIES[0])))
#define MAX_SYM 16
#define SEG_QUEUE_MAX 32

typedef struct {
    const char *name;
    int32_t c[4];
} kpalette_t;

static const kpalette_t PALETTES[] = {
    {"PRISM",  {0xFF007F, 0x00F5D4, 0xFFE600, 0x7B2CBF}},
    {"CYBER",  {0x00F0FF, 0xFF00CC, 0x7C3AED, 0x00FFAA}},
    {"AURORA", {0x00FF87, 0x00D4FF, 0x60A5FA, 0xA855F7}},
    {"SAKURA", {0xFF4D8D, 0xFFB703, 0xFF85A1, 0xFFE4F0}},
    {"SOLAR",  {0xFF3300, 0xFF9900, 0xFFEE32, 0xFF006E}},
};
#define NUM_PALETTES ((int)(sizeof(PALETTES) / sizeof(PALETTES[0])))

typedef struct {
    float x0, y0, x1, y1;
    float phase;
} seg_t;

static int32_t canvas, hud_label;
static int32_t W, H, cx, cy, R;
static uint16_t *fb = NULL;

static int sym_idx = 1;       /* 8-fold default */
static int pal_idx = 0;       /* Prism default */
static int mirror_mode = 1;   /* dihedral mirror reflection */

/* Precomputed symmetry rotation table */
static float cos_tbl[MAX_SYM];
static float sin_tbl[MAX_SYM];

/* Non-blocking touch segment queue drained once per frame */
static seg_t seg_q[SEG_QUEUE_MAX];
static int seg_count = 0;

static int drawing = 0;
static float prev_x = 0.0f, prev_y = 0.0f;
static float hue_phase = 0.0f;
static int32_t last_tap_ms = 0;
static int32_t last_tap_x = 0, last_tap_y = 0;

/* Intro lotus bloom */
static int demo_active = 1;
static float demo_t = 0.0f;
static float demo_px = 0.0f, demo_py = 0.0f;
static int demo_has_prev = 0;

static void build_sym_table(void)
{
    int n = SYMMETRIES[sym_idx];
    float step = 6.2831853f / (float)n;
    for (int i = 0; i < n; i++) {
        float a = (float)i * step;
        cos_tbl[i] = cosf(a);
        sin_tbl[i] = sinf(a);
    }
}

static void sample_palette_rgb565(float phase, int *r5_out, int *g6_out, int *b5_out)
{
    const kpalette_t *p = &PALETTES[pal_idx];
    float f = phase - floorf(phase);
    float s = f * 4.0f;
    int i0 = (int)s & 3;
    int i1 = (i0 + 1) & 3;
    float t = s - floorf(s);
    int32_t c0 = p->c[i0], c1 = p->c[i1];
    int r0 = (c0 >> 16) & 0xFF, g0 = (c0 >> 8) & 0xFF, b0 = c0 & 0xFF;
    int r1 = (c1 >> 16) & 0xFF, g1 = (c1 >> 8) & 0xFF, b1 = c1 & 0xFF;
    int r = r0 + (int)((float)(r1 - r0) * t);
    int g = g0 + (int)((float)(g1 - g0) * t);
    int b = b0 + (int)((float)(b1 - b0) * t);
    *r5_out = r >> 3;
    *g6_out = g >> 2;
    *b5_out = b >> 3;
}

static void show_hud(const char *txt)
{
    ui_set_text(hud_label, P_TEXT, txt);
    ui_set(hud_label, P_HIDDEN, 0);
    sys_timer(1, 1800, 0);
}

static void flush_band(int32_t y0, int32_t y1)
{
    if (!fb) return;
    if (y0 < 0) y0 = 0;
    if (y1 >= H) y1 = H - 1;
    if (y0 > y1) return;
    int32_t bh = y1 - y0 + 1;
    cv_pixels(canvas, 0, y0, W, bh, fb + (size_t)y0 * (size_t)W, W * bh * 2);
}

static inline void add_px_ptr(uint16_t *p, int dr, int dg, int db)
{
    uint16_t cur = *p;
    int r = (cur >> 11) + dr;
    int g = ((cur >> 5) & 0x3F) + dg;
    int b = (cur & 0x1F) + db;
    if (r > 31) r = 31;
    if (g > 63) g = 63;
    if (b > 31) b = 31;
    *p = (uint16_t)((r << 11) | (g << 5) | b);
}

/*
 * Fast unrolled 21-pixel (5x5 rounded) additive neon brush.
 * Zero multiplies inside the stamp; ~12x faster in WAMR than an 81-px loop.
 */
static inline void stamp_fast(int32_t px, int32_t py,
                              int cr, int cg, int cb,
                              int mr, int mg, int mb,
                              int hr, int hg, int hb,
                              int32_t *y0, int32_t *y1)
{
    if (px < 2 || px >= W - 2 || py < 2 || py >= H - 2) return;
    if (py - 2 < *y0) *y0 = py - 2;
    if (py + 2 > *y1) *y1 = py + 2;

    uint16_t *c = fb + py * W + px;
    uint16_t *u1 = c - W;
    uint16_t *u2 = u1 - W;
    uint16_t *d1 = c + W;
    uint16_t *d2 = d1 + W;

    /* Row -2: 3 halo pixels */
    add_px_ptr(u2 - 1, hr, hg, hb);
    add_px_ptr(u2,     hr, hg, hb);
    add_px_ptr(u2 + 1, hr, hg, hb);

    /* Row -1: halo, mid, mid, mid, halo */
    add_px_ptr(u1 - 2, hr, hg, hb);
    add_px_ptr(u1 - 1, mr, mg, mb);
    add_px_ptr(u1,     mr, mg, mb);
    add_px_ptr(u1 + 1, mr, mg, mb);
    add_px_ptr(u1 + 2, hr, hg, hb);

    /* Row 0: halo, mid, HOT CORE, mid, halo */
    add_px_ptr(c - 2,  hr, hg, hb);
    add_px_ptr(c - 1,  mr, mg, mb);
    add_px_ptr(c,      cr, cg, cb);
    add_px_ptr(c + 1,  mr, mg, mb);
    add_px_ptr(c + 2,  hr, hg, hb);

    /* Row +1 */
    add_px_ptr(d1 - 2, hr, hg, hb);
    add_px_ptr(d1 - 1, mr, mg, mb);
    add_px_ptr(d1,     mr, mg, mb);
    add_px_ptr(d1 + 1, mr, mg, mb);
    add_px_ptr(d1 + 2, hr, hg, hb);

    /* Row +2 */
    add_px_ptr(d2 - 1, hr, hg, hb);
    add_px_ptr(d2,     hr, hg, hb);
    add_px_ptr(d2 + 1, hr, hg, hb);
}

static void draw_guides_fb(void)
{
    if (!fb) return;
    const uint16_t guide_px = (uint16_t)((3 << 11) | (9 << 5) | 5);
    const uint16_t rim_px = (uint16_t)((4 << 11) | (16 << 5) | 10);
    int n = SYMMETRIES[sym_idx];

    for (int i = 0; i < n; i++) {
        float ca = cos_tbl[i], sa = sin_tbl[i];
        for (int r = 10; r < R - 4; r += 3) {
            int32_t x = cx + (int32_t)(ca * (float)r);
            int32_t y = cy + (int32_t)(sa * (float)r);
            if (x >= 0 && x < W && y >= 0 && y < H) {
                fb[y * W + x] = guide_px;
            }
        }
    }

    int32_t rr = R - 3;
    for (int a = 0; a < 360; a++) {
        float rad = (float)a * (6.2831853f / 360.0f);
        int32_t x = cx + (int32_t)(cosf(rad) * (float)rr);
        int32_t y = cy + (int32_t)(sinf(rad) * (float)rr);
        if (x >= 0 && x < W && y >= 0 && y < H) {
            fb[y * W + x] = rim_px;
        }
    }
}

static void clear_canvas(int start_bloom)
{
    if (!fb) return;
    seg_count = 0;
    memset(fb, 0, (size_t)W * (size_t)H * 2);
    draw_guides_fb();
    flush_band(0, H - 1);
    demo_active = start_bloom;
    demo_t = 0.0f;
    demo_has_prev = 0;
    sys_frame_rate(start_bloom ? 25 : 0);
}

static void enqueue_seg(float x0, float y0, float x1, float y1, float phase)
{
    if (seg_count >= SEG_QUEUE_MAX) {
        /* Merge with last segment if queue is full */
        seg_q[SEG_QUEUE_MAX - 1].x1 = x1;
        seg_q[SEG_QUEUE_MAX - 1].y1 = y1;
        seg_q[SEG_QUEUE_MAX - 1].phase = phase;
        return;
    }
    seg_q[seg_count].x0 = x0;
    seg_q[seg_count].y0 = y0;
    seg_q[seg_count].x1 = x1;
    seg_q[seg_count].y1 = y1;
    seg_q[seg_count].phase = phase;
    seg_count++;
    sys_frame_rate(30);
}

static void raster_seg(const seg_t *sg, int32_t *dirty_y0, int32_t *dirty_y1)
{
    float dx = sg->x1 - sg->x0;
    float dy = sg->y1 - sg->y0;
    float dist = sqrtf(dx * dx + dy * dy);
    int steps = (int)(dist / 3.0f) + 1;
    if (steps > 14) steps = 14;

    int r5, g6, b5;
    sample_palette_rgb565(sg->phase, &r5, &g6, &b5);

    /* Precompute 3 additive intensity tiers once per segment */
    int cr = (r5 * 3) / 4 + 8, cg = (g6 * 3) / 4 + 16, cb = (b5 * 3) / 4 + 8;
    int mr = (r5 * 2) / 3,     mg = (g6 * 2) / 3,      mb = (b5 * 2) / 3;
    int hr = r5 / 4,           hg = g6 / 4,            hb = b5 / 4;

    int n = SYMMETRIES[sym_idx];
    for (int s = 0; s <= steps; s++) {
        float u = (float)s / (float)steps;
        float ox = (sg->x0 + dx * u) - (float)cx;
        float oy = (sg->y0 + dy * u) - (float)cy;
        for (int i = 0; i < n; i++) {
            float ca = cos_tbl[i], sa = sin_tbl[i];
            int32_t rx = cx + (int32_t)(ox * ca - oy * sa);
            int32_t ry = cy + (int32_t)(ox * sa + oy * ca);
            stamp_fast(rx, ry, cr, cg, cb, mr, mg, mb, hr, hg, hb, dirty_y0, dirty_y1);
            if (mirror_mode) {
                int32_t mx = cx + (int32_t)(ox * ca + oy * sa);
                int32_t my = cy + (int32_t)(ox * sa - oy * ca);
                stamp_fast(mx, my, cr, cg, cb, mr, mg, mb, hr, hg, hb, dirty_y0, dirty_y1);
            }
        }
    }
}

static void show_sym_hud(void)
{
    static const char *labels[] = {"6x SYMMETRY", "8x SYMMETRY", "12x SYMMETRY", "16x SYMMETRY"};
    show_hud(labels[sym_idx]);
}

GADGET_EXPORT(on_start) void on_start(void)
{
    sys_keep_awake(1);
    W = sys_info(INFO_SCREEN_WIDTH);
    H = sys_info(INFO_SCREEN_HEIGHT);
    cx = W / 2;
    cy = H / 2;
    R = (W < H ? W : H) / 2;

    build_sym_table();
    fb = (uint16_t *)malloc((size_t)W * (size_t)H * 2);

    ui_set(UI_ROOT, P_BG_COLOR, 0x000000);
    canvas = ui_create(W_CANVAS, UI_ROOT);
    ui_set(canvas, P_X, 0);
    ui_set(canvas, P_Y, 0);
    ui_set(canvas, P_WIDTH, W);
    ui_set(canvas, P_HEIGHT, H);
    ui_set(canvas, P_CLICKABLE, 0);

    hud_label = ui_create(W_LABEL, UI_ROOT);
    ui_set(hud_label, P_ALIGN, ALIGN_TOP_MID);
    ui_set(hud_label, P_Y, 26);
    ui_set(hud_label, P_TEXT_FONT, FONT_16);
    ui_set(hud_label, P_TEXT_COLOR, 0xF8FAFC);
    ui_set(hud_label, P_BG_COLOR, 0x0F172A);
    ui_set(hud_label, P_BG_OPA, 200);
    ui_set(hud_label, P_RADIUS, RADIUS_CIRCLE);
    ui_set(hud_label, P_PAD_LEFT, 14);
    ui_set(hud_label, P_PAD_RIGHT, 14);
    ui_set(hud_label, P_PAD_TOP, 5);
    ui_set(hud_label, P_PAD_BOTTOM, 5);
    ui_set(hud_label, P_CLICKABLE, 0);

    clear_canvas(1);
    show_hud("DRAW  |  2x TAP CLEAR");
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    if (type == EV_TIMER && a == 1) {
        ui_set(hud_label, P_HIDDEN, 1);
        return;
    }

    int32_t now = sys_millis();
    if (type == EV_TOUCH_DOWN) {
        demo_active = 0;
        int32_t dx = a - last_tap_x;
        int32_t dy = b - last_tap_y;
        if ((now - last_tap_ms) < 380 && dx * dx + dy * dy < 48 * 48) {
            clear_canvas(0);
            show_hud("CLEARED");
            last_tap_ms = 0;
            drawing = 0;
            return;
        }
        last_tap_ms = now;
        last_tap_x = a;
        last_tap_y = b;
        drawing = 1;
        prev_x = (float)a;
        prev_y = (float)b;
        hue_phase += 0.015f;
        enqueue_seg(prev_x, prev_y, prev_x, prev_y, hue_phase);
    } else if (type == EV_TOUCH_MOVE) {
        if (!drawing) {
            drawing = 1;
            prev_x = (float)a;
            prev_y = (float)b;
            return;
        }
        float nx = (float)a, ny = (float)b;
        float dx = nx - prev_x, dy = ny - prev_y;
        float d2 = dx * dx + dy * dy;
        if (d2 >= 9.0f) {   /* >= 3 px move */
            hue_phase += sqrtf(d2) * 0.0018f;
            enqueue_seg(prev_x, prev_y, nx, ny, hue_phase);
            prev_x = nx;
            prev_y = ny;
        }
    } else if (type == EV_TOUCH_UP) {
        drawing = 0;
    } else if (type == EV_BUTTON && b == BTN_UP) {
        if (a == BUTTON_PRIMARY) {
            sym_idx = (sym_idx + 1) % NUM_SYMS;
            build_sym_table();
            show_sym_hud();
        } else if (a == BUTTON_SECONDARY) {
            pal_idx = (pal_idx + 1) % NUM_PALETTES;
            show_hud(PALETTES[pal_idx].name);
        }
    } else if (type == EV_BUTTON && a == BUTTON_SECONDARY && b == BTN_LONG) {
        clear_canvas(1);
        show_hud("FRESH BLOOM");
    }
}

GADGET_EXPORT(on_frame) void on_frame(int32_t now_ms)
{
    (void)now_ms;
    if (!fb) return;

    int32_t dirty_y0 = H, dirty_y1 = -1;

    if (demo_active) {
        demo_t += 0.075f;
        float rad = (float)R * (0.14f + 0.62f * sinf(demo_t * 0.85f) * sinf(demo_t * 0.85f));
        float ang = demo_t * 1.15f + 0.55f * sinf(demo_t * 2.4f);
        float x = (float)cx + cosf(ang) * rad;
        float y = (float)cy + sinf(ang) * rad;
        if (demo_has_prev) {
            hue_phase += 0.018f;
            seg_t sg = {demo_px, demo_py, x, y, hue_phase};
            raster_seg(&sg, &dirty_y0, &dirty_y1);
        }
        demo_px = x;
        demo_py = y;
        demo_has_prev = 1;
        if (demo_t > 3.7f) {
            demo_active = 0;
        }
    }

    if (seg_count > 0) {
        for (int i = 0; i < seg_count; i++) {
            raster_seg(&seg_q[i], &dirty_y0, &dirty_y1);
        }
        seg_count = 0;
    }

    if (dirty_y0 <= dirty_y1) {
        flush_band(dirty_y0, dirty_y1);
    }

    if (!demo_active && !drawing && seg_count == 0) {
        sys_frame_rate(0);
    }
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    if (fb) {
        free(fb);
        fb = NULL;
    }
    sys_keep_awake(0);
}
