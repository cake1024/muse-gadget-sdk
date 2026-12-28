/*
 * Neon Dice: multi-polyhedral visual dice roller for round high-DPI AMOLED.
 *
 * Supports two selectable visual themes (saved across launches):
 *   - NEON: Classic high-contrast glowing neon wireframe dice on pure black AMOLED.
 *   - KIDS: Cozy pastel twilight palette inspired by Tempo Buddy, featuring
 *           Pip the Dice Cat (3 embedded 104x104 transparent PNG expressions:
 *           idle, rolling, celebrating), plump pastel toy dice with candy pips,
 *           encouraging kid-friendly banners, and cheerful chimes.
 *
 * Controls:
 *   - Shake device or Tap screen: roll dice!
 *   - Tap theme pill (top right) or Bottom button long press: switch theme (NEON / KIDS)
 *   - Top button (short press) or Swipe Left/Right: change die type
 *       (D6 -> D20 -> D4 -> D8 -> D10 -> D12 -> D100)
 *   - Bottom button (short press) or Swipe Up/Down: change dice count (1x..4x)
 *   - Hold top button 2 s: exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"
#include "assets.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"neon-dice\",\"title\":\"Neon Dice\",\"icon\":\"dice\",\"color\":\"orange\",\"uses\":[\"accel\",\"speaker\"]}");

#define PI_F 3.14159265f
#define TWO_PI 6.28318530f

#define MAX_DICE 4
#define MAX_SPARKS 14
#define MAX_PIPS 6
#define HIST_LEN 4

/* Themes */
#define THEME_NEON 0
#define THEME_KIDS 1
#define NUM_THEMES 2

/* Cozy soft pastel palette for KIDS theme (AMOLED-friendly, no harsh white glare) */
#define KIDS_BG          0x594A82 /* dusty pastel lavender outer ring */
#define KIDS_INNER_DISC  0x7664A3 /* soft pastel lilac center disc */
#define KIDS_CARD_LIGHT  0xEADCC8 /* warm oat-cream D6 die body */
#define KIDS_CARD_TINT   0x5E4E88 /* cozy lilac cushion for polyhedra */
#define KIDS_BTN_BG      0x5A4B84 /* soft pastel plum pill fill */
#define KIDS_BTN_PRESS   0x9A7EC9 /* lighter lavender pressed fill */
#define KIDS_INK         0x4A2C1D /* warm cocoa-brown ink (on oat-cream D6) */
#define KIDS_CREAM       0xFFF0D9 /* soft warm cream text (on pastel lilac) */
#define KIDS_MUTED       0xDCD0F5 /* soft pastel lavender secondary text */
#define KIDS_GOLD        0xFFE082 /* warm butter gold */
#define KIDS_PINK        0xFF8FAB /* soft bubblegum pink */
#define KIDS_PINK_SOFT   0xFFB3C6 /* blush pink */
#define KIDS_MINT        0x86EFAC /* soft pastel mint */
#define KIDS_PEACH       0xFFAD87 /* soft pastel peach */
#define KIDS_PURPLE      0xE9D5FF /* soft pastel lilac highlight */

/* Candy colors for D6 pips in KIDS theme */
static const int32_t KIDS_PIP_COLORS[MAX_PIPS] = {
    0xFF6B9D, /* bubblegum pink */
    0xFF8A5B, /* peach */
    0x4ADE80, /* mint */
    0x38BDF8, /* sky */
    0xA78BFA, /* lavender */
    0xF59E0B, /* warm honey */
};

typedef enum {
    BUDDY_IDLE = 0,
    BUDDY_ROLL = 1,
    BUDDY_CHEER = 2,
} buddy_expr_t;

typedef struct {
    int sides;
    const char *label;
    int32_t neon_col;
    int32_t neon_glow;
    int32_t kids_col;
    int32_t kids_glow;
    int shape;   /* 0=tri(D4), 1=sq(D6), 2=diamond(D8), 3=kite(D10), 4=pent(D12), 5=hex(D20), 6=ring(D100) */
    float base_hz;
} die_type_t;

static const die_type_t DIE_TYPES[] = {
    {6,   "D6",   0x00F0FF, 0x0EA5E9, 0xFF8FAB, 0xFFB3C6, 1, 1180.0f},
    {20,  "D20",  0xFF2E93, 0xA855F7, 0xFFD166, 0xFFE599, 5, 920.0f},
    {4,   "D4",   0xFF5400, 0xEF4444, 0xFF9E7D, 0xFFC2AD, 0, 1520.0f},
    {8,   "D8",   0x00FFAA, 0x10B981, 0x6EE7B7, 0xA7F3D0, 2, 1320.0f},
    {10,  "D10",  0xFFD166, 0xF59E0B, 0x7DD3FC, 0xBAE6FD, 3, 1060.0f},
    {12,  "D12",  0xA855F7, 0x7C3AED, 0xD8B4FE, 0xE9D5FF, 4, 980.0f},
    {100, "D100", 0x38BDF8, 0x2563EB, 0x93C5FD, 0xBFDBFE, 6, 1400.0f},
};
#define NUM_DIE_TYPES ((int)(sizeof(DIE_TYPES) / sizeof(DIE_TYPES[0])))

typedef struct {
    int32_t obj;
    float x, y, vx, vy, life;
} spark_t;

/* Persistent user preferences */
#define SAVE_MAGIC 0x44494345u /* "DICE" */
typedef struct {
    uint32_t magic;
    int32_t theme_idx;
} prefs_data_t;

static prefs_data_t load_buf;
static int32_t load_op = -1;
static int prefs_dirty = 0;

static int32_t W, H, cx, cy, R;
static int32_t bg_disc, rim_arc, shock_arc;
static int32_t mode_lbl, btn_theme, theme_lbl, total_lbl, hist_lbl, banner_lbl;
static int32_t buddy_img[3];
static int32_t buddy_base_y = 66;
static int32_t die_card[MAX_DICE];
static int32_t poly_outer[MAX_DICE], poly_inner[MAX_DICE], num_lbl[MAX_DICE];
static int32_t pips[MAX_PIPS];
static spark_t sparks[MAX_SPARKS];

static int theme_idx = THEME_NEON;
static int type_idx = 0;      /* D6 default */
static int die_count = 1;     /* 1..4 */
static int values[MAX_DICE] = {6, 1, 1, 1};
static int disp_vals[MAX_DICE] = {6, 1, 1, 1};
static int history[HIST_LEN];
static int hist_count = 0;

/* Roll & mascot animation state */
static int rolling = 0;
static float roll_t = 0.0f;
static float roll_dur = 0.82f;
static float next_flicker = 0.0f;
static float base_angle[MAX_DICE];
static float spin_vel[MAX_DICE];
static float shock_t = 0.0f;
static int32_t banner_until_ms = 0;
static int32_t last_frame_ms = 0;

static buddy_expr_t buddy_expr = BUDDY_IDLE;
static int32_t buddy_until_ms = 0;
static float buddy_bounce_t = 0.0f;

/* Touch tap vs swipe & button long-press tracking */
static int32_t down_x = 0, down_y = 0, down_ms = 0;
static int swiped = 0;
static int sec_long_handled = 0;

/* IMU shake detection & speaker audio */
static int32_t accel_dev = -1;
static int32_t speaker_dev = -1;
static int32_t last_shake_ms = 0;

static uint32_t rng_state = 0xD1CE2026u;

static uint32_t xorshift(void)
{
    uint32_t x = rng_state ^ (uint32_t)sys_random();
    if (!x) x = 0xD1CE5555u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static int roll_one(int sides)
{
    return (int)(xorshift() % (uint32_t)sides) + 1;
}

static float rand_range(float lo, float hi)
{
    return lo + (hi - lo) * ((float)(xorshift() & 1023u) / 1023.0f);
}

static int32_t die_color(const die_type_t *dt)
{
    return (theme_idx == THEME_KIDS) ? dt->kids_col : dt->neon_col;
}

static int32_t die_glow(const die_type_t *dt)
{
    return (theme_idx == THEME_KIDS) ? dt->kids_glow : dt->neon_glow;
}

static void save_prefs(void)
{
    prefs_data_t pd;
    pd.magic = SAVE_MAGIC;
    pd.theme_idx = theme_idx;
    state_save("prefs", &pd, (int32_t)sizeof(pd));
    prefs_dirty = 0;
}

static void play_tone(float hz, float ms, float vol)
{
    if (speaker_dev <= 0) return;
    if (hz < 100.0f) hz = 100.0f;
    if (hz > 7600.0f) hz = 7600.0f;
    if (ms < 1.0f) ms = 1.0f;
    if (ms > 2000.0f) ms = 2000.0f;
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 100.0f) vol = 100.0f;
    float p[3] = {hz, ms, vol};
    dev_call(speaker_dev, DEV_SPEAKER_TONE, p, (int32_t)sizeof(p), "");
}

static void play_gap(float ms)
{
    play_tone(440.0f, ms, 0.0f);
}

static void play_roll_start(void)
{
    if (theme_idx == THEME_KIDS) {
        /* Playful upbeat marimba hop */
        play_tone(523.3f, 22.0f, 68.0f);
        play_gap(12.0f);
        play_tone(659.3f, 22.0f, 66.0f);
        play_gap(12.0f);
        play_tone(784.0f, 24.0f, 64.0f);
        return;
    }
    float base = DIE_TYPES[type_idx].base_hz;
    play_tone(base * rand_range(0.95f, 1.15f), 14.0f, 74.0f);
    play_gap(18.0f);
    play_tone(base * rand_range(1.12f, 1.34f), 12.0f, 64.0f);
    if (die_count >= 2) {
        play_gap(14.0f);
        play_tone(base * rand_range(0.84f, 1.02f), 11.0f, 58.0f);
    }
}

static void play_roll_tick(float u)
{
    if (theme_idx == THEME_KIDS) {
        /* Gentle wooden xylophone rattle in pentatonic scale */
        static const float penta[5] = {523.3f, 587.3f, 659.3f, 784.0f, 880.0f};
        float hz = penta[xorshift() % 5u];
        float vol = 56.0f - u * 20.0f;
        play_tone(hz, 16.0f + u * 6.0f, vol);
        return;
    }
    float base = DIE_TYPES[type_idx].base_hz;
    float vol = 68.0f - u * 26.0f;
    float ms = 12.0f + u * 6.0f;
    play_tone(base * rand_range(0.78f, 1.36f), ms, vol);
    if (die_count > 1 && u < 0.78f) {
        play_gap(rand_range(13.0f, 22.0f));
        play_tone(base * rand_range(0.82f, 1.42f), 11.0f + u * 4.0f, vol * 0.78f);
    }
}

static void play_roll_land(int has_nat20, int has_nat1, int all_max)
{
    if (theme_idx == THEME_KIDS) {
        if (has_nat20 || all_max) {
            /* Bright joyful kids fanfare: C5 -> E5 -> G5 -> C6 */
            play_tone(523.3f, 58.0f, 66.0f);
            play_tone(659.3f, 58.0f, 70.0f);
            play_tone(784.0f, 58.0f, 74.0f);
            play_tone(1046.5f, 155.0f, 80.0f);
        } else if (has_nat1) {
            /* Cute playful "boing-boop" */
            play_tone(493.9f, 70.0f, 58.0f);
            play_gap(14.0f);
            play_tone(392.0f, 110.0f, 54.0f);
        } else {
            /* Warm happy two-note chime */
            play_tone(659.3f, 36.0f, 58.0f);
            play_gap(10.0f);
            play_tone(880.0f, 64.0f, 62.0f);
        }
        return;
    }

    float base = DIE_TYPES[type_idx].base_hz;
    /* Solid table settle + tiny bounce */
    play_tone(base * 0.72f, 18.0f, 75.0f);
    play_gap(22.0f);
    play_tone(base * 1.12f, 11.0f, 44.0f);
    play_gap(26.0f);

    if (has_nat20) {
        /* Triumphant neon arpeggio: C6 -> E6 -> G6 -> C7 */
        play_tone(1046.5f, 68.0f, 68.0f);
        play_tone(1318.5f, 68.0f, 72.0f);
        play_tone(1568.0f, 68.0f, 76.0f);
        play_tone(2093.0f, 175.0f, 82.0f);
    } else if (has_nat1) {
        /* Descending critical-fail drop */
        play_tone(523.3f, 95.0f, 66.0f);
        play_gap(14.0f);
        play_tone(466.2f, 95.0f, 62.0f);
        play_gap(14.0f);
        play_tone(392.0f, 195.0f, 58.0f);
    } else if (all_max) {
        /* Bright double-sparkle for rolling max value */
        play_tone(1318.5f, 55.0f, 58.0f);
        play_tone(1760.0f, 110.0f, 64.0f);
    } else {
        /* Crisp settle chime */
        play_tone(base * 1.25f, 48.0f, 46.0f);
    }
}

static char *put_int(char *p, int v)
{
    char tmp[12];
    int n = 0;
    if (v < 0) { *p++ = '-'; v = -v; }
    if (v == 0) { *p++ = '0'; return p; }
    while (v > 0 && n < 11) {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0) *p++ = tmp[--n];
    return p;
}

static char *put_str(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
}

static int32_t make_arc(int32_t diam, int32_t width, int32_t color, int32_t opa)
{
    int32_t a = ui_create(W_ARC, UI_ROOT);
    ui_set(a, P_WIDTH, diam);
    ui_set(a, P_HEIGHT, diam);
    ui_set(a, P_ALIGN, ALIGN_CENTER);
    ui_set(a, P_CLICKABLE, 0);
    ui_set(a, P_ARC_OPA, OPA_TRANSP);
    ui_set(a, P_START_ANGLE, 0);
    ui_set(a, P_END_ANGLE, 360);
    ui_style(a, PART_INDICATOR, P_ARC_WIDTH, width);
    ui_style(a, PART_INDICATOR, P_ARC_COLOR, color);
    ui_style(a, PART_INDICATOR, P_ARC_OPA, opa);
    ui_style(a, PART_KNOB, P_BG_OPA, OPA_TRANSP);
    return a;
}

static int32_t make_dot(int32_t size, int32_t color, int32_t opa)
{
    int32_t o = ui_create(W_OBJ, UI_ROOT);
    ui_set(o, P_WIDTH, size);
    ui_set(o, P_HEIGHT, size);
    ui_set(o, P_RADIUS, RADIUS_CIRCLE);
    ui_set(o, P_BG_COLOR, color);
    ui_set(o, P_BG_OPA, opa);
    ui_set(o, P_BORDER_WIDTH, 0);
    ui_set(o, P_SCROLLABLE, 0);
    ui_set(o, P_CLICKABLE, 0);
    return o;
}

static void set_buddy_expr(buddy_expr_t e, int32_t now_ms, int32_t hold_ms)
{
    buddy_expr = e;
    buddy_until_ms = (hold_ms > 0) ? (now_ms + hold_ms) : 0;
    int show = (theme_idx == THEME_KIDS);
    for (int i = 0; i < 3; i++) {
        ui_set(buddy_img[i], P_HIDDEN, (show && i == (int)e) ? 0 : 1);
    }
}

static void die_slot_center(int idx, int count, float *ox, float *oy, float *rad)
{
    if (theme_idx == THEME_KIDS) {
        /* Shifted slightly below Pip the Dice Cat so mascot and dice never overlap */
        float base_y = (float)cy + 40.0f;
        if (count == 1) {
            *ox = (float)cx;
            *oy = base_y;
            *rad = (float)R * 0.34f;
        } else if (count == 2) {
            float off = (float)R * 0.34f;
            *ox = (float)cx + (idx == 0 ? -off : off);
            *oy = base_y;
            *rad = (float)R * 0.25f;
        } else if (count == 3) {
            float offx = (float)R * 0.31f;
            float offy = (float)R * 0.19f;
            if (idx == 0) { *ox = (float)cx; *oy = base_y - offy; }
            else if (idx == 1) { *ox = (float)cx - offx; *oy = base_y + offy; }
            else { *ox = (float)cx + offx; *oy = base_y + offy; }
            *rad = (float)R * 0.195f;
        } else {
            float offx = (float)R * 0.25f;
            float offy = (float)R * 0.20f;
            *ox = (float)cx + ((idx & 1) ? offx : -offx);
            *oy = base_y + ((idx & 2) ? offy : -offy);
            *rad = (float)R * 0.185f;
        }
        return;
    }

    if (count == 1) {
        *ox = (float)cx;
        *oy = (float)cy - 4.0f;
        *rad = (float)R * 0.44f;
    } else if (count == 2) {
        float off = (float)R * 0.37f;
        *ox = (float)cx + (idx == 0 ? -off : off);
        *oy = (float)cy - 6.0f;
        *rad = (float)R * 0.30f;
    } else if (count == 3) {
        float offx = (float)R * 0.36f;
        float offy = (float)R * 0.25f;
        if (idx == 0) { *ox = (float)cx; *oy = (float)cy - offy - 6.0f; }
        else if (idx == 1) { *ox = (float)cx - offx; *oy = (float)cy + offy - 6.0f; }
        else { *ox = (float)cx + offx; *oy = (float)cy + offy - 6.0f; }
        *rad = (float)R * 0.25f;
    } else {
        float off = (float)R * 0.31f;
        *ox = (float)cx + ((idx & 1) ? off : -off);
        *oy = (float)cy + ((idx & 2) ? off : -off) - 6.0f;
        *rad = (float)R * 0.24f;
    }
}

/* Build polygon vertices for the selected polyhedral die shape */
static void update_die_polygon(int idx, float x, float y, float rad, float angle, int shape, int32_t col, int32_t glow)
{
    float vx[12], vy[12];
    int n = 0;

    if (shape == 0) { /* D4 triangle */
        n = 3;
        for (int i = 0; i < 3; i++) {
            float a = angle - PI_F * 0.5f + (float)i * (TWO_PI / 3.0f);
            vx[i] = cosf(a) * rad * 1.08f;
            vy[i] = sinf(a) * rad * 1.08f;
        }
    } else if (shape == 1) { /* D6 rounded-feel octagon/square */
        n = 8;
        float c = rad * 0.84f;
        float b = rad * 0.54f;
        float raw[8][2] = {
            {-b,-c},{b,-c},{c,-b},{c,b},{b,c},{-b,c},{-c,b},{-c,-b}
        };
        float ca = cosf(angle), sa = sinf(angle);
        for (int i = 0; i < 8; i++) {
            vx[i] = raw[i][0] * ca - raw[i][1] * sa;
            vy[i] = raw[i][0] * sa + raw[i][1] * ca;
        }
    } else if (shape == 2) { /* D8 diamond */
        n = 4;
        float raw[4][2] = {{0, -rad * 1.06f}, {rad * 0.88f, 0}, {0, rad * 1.06f}, {-rad * 0.88f, 0}};
        float ca = cosf(angle), sa = sinf(angle);
        for (int i = 0; i < 4; i++) {
            vx[i] = raw[i][0] * ca - raw[i][1] * sa;
            vy[i] = raw[i][0] * sa + raw[i][1] * ca;
        }
    } else if (shape == 3) { /* D10 kite */
        n = 4;
        float raw[4][2] = {{0, -rad * 1.08f}, {rad * 0.90f, -rad * 0.14f}, {0, rad * 1.05f}, {-rad * 0.90f, -rad * 0.14f}};
        float ca = cosf(angle), sa = sinf(angle);
        for (int i = 0; i < 4; i++) {
            vx[i] = raw[i][0] * ca - raw[i][1] * sa;
            vy[i] = raw[i][0] * sa + raw[i][1] * ca;
        }
    } else if (shape == 4) { /* D12 pentagon */
        n = 5;
        for (int i = 0; i < 5; i++) {
            float a = angle - PI_F * 0.5f + (float)i * (TWO_PI / 5.0f);
            vx[i] = cosf(a) * rad;
            vy[i] = sinf(a) * rad;
        }
    } else if (shape == 5) { /* D20 hexagon */
        n = 6;
        for (int i = 0; i < 6; i++) {
            float a = angle - PI_F * 0.5f + (float)i * (TWO_PI / 6.0f);
            vx[i] = cosf(a) * rad;
            vy[i] = sinf(a) * rad;
        }
    } else { /* D100 decagon tech ring */
        n = 10;
        for (int i = 0; i < 10; i++) {
            float a = angle + (float)i * (TWO_PI / 10.0f);
            vx[i] = cosf(a) * rad;
            vy[i] = sinf(a) * rad;
        }
    }

    int32_t pts[24];
    for (int i = 0; i <= n; i++) {
        int k = (i == n) ? 0 : i;
        pts[i * 2] = (int32_t)(x + vx[k]);
        pts[i * 2 + 1] = (int32_t)(y + vy[k]);
    }

    ui_set(poly_outer[idx], P_HIDDEN, 0);
    ui_set(poly_outer[idx], P_LINE_COLOR, glow);
    ui_line_points(poly_outer[idx], pts, (n + 1) * 8);

    /* Crisp inner facet polygon (scaled 0.87x) */
    int32_t ipts[24];
    for (int i = 0; i <= n; i++) {
        int k = (i == n) ? 0 : i;
        ipts[i * 2] = (int32_t)(x + vx[k] * 0.87f);
        ipts[i * 2 + 1] = (int32_t)(y + vy[k] * 0.87f);
    }
    ui_set(poly_inner[idx], P_HIDDEN, 0);
    ui_set(poly_inner[idx], P_LINE_COLOR, col);
    ui_line_points(poly_inner[idx], ipts, (n + 1) * 8);
}

static void update_d6_pips(float x, float y, float rad, float angle, int val, int32_t border_col)
{
    static const int8_t layouts[6][6][2] = {
        {{0,0}, {9,9}, {9,9}, {9,9}, {9,9}, {9,9}},                     /* 1 */
        {{-1,-1}, {1,1}, {9,9}, {9,9}, {9,9}, {9,9}},                   /* 2 */
        {{-1,-1}, {0,0}, {1,1}, {9,9}, {9,9}, {9,9}},                   /* 3 */
        {{-1,-1}, {1,-1}, {-1,1}, {1,1}, {9,9}, {9,9}},                 /* 4 */
        {{-1,-1}, {1,-1}, {0,0}, {-1,1}, {1,1}, {9,9}},                 /* 5 */
        {{-1,-1}, {1,-1}, {-1,0}, {1,0}, {-1,1}, {1,1}},                /* 6 */
    };
    if (val < 1 || val > 6) val = 1;
    int is_kids = (theme_idx == THEME_KIDS);
    int32_t sz = is_kids ? 22 : 20;
    float sp = rad * (is_kids ? 0.42f : 0.38f);
    float ca = cosf(angle), sa = sinf(angle);
    for (int i = 0; i < MAX_PIPS; i++) {
        int8_t lx = layouts[val - 1][i][0];
        int8_t ly = layouts[val - 1][i][1];
        if (lx == 9) {
            ui_set(pips[i], P_HIDDEN, 1);
            continue;
        }
        float px = (float)lx * sp;
        float py = (float)ly * sp;
        float rx = x + px * ca - py * sa;
        float ry = y + px * sa + py * ca;
        ui_set(pips[i], P_HIDDEN, 0);
        ui_set(pips[i], P_WIDTH, sz);
        ui_set(pips[i], P_HEIGHT, sz);
        if (is_kids) {
            ui_set(pips[i], P_BG_COLOR, KIDS_PIP_COLORS[i]);
            ui_set(pips[i], P_BORDER_WIDTH, 2);
            ui_set(pips[i], P_BORDER_COLOR, 0x5A3523);
            ui_set(pips[i], P_BORDER_OPA, 160);
        } else {
            ui_set(pips[i], P_BG_COLOR, 0xFFFFFF);
            ui_set(pips[i], P_BORDER_WIDTH, 4);
            ui_set(pips[i], P_BORDER_COLOR, border_col);
            ui_set(pips[i], P_BORDER_OPA, 230);
        }
        ui_set(pips[i], P_X, (int32_t)rx - sz / 2);
        ui_set(pips[i], P_Y, (int32_t)ry - sz / 2);
    }
}

static void hide_all_pips(void)
{
    for (int i = 0; i < MAX_PIPS; i++) {
        ui_set(pips[i], P_HIDDEN, 1);
    }
}

static void spawn_sparks(float x, float y, int32_t col, int count)
{
    int is_kids = (theme_idx == THEME_KIDS);
    int spawned = 0;
    for (int i = 0; i < MAX_SPARKS && spawned < count; i++) {
        if (sparks[i].life > 0.0f) continue;
        float ang = ((float)(xorshift() & 1023u) / 1024.0f) * TWO_PI;
        float spd = 100.0f + (float)(xorshift() % 175u);
        sparks[i].x = x;
        sparks[i].y = y;
        sparks[i].vx = cosf(ang) * spd;
        sparks[i].vy = sinf(ang) * spd;
        sparks[i].life = 0.45f + 0.25f * ((float)(xorshift() & 255u) / 255.0f);
        int32_t scol = is_kids ? KIDS_PIP_COLORS[spawned % MAX_PIPS] : col;
        int32_t ssz = is_kids ? 10 : 8;
        ui_set(sparks[i].obj, P_WIDTH, ssz);
        ui_set(sparks[i].obj, P_HEIGHT, ssz);
        ui_set(sparks[i].obj, P_BG_COLOR, scol);
        ui_set(sparks[i].obj, P_HIDDEN, 0);
        ui_set(sparks[i].obj, P_X, (int32_t)x - ssz / 2);
        ui_set(sparks[i].obj, P_Y, (int32_t)y - ssz / 2);
        spawned++;
    }
}

static void show_banner(const char *txt, int32_t col, int32_t now_ms)
{
    ui_set_text(banner_lbl, P_TEXT, txt);
    ui_set(banner_lbl, P_TEXT_COLOR, col);
    ui_set(banner_lbl, P_HIDDEN, 0);
    banner_until_ms = now_ms + 1700;
}

static void update_labels(void)
{
    const die_type_t *dt = &DIE_TYPES[type_idx];
    int is_kids = (theme_idx == THEME_KIDS);
    int32_t col = die_color(dt);
    int32_t glow = die_glow(dt);

    char buf[24];
    char *p = put_int(buf, die_count);
    p = put_str(p, "x ");
    p = put_str(p, dt->label);
    *p = 0;
    ui_set_text(mode_lbl, P_TEXT, buf);
    ui_set(mode_lbl, P_TEXT_COLOR, is_kids ? KIDS_CREAM : col);
    ui_set(mode_lbl, P_BORDER_COLOR, is_kids ? col : glow);
    ui_style(rim_arc, PART_INDICATOR, P_ARC_COLOR, is_kids ? col : glow);

    /* History strip */
    if (hist_count > 0) {
        char hb[40];
        char *hp = put_str(hb, "LAST ");
        for (int i = 0; i < hist_count; i++) {
            if (i > 0) hp = put_str(hp, " | ");
            hp = put_int(hp, history[i]);
        }
        *hp = 0;
        ui_set_text(hist_lbl, P_TEXT, hb);
        ui_set(hist_lbl, P_HIDDEN, 0);
    } else {
        ui_set_text(hist_lbl, P_TEXT, is_kids ? "TAP OR SHAKE TO ROLL!" : "TAP OR SHAKE TO ROLL");
        ui_set(hist_lbl, P_HIDDEN, 0);
    }

    /* Sum total when rolling 2+ dice */
    if (die_count > 1 && !rolling) {
        int sum = 0;
        for (int i = 0; i < die_count; i++) sum += values[i];
        char tb[24];
        char *tp = put_str(tb, "TOTAL ");
        tp = put_int(tp, sum);
        *tp = 0;
        ui_set_text(total_lbl, P_TEXT, tb);
        ui_set(total_lbl, P_TEXT_COLOR, is_kids ? KIDS_GOLD : 0xF8FAFC);
        ui_set(total_lbl, P_HIDDEN, 0);
    } else {
        ui_set(total_lbl, P_HIDDEN, 1);
    }
}

static void render_dice(float scale_mul)
{
    const die_type_t *dt = &DIE_TYPES[type_idx];
    int is_kids = (theme_idx == THEME_KIDS);
    int use_pips = (dt->sides == 6 && die_count == 1);
    if (!use_pips) hide_all_pips();

    for (int i = 0; i < MAX_DICE; i++) {
        if (i >= die_count) {
            ui_set(die_card[i], P_HIDDEN, 1);
            ui_set(poly_outer[i], P_HIDDEN, 1);
            ui_set(poly_inner[i], P_HIDDEN, 1);
            ui_set(num_lbl[i], P_HIDDEN, 1);
            continue;
        }
        float ox, oy, rad;
        die_slot_center(i, die_count, &ox, &oy, &rad);
        float draw_rad = rad * scale_mul;

        int32_t col = die_color(dt);
        int32_t glow = die_glow(dt);
        if (!rolling && dt->sides == 20) {
            if (values[i] == 20) { col = 0xFFD166; glow = 0xFF9900; }
            else if (values[i] == 1) {
                col = is_kids ? KIDS_PEACH : 0xFF3355;
                glow = is_kids ? 0xE06040 : 0x991B1B;
            }
        }

        if (is_kids) {
            /* Plump warm oat-cream rounded toy die for landed D6; clean spinning polygon while rolling */
            int is_cream_d6 = (dt->shape == 1 && !rolling);
            if (is_cream_d6) {
                int32_t card_sz = (int32_t)(draw_rad * 1.78f);
                ui_set(die_card[i], P_HIDDEN, 0);
                ui_set(die_card[i], P_WIDTH, card_sz);
                ui_set(die_card[i], P_HEIGHT, card_sz);
                ui_set(die_card[i], P_X, (int32_t)ox - card_sz / 2);
                ui_set(die_card[i], P_Y, (int32_t)oy - card_sz / 2);
                ui_set(die_card[i], P_RADIUS, die_count == 1 ? 26 : 16);
                ui_set(die_card[i], P_BG_COLOR, KIDS_CARD_LIGHT);
                ui_set(die_card[i], P_BG_OPA, OPA_COVER);
                ui_set(die_card[i], P_BORDER_WIDTH, die_count == 1 ? 6 : 4);
                ui_set(die_card[i], P_BORDER_COLOR, col);
                ui_set(die_card[i], P_BORDER_OPA, OPA_COVER);
                ui_set(poly_outer[i], P_HIDDEN, 1);
                ui_set(poly_inner[i], P_HIDDEN, 1);
            } else {
                ui_set(die_card[i], P_HIDDEN, 1);
                update_die_polygon(i, ox, oy, draw_rad, base_angle[i], dt->shape, col, glow);
            }
        } else {
            ui_set(die_card[i], P_HIDDEN, 1);
            update_die_polygon(i, ox, oy, draw_rad, base_angle[i], dt->shape, col, glow);
        }

        if (use_pips) {
            ui_set(num_lbl[i], P_HIDDEN, 1);
            update_d6_pips(ox, oy, draw_rad, base_angle[i], disp_vals[i], col);
        } else {
            char nb[8];
            *put_int(nb, disp_vals[i]) = 0;
            ui_set_text(num_lbl[i], P_TEXT, nb);
            ui_set(num_lbl[i], P_TEXT_FONT, die_count == 1 ? FONT_48 : FONT_28);
            int32_t txt_col;
            if (is_kids && dt->shape == 1 && !rolling) {
                txt_col = KIDS_INK;
            } else if (!rolling && dt->sides == 20 && values[i] == 20) {
                txt_col = is_kids ? KIDS_GOLD : 0xFFD166;
            } else {
                txt_col = is_kids ? KIDS_CREAM : 0xFFFFFF;
            }
            ui_set(num_lbl[i], P_TEXT_COLOR, txt_col);
            ui_set(num_lbl[i], P_HIDDEN, 0);
            int32_t font_off = (die_count == 1) ? 24 : 15;
            ui_set(num_lbl[i], P_X, (int32_t)ox - 50);
            ui_set(num_lbl[i], P_Y, (int32_t)oy - font_off);
        }
    }
}

static void apply_theme(int32_t now_ms)
{
    int is_kids = (theme_idx == THEME_KIDS);
    const die_type_t *dt = &DIE_TYPES[type_idx];

    ui_set(UI_ROOT, P_BG_COLOR, is_kids ? KIDS_BG : 0x000000);
    ui_set(bg_disc, P_HIDDEN, is_kids ? 0 : 1);
    set_buddy_expr(rolling ? BUDDY_ROLL : buddy_expr, now_ms, 0);

    /* Rim arc styling */
    ui_style(rim_arc, PART_INDICATOR, P_ARC_WIDTH, is_kids ? 7 : 3);
    ui_style(rim_arc, PART_INDICATOR, P_ARC_OPA, is_kids ? 210 : 130);
    ui_style(rim_arc, PART_INDICATOR, P_ARC_COLOR, is_kids ? die_color(dt) : die_glow(dt));

    /* Top mode pill & theme button styling */
    ui_set(mode_lbl, P_BG_COLOR, is_kids ? KIDS_BTN_BG : 0x0D1520);
    ui_set(mode_lbl, P_BG_OPA, is_kids ? OPA_COVER : 195);
    ui_set(mode_lbl, P_BORDER_WIDTH, is_kids ? 2 : 1);

    ui_set(btn_theme, P_BG_COLOR, is_kids ? KIDS_BTN_BG : 0x0D1520);
    ui_set(btn_theme, P_BORDER_COLOR, is_kids ? KIDS_GOLD : 0x38BDF8);
    ui_style(btn_theme, PART_MAIN | STATE_PRESSED, P_BG_COLOR, is_kids ? KIDS_BTN_PRESS : 0x1E293B);
    ui_set_text(theme_lbl, P_TEXT, is_kids ? "KIDS" : "NEON");
    ui_set(theme_lbl, P_TEXT_COLOR, is_kids ? KIDS_GOLD : 0xE2E8F0);

    /* Banner & bottom labels positioning */
    ui_set(banner_lbl, P_Y, is_kids ? 172 : 68);
    ui_set(total_lbl, P_Y, is_kids ? -66 : -56);
    ui_set(hist_lbl, P_Y, is_kids ? -34 : -28);
    ui_set(hist_lbl, P_TEXT_COLOR, is_kids ? KIDS_MUTED : 0x94A3B8);

    /* Line width slightly softer in Kids theme */
    for (int i = 0; i < MAX_DICE; i++) {
        ui_set(poly_outer[i], P_LINE_WIDTH, is_kids ? 8 : 10);
        ui_set(poly_outer[i], P_LINE_OPA, is_kids ? 110 : 95);
        ui_set(poly_inner[i], P_LINE_WIDTH, is_kids ? 4 : 3);
    }

    render_dice(1.0f);
    update_labels();
}

static void toggle_theme(int32_t now_ms)
{
    theme_idx = (theme_idx + 1) % NUM_THEMES;
    buddy_expr = BUDDY_IDLE;
    buddy_until_ms = 0;
    buddy_bounce_t = 0.0f;
    apply_theme(now_ms);
    if (theme_idx == THEME_KIDS) {
        set_buddy_expr(BUDDY_CHEER, now_ms, 1100);
        buddy_bounce_t = 0.001f;
        show_banner("KIDS THEME!", KIDS_PURPLE, now_ms);
        play_tone(659.3f, 40.0f, 62.0f);
        play_tone(880.0f, 65.0f, 68.0f);
    } else {
        show_banner("NEON THEME", 0x00F0FF, now_ms);
        play_tone(1180.0f, 32.0f, 55.0f);
    }
    prefs_dirty = 1;
    save_prefs();
    sys_frame_rate(30);
}

static void start_roll(int32_t now_ms)
{
    const die_type_t *dt = &DIE_TYPES[type_idx];
    rolling = 1;
    roll_t = 0.0f;
    next_flicker = 0.075f;
    ui_set(total_lbl, P_HIDDEN, 1);
    ui_set(banner_lbl, P_HIDDEN, 1);
    banner_until_ms = 0;

    for (int i = 0; i < die_count; i++) {
        values[i] = roll_one(dt->sides);
        disp_vals[i] = roll_one(dt->sides);
        float dir = (i & 1) ? -1.0f : 1.0f;
        spin_vel[i] = dir * (13.0f + (float)(xorshift() % 6u));
    }

    if (theme_idx == THEME_KIDS) {
        set_buddy_expr(BUDDY_ROLL, now_ms, 0);
        buddy_bounce_t = 0.001f;
    }

    play_roll_start();
    last_frame_ms = now_ms;
    sys_frame_rate(30);
}

static void finish_roll(int32_t now_ms)
{
    const die_type_t *dt = &DIE_TYPES[type_idx];
    int is_kids = (theme_idx == THEME_KIDS);
    rolling = 0;
    int sum = 0;
    int has_nat20 = 0, has_nat1 = 0;
    int all_max = 1;
    for (int i = 0; i < die_count; i++) {
        disp_vals[i] = values[i];
        base_angle[i] = 0.0f;
        sum += values[i];
        if (values[i] != dt->sides) all_max = 0;
        if (dt->sides == 20 && values[i] == 20) has_nat20 = 1;
        if (dt->sides == 20 && values[i] == 1) has_nat1 = 1;
    }

    play_roll_land(has_nat20, has_nat1, all_max);

    /* Push to roll history */
    int keep = hist_count < HIST_LEN ? hist_count : HIST_LEN - 1;
    for (int i = keep; i > 0; i--) history[i] = history[i - 1];
    history[0] = sum;
    if (hist_count < HIST_LEN) hist_count++;

    /* Impact shockwave + spark burst */
    shock_t = 0.001f;
    int32_t burst_col = has_nat20 ? 0xFFD166
                      : (has_nat1 ? (is_kids ? KIDS_PEACH : 0xFF3355) : die_color(dt));
    ui_style(shock_arc, PART_INDICATOR, P_ARC_COLOR, burst_col);
    ui_set(shock_arc, P_HIDDEN, 0);
    float burst_y = is_kids ? ((float)cy + 40.0f) : (float)cy;
    spawn_sparks((float)cx, burst_y, burst_col, (has_nat20 || all_max) ? MAX_SPARKS : 9);

    if (is_kids) {
        int high_roll = (sum * 4 >= die_count * dt->sides * 3);
        if (has_nat20) {
            set_buddy_expr(BUDDY_CHEER, now_ms, 1800);
            buddy_bounce_t = 0.001f;
            show_banner("SUPER 20!", KIDS_GOLD, now_ms);
        } else if (all_max) {
            set_buddy_expr(BUDDY_CHEER, now_ms, 1600);
            buddy_bounce_t = 0.001f;
            show_banner("LUCKY MAX!", KIDS_MINT, now_ms);
        } else if (has_nat1) {
            set_buddy_expr(BUDDY_IDLE, now_ms, 0);
            show_banner("OOPS! 1", KIDS_PEACH, now_ms);
        } else if (high_roll) {
            set_buddy_expr(BUDDY_CHEER, now_ms, 1200);
            buddy_bounce_t = 0.001f;
            show_banner("YAY!", KIDS_PINK, now_ms);
        } else {
            set_buddy_expr(BUDDY_IDLE, now_ms, 0);
        }
    } else {
        if (has_nat20) {
            show_banner("NAT 20!", 0xFFD166, now_ms);
        } else if (has_nat1) {
            show_banner("NAT 1", 0xFF3355, now_ms);
        }
    }

    render_dice(1.0f);
    update_labels();
}

static void cycle_type(int delta, int32_t now_ms)
{
    type_idx = (type_idx + delta + NUM_DIE_TYPES) % NUM_DIE_TYPES;
    const die_type_t *dt = &DIE_TYPES[type_idx];
    for (int i = 0; i < MAX_DICE; i++) {
        values[i] = dt->sides;
        disp_vals[i] = dt->sides;
        base_angle[i] = 0.0f;
    }
    rolling = 0;
    if (theme_idx == THEME_KIDS) {
        set_buddy_expr(BUDDY_IDLE, now_ms, 0);
    }
    render_dice(1.0f);
    update_labels();
    show_banner(dt->label, die_color(dt), now_ms);
    play_tone(dt->base_hz * 1.1f, 18.0f, 45.0f);
    sys_frame_rate(30);
}

static void cycle_count(int delta, int32_t now_ms)
{
    die_count += delta;
    if (die_count > MAX_DICE) die_count = 1;
    if (die_count < 1) die_count = MAX_DICE;
    const die_type_t *dt = &DIE_TYPES[type_idx];
    for (int i = 0; i < die_count; i++) {
        if (values[i] > dt->sides || values[i] < 1) values[i] = dt->sides;
        disp_vals[i] = values[i];
        base_angle[i] = 0.0f;
    }
    rolling = 0;
    if (theme_idx == THEME_KIDS) {
        set_buddy_expr(BUDDY_IDLE, now_ms, 0);
    }
    render_dice(1.0f);
    update_labels();
    char b[16];
    char *p = put_int(b, die_count);
    p = put_str(p, " DICE");
    *p = 0;
    show_banner(b, die_color(dt), now_ms);
    play_tone(920.0f + (float)die_count * 180.0f, 18.0f, 45.0f);
    sys_frame_rate(30);
}

GADGET_EXPORT(on_start) void on_start(void)
{
    sys_keep_awake(1);
    W = sys_info(INFO_SCREEN_WIDTH);
    H = sys_info(INFO_SCREEN_HEIGHT);
    if (W <= 0) W = 466;
    if (H <= 0) H = 466;
    cx = W / 2;
    cy = H / 2;
    R = (W < H ? W : H) / 2;

    uint32_t r = (uint32_t)sys_random();
    if (r) rng_state = r;

    ui_set(UI_ROOT, P_BG_COLOR, 0x000000);
    ui_set(UI_ROOT, P_SCROLLABLE, 0);

    /* Cozy round backdrop disc (shown in KIDS theme, matching Tempo Buddy) */
    bg_disc = ui_create(W_OBJ, UI_ROOT);
    ui_set(bg_disc, P_WIDTH, 412);
    ui_set(bg_disc, P_HEIGHT, 412);
    ui_set(bg_disc, P_X, cx - 206);
    ui_set(bg_disc, P_Y, cy - 206);
    ui_set(bg_disc, P_RADIUS, RADIUS_CIRCLE);
    ui_set(bg_disc, P_BG_COLOR, KIDS_INNER_DISC);
    ui_set(bg_disc, P_BG_OPA, OPA_COVER);
    ui_set(bg_disc, P_BORDER_WIDTH, 0);
    ui_set(bg_disc, P_CLICKABLE, 0);
    ui_set(bg_disc, P_SCROLLABLE, 0);
    ui_set(bg_disc, P_HIDDEN, 1);

    rim_arc = make_arc(R * 2 - 8, 3, DIE_TYPES[0].neon_glow, 130);
    shock_arc = make_arc(R, 4, DIE_TYPES[0].neon_col, 210);
    ui_set(shock_arc, P_HIDDEN, 1);

    /* 3 pre-decoded Pip the Dice Cat sprites (shown in KIDS theme) */
    const uint8_t *pngs[3] = { BUDDY_IDLE_PNG, BUDDY_ROLL_PNG, BUDDY_CHEER_PNG };
    const int32_t lens[3] = {
        (int32_t)sizeof(BUDDY_IDLE_PNG),
        (int32_t)sizeof(BUDDY_ROLL_PNG),
        (int32_t)sizeof(BUDDY_CHEER_PNG),
    };
    for (int i = 0; i < 3; i++) {
        buddy_img[i] = ui_create(W_IMAGE, UI_ROOT);
        ui_image_set(buddy_img[i], pngs[i], lens[i]);
        ui_set(buddy_img[i], P_X, cx - BUDDY_SPRITE_SIZE / 2);
        ui_set(buddy_img[i], P_Y, buddy_base_y);
        ui_set(buddy_img[i], P_CLICKABLE, 0);
        ui_set(buddy_img[i], P_HIDDEN, 1);
    }

    /* Cozy pastel die cards (KIDS theme) + polyhedral outlines + numbers */
    for (int i = 0; i < MAX_DICE; i++) {
        die_card[i] = ui_create(W_OBJ, UI_ROOT);
        ui_set(die_card[i], P_CLICKABLE, 0);
        ui_set(die_card[i], P_SCROLLABLE, 0);
        ui_set(die_card[i], P_HIDDEN, 1);

        poly_outer[i] = ui_create(W_LINE, UI_ROOT);
        ui_set(poly_outer[i], P_LINE_WIDTH, 10);
        ui_set(poly_outer[i], P_LINE_OPA, 95);
        ui_set(poly_outer[i], P_LINE_ROUNDED, 1);
        ui_set(poly_outer[i], P_CLICKABLE, 0);

        poly_inner[i] = ui_create(W_LINE, UI_ROOT);
        ui_set(poly_inner[i], P_LINE_WIDTH, 3);
        ui_set(poly_inner[i], P_LINE_OPA, 250);
        ui_set(poly_inner[i], P_LINE_ROUNDED, 1);
        ui_set(poly_inner[i], P_CLICKABLE, 0);

        num_lbl[i] = ui_create(W_LABEL, UI_ROOT);
        ui_set(num_lbl[i], P_WIDTH, 100);
        ui_set(num_lbl[i], P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
        ui_set(num_lbl[i], P_TEXT_FONT, FONT_48);
        ui_set(num_lbl[i], P_TEXT_COLOR, 0xFFFFFF);
        ui_set(num_lbl[i], P_CLICKABLE, 0);
    }

    /* Classic glowing / candy D6 pips (single-die mode) */
    for (int i = 0; i < MAX_PIPS; i++) {
        pips[i] = make_dot(20, 0xFFFFFF, 255);
        ui_set(pips[i], P_BORDER_WIDTH, 4);
        ui_set(pips[i], P_BORDER_COLOR, 0x00F0FF);
        ui_set(pips[i], P_BORDER_OPA, 230);
        ui_set(pips[i], P_HIDDEN, 1);
    }

    /* Celebration sparks */
    for (int i = 0; i < MAX_SPARKS; i++) {
        sparks[i].obj = make_dot(8, 0x00F0FF, 240);
        ui_set(sparks[i].obj, P_HIDDEN, 1);
    }

    /* Top row: [1x D6] mode pill (left) + [NEON / KIDS] theme button (right) */
    mode_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(mode_lbl, P_X, cx - 106);
    ui_set(mode_lbl, P_Y, 26);
    ui_set(mode_lbl, P_WIDTH, 102);
    ui_set(mode_lbl, P_HEIGHT, 32);
    ui_set(mode_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(mode_lbl, P_TEXT_FONT, FONT_16);
    ui_set(mode_lbl, P_BG_COLOR, 0x0D1520);
    ui_set(mode_lbl, P_BG_OPA, 195);
    ui_set(mode_lbl, P_RADIUS, RADIUS_CIRCLE);
    ui_set(mode_lbl, P_BORDER_WIDTH, 1);
    ui_set(mode_lbl, P_BORDER_COLOR, DIE_TYPES[0].neon_glow);
    ui_set(mode_lbl, P_PAD_TOP, 5);
    ui_set(mode_lbl, P_CLICKABLE, 0);

    btn_theme = ui_create(W_BUTTON, UI_ROOT);
    ui_set(btn_theme, P_X, cx + 6);
    ui_set(btn_theme, P_Y, 26);
    ui_set(btn_theme, P_WIDTH, 98);
    ui_set(btn_theme, P_HEIGHT, 32);
    ui_set(btn_theme, P_RADIUS, RADIUS_CIRCLE);
    ui_set(btn_theme, P_BG_COLOR, 0x0D1520);
    ui_set(btn_theme, P_BG_OPA, OPA_COVER);
    ui_set(btn_theme, P_BORDER_WIDTH, 2);
    ui_set(btn_theme, P_BORDER_COLOR, 0x38BDF8);
    ui_set(btn_theme, P_PAD_ALL, 0);
    ui_on(btn_theme, UI_CLICKED);

    theme_lbl = ui_create(W_LABEL, btn_theme);
    ui_set_text(theme_lbl, P_TEXT, "NEON");
    ui_set(theme_lbl, P_TEXT_FONT, FONT_16);
    ui_set(theme_lbl, P_TEXT_COLOR, 0xE2E8F0);
    ui_align(theme_lbl, ALIGN_CENTER, 0, 0);

    /* Multi-dice sum total */
    total_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(total_lbl, P_ALIGN, ALIGN_BOTTOM_MID);
    ui_set(total_lbl, P_Y, -56);
    ui_set(total_lbl, P_TEXT_FONT, FONT_20);
    ui_set(total_lbl, P_TEXT_COLOR, 0xF8FAFC);
    ui_set(total_lbl, P_CLICKABLE, 0);
    ui_set(total_lbl, P_HIDDEN, 1);

    /* Bottom history / hint */
    hist_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(hist_lbl, P_ALIGN, ALIGN_BOTTOM_MID);
    ui_set(hist_lbl, P_Y, -28);
    ui_set(hist_lbl, P_TEXT_FONT, FONT_14);
    ui_set(hist_lbl, P_TEXT_COLOR, 0x94A3B8);
    ui_set(hist_lbl, P_CLICKABLE, 0);

    /* Crit / mode / theme banner */
    banner_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(banner_lbl, P_ALIGN, ALIGN_TOP_MID);
    ui_set(banner_lbl, P_Y, 68);
    ui_set(banner_lbl, P_TEXT_FONT, FONT_20);
    ui_set(banner_lbl, P_CLICKABLE, 0);
    ui_set(banner_lbl, P_HIDDEN, 1);

    /* Open QMI8658 accel for shake-to-roll and locate speaker for roll SFX */
    accel_dev = dev_find(DEV_ACCEL);
    if (accel_dev > 0) {
        dev_open(accel_dev, 25);
    }
    speaker_dev = dev_find(DEV_SPEAKER);

    /* Load saved theme preference asynchronously */
    int32_t op = state_load("prefs", &load_buf, (int32_t)sizeof(load_buf));
    if (op > 0) load_op = op;

    last_frame_ms = sys_millis();
    apply_theme(last_frame_ms);
    sys_frame_rate(0);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    int32_t now = sys_millis();

    if (type == EV_DONE && a == load_op) {
        load_op = -1;
        if (b == (int32_t)sizeof(prefs_data_t) && load_buf.magic == SAVE_MAGIC) {
            if (load_buf.theme_idx >= 0 && load_buf.theme_idx < NUM_THEMES &&
                load_buf.theme_idx != theme_idx) {
                theme_idx = load_buf.theme_idx;
                apply_theme(now);
            }
        }
        return;
    }

    if (type == EV_UI && b == UI_CLICKED && a == btn_theme) {
        toggle_theme(now);
        return;
    }

    if (type == EV_DEV_EVENT && a == accel_dev && b == DEV_ACCEL_SHAKE) {
        if (!rolling && (now - last_shake_ms) > 600) {
            last_shake_ms = now;
            start_roll(now);
        }
    } else if (type == EV_DEV_DATA && a == accel_dev) {
        /* Quick flick/shake detector alongside hardware/software shake event */
        gadget_reading_t s[4];
        int32_t n = dev_take(accel_dev, s, (int32_t)sizeof(s));
        for (int i = 0; i < n; i++) {
            float ax = s[i].v[DEV_ACCEL_X];
            float ay = s[i].v[DEV_ACCEL_Y];
            float az = s[i].v[DEV_ACCEL_Z];
            float mag2 = ax * ax + ay * ay + az * az;
            if (mag2 > 4.6f && !rolling && (now - last_shake_ms) > 650) {
                last_shake_ms = now;
                start_roll(now);
                break;
            }
        }
    } else if (type == EV_TOUCH_DOWN) {
        down_x = a;
        down_y = b;
        down_ms = now;
        swiped = 0;
    } else if (type == EV_GESTURE) {
        swiped = 1;
        if (a == GESTURE_LEFT) cycle_type(1, now);
        else if (a == GESTURE_RIGHT) cycle_type(-1, now);
        else if (a == GESTURE_UP) cycle_count(1, now);
        else if (a == GESTURE_DOWN) cycle_count(-1, now);
    } else if (type == EV_TOUCH_UP) {
        int32_t dx = a - down_x;
        int32_t dy = b - down_y;
        if (!swiped && dx * dx + dy * dy < 32 * 32) {
            start_roll(now);
        }
    } else if (type == EV_BUTTON) {
        if (a == BUTTON_PRIMARY && b == BTN_UP) {
            cycle_type(1, now);
        } else if (a == BUTTON_SECONDARY && b == BTN_DOWN) {
            sec_long_handled = 0;
        } else if (a == BUTTON_SECONDARY && b == BTN_LONG) {
            sec_long_handled = 1;
            toggle_theme(now);
        } else if (a == BUTTON_SECONDARY && b == BTN_UP) {
            if (!sec_long_handled) {
                cycle_count(1, now);
            }
            sec_long_handled = 0;
        }
    }
}

GADGET_EXPORT(on_frame) void on_frame(int32_t now_ms)
{
    float dt = (float)(now_ms - last_frame_ms) * 0.001f;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.08f) dt = 0.08f;
    last_frame_ms = now_ms;

    int active = 0;

    if (banner_until_ms) {
        if (now_ms > banner_until_ms) {
            ui_set(banner_lbl, P_HIDDEN, 1);
            banner_until_ms = 0;
        } else {
            active = 1;
        }
    }

    /* Kids theme mascot expression hold & cheerful hop bounce */
    if (theme_idx == THEME_KIDS) {
        if (!rolling && buddy_expr != BUDDY_IDLE && buddy_until_ms > 0) {
            if (now_ms >= buddy_until_ms) {
                set_buddy_expr(BUDDY_IDLE, now_ms, 0);
            } else {
                active = 1;
            }
        }

        if (rolling) {
            float hop = fabsf(sinf(roll_t * 15.0f)) * 7.0f;
            ui_set(buddy_img[BUDDY_ROLL], P_Y, buddy_base_y - (int32_t)hop);
        } else if (buddy_bounce_t > 0.0f) {
            active = 1;
            buddy_bounce_t += dt * 3.2f;
            if (buddy_bounce_t >= 1.0f) {
                buddy_bounce_t = 0.0f;
                for (int i = 0; i < 3; i++) {
                    ui_set(buddy_img[i], P_Y, buddy_base_y);
                }
            } else {
                float hop = sinf(buddy_bounce_t * PI_F) * 9.0f;
                ui_set(buddy_img[buddy_expr], P_Y, buddy_base_y - (int32_t)hop);
            }
        }
    }

    if (rolling) {
        active = 1;
        roll_t += dt;
        float u = roll_t / roll_dur;
        if (u >= 1.0f) {
            finish_roll(now_ms);
        } else {
            float ease = 1.0f - u;
            ease = ease * ease; /* quadratic deceleration */
            for (int i = 0; i < die_count; i++) {
                base_angle[i] += spin_vel[i] * ease * dt;
            }
            /* Flicker random face numbers rapidly at first, slowing near landing */
            if (roll_t >= next_flicker) {
                int sides = DIE_TYPES[type_idx].sides;
                for (int i = 0; i < die_count; i++) {
                    disp_vals[i] = roll_one(sides);
                }
                play_roll_tick(u);
                next_flicker = roll_t + 0.055f + u * 0.115f;
            }
            float bounce = 1.0f + 0.14f * sinf(u * PI_F);
            render_dice(bounce);
        }
    }

    /* Expanding shockwave ring on roll landing */
    if (shock_t > 0.0f) {
        active = 1;
        shock_t += dt * 2.6f;
        if (shock_t >= 1.0f) {
            shock_t = 0.0f;
            ui_set(shock_arc, P_HIDDEN, 1);
        } else {
            int32_t d = (int32_t)((float)R * (0.65f + 1.25f * shock_t));
            int32_t opa = (int32_t)((1.0f - shock_t) * 210.0f);
            ui_set(shock_arc, P_WIDTH, d);
            ui_set(shock_arc, P_HEIGHT, d);
            ui_style(shock_arc, PART_INDICATOR, P_ARC_OPA, opa);
        }
    }

    /* Update celebration sparks */
    for (int i = 0; i < MAX_SPARKS; i++) {
        if (sparks[i].life > 0.0f) {
            active = 1;
            sparks[i].x += sparks[i].vx * dt;
            sparks[i].y += sparks[i].vy * dt;
            sparks[i].vx *= 0.92f;
            sparks[i].vy *= 0.92f;
            sparks[i].life -= dt;
            if (sparks[i].life <= 0.0f) {
                ui_set(sparks[i].obj, P_HIDDEN, 1);
            } else {
                int32_t half = (theme_idx == THEME_KIDS) ? 5 : 4;
                ui_set(sparks[i].obj, P_X, (int32_t)sparks[i].x - half);
                ui_set(sparks[i].obj, P_Y, (int32_t)sparks[i].y - half);
            }
        }
    }

    if (!active) {
        sys_frame_rate(0);
    }
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    if (prefs_dirty) {
        save_prefs();
    }
    if (accel_dev > 0) {
        dev_close(accel_dev);
    }
    sys_keep_awake(0);
}
