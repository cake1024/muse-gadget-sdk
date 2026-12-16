/*
 * Neon Dice: multi-polyhedral visual dice roller for round high-DPI AMOLED.
 *
 * Uses native LVGL W_LINE / W_ARC / W_OBJ / W_LABEL widgets for silky 30 fps
 * tumbling animations, true glowing pips on D6, distinct polyhedral frames
 * (D4, D6, D8, D10, D12, D20, D100), multi-dice pools (1x-4x) with live total,
 * shockwave & spark bursts, shake-to-roll via the QMI8658 IMU ("accel"),
 * and tactile dice roll sound effects via the "speaker" capability.
 *
 * Controls:
 *   - Shake device or Tap screen: roll dice!
 *   - Top button (short press) or Swipe Left/Right: change die type
 *       (D6 -> D20 -> D4 -> D8 -> D10 -> D12 -> D100)
 *   - Bottom button (short press) or Swipe Up/Down: change dice count (1x..4x)
 *   - Hold top button 2 s: exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"neon-dice\",\"title\":\"Neon Dice\",\"icon\":\"dice\",\"color\":\"orange\",\"uses\":[\"accel\",\"speaker\"]}");

#define PI_F 3.14159265f
#define TWO_PI 6.28318530f

#define MAX_DICE 4
#define MAX_SPARKS 14
#define MAX_PIPS 6
#define HIST_LEN 4

typedef struct {
    int sides;
    const char *label;
    int32_t color;
    int32_t glow;
    int shape;   /* 0=tri(D4), 1=sq(D6), 2=diamond(D8), 3=kite(D10), 4=pent(D12), 5=hex(D20), 6=ring(D100) */
    float base_hz;
} die_type_t;

static const die_type_t DIE_TYPES[] = {
    {6,   "D6",   0x00F0FF, 0x0EA5E9, 1, 1180.0f},
    {20,  "D20",  0xFF2E93, 0xA855F7, 5, 920.0f},
    {4,   "D4",   0xFF5400, 0xEF4444, 0, 1520.0f},
    {8,   "D8",   0x00FFAA, 0x10B981, 2, 1320.0f},
    {10,  "D10",  0xFFD166, 0xF59E0B, 3, 1060.0f},
    {12,  "D12",  0xA855F7, 0x7C3AED, 4, 980.0f},
    {100, "D100", 0x38BDF8, 0x2563EB, 6, 1400.0f},
};
#define NUM_DIE_TYPES ((int)(sizeof(DIE_TYPES) / sizeof(DIE_TYPES[0])))

typedef struct {
    int32_t obj;
    float x, y, vx, vy, life;
} spark_t;

static int32_t W, H, cx, cy, R;
static int32_t rim_arc, shock_arc, mode_lbl, total_lbl, hist_lbl, banner_lbl;
static int32_t poly_outer[MAX_DICE], poly_inner[MAX_DICE], num_lbl[MAX_DICE];
static int32_t pips[MAX_PIPS];
static spark_t sparks[MAX_SPARKS];

static int type_idx = 0;      /* D6 default */
static int die_count = 1;     /* 1..4 */
static int values[MAX_DICE] = {6, 1, 1, 1};
static int disp_vals[MAX_DICE] = {6, 1, 1, 1};
static int history[HIST_LEN];
static int hist_count = 0;

/* Roll animation state */
static int rolling = 0;
static float roll_t = 0.0f;
static float roll_dur = 0.82f;
static float next_flicker = 0.0f;
static float base_angle[MAX_DICE];
static float spin_vel[MAX_DICE];
static float shock_t = 0.0f;
static int32_t banner_until_ms = 0;
static int32_t last_frame_ms = 0;

/* Touch tap vs swipe tracking */
static int32_t down_x = 0, down_y = 0, down_ms = 0;
static int swiped = 0;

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

static void die_slot_center(int idx, int count, float *ox, float *oy, float *rad)
{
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

    /* Crisp inner facet polygon (scaled 0.88x) */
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
    float sp = rad * 0.38f;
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
        ui_set(pips[i], P_BORDER_COLOR, border_col);
        ui_set(pips[i], P_X, (int32_t)rx - 10);
        ui_set(pips[i], P_Y, (int32_t)ry - 10);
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
    int spawned = 0;
    for (int i = 0; i < MAX_SPARKS && spawned < count; i++) {
        if (sparks[i].life > 0.0f) continue;
        float ang = ((float)(xorshift() & 1023u) / 1024.0f) * TWO_PI;
        float spd = 110.0f + (float)(xorshift() % 180u);
        sparks[i].x = x;
        sparks[i].y = y;
        sparks[i].vx = cosf(ang) * spd;
        sparks[i].vy = sinf(ang) * spd;
        sparks[i].life = 0.42f + 0.22f * ((float)(xorshift() & 255u) / 255.0f);
        ui_set(sparks[i].obj, P_BG_COLOR, col);
        ui_set(sparks[i].obj, P_HIDDEN, 0);
        ui_set(sparks[i].obj, P_X, (int32_t)x - 4);
        ui_set(sparks[i].obj, P_Y, (int32_t)y - 4);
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
    char buf[24];
    char *p = put_int(buf, die_count);
    p = put_str(p, "x ");
    p = put_str(p, dt->label);
    *p = 0;
    ui_set_text(mode_lbl, P_TEXT, buf);
    ui_set(mode_lbl, P_TEXT_COLOR, dt->color);
    ui_style(rim_arc, PART_INDICATOR, P_ARC_COLOR, dt->glow);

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
        ui_set_text(hist_lbl, P_TEXT, "TAP OR SHAKE TO ROLL");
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
        ui_set(total_lbl, P_TEXT_COLOR, 0xF8FAFC);
        ui_set(total_lbl, P_HIDDEN, 0);
    } else {
        ui_set(total_lbl, P_HIDDEN, 1);
    }
}

static void render_dice(float scale_mul)
{
    const die_type_t *dt = &DIE_TYPES[type_idx];
    int use_pips = (dt->sides == 6 && die_count == 1);
    if (!use_pips) hide_all_pips();

    for (int i = 0; i < MAX_DICE; i++) {
        if (i >= die_count) {
            ui_set(poly_outer[i], P_HIDDEN, 1);
            ui_set(poly_inner[i], P_HIDDEN, 1);
            ui_set(num_lbl[i], P_HIDDEN, 1);
            continue;
        }
        float ox, oy, rad;
        die_slot_center(i, die_count, &ox, &oy, &rad);
        float draw_rad = rad * scale_mul;

        int32_t col = dt->color;
        int32_t glow = dt->glow;
        if (!rolling && dt->sides == 20) {
            if (values[i] == 20) { col = 0xFFD166; glow = 0xFF9900; }
            else if (values[i] == 1) { col = 0xFF3355; glow = 0x991B1B; }
        }

        update_die_polygon(i, ox, oy, draw_rad, base_angle[i], dt->shape, col, glow);

        if (use_pips) {
            ui_set(num_lbl[i], P_HIDDEN, 1);
            update_d6_pips(ox, oy, draw_rad, base_angle[i], disp_vals[i], col);
        } else {
            char nb[8];
            *put_int(nb, disp_vals[i]) = 0;
            ui_set_text(num_lbl[i], P_TEXT, nb);
            ui_set(num_lbl[i], P_TEXT_FONT, die_count == 1 ? FONT_48 : FONT_28);
            ui_set(num_lbl[i], P_TEXT_COLOR, (!rolling && dt->sides == 20 && values[i] == 20) ? 0xFFD166 : 0xFFFFFF);
            ui_set(num_lbl[i], P_HIDDEN, 0);
            int32_t font_off = (die_count == 1) ? 24 : 15;
            ui_set(num_lbl[i], P_X, (int32_t)ox - 50);
            ui_set(num_lbl[i], P_Y, (int32_t)oy - font_off);
        }
    }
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

    play_roll_start();
    last_frame_ms = now_ms;
    sys_frame_rate(30);
}

static void finish_roll(int32_t now_ms)
{
    const die_type_t *dt = &DIE_TYPES[type_idx];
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

    /* Impact shockwave + neon spark burst */
    shock_t = 0.001f;
    int32_t burst_col = has_nat20 ? 0xFFD166 : (has_nat1 ? 0xFF3355 : dt->color);
    ui_style(shock_arc, PART_INDICATOR, P_ARC_COLOR, burst_col);
    ui_set(shock_arc, P_HIDDEN, 0);
    spawn_sparks((float)cx, (float)cy, burst_col, has_nat20 ? MAX_SPARKS : 9);

    if (has_nat20) {
        show_banner("NAT 20!", 0xFFD166, now_ms);
    } else if (has_nat1) {
        show_banner("NAT 1", 0xFF3355, now_ms);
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
    render_dice(1.0f);
    update_labels();
    show_banner(dt->label, dt->color, now_ms);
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
    render_dice(1.0f);
    update_labels();
    char b[16];
    char *p = put_int(b, die_count);
    p = put_str(p, " DICE");
    *p = 0;
    show_banner(b, dt->color, now_ms);
    play_tone(920.0f + (float)die_count * 180.0f, 18.0f, 45.0f);
    sys_frame_rate(30);
}

GADGET_EXPORT(on_start) void on_start(void)
{
    sys_keep_awake(1);
    W = sys_info(INFO_SCREEN_WIDTH);
    H = sys_info(INFO_SCREEN_HEIGHT);
    cx = W / 2;
    cy = H / 2;
    R = (W < H ? W : H) / 2;

    uint32_t r = (uint32_t)sys_random();
    if (r) rng_state = r;

    ui_set(UI_ROOT, P_BG_COLOR, 0x000000);

    rim_arc = make_arc(R * 2 - 8, 3, DIE_TYPES[0].glow, 130);
    shock_arc = make_arc(R, 4, DIE_TYPES[0].color, 210);
    ui_set(shock_arc, P_HIDDEN, 1);

    /* Polyhedral die outlines (outer glow + crisp inner edge) */
    for (int i = 0; i < MAX_DICE; i++) {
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

    /* Classic glowing D6 pips (single-die mode) */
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

    /* Top mode pill (e.g., "1x D6") */
    mode_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(mode_lbl, P_ALIGN, ALIGN_TOP_MID);
    ui_set(mode_lbl, P_Y, 26);
    ui_set(mode_lbl, P_TEXT_FONT, FONT_20);
    ui_set(mode_lbl, P_BG_COLOR, 0x0D1520);
    ui_set(mode_lbl, P_BG_OPA, 195);
    ui_set(mode_lbl, P_RADIUS, RADIUS_CIRCLE);
    ui_set(mode_lbl, P_PAD_LEFT, 16);
    ui_set(mode_lbl, P_PAD_RIGHT, 16);
    ui_set(mode_lbl, P_PAD_TOP, 4);
    ui_set(mode_lbl, P_PAD_BOTTOM, 4);
    ui_set(mode_lbl, P_CLICKABLE, 0);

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

    /* Crit / mode banner */
    banner_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(banner_lbl, P_ALIGN, ALIGN_TOP_MID);
    ui_set(banner_lbl, P_Y, 66);
    ui_set(banner_lbl, P_TEXT_FONT, FONT_20);
    ui_set(banner_lbl, P_CLICKABLE, 0);
    ui_set(banner_lbl, P_HIDDEN, 1);

    /* Open QMI8658 accel for shake-to-roll and locate speaker for roll SFX */
    accel_dev = dev_find(DEV_ACCEL);
    if (accel_dev > 0) {
        dev_open(accel_dev, 25);
    }
    speaker_dev = dev_find(DEV_SPEAKER);

    last_frame_ms = sys_millis();
    render_dice(1.0f);
    update_labels();
    sys_frame_rate(0);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    int32_t now = sys_millis();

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
    } else if (type == EV_BUTTON && b == BTN_UP) {
        if (a == BUTTON_PRIMARY) {
            cycle_type(1, now);
        } else if (a == BUTTON_SECONDARY) {
            cycle_count(1, now);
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
                ui_set(sparks[i].obj, P_X, (int32_t)sparks[i].x - 4);
                ui_set(sparks[i].obj, P_Y, (int32_t)sparks[i].y - 4);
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
    if (accel_dev > 0) {
        dev_close(accel_dev);
    }
    sys_keep_awake(0);
}
