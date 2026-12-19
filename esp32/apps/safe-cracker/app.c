/*
 * Safe Cracker: tactile rotary vault dial game for round high-DPI AMOLED.
 *
 * Uses native LVGL W_ARC / W_LINE / W_OBJ / W_LABEL widgets with tightly
 * bounded dirty rects for silky 30 fps dial physics, QMI8658 gyroscope twist
 * input ("gyro") with capacitive bezel-drag fallback, and crack-by-ear
 * mechanical audio cues via the ES8311 speaker ("speaker").
 *
 * Controls:
 *   - Twist device flat in hand (gyro Z) or drag circularly around the dial
 *   - Hold steady on the target notch (0.55 s) or tap the center hub to lock
 *   - Top button (short press): start a fresh vault / reset lock
 *   - Bottom button (short press): cycle difficulty (3-Dial -> 4-Dial -> 5-Dial)
 *   - Bottom button (long press): cycle visual theme (Vault Brass / Cyber Cyan / Stealth Crimson)
 *   - Hold top button 2 s: exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"safe-cracker\",\"title\":\"Safe Cracker\",\"icon\":\"compass\",\"color\":\"yellow\",\"uses\":[\"gyro\",\"speaker\"]}");

#define PI_F 3.14159265f
#define TWO_PI 6.28318530f
#define DEG_TO_RAD (PI_F / 180.0f)
#define RAD_TO_DEG (180.0f / PI_F)

#define NUM_NOTCHES 40
#define DEG_PER_NOTCH 9.0f
#define NUM_MAJOR 8
#define NUM_BOLTS 8
#define MAX_TUMBLERS 5
#define MAX_SPARKS 12

#define GYRO_DEADBAND_DPS 7.0f
#define GYRO_GAIN 1.45f
#define HOLD_LOCK_SEC 0.55f
#define SAVE_MAGIC 0x5AFE0001u

enum {
    ST_CRACKING = 0,
    ST_OPEN = 1,
};

typedef struct {
    const char *name;
    int32_t accent;
    int32_t accent_hi;
    int32_t accent_dim;
    int32_t minor_tick;
    int32_t rim;
    int32_t hub_bg;
    int32_t bolt;
    int32_t lock_ok;
    int32_t warn;
} theme_t;

static const theme_t THEMES[] = {
    {
        "VAULT BRASS",
        0xFFD166, 0xFFF4CC, 0x8C641D, 0x6E5B3B,
        0x3B2B11, 0x0C0905, 0xD4AF37, 0x22FF99, 0xFF3B5C
    },
    {
        "CYBER CYAN",
        0x00F0FF, 0xE0FCFF, 0x0E5B73, 0x2E5D75,
        0x0B2638, 0x050C12, 0x38BDF8, 0x00FFAA, 0xFF2E93
    },
    {
        "STEALTH CRIMSON",
        0xFF3355, 0xFFD9E1, 0x7A1629, 0x6E313E,
        0x2E0B14, 0x0D0508, 0xFF6B6B, 0xFFD166, 0xFF9900
    },
};
#define NUM_THEMES ((int)(sizeof(THEMES) / sizeof(THEMES[0])))

typedef struct {
    int tumblers;
    const char *short_name;
    const char *toast_name;
} diff_t;

static const diff_t DIFFS[] = {
    {3, "STD",  "3-DIAL STANDARD"},
    {4, "BANK", "4-DIAL BANK VAULT"},
    {5, "MSTR", "5-DIAL MASTER"},
};
#define NUM_DIFFS ((int)(sizeof(DIFFS) / sizeof(DIFFS[0])))

typedef struct {
    int32_t obj;
    float x, y, vx, vy, life;
} spark_t;

typedef struct {
    uint32_t magic;
    int32_t vaults_cracked;
    int32_t best_ms[NUM_DIFFS];
    int32_t diff_idx;
    int32_t theme_idx;
} save_data_t;

/* Screen geometry */
static int32_t W, H, cx, cy, R;

/* UI handles */
static int32_t outer_rim, steth_arc, dial_bezel;
static int32_t bolts[NUM_BOLTS];
static int32_t ticks[NUM_NOTCHES];
static int32_t major_lbl[NUM_MAJOR];
static int32_t ptr_glow, ptr_core, ptr_jewel;
static int32_t hub_disc, hold_arc, dir_arc, dir_arrow;
static int32_t diff_lbl, dir_lbl, dial_num_lbl, combo_lbl, status_lbl, sub_lbl, toast_lbl;
static spark_t sparks[MAX_SPARKS];

/* Devices */
static int32_t gyro_dev = -1;
static int32_t speaker_dev = -1;
static int has_gyro = 0;
static float gyro_bias = 0.0f;
static float gyro_accum_deg = 0.0f;
static float gyro_vel_dps = 0.0f;
static int32_t last_gyro_ms = 0;

/* Touch input */
static int touch_down = 0;
static int touch_dragging = 0;
static int touch_moved = 0;
static int32_t down_x = 0, down_y = 0;
static float last_touch_ang = 0.0f;
static int32_t last_touch_ms = 0;
static float touch_ang_vel = 0.0f;
static int sec_long_fired = 0;

/* Dial physics */
static float dial_deg = 0.0f;         /* CW positive degrees; 0 => notch 0 at 12 o'clock */
static float prev_frame_deg = 0.0f;   /* dial_deg at end of previous frame */
static float inertia_vel = 0.0f;      /* deg/s after touch release */
static float dial_vel = 0.0f;         /* instantaneous deg/s */
static int cur_notch = 0;
static float last_render_deg = -9999.0f;
static int last_active_notch = -1;
static int last_on_target = -1;
static int theme_dirty = 1;
static int hub_dirty = 1;

/* Gameplay state */
static int game_state = ST_CRACKING;
static int diff_idx = 0;
static int theme_idx = 0;
static int num_tumblers = 3;
static int secret[MAX_TUMBLERS];
static int cracked[MAX_TUMBLERS];
static int step = 0;                  /* current tumbler index 0..num_tumblers-1 */
static int right_dir_engaged = 0;     /* 1 if approached/turning in required direction */
static float hold_t = 0.0f;
static float warn_flash_t = 0.0f;
static float bolt_pulse_t = 0.0f;     /* brief mechanical kick when a tumbler locks */
static float bolt_retract = 0.0f;     /* 0 = locked, 1 = fully retracted */
static float last_bolt_retract = -1.0f;
static int32_t last_bolt_col = -1;
static int32_t start_ms = 0;
static int32_t crack_time_ms = 0;
static int32_t open_ms = 0;
static int32_t last_frame_ms = 0;
static int32_t last_click_ms = 0;
static int32_t last_warn_snd_ms = 0;
static int32_t last_timer_tenths = -1;
static int32_t toast_until_ms = 0;

/* Cached UI state to avoid redundant redraws */
static int last_hold_sweep = -1;
static int last_steth_level = -1;
static int last_steth_col = -1;
static int last_dir_shown = 0;
static int last_dir_warn = -1;

/* Persistence */
static int32_t vaults_cracked = 0;
static int32_t best_ms[NUM_DIFFS] = {0, 0, 0};
static save_data_t load_buf;
static int32_t load_op = 0;
static int state_dirty = 0;

/* RNG */
static uint32_t rng_state = 0x5AFEC4A1u;

static uint32_t xorshift(void)
{
    uint32_t x = rng_state ^ (uint32_t)sys_random();
    if (!x) x = 0x5AFE1234u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static float wrap_deg(float d)
{
    while (d < 0.0f) d += 360.0f;
    while (d >= 360.0f) d -= 360.0f;
    return d;
}

static float angle_diff_deg(float a, float b)
{
    float d = wrap_deg(a - b);
    if (d > 180.0f) d -= 360.0f;
    return d;
}

static int notch_from_deg(float deg)
{
    float f = -deg / DEG_PER_NOTCH;
    int k = (int)floorf(f + 0.5f);
    k %= NUM_NOTCHES;
    if (k < 0) k += NUM_NOTCHES;
    return k;
}

static int circ_dist(int a, int b)
{
    int d = a - b;
    if (d > NUM_NOTCHES / 2) d -= NUM_NOTCHES;
    if (d < -(NUM_NOTCHES / 2)) d += NUM_NOTCHES;
    return d < 0 ? -d : d;
}

static int req_dir_for_step(int s)
{
    return (s & 1) ? -1 : 1; /* +1 = CW, -1 = CCW */
}

/* ---- Manual string formatting (no printf/snprintf in Wasm) ---- */

static char *put_str(char *p, const char *s)
{
    while (*s) *p++ = *s++;
    return p;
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

static char *put_int2(char *p, int v)
{
    if (v < 0) v = 0;
    if (v < 10) *p++ = '0';
    return put_int(p, v);
}

static char *put_time_compact(char *p, int32_t ms)
{
    if (ms < 0) ms = 0;
    int32_t total_tenths = ms / 100;
    int32_t tenths = total_tenths % 10;
    int32_t secs = (total_tenths / 10) % 60;
    int32_t mins = (total_tenths / 600);
    if (mins > 0) {
        p = put_int(p, mins);
        *p++ = ':';
        p = put_int2(p, secs);
    } else {
        p = put_int(p, secs);
    }
    *p++ = '.';
    *p++ = (char)('0' + tenths);
    return p;
}

/* ---- Speaker audio cues ---- */

static void play_tone(float hz, float ms, float vol)
{
    if (speaker_dev <= 0) return;
    if (hz < 100.0f) hz = 100.0f;
    if (hz > 7800.0f) hz = 7800.0f;
    if (ms < 1.0f) ms = 1.0f;
    if (ms > 1500.0f) ms = 1500.0f;
    if (vol < 0.0f) vol = 0.0f;
    if (vol > 100.0f) vol = 100.0f;
    float p[3] = {hz, ms, vol};
    dev_call(speaker_dev, DEV_SPEAKER_TONE, p, (int32_t)sizeof(p), "");
}

static void play_gap(float ms)
{
    play_tone(440.0f, ms, 0.0f);
}

static void play_notch_sound(int notch, int dist, int right_dir, int32_t now_ms)
{
    if (speaker_dev <= 0) return;

    /* Target tumbler drop cue always gets priority */
    if (right_dir && dist == 0) {
        if (now_ms - last_click_ms < 12) return;
        last_click_ms = now_ms;
        play_tone(235.0f, 26.0f, 84.0f);
        play_gap(16.0f);
        play_tone(1480.0f, 15.0f, 78.0f);
        play_gap(12.0f);
        play_tone(880.0f, 34.0f, 62.0f);
        return;
    }

    if (now_ms - last_click_ms < 28) return;
    last_click_ms = now_ms;

    if (right_dir && dist == 1) {
        play_tone(1320.0f, 9.0f, 60.0f);
        play_tone(360.0f, 22.0f, 58.0f);
    } else if (right_dir && dist == 2) {
        play_tone(1520.0f, 8.0f, 54.0f);
        play_tone(450.0f, 16.0f, 46.0f);
    } else if (right_dir && dist == 3) {
        play_tone(1680.0f, 8.0f, 48.0f);
        play_tone(540.0f, 12.0f, 36.0f);
    } else {
        /* Crisp mechanical ratchet click; major notches slightly brighter */
        float hz = ((notch % 5) == 0) ? 2280.0f : 1860.0f;
        play_tone(hz, 7.0f, 42.0f);
    }
}

static void play_wrong_dir_sound(int32_t now_ms)
{
    if (speaker_dev <= 0) return;
    if (now_ms - last_warn_snd_ms < 120) return;
    last_warn_snd_ms = now_ms;
    play_tone(175.0f, 16.0f, 42.0f);
    play_gap(12.0f);
    play_tone(145.0f, 18.0f, 36.0f);
}

static void play_tumbler_lock_sound(int locked_idx)
{
    static const float notes[MAX_TUMBLERS] = {659.25f, 783.99f, 987.77f, 1174.66f, 1318.51f};
    float n = notes[locked_idx % MAX_TUMBLERS];
    play_tone(190.0f, 36.0f, 88.0f);
    play_gap(20.0f);
    play_tone(n, 52.0f, 74.0f);
    play_tone(n * 1.25f, 88.0f, 76.0f);
}

static void play_vault_open_sound(void)
{
    /* Heavy locking bolts retracting */
    play_tone(150.0f, 50.0f, 90.0f);
    play_gap(24.0f);
    play_tone(215.0f, 42.0f, 84.0f);
    play_gap(32.0f);
    /* Bright victory arpeggio */
    play_tone(523.25f, 60.0f, 72.0f);
    play_tone(659.25f, 60.0f, 75.0f);
    play_tone(783.99f, 60.0f, 78.0f);
    play_tone(1046.50f, 75.0f, 82.0f);
    play_tone(1318.51f, 75.0f, 84.0f);
    play_tone(1567.98f, 195.0f, 88.0f);
}

static void play_ui_click(float hz)
{
    play_tone(hz, 15.0f, 46.0f);
}

/* ---- Widget helpers ---- */

static int32_t make_arc(int32_t diam, int32_t width, int32_t color, int32_t opa, int32_t sweep)
{
    int32_t a = ui_create(W_ARC, UI_ROOT);
    ui_set(a, P_WIDTH, diam);
    ui_set(a, P_HEIGHT, diam);
    ui_set(a, P_ALIGN, ALIGN_CENTER);
    ui_set(a, P_CLICKABLE, 0);
    ui_set(a, P_ARC_OPA, OPA_TRANSP);
    ui_set(a, P_BG_START_ANGLE, 0);
    ui_set(a, P_BG_END_ANGLE, 360);
    ui_set(a, P_START_ANGLE, 0);
    ui_set(a, P_END_ANGLE, sweep);
    ui_style(a, PART_INDICATOR, P_ARC_WIDTH, width);
    ui_style(a, PART_INDICATOR, P_ARC_COLOR, color);
    ui_style(a, PART_INDICATOR, P_ARC_OPA, opa);
    ui_style(a, PART_INDICATOR, P_ARC_ROUNDED, 1);
    ui_style(a, PART_KNOB, P_BG_OPA, OPA_TRANSP);
    ui_style(a, PART_KNOB, P_PAD_ALL, 0);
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

/* Position a 2-point W_LINE tightly around its endpoints for tiny LVGL dirty rects */
static void set_line_seg(int32_t line, int32_t x0, int32_t y0, int32_t x1, int32_t y1, int32_t pad)
{
    int32_t minx = x0 < x1 ? x0 : x1;
    int32_t miny = y0 < y1 ? y0 : y1;
    int32_t ox = minx - pad;
    int32_t oy = miny - pad;
    int32_t pts[4] = {x0 - ox, y0 - oy, x1 - ox, y1 - oy};
    ui_set(line, P_X, ox);
    ui_set(line, P_Y, oy);
    ui_line_points(line, pts, (int32_t)sizeof(pts));
}

static void show_toast(const char *txt, int32_t col, int32_t now_ms)
{
    ui_set_text(toast_lbl, P_TEXT, txt);
    ui_set(toast_lbl, P_TEXT_COLOR, col);
    ui_set(toast_lbl, P_HIDDEN, 0);
    toast_until_ms = now_ms + 1450;
}

static void spawn_sparks(float x, float y, int32_t col, int count, float spd_min, float spd_max)
{
    int spawned = 0;
    for (int i = 0; i < MAX_SPARKS && spawned < count; i++) {
        if (sparks[i].life > 0.0f) continue;
        float ang = ((float)(xorshift() & 1023u) / 1024.0f) * TWO_PI;
        float spd = spd_min + (spd_max - spd_min) * ((float)(xorshift() & 255u) / 255.0f);
        sparks[i].x = x;
        sparks[i].y = y;
        sparks[i].vx = cosf(ang) * spd;
        sparks[i].vy = sinf(ang) * spd;
        sparks[i].life = 0.40f + 0.28f * ((float)(xorshift() & 255u) / 255.0f);
        ui_set(sparks[i].obj, P_BG_COLOR, col);
        ui_set(sparks[i].obj, P_HIDDEN, 0);
        ui_set(sparks[i].obj, P_X, (int32_t)x - 3);
        ui_set(sparks[i].obj, P_Y, (int32_t)y - 3);
        spawned++;
    }
}

/* ---- Persistence ---- */

static void save_stats(void)
{
    save_data_t sd;
    sd.magic = SAVE_MAGIC;
    sd.vaults_cracked = vaults_cracked;
    for (int i = 0; i < NUM_DIFFS; i++) sd.best_ms[i] = best_ms[i];
    sd.diff_idx = diff_idx;
    sd.theme_idx = theme_idx;
    state_save("stats", &sd, (int32_t)sizeof(sd));
    state_dirty = 0;
}

/* ---- Rendering helpers ---- */

static void update_bolts(float retract, int32_t col)
{
    if (fabsf(retract - last_bolt_retract) < 0.005f && col == last_bolt_col && !theme_dirty) return;
    last_bolt_retract = retract;
    last_bolt_col = col;

    float r_in_locked = (float)R * 0.875f;
    float r_out_locked = (float)R * 0.960f;
    float shift = retract * ((float)R * 0.145f);
    float r0 = r_in_locked - shift;
    float r1 = r_out_locked - shift;

    for (int i = 0; i < NUM_BOLTS; i++) {
        float ang = (22.5f + (float)i * 45.0f) * DEG_TO_RAD;
        float ca = cosf(ang), sa = sinf(ang);
        int32_t x0 = cx + (int32_t)(ca * r0);
        int32_t y0 = cy + (int32_t)(sa * r0);
        int32_t x1 = cx + (int32_t)(ca * r1);
        int32_t y1 = cy + (int32_t)(sa * r1);
        ui_set(bolts[i], P_LINE_COLOR, col);
        set_line_seg(bolts[i], x0, y0, x1, y1, 8);
    }
}

static void update_dir_indicator(int req_dir, int is_warn, int hidden)
{
    const theme_t *th = &THEMES[theme_idx];
    if (hidden) {
        if (last_dir_shown != 99) {
            ui_set(dir_arc, P_HIDDEN, 1);
            ui_set(dir_arrow, P_HIDDEN, 1);
            last_dir_shown = 99;
        }
        return;
    }

    if (req_dir == last_dir_shown && is_warn == last_dir_warn && !theme_dirty) return;
    last_dir_shown = req_dir;
    last_dir_warn = is_warn;

    int32_t col = is_warn ? th->warn : th->accent;
    int32_t opa = is_warn ? 255 : 210;
    ui_set(dir_arc, P_HIDDEN, 0);
    ui_style(dir_arc, PART_INDICATOR, P_ARC_COLOR, col);
    ui_style(dir_arc, PART_INDICATOR, P_ARC_OPA, opa);

    /* Arrowhead chevron at end of the 228..312 deg top arch */
    float r_dir = (float)R * 0.460f;
    float ang_deg = (req_dir > 0) ? 312.0f : 228.0f;
    float a = ang_deg * DEG_TO_RAD;
    float rx = cosf(a), ry = sinf(a);
    float tx = -sinf(a), ty = cosf(a); /* CW unit tangent */
    float s = (req_dir > 0) ? 1.0f : -1.0f;

    float px = (float)cx + rx * r_dir;
    float py = (float)cy + ry * r_dir;
    int32_t x_tip = (int32_t)(px + s * tx * 5.0f);
    int32_t y_tip = (int32_t)(py + s * ty * 5.0f);
    int32_t x_b1  = (int32_t)(px - s * tx * 9.0f + rx * 7.0f);
    int32_t y_b1  = (int32_t)(py - s * ty * 9.0f + ry * 7.0f);
    int32_t x_b2  = (int32_t)(px - s * tx * 9.0f - rx * 7.0f);
    int32_t y_b2  = (int32_t)(py - s * ty * 9.0f - ry * 7.0f);

    int32_t minx = x_tip < x_b1 ? x_tip : x_b1;
    if (x_b2 < minx) minx = x_b2;
    int32_t miny = y_tip < y_b1 ? y_tip : y_b1;
    if (y_b2 < miny) miny = y_b2;
    int32_t ox = minx - 4;
    int32_t oy = miny - 4;
    int32_t pts[6] = {x_b1 - ox, y_b1 - oy, x_tip - ox, y_tip - oy, x_b2 - ox, y_b2 - oy};

    ui_set(dir_arrow, P_HIDDEN, 0);
    ui_set(dir_arrow, P_LINE_COLOR, col);
    ui_set(dir_arrow, P_LINE_OPA, opa);
    ui_set(dir_arrow, P_X, ox);
    ui_set(dir_arrow, P_Y, oy);
    ui_line_points(dir_arrow, pts, (int32_t)sizeof(pts));
}

static void update_dial_geometry(void)
{
    const theme_t *th = &THEMES[theme_idx];
    int active = notch_from_deg(dial_deg);
    int on_target = (game_state == ST_CRACKING && right_dir_engaged && active == secret[step]);
    int geom_changed = (fabsf(dial_deg - last_render_deg) > 0.12f);

    if (!geom_changed && active == last_active_notch && on_target == last_on_target && !theme_dirty) return;
    last_render_deg = dial_deg;

    float r_out = (float)R * 0.845f;
    float r_maj = (float)R * 0.752f;
    float r_min = (float)R * 0.794f;
    float r_num = (float)R * 0.655f;

    for (int i = 0; i < NUM_NOTCHES; i++) {
        int is_major = ((i % 5) == 0);
        if (geom_changed) {
            float ang = (-90.0f + dial_deg + (float)i * DEG_PER_NOTCH) * DEG_TO_RAD;
            float ca = cosf(ang), sa = sinf(ang);
            float r0 = is_major ? r_maj : r_min;
            int32_t x0 = cx + (int32_t)(ca * r0);
            int32_t y0 = cy + (int32_t)(sa * r0);
            int32_t x1 = cx + (int32_t)(ca * r_out);
            int32_t y1 = cy + (int32_t)(sa * r_out);
            set_line_seg(ticks[i], x0, y0, x1, y1, 4);
        }

        if (theme_dirty || i == active || i == last_active_notch) {
            int32_t col;
            if (i == active) {
                col = on_target ? th->lock_ok : th->accent_hi;
            } else if (is_major) {
                col = th->accent;
            } else {
                col = th->minor_tick;
            }
            ui_set(ticks[i], P_LINE_COLOR, col);
        }
    }

    for (int m = 0; m < NUM_MAJOR; m++) {
        int notch = m * 5;
        if (geom_changed) {
            float ang = (-90.0f + dial_deg + (float)notch * DEG_PER_NOTCH) * DEG_TO_RAD;
            int32_t lx = cx + (int32_t)(cosf(ang) * r_num) - 18;
            int32_t ly = cy + (int32_t)(sinf(ang) * r_num) - 9;
            ui_set(major_lbl[m], P_X, lx);
            ui_set(major_lbl[m], P_Y, ly);
        }
        if (theme_dirty || active != last_active_notch) {
            int near_top = (circ_dist(notch, active) <= 1);
            ui_set(major_lbl[m], P_TEXT_COLOR, near_top ? th->accent_hi : th->accent);
        }
    }

    last_active_notch = active;
    last_on_target = on_target;
}

static void update_combo_label(void)
{
    const theme_t *th = &THEMES[theme_idx];
    char buf[40];
    char *p = buf;
    for (int i = 0; i < num_tumblers; i++) {
        if (i > 0) p = put_str(p, num_tumblers >= 5 ? "-" : " - ");
        if (i < step || game_state == ST_OPEN) {
            p = put_int2(p, cracked[i]);
        } else {
            p = put_str(p, "--");
        }
    }
    *p = 0;
    ui_set_text(combo_lbl, P_TEXT, buf);
    ui_set(combo_lbl, P_TEXT_FONT, num_tumblers >= 5 ? FONT_14 : FONT_16);
    ui_set(combo_lbl, P_TEXT_COLOR, game_state == ST_OPEN ? th->lock_ok : th->accent);
}

static void update_hub_text(int32_t now_ms)
{
    const theme_t *th = &THEMES[theme_idx];

    if (game_state == ST_OPEN) {
        if (!hub_dirty && !theme_dirty) return;
        hub_dirty = 0;
        ui_set_text(diff_lbl, P_TEXT, "VAULT OPEN");
        ui_set(diff_lbl, P_TEXT_COLOR, th->lock_ok);
        ui_set_text(dir_lbl, P_TEXT, "CRACKED IN (SEC)");
        ui_set(dir_lbl, P_TEXT_COLOR, th->accent_hi);

        char tb[16];
        *put_time_compact(tb, crack_time_ms) = 0;
        ui_set_text(dial_num_lbl, P_TEXT, tb);
        ui_set(dial_num_lbl, P_TEXT_COLOR, th->lock_ok);

        char sb[40];
        char *sp = put_str(sb, "BEST ");
        sp = put_time_compact(sp, best_ms[diff_idx] > 0 ? best_ms[diff_idx] : crack_time_ms);
        sp = put_str(sp, "s  #");
        sp = put_int(sp, vaults_cracked);
        *sp = 0;
        ui_set_text(status_lbl, P_TEXT, sb);
        ui_set(status_lbl, P_TEXT_COLOR, 0xCBD5E1);
        ui_set(sub_lbl, P_HIDDEN, 0);
        ui_set(sub_lbl, P_TEXT_COLOR, th->accent);
        update_combo_label();
        return;
    }

    if (hub_dirty || theme_dirty) {
        hub_dirty = 0;
        ui_set(sub_lbl, P_HIDDEN, 1);

        /* Top badge: e.g. "STD  1/3" */
        char db[24];
        char *dp = put_str(db, DIFFS[diff_idx].short_name);
        dp = put_str(dp, "  ");
        dp = put_int(dp, step + 1);
        *dp++ = '/';
        dp = put_int(dp, num_tumblers);
        *dp = 0;
        ui_set_text(diff_lbl, P_TEXT, db);
        ui_set(diff_lbl, P_TEXT_COLOR, th->accent);

        /* Direction / status prompt */
        int req = req_dir_for_step(step);
        int on_target = (right_dir_engaged && cur_notch == secret[step]);
        if (warn_flash_t > 0.0f) {
            ui_set_text(dir_lbl, P_TEXT, req > 0 ? "TURN CW >>" : "<< TURN CCW");
            ui_set(dir_lbl, P_TEXT_COLOR, th->warn);
        } else if (on_target) {
            ui_set_text(dir_lbl, P_TEXT, "HOLD / TAP!");
            ui_set(dir_lbl, P_TEXT_COLOR, th->lock_ok);
        } else {
            ui_set_text(dir_lbl, P_TEXT, req > 0 ? "TURN CW >>" : "<< TURN CCW");
            ui_set(dir_lbl, P_TEXT_COLOR, th->accent_hi);
        }

        /* Big live dial number (digits only for FONT_48) */
        char nb[8];
        *put_int2(nb, cur_notch) = 0;
        ui_set_text(dial_num_lbl, P_TEXT, nb);
        ui_set(dial_num_lbl, P_TEXT_COLOR, on_target ? th->lock_ok : 0xFFFFFF);

        update_combo_label();
    }

    /* Live elapsed timer (updates only at 10 Hz when tenths change) */
    int32_t elapsed = now_ms - start_ms;
    int32_t tenths = elapsed / 100;
    if (tenths != last_timer_tenths || theme_dirty) {
        last_timer_tenths = tenths;
        char sb[24];
        char *sp = put_time_compact(sb, elapsed);
        *sp++ = 's';
        *sp = 0;
        ui_set_text(status_lbl, P_TEXT, sb);
        ui_set(status_lbl, P_TEXT_COLOR, 0x94A3B8);
    }
}

static void update_stethoscope(int32_t now_ms)
{
    const theme_t *th = &THEMES[theme_idx];
    int level = 0; /* 0=off, 1=far(3), 2=mid(2), 3=close(1), 4=lock(0), 5=open */
    if (game_state == ST_OPEN) {
        level = 5;
    } else if (right_dir_engaged) {
        int d = circ_dist(cur_notch, secret[step]);
        if (d == 0) level = 4;
        else if (d == 1) level = 3;
        else if (d == 2) level = 2;
        else if (d == 3) level = 1;
    }

    int32_t col = (level >= 4) ? th->lock_ok : th->accent;
    if (level == last_steth_level && col == last_steth_col && !theme_dirty && level < 4) {
        return;
    }
    last_steth_level = level;
    last_steth_col = col;

    if (level == 0) {
        ui_set(steth_arc, P_HIDDEN, 1);
        return;
    }

    int32_t half_sweep = 12;
    int32_t opa = 100;
    if (level == 1) { half_sweep = 12; opa = 95; }
    else if (level == 2) { half_sweep = 20; opa = 155; }
    else if (level == 3) { half_sweep = 29; opa = 215; }
    else if (level == 4) {
        float pulse = 0.5f + 0.5f * sinf((float)now_ms * 0.014f);
        half_sweep = 36 + (int32_t)(pulse * 6.0f);
        opa = 215 + (int32_t)(pulse * 40.0f);
    } else {
        float pulse = 0.5f + 0.5f * sinf((float)now_ms * 0.008f);
        half_sweep = 180;
        opa = 160 + (int32_t)(pulse * 85.0f);
    }

    ui_set(steth_arc, P_HIDDEN, 0);
    ui_style(steth_arc, PART_INDICATOR, P_ARC_COLOR, col);
    ui_style(steth_arc, PART_INDICATOR, P_ARC_OPA, opa);
    if (half_sweep >= 180) {
        ui_set(steth_arc, P_ROTATION, 0);
        ui_set(steth_arc, P_END_ANGLE, 360);
    } else {
        ui_set(steth_arc, P_ROTATION, 270 - half_sweep);
        ui_set(steth_arc, P_END_ANGLE, half_sweep * 2);
    }
}

static void update_hold_ring(void)
{
    const theme_t *th = &THEMES[theme_idx];
    int sweep = 0;
    int32_t col = th->lock_ok;

    if (game_state == ST_OPEN) {
        sweep = 360;
        col = th->lock_ok;
    } else if (hold_t > 0.01f) {
        float frac = hold_t / HOLD_LOCK_SEC;
        if (frac > 1.0f) frac = 1.0f;
        sweep = (int)(frac * 360.0f);
        if (sweep < 4) sweep = 4;
    }

    if (sweep == last_hold_sweep && !theme_dirty) return;
    last_hold_sweep = sweep;

    if (sweep <= 0) {
        ui_set(hold_arc, P_HIDDEN, 1);
    } else {
        ui_set(hold_arc, P_HIDDEN, 0);
        ui_style(hold_arc, PART_INDICATOR, P_ARC_COLOR, col);
        ui_set(hold_arc, P_END_ANGLE, sweep);
    }
}

static void apply_theme(void)
{
    const theme_t *th = &THEMES[theme_idx];
    theme_dirty = 1;

    ui_style(outer_rim, PART_INDICATOR, P_ARC_COLOR, th->rim);
    ui_style(dial_bezel, PART_INDICATOR, P_ARC_COLOR, th->accent_dim);

    ui_set(ptr_glow, P_LINE_COLOR, th->accent);
    ui_set(ptr_core, P_LINE_COLOR, th->accent_hi);
    ui_set(ptr_jewel, P_BG_COLOR, th->accent_hi);
    ui_set(ptr_jewel, P_BORDER_COLOR, th->accent);

    ui_set(hub_disc, P_BG_COLOR, th->hub_bg);
    ui_set(hub_disc, P_BORDER_COLOR, game_state == ST_OPEN ? th->lock_ok : th->accent_dim);

    update_bolts(bolt_retract, game_state == ST_OPEN ? th->lock_ok : th->bolt);
    update_dial_geometry();
    update_hold_ring();
    update_dir_indicator(req_dir_for_step(step), warn_flash_t > 0.0f, game_state == ST_OPEN);
    update_stethoscope(sys_millis());
    update_hub_text(sys_millis());

    theme_dirty = 0;
}

/* ---- Gameplay transitions ---- */

static void start_new_vault(int32_t now_ms, int silent)
{
    const theme_t *th = &THEMES[theme_idx];
    num_tumblers = DIFFS[diff_idx].tumblers;
    game_state = ST_CRACKING;
    step = 0;
    dial_deg = 0.0f;
    prev_frame_deg = 0.0f;
    inertia_vel = 0.0f;
    dial_vel = 0.0f;
    gyro_accum_deg = 0.0f;
    gyro_vel_dps = 0.0f;
    cur_notch = 0;
    right_dir_engaged = 0;
    hold_t = 0.0f;
    warn_flash_t = 0.0f;
    bolt_pulse_t = 0.0f;
    bolt_retract = 0.0f;
    start_ms = now_ms;
    crack_time_ms = 0;
    last_timer_tenths = -1;

    /* Generate well-spaced combination */
    int prev = 0;
    for (int i = 0; i < num_tumblers; i++) {
        int cand = 0;
        int min_gap = (i == 0) ? 6 : 8;
        for (int tries = 0; tries < 24; tries++) {
            cand = (int)(xorshift() % (uint32_t)NUM_NOTCHES);
            if (circ_dist(cand, prev) >= min_gap) break;
        }
        secret[i] = cand;
        cracked[i] = 0;
        prev = cand;
    }

    last_render_deg = -9999.0f;
    last_active_notch = -1;
    last_on_target = -1;
    last_hold_sweep = -1;
    last_steth_level = -1;
    last_dir_shown = 0;
    last_bolt_retract = -1.0f;
    last_bolt_col = -1;
    hub_dirty = 1;

    ui_set(hub_disc, P_BORDER_COLOR, th->accent_dim);
    apply_theme();

    if (!silent) {
        play_ui_click(1180.0f);
        show_toast("NEW VAULT", th->accent, now_ms);
    }
}

static void lock_current_tumbler(int32_t now_ms)
{
    const theme_t *th = &THEMES[theme_idx];
    int locked_step = step;
    cracked[step] = secret[step];
    step++;
    hold_t = 0.0f;
    right_dir_engaged = 0;
    warn_flash_t = 0.0f;
    inertia_vel = 0.0f;

    if (step >= num_tumblers) {
        /* VAULT OPEN! */
        game_state = ST_OPEN;
        crack_time_ms = now_ms - start_ms;
        if (crack_time_ms < 100) crack_time_ms = 100;
        open_ms = now_ms;
        vaults_cracked++;
        if (best_ms[diff_idx] == 0 || crack_time_ms < best_ms[diff_idx]) {
            best_ms[diff_idx] = crack_time_ms;
        }
        state_dirty = 1;
        save_stats();

        ui_set(hub_disc, P_BORDER_COLOR, th->lock_ok);
        spawn_sparks((float)cx, (float)cy, th->lock_ok, MAX_SPARKS, 140.0f, 290.0f);
        play_vault_open_sound();
        hub_dirty = 1;
        update_dir_indicator(1, 0, 1);
        update_hold_ring();
        update_stethoscope(now_ms);
        update_hub_text(now_ms);
    } else {
        /* Tumbler locked; advance to next alternating direction */
        bolt_pulse_t = 0.28f;
        spawn_sparks((float)cx, (float)cy, th->accent_hi, 7, 100.0f, 210.0f);
        play_tumbler_lock_sound(locked_step);
        last_dir_shown = 0;
        hub_dirty = 1;
        update_dir_indicator(req_dir_for_step(step), 0, 0);
        update_hold_ring();
        update_stethoscope(now_ms);
        update_hub_text(now_ms);
    }
}

static void apply_dial_delta(float d_deg, int32_t now_ms)
{
    if (game_state != ST_CRACKING) return;
    if (fabsf(d_deg) < 0.0001f) return;

    dial_deg += d_deg;
    /* Keep dial_deg bounded to prevent float precision loss over long play */
    if (dial_deg > 36000.0f) { dial_deg -= 36000.0f; prev_frame_deg -= 36000.0f; }
    if (dial_deg < -36000.0f) { dial_deg += 36000.0f; prev_frame_deg += 36000.0f; }

    int old_notch = cur_notch;
    int new_notch = notch_from_deg(dial_deg);
    if (new_notch != old_notch) {
        int move_dir = (d_deg > 0.0f) ? 1 : -1;
        int req = req_dir_for_step(step);
        cur_notch = new_notch;
        hold_t = 0.0f;

        if (move_dir == req) {
            right_dir_engaged = 1;
            warn_flash_t = 0.0f;
            /* Check all crossed notches so a fast spin still catches the tumbler-drop cue */
            int min_dist = circ_dist(new_notch, secret[step]);
            int n = old_notch;
            int step_n = -move_dir; /* CW (+1) moves notch index downward */
            for (int k = 0; k < 6 && n != new_notch; k++) {
                n = (n + step_n + NUM_NOTCHES) % NUM_NOTCHES;
                int d = circ_dist(n, secret[step]);
                if (d < min_dist) min_dist = d;
            }
            play_notch_sound(cur_notch, min_dist, 1, now_ms);
        } else {
            right_dir_engaged = 0;
            warn_flash_t = 0.45f;
            play_wrong_dir_sound(now_ms);
        }
        hub_dirty = 1;
        update_hub_text(now_ms);
    }
}

/* ---- Gyroscope polling ---- */

static void poll_gyro(void)
{
    if (gyro_dev <= 0) return;
    gadget_reading_t samples[16];
    int32_t n = dev_take(gyro_dev, samples, (int32_t)sizeof(samples));
    if (n <= 0) return;

    has_gyro = 1;
    for (int i = 0; i < n; i++) {
        float gdt = 0.02f;
        if (last_gyro_ms > 0) {
            int32_t dms = samples[i].t_ms - last_gyro_ms;
            if (dms > 0 && dms < 200) gdt = (float)dms * 0.001f;
        }
        last_gyro_ms = samples[i].t_ms;
        if (gdt < 0.002f) gdt = 0.002f;
        if (gdt > 0.06f) gdt = 0.06f;

        float gz = samples[i].v[DEV_GYRO_Z];
        /* Slowly track zero-rate bias when held steady */
        if (fabsf(gz) < 4.5f) {
            gyro_bias += (gz - gyro_bias) * 0.025f;
            if (gyro_bias > 12.0f) gyro_bias = 12.0f;
            if (gyro_bias < -12.0f) gyro_bias = -12.0f;
        }

        float wz = gz - gyro_bias;
        float wz_eff = 0.0f;
        if (wz > GYRO_DEADBAND_DPS) wz_eff = wz - GYRO_DEADBAND_DPS;
        else if (wz < -GYRO_DEADBAND_DPS) wz_eff = wz + GYRO_DEADBAND_DPS;

        /* +Z points out of screen: CW wrist twist => gz < 0 => positive CW dial delta */
        float rate_cw = -wz_eff * GYRO_GAIN;
        gyro_vel_dps += (rate_cw - gyro_vel_dps) * 0.35f;
        if (!touch_dragging && game_state == ST_CRACKING) {
            gyro_accum_deg += rate_cw * gdt;
        }
    }
}

/* ---- Lifecycle callbacks ---- */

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

    const theme_t *th = &THEMES[theme_idx];

    /* 1. Outer vault casing rim & stethoscope resonance arc */
    outer_rim = make_arc((int32_t)((float)R * 1.95f), 4, th->rim, 200, 360);
    steth_arc = make_arc((int32_t)((float)R * 1.80f), 6, th->accent, 0, 24);
    ui_set(steth_arc, P_HIDDEN, 1);

    /* 2. Eight retractable vault locking bolts */
    for (int i = 0; i < NUM_BOLTS; i++) {
        bolts[i] = ui_create(W_LINE, UI_ROOT);
        ui_set(bolts[i], P_LINE_WIDTH, 11);
        ui_set(bolts[i], P_LINE_OPA, 225);
        ui_set(bolts[i], P_LINE_ROUNDED, 1);
        ui_set(bolts[i], P_CLICKABLE, 0);
    }

    /* 3. Dial outer bezel ring */
    dial_bezel = make_arc((int32_t)((float)R * 1.72f), 2, th->accent_dim, 180, 360);

    /* 4. 40 crisp dial ticks */
    for (int i = 0; i < NUM_NOTCHES; i++) {
        int is_major = ((i % 5) == 0);
        ticks[i] = ui_create(W_LINE, UI_ROOT);
        ui_set(ticks[i], P_LINE_WIDTH, is_major ? 4 : 2);
        ui_set(ticks[i], P_LINE_OPA, is_major ? 250 : 190);
        ui_set(ticks[i], P_LINE_ROUNDED, 1);
        ui_set(ticks[i], P_CLICKABLE, 0);
    }

    /* 5. 8 major numbered labels (0, 5, 10, ..., 35) */
    for (int m = 0; m < NUM_MAJOR; m++) {
        char nb[4];
        *put_int(nb, m * 5) = 0;
        major_lbl[m] = ui_create(W_LABEL, UI_ROOT);
        ui_set(major_lbl[m], P_WIDTH, 36);
        ui_set(major_lbl[m], P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
        ui_set(major_lbl[m], P_TEXT_FONT, FONT_16);
        ui_set(major_lbl[m], P_TEXT_COLOR, th->accent);
        ui_set_text(major_lbl[m], P_TEXT, nb);
        ui_set(major_lbl[m], P_CLICKABLE, 0);
    }

    /* 6. Fixed 12 o'clock gleaming pointer chevron + top jewel */
    int32_t py_top = cy - (int32_t)((float)R * 0.945f);
    int32_t py_tip = cy - (int32_t)((float)R * 0.840f);
    int32_t pw = 11;
    int32_t pox = cx - pw - 5;
    int32_t poy = py_top - 5;
    int32_t ppts[6] = {
        cx - pw - pox, py_top - poy,
        cx - pox,      py_tip - poy,
        cx + pw - pox, py_top - poy,
    };
    ptr_glow = ui_create(W_LINE, UI_ROOT);
    ui_set(ptr_glow, P_LINE_WIDTH, 8);
    ui_set(ptr_glow, P_LINE_OPA, 110);
    ui_set(ptr_glow, P_LINE_ROUNDED, 1);
    ui_set(ptr_glow, P_CLICKABLE, 0);
    ui_set(ptr_glow, P_X, pox);
    ui_set(ptr_glow, P_Y, poy);
    ui_line_points(ptr_glow, ppts, (int32_t)sizeof(ppts));

    ptr_core = ui_create(W_LINE, UI_ROOT);
    ui_set(ptr_core, P_LINE_WIDTH, 3);
    ui_set(ptr_core, P_LINE_OPA, 255);
    ui_set(ptr_core, P_LINE_ROUNDED, 1);
    ui_set(ptr_core, P_CLICKABLE, 0);
    ui_set(ptr_core, P_X, pox);
    ui_set(ptr_core, P_Y, poy);
    ui_line_points(ptr_core, ppts, (int32_t)sizeof(ppts));

    ptr_jewel = make_dot(10, th->accent_hi, 255);
    ui_set(ptr_jewel, P_BORDER_WIDTH, 2);
    ui_set(ptr_jewel, P_BORDER_COLOR, th->accent);
    ui_set(ptr_jewel, P_X, cx - 5);
    ui_set(ptr_jewel, P_Y, py_top - 6);

    /* 7. Center vault hub disc + lock-in progress ring + directional turn arc */
    int32_t hub_d = (int32_t)((float)R * 1.02f);
    hub_disc = make_dot(hub_d, th->hub_bg, 250);
    ui_set(hub_disc, P_ALIGN, ALIGN_CENTER);
    ui_set(hub_disc, P_BORDER_WIDTH, 3);
    ui_set(hub_disc, P_BORDER_COLOR, th->accent_dim);
    ui_set(hub_disc, P_BORDER_OPA, 230);

    hold_arc = make_arc((int32_t)((float)R * 1.09f), 7, th->lock_ok, 245, 0);
    ui_set(hold_arc, P_ROTATION, 270);
    ui_set(hold_arc, P_HIDDEN, 1);

    dir_arc = make_arc((int32_t)((float)R * 0.92f), 4, th->accent, 210, 84);
    ui_set(dir_arc, P_ROTATION, 228);

    dir_arrow = ui_create(W_LINE, UI_ROOT);
    ui_set(dir_arrow, P_LINE_WIDTH, 4);
    ui_set(dir_arrow, P_LINE_ROUNDED, 1);
    ui_set(dir_arrow, P_CLICKABLE, 0);

    /* 8. Center hub labels */
    diff_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(diff_lbl, P_WIDTH, 160);
    ui_set(diff_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(diff_lbl, P_TEXT_FONT, FONT_14);
    ui_set(diff_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(diff_lbl, P_Y, -78);
    ui_set(diff_lbl, P_CLICKABLE, 0);

    dir_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(dir_lbl, P_WIDTH, 170);
    ui_set(dir_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(dir_lbl, P_TEXT_FONT, FONT_14);
    ui_set(dir_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(dir_lbl, P_Y, -56);
    ui_set(dir_lbl, P_CLICKABLE, 0);

    dial_num_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(dial_num_lbl, P_WIDTH, 190);
    ui_set(dial_num_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(dial_num_lbl, P_TEXT_FONT, FONT_48);
    ui_set(dial_num_lbl, P_TEXT_COLOR, 0xFFFFFF);
    ui_set(dial_num_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(dial_num_lbl, P_Y, -10);
    ui_set(dial_num_lbl, P_CLICKABLE, 0);

    combo_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(combo_lbl, P_WIDTH, 196);
    ui_set(combo_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(combo_lbl, P_TEXT_FONT, FONT_16);
    ui_set(combo_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(combo_lbl, P_Y, 34);
    ui_set(combo_lbl, P_CLICKABLE, 0);

    status_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(status_lbl, P_WIDTH, 180);
    ui_set(status_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(status_lbl, P_TEXT_FONT, FONT_14);
    ui_set(status_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(status_lbl, P_Y, 60);
    ui_set(status_lbl, P_CLICKABLE, 0);

    sub_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(sub_lbl, P_WIDTH, 160);
    ui_set(sub_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(sub_lbl, P_TEXT_FONT, FONT_14);
    ui_set(sub_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(sub_lbl, P_Y, 82);
    ui_set_text(sub_lbl, P_TEXT, "TAP NEW VAULT");
    ui_set(sub_lbl, P_CLICKABLE, 0);
    ui_set(sub_lbl, P_HIDDEN, 1);

    /* 9. Celebration sparks */
    for (int i = 0; i < MAX_SPARKS; i++) {
        sparks[i].obj = make_dot(7, th->accent_hi, 240);
        ui_set(sparks[i].obj, P_HIDDEN, 1);
    }

    /* 10. Floating toast pill */
    toast_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(toast_lbl, P_ALIGN, ALIGN_BOTTOM_MID);
    ui_set(toast_lbl, P_Y, -34);
    ui_set(toast_lbl, P_TEXT_FONT, FONT_14);
    ui_set(toast_lbl, P_BG_COLOR, 0x0E131B);
    ui_set(toast_lbl, P_BG_OPA, 220);
    ui_set(toast_lbl, P_RADIUS, RADIUS_CIRCLE);
    ui_set(toast_lbl, P_PAD_LEFT, 14);
    ui_set(toast_lbl, P_PAD_RIGHT, 14);
    ui_set(toast_lbl, P_PAD_TOP, 5);
    ui_set(toast_lbl, P_PAD_BOTTOM, 5);
    ui_set(toast_lbl, P_CLICKABLE, 0);
    ui_set(toast_lbl, P_HIDDEN, 1);

    /* Open QMI8658 gyroscope (50 Hz) and locate ES8311 speaker */
    gyro_dev = dev_find(DEV_GYRO);
    if (gyro_dev > 0 && dev_open(gyro_dev, 50) >= 0) {
        has_gyro = 1;
    }
    speaker_dev = dev_find(DEV_SPEAKER);

    /* Request saved stats asynchronously (fails silently if offline) */
    int32_t op = state_load("stats", &load_buf, (int32_t)sizeof(load_buf));
    if (op > 0) load_op = op;

    last_frame_ms = sys_millis();
    start_new_vault(last_frame_ms, 1);
    show_toast(has_gyro ? "TWIST OR DRAG" : "DRAG BEZEL", th->accent, last_frame_ms);
    sys_frame_rate(30);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    int32_t now = sys_millis();

    if (type == EV_DEV_DATA && a == gyro_dev) {
        poll_gyro();
    } else if (type == EV_SCREEN && a == 1) {
        last_frame_ms = now;
        last_gyro_ms = 0;
    } else if (type == EV_DONE && a == load_op && load_op > 0) {
        load_op = 0;
        if (b == (int32_t)sizeof(save_data_t) && load_buf.magic == SAVE_MAGIC) {
            vaults_cracked = load_buf.vaults_cracked;
            for (int i = 0; i < NUM_DIFFS; i++) best_ms[i] = load_buf.best_ms[i];
            if (load_buf.theme_idx >= 0 && load_buf.theme_idx < NUM_THEMES) {
                theme_idx = load_buf.theme_idx;
            }
            if (load_buf.diff_idx >= 0 && load_buf.diff_idx < NUM_DIFFS && load_buf.diff_idx != diff_idx) {
                diff_idx = load_buf.diff_idx;
                start_new_vault(now, 1);
            } else {
                apply_theme();
            }
        }
    } else if (type == EV_TOUCH_DOWN) {
        touch_down = 1;
        touch_moved = 0;
        touch_dragging = 0;
        down_x = a;
        down_y = b;
        last_touch_ms = now;
        touch_ang_vel = 0.0f;

        if (game_state == ST_CRACKING) {
            float dx = (float)(a - cx);
            float dy = (float)(b - cy);
            float dist = sqrtf(dx * dx + dy * dy);
            if (dist >= (float)R * 0.28f) {
                touch_dragging = 1;
                last_touch_ang = atan2f(dy, dx) * RAD_TO_DEG;
                inertia_vel = 0.0f;
            }
        }
    } else if (type == EV_TOUCH_MOVE) {
        if (!touch_down || game_state != ST_CRACKING) return;
        int32_t mdx = a - down_x;
        int32_t mdy = b - down_y;
        if (mdx * mdx + mdy * mdy > 16 * 16) {
            touch_moved = 1;
        }
        float dx = (float)(a - cx);
        float dy = (float)(b - cy);
        float dist = sqrtf(dx * dx + dy * dy);
        if (dist >= (float)R * 0.20f) {
            float ang = atan2f(dy, dx) * RAD_TO_DEG;
            if (touch_dragging) {
                float d_ang = angle_diff_deg(ang, last_touch_ang);
                /* Ignore single-sample glitches */
                if (fabsf(d_ang) < 65.0f) {
                    apply_dial_delta(d_ang, now);
                    int32_t dt_ms = now - last_touch_ms;
                    if (dt_ms >= 4 && dt_ms <= 120) {
                        float inst_v = d_ang / ((float)dt_ms * 0.001f);
                        touch_ang_vel += (inst_v - touch_ang_vel) * 0.45f;
                    }
                }
            }
            last_touch_ang = ang;
            last_touch_ms = now;
            touch_dragging = 1;
        }
    } else if (type == EV_TOUCH_UP) {
        if (!touch_down) return;
        touch_down = 0;

        if (touch_dragging && touch_moved && game_state == ST_CRACKING) {
            /* Release with weighted vault-dial inertia unless finger paused before lift */
            if (now - last_touch_ms <= 65) {
                float v = touch_ang_vel;
                if (v > 420.0f) v = 420.0f;
                if (v < -420.0f) v = -420.0f;
                if (fabsf(v) > 28.0f) inertia_vel = v;
            }
        } else if (!touch_moved) {
            if (game_state == ST_OPEN) {
                if (now - open_ms > 350) {
                    start_new_vault(now, 0);
                }
            } else {
                float dx = (float)(a - cx);
                float dy = (float)(b - cy);
                float dist = sqrtf(dx * dx + dy * dy);
                if (dist < (float)R * 0.56f && right_dir_engaged && cur_notch == secret[step]) {
                    lock_current_tumbler(now);
                }
            }
        }
        touch_dragging = 0;
    } else if (type == EV_BUTTON) {
        if (a == BUTTON_PRIMARY && b == BTN_UP) {
            start_new_vault(now, 0);
        } else if (a == BUTTON_SECONDARY) {
            if (b == BTN_DOWN) {
                sec_long_fired = 0;
            } else if (b == BTN_LONG) {
                sec_long_fired = 1;
                theme_idx = (theme_idx + 1) % NUM_THEMES;
                state_dirty = 1;
                apply_theme();
                play_ui_click(1440.0f);
                show_toast(THEMES[theme_idx].name, THEMES[theme_idx].accent, now);
            } else if (b == BTN_UP) {
                if (sec_long_fired) {
                    sec_long_fired = 0;
                } else {
                    diff_idx = (diff_idx + 1) % NUM_DIFFS;
                    state_dirty = 1;
                    start_new_vault(now, 1);
                    play_ui_click(960.0f + (float)diff_idx * 220.0f);
                    show_toast(DIFFS[diff_idx].toast_name, THEMES[theme_idx].accent, now);
                }
            }
        }
    }
}

GADGET_EXPORT(on_frame) void on_frame(int32_t now_ms)
{
    float dt = (float)(now_ms - last_frame_ms) * 0.001f;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.08f) dt = 0.08f;
    last_frame_ms = now_ms;

    if (toast_until_ms && now_ms > toast_until_ms) {
        ui_set(toast_lbl, P_HIDDEN, 1);
        toast_until_ms = 0;
    }

    poll_gyro();

    if (game_state == ST_CRACKING) {
        /* Decay touch angular velocity if finger rests still on bezel */
        if (touch_dragging && (now_ms - last_touch_ms) > 45) {
            touch_ang_vel *= 0.4f;
        }

        /* Apply gyro twist when not actively dragging with finger */
        if (!touch_dragging && fabsf(gyro_accum_deg) > 0.001f) {
            float d = gyro_accum_deg;
            gyro_accum_deg = 0.0f;
            inertia_vel = 0.0f;
            apply_dial_delta(d, now_ms);
        } else {
            gyro_accum_deg = 0.0f;
        }

        /* Apply touch release inertia with heavy mechanical damping */
        if (!touch_dragging && fabsf(inertia_vel) > 1.0f) {
            apply_dial_delta(inertia_vel * dt, now_ms);
            float damp = 1.0f - 6.8f * dt;
            if (damp < 0.15f) damp = 0.15f;
            inertia_vel *= damp;
            if (fabsf(inertia_vel) < 6.0f) inertia_vel = 0.0f;
        }

        /* Subtle magnetic notch detent when stationary & not touched */
        if (!touch_dragging && fabsf(inertia_vel) < 1.0f && fabsf(gyro_vel_dps) < 10.0f) {
            float nearest_deg = -(float)cur_notch * DEG_PER_NOTCH;
            float err = angle_diff_deg(nearest_deg, dial_deg);
            if (fabsf(err) > 0.08f && fabsf(err) < 4.5f) {
                dial_deg += err * (1.0f - expf(-12.0f * dt));
            }
        }

        dial_vel = (dial_deg - prev_frame_deg) / dt;
        prev_frame_deg = dial_deg;

        /* Decay wrong-direction flash */
        if (warn_flash_t > 0.0f) {
            warn_flash_t -= dt;
            if (warn_flash_t <= 0.0f) {
                warn_flash_t = 0.0f;
                hub_dirty = 1;
            }
        }

        /* Brief mechanical bolt kick when a tumbler locks */
        if (bolt_pulse_t > 0.0f) {
            bolt_pulse_t -= dt;
            if (bolt_pulse_t <= 0.0f) {
                bolt_pulse_t = 0.0f;
                update_bolts(0.0f, THEMES[theme_idx].bolt);
            } else {
                float u = bolt_pulse_t / 0.28f;
                float kick = sinf(u * PI_F) * 0.22f;
                update_bolts(kick, THEMES[theme_idx].lock_ok);
            }
        }

        /* Hold-to-lock progression when resting on target notch in correct direction */
        if (right_dir_engaged && cur_notch == secret[step]) {
            int steady = (fabsf(dial_vel) < 42.0f && fabsf(gyro_vel_dps) < 28.0f &&
                          (!touch_dragging || fabsf(touch_ang_vel) < 32.0f));
            if (steady) {
                hold_t += dt;
                if (hold_t >= HOLD_LOCK_SEC) {
                    lock_current_tumbler(now_ms);
                }
            }
        } else if (hold_t > 0.0f) {
            hold_t -= dt * 3.5f;
            if (hold_t < 0.0f) hold_t = 0.0f;
        }

        /* Update timer & visuals */
        if (game_state == ST_CRACKING) {
            update_dial_geometry();
            update_hold_ring();
            update_dir_indicator(req_dir_for_step(step), warn_flash_t > 0.0f, 0);
            update_stethoscope(now_ms);
            update_hub_text(now_ms);
        }
    } else {
        /* Vault Open celebration: smoothly retract all 8 locking bolts + pulse glow */
        if (bolt_retract < 1.0f) {
            bolt_retract += dt * 2.8f;
            if (bolt_retract > 1.0f) bolt_retract = 1.0f;
            /* Ease-out cubic for satisfying heavy mechanical slide */
            float inv = 1.0f - bolt_retract;
            float eased = 1.0f - inv * inv * inv;
            update_bolts(eased, THEMES[theme_idx].lock_ok);
        }
        update_stethoscope(now_ms);
    }

    /* Update celebration sparks */
    for (int i = 0; i < MAX_SPARKS; i++) {
        if (sparks[i].life > 0.0f) {
            sparks[i].x += sparks[i].vx * dt;
            sparks[i].y += sparks[i].vy * dt;
            sparks[i].vx *= 0.90f;
            sparks[i].vy *= 0.90f;
            sparks[i].life -= dt;
            if (sparks[i].life <= 0.0f) {
                ui_set(sparks[i].obj, P_HIDDEN, 1);
            } else {
                ui_set(sparks[i].obj, P_X, (int32_t)sparks[i].x - 3);
                ui_set(sparks[i].obj, P_Y, (int32_t)sparks[i].y - 3);
            }
        }
    }
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    if (gyro_dev > 0) {
        dev_close(gyro_dev);
    }
    if (state_dirty) {
        save_stats();
    }
    sys_keep_awake(0);
}
