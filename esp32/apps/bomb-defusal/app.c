/*
 * Bomb Defusal ("Steady Hand"): tactile IMU balance & bomb defusal gadget
 * for the Waveshare ESP32-S3-Touch-AMOLED-1.75C round display.
 *
 * Uses native LVGL W_ARC / W_LINE / W_OBJ / W_LABEL widgets with tightly
 * bounded dirty rects for silky 30 fps physics, QMI8658 6-axis IMU
 * ("accel" + "gyro") for tilt stabilization and micro-tremor detection,
 * capacitive touch for holding active circuit nodes, and Geiger-counter /
 * countdown / defusal / detonation sound synthesis via ES8311 ("speaker").
 *
 * Modes (Bottom button short press):
 *   1. DEFUSE     - Keep the unstable plasma core inside the shrinking
 *                   containment ring while holding each pulsing circuit node
 *                   to sever its wire before the fuse or instability blows.
 *   2. HOT POTATO - Pass the armed puck smoothly around the table! Hidden
 *                   fuse accelerates on every jolt or shaky hand; tap on
 *                   handoff to log a pass and earn a brief catch grace.
 *
 * Controls:
 *   - Tap screen / Top button: arm & start (captures natural hand angle)
 *   - Hold glowing rim node while steady: cut active wire (Defuse mode)
 *   - Tap screen while armed (Hot Potato): log clean handoff pass
 *   - Top button (short press): instant re-arm / restart
 *   - Bottom button (short press): switch mode (Defuse <-> Hot Potato)
 *   - Bottom button (long press): cycle difficulty (Rookie / Agent / EOD Pro)
 *   - Hold top button 2 s: exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"bomb-defusal\",\"title\":\"Bomb Defusal\",\"icon\":\"bolt\",\"color\":\"red\",\"uses\":[\"accel\",\"gyro\",\"speaker\"]}");

#define PI_F 3.14159265f
#define TWO_PI 6.28318530f
#define DEG_TO_RAD (PI_F / 180.0f)

#define MAX_WIRES 4
#define MAX_SPARKS 14
#define SAVE_MAGIC 0xB0BB0001u

enum {
    MODE_DEFUSE = 0,
    MODE_POTATO = 1,
    NUM_MODES = 2,
};

enum {
    ST_READY = 0,
    ST_ARMED = 1,
    ST_DEFUSED = 2,
    ST_BOOM = 3,
};

typedef struct {
    const char *short_name;
    const char *toast_name;
    int wires;
    float fuse_sec;
    float ring_start_frac;   /* containment ring radius as fraction of R */
    float ring_shrink_step;  /* shrink per cut wire */
    float tilt_gain;         /* core accel from tilt */
    float drift_amp;         /* organic plasma drift force */
    float tremor_sens;       /* tremor -> instability multiplier */
    float cut_sec;           /* hold time per wire */
    float potato_min_sec;
    float potato_max_sec;
    float potato_jolt_burn;  /* extra fuse seconds burned per jolt unit */
} diff_cfg_t;

static const diff_cfg_t DIFFS[] = {
    {
        "ROOKIE", "ROOKIE - 3 WIRES",
        3, 28.0f, 0.36f, 0.025f, 430.0f, 34.0f, 0.72f, 0.95f,
        15.0f, 28.0f, 0.75f
    },
    {
        "AGENT", "AGENT - 4 WIRES",
        4, 22.0f, 0.33f, 0.026f, 540.0f, 48.0f, 1.00f, 1.05f,
        12.0f, 24.0f, 1.15f
    },
    {
        "EOD PRO", "EOD PRO - RAZOR",
        4, 17.0f, 0.30f, 0.028f, 660.0f, 64.0f, 1.38f, 1.15f,
        9.0f,  19.0f, 1.65f
    },
};
#define NUM_DIFFS ((int)(sizeof(DIFFS) / sizeof(DIFFS[0])))

static const int32_t WIRE_COLS[MAX_WIRES] = {
    0x00F0FF, /* Cyan */
    0xFFD166, /* Amber */
    0xFF2E93, /* Magenta */
    0x22FF99, /* Mint */
};

/* Ergonomic angular placement clear of top timer and bottom HUD */
static const float WIRE_ANGLES_DEG[MAX_WIRES] = {
    -32.0f,   /* Upper-right */
     32.0f,   /* Lower-right */
    148.0f,   /* Lower-left */
    212.0f,   /* Upper-left */
};

typedef struct {
    int32_t pad;
    int32_t halo;
    int32_t line;
    float x, y;
    int active_slot;   /* 1 if used in current difficulty */
    int cut;           /* 1 if already disarmed */
    int last_state;    /* cached visual state to limit redraws */
} wire_t;

typedef struct {
    int32_t obj;
    float x, y, vx, vy, life;
} spark_t;

typedef struct {
    uint32_t magic;
    int32_t defused_total;
    int32_t best_ms[NUM_DIFFS];
    int32_t best_passes;
    int32_t mode;
    int32_t diff_idx;
} save_data_t;

/* Screen geometry */
static int32_t W, H, cx, cy, R;

/* UI widgets */
static int32_t rim_track, instab_arc, fuse_arc, cut_arc;
static int32_t shock_ring1, shock_ring2;
static int32_t safe_ring, ring_flash;
static int32_t xhair[4];
static wire_t wires[MAX_WIRES];
static int32_t core_halo, core_orb;
static int32_t mode_lbl, clock_lbl, center_lbl, status_lbl, sub_lbl, toast_lbl;
static spark_t sparks[MAX_SPARKS];

/* Devices & IMU state */
static int32_t accel_dev = -1;
static int32_t gyro_dev = -1;
static int32_t speaker_dev = -1;
static int has_accel = 0;
static int has_gyro = 0;

static float raw_ax = 0.0f, raw_ay = 0.0f, raw_az = 1.0f;
static float lpf_ax = 0.0f, lpf_ay = 0.0f, lpf_az = 1.0f;
static int accel_inited = 0;
static float zero_ax = 0.0f, zero_ay = 0.0f;
static float filt_tx = 0.0f, filt_ty = 0.0f;
static float jerk_peak = 0.0f;

static float gyro_bx = 0.0f, gyro_by = 0.0f, gyro_bz = 0.0f;
static float gyro_peak_dps = 0.0f;

/* Touch state */
static int touch_down = 0;
static int holding_wire = -1;
static int touch_steer = 0; /* Fallback steering when no IMU */
static float touch_gx = 0.0f, touch_gy = 0.0f;
static int sec_long_fired = 0;

/* Game state */
static int mode = MODE_DEFUSE;
static int diff_idx = 1; /* Default: Agent (4 wires) */
static int game_state = ST_READY;
static int wire_order[MAX_WIRES];
static int active_step = 0;
static int wires_total = 4;

static float core_x = 0.0f, core_y = 0.0f; /* Relative to screen center */
static float core_vx = 0.0f, core_vy = 0.0f;
static float safe_r = 76.0f;
static float target_safe_r = 76.0f;
static float drift_phase = 0.0f;

static float fuse_left = 22.0f;
static float fuse_total = 22.0f;
static float instability = 0.0f;   /* 0.0 .. 1.0 */
static float tremor_level = 0.0f;  /* smoothed 0.0 .. 1.0 */
static float cut_prog = 0.0f;      /* 0.0 .. 1.0 */
static float grace_t = 0.0f;       /* initial arm / catch grace */
static float warn_flash_t = 0.0f;
static float boom_t = 0.0f;
static int passes_count = 0;
static int boom_by_tremor = 0;

static int32_t arm_ms = 0;
static int32_t end_ms = 0;
static int32_t defuse_time_ms = 0;
static int32_t last_frame_ms = 0;
static int32_t toast_until_ms = 0;

/* Audio schedulers */
static int32_t next_tick_ms = 0;
static int32_t next_geiger_ms = 0;
static int32_t next_cut_snd_ms = 0;
static int32_t last_warn_snd_ms = 0;
static int boom_stage = 0;

/* Cached visual values */
static int last_instab_sweep = -1;
static int32_t last_instab_col = -1;
static int last_fuse_sweep = -1;
static int32_t last_fuse_col = -1;
static int last_cut_sweep = -1;
static int32_t last_cut_col = -1;
static int32_t last_ring_d = -1;
static int32_t last_ring_col = -1;
static int32_t last_core_col = -1;
static int32_t last_clock_tenths = -9999;
static int32_t last_stab_pct = -1;
static int last_potato_blink = -1;
static int last_core_hidden = -1;
static int hud_dirty = 1;

/* Persistence */
static int32_t defused_total = 0;
static int32_t best_ms[NUM_DIFFS] = {0, 0, 0};
static int32_t best_passes = 0;
static save_data_t load_buf;
static int32_t load_op = 0;
static int state_dirty = 0;

/* RNG */
static uint32_t rng_state = 0xB0BDEF05u;

static uint32_t xorshift(void)
{
    uint32_t x = rng_state ^ (uint32_t)sys_random();
    if (!x) x = 0xB0B12345u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static float rand_01(void)
{
    return (float)(xorshift() & 1023u) / 1023.0f;
}

static float clampf(float v, float lo, float hi)
{
    if (v < lo) return lo;
    if (v > hi) return hi;
    return v;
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

static char *put_tenths(char *p, int32_t tenths)
{
    if (tenths < 0) tenths = 0;
    int secs = tenths / 10;
    int t = tenths % 10;
    p = put_int2(p, secs);
    *p++ = '.';
    *p++ = (char)('0' + t);
    return p;
}

/* ---- Speaker audio synthesis ---- */

static void play_tone(float hz, float ms, float vol)
{
    if (speaker_dev <= 0) return;
    hz = clampf(hz, 100.0f, 7800.0f);
    ms = clampf(ms, 1.0f, 1500.0f);
    vol = clampf(vol, 0.0f, 100.0f);
    float p[3] = {hz, ms, vol};
    dev_call(speaker_dev, DEV_SPEAKER_TONE, p, (int32_t)sizeof(p), "");
}

static void play_gap(float ms)
{
    play_tone(440.0f, ms, 0.0f);
}

static void play_arm_sound(void)
{
    play_tone(640.0f, 38.0f, 62.0f);
    play_gap(24.0f);
    play_tone(960.0f, 44.0f, 70.0f);
    play_gap(24.0f);
    play_tone(1280.0f, 68.0f, 76.0f);
}

static void play_countdown_beep(float urgency)
{
    float hz = 860.0f + urgency * 760.0f;
    float ms = 36.0f - urgency * 14.0f;
    float vol = 46.0f + urgency * 34.0f;
    play_tone(hz, ms, vol);
}

static void play_geiger_click(float intensity)
{
    float hz = 2100.0f + rand_01() * 1400.0f + intensity * 600.0f;
    float vol = 34.0f + intensity * 42.0f;
    play_tone(hz, 6.0f, vol);
}

static void play_cut_charge(float prog)
{
    float hz = 520.0f + prog * 960.0f;
    play_tone(hz, 16.0f, 44.0f + prog * 22.0f);
}

static void play_wire_snipped(int idx)
{
    static const float notes[MAX_WIRES] = {783.99f, 987.77f, 1174.66f, 1567.98f};
    float n = notes[idx % MAX_WIRES];
    /* Relay mechanical snap + harmonic chime */
    play_tone(240.0f, 22.0f, 82.0f);
    play_gap(16.0f);
    play_tone(n, 48.0f, 70.0f);
    play_tone(n * 1.25f, 76.0f, 74.0f);
}

static void play_cut_abort(int32_t now_ms)
{
    if (now_ms - last_warn_snd_ms < 160) return;
    last_warn_snd_ms = now_ms;
    play_tone(210.0f, 34.0f, 76.0f);
    play_gap(18.0f);
    play_tone(145.0f, 48.0f, 78.0f);
}

static void play_handoff_chirp(void)
{
    play_tone(880.0f, 24.0f, 56.0f);
    play_gap(14.0f);
    play_tone(1320.0f, 36.0f, 64.0f);
}

static void play_defused_fanfare(void)
{
    /* Power-down relief + heroic major fanfare */
    play_tone(440.0f, 40.0f, 64.0f);
    play_gap(24.0f);
    play_tone(523.25f, 62.0f, 72.0f);
    play_tone(659.25f, 62.0f, 76.0f);
    play_tone(783.99f, 64.0f, 80.0f);
    play_tone(1046.50f, 82.0f, 84.0f);
    play_tone(1318.51f, 180.0f, 88.0f);
}

static void play_boom_stage(int stage)
{
    if (stage == 0) {
        /* Sharp critical lock-on shriek into initial blast crack */
        play_tone(2400.0f, 45.0f, 92.0f);
        play_tone(135.0f, 62.0f, 98.0f);
        play_tone(195.0f, 44.0f, 94.0f);
        play_tone(112.0f, 72.0f, 98.0f);
    } else if (stage == 1) {
        /* Thunderous chaotic rubble rumble */
        play_tone(165.0f, 48.0f, 90.0f);
        play_tone(105.0f, 64.0f, 92.0f);
        play_tone(220.0f, 36.0f, 82.0f);
        play_tone(118.0f, 78.0f, 86.0f);
    } else if (stage == 2) {
        /* Trailing sub-bass decay + faint post-blast ear ring */
        play_tone(104.0f, 95.0f, 70.0f);
        play_gap(25.0f);
        play_tone(3100.0f, 240.0f, 24.0f);
    }
}

static void play_ui_click(float hz)
{
    play_tone(hz, 16.0f, 48.0f);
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
        float ang = rand_01() * TWO_PI;
        float spd = spd_min + (spd_max - spd_min) * rand_01();
        sparks[i].x = x;
        sparks[i].y = y;
        sparks[i].vx = cosf(ang) * spd;
        sparks[i].vy = sinf(ang) * spd;
        sparks[i].life = 0.35f + 0.35f * rand_01();
        ui_set(sparks[i].obj, P_BG_COLOR, col);
        ui_set(sparks[i].obj, P_HIDDEN, 0);
        ui_set(sparks[i].obj, P_X, (int32_t)x - 4);
        ui_set(sparks[i].obj, P_Y, (int32_t)y - 4);
        spawned++;
    }
}

/* ---- Persistence ---- */

static void save_stats(void)
{
    save_data_t sd;
    sd.magic = SAVE_MAGIC;
    sd.defused_total = defused_total;
    for (int i = 0; i < NUM_DIFFS; i++) sd.best_ms[i] = best_ms[i];
    sd.best_passes = best_passes;
    sd.mode = mode;
    sd.diff_idx = diff_idx;
    state_save("stats", &sd, (int32_t)sizeof(sd));
    state_dirty = 0;
}

/* ---- IMU polling ---- */

static void poll_accel(void)
{
    if (accel_dev <= 0) return;
    gadget_reading_t samples[12];
    int32_t n = dev_take(accel_dev, samples, (int32_t)sizeof(samples));
    if (n <= 0) {
        gadget_reading_t r;
        if (dev_read(accel_dev, &r, (int32_t)sizeof(r)) >= 3) {
            samples[0] = r;
            n = 1;
        }
    }
    if (n <= 0) return;
    has_accel = 1;

    for (int i = 0; i < n; i++) {
        float ax = samples[i].v[DEV_ACCEL_X];
        float ay = samples[i].v[DEV_ACCEL_Y];
        float az = samples[i].v[DEV_ACCEL_Z];
        raw_ax = ax;
        raw_ay = ay;
        raw_az = az;

        if (!accel_inited) {
            lpf_ax = ax;
            lpf_ay = ay;
            lpf_az = az;
            zero_ax = ax;
            zero_ay = ay;
            accel_inited = 1;
        } else {
            /* High-pass linear acceleration jerk (hand tremble / sudden jolt) */
            float dx = ax - lpf_ax;
            float dy = ay - lpf_ay;
            float dz = az - lpf_az;
            float j = sqrtf(dx * dx + dy * dy + dz * dz);
            if (j > jerk_peak) jerk_peak = j;
            lpf_ax += dx * 0.16f;
            lpf_ay += dy * 0.16f;
            lpf_az += dz * 0.16f;
        }
    }
}

static void poll_gyro(void)
{
    if (gyro_dev <= 0) return;
    gadget_reading_t samples[12];
    int32_t n = dev_take(gyro_dev, samples, (int32_t)sizeof(samples));
    if (n <= 0) return;
    has_gyro = 1;

    for (int i = 0; i < n; i++) {
        float gx = samples[i].v[DEV_GYRO_X];
        float gy = samples[i].v[DEV_GYRO_Y];
        float gz = samples[i].v[DEV_GYRO_Z];

        /* Gently track zero-rate bias when held calm */
        if (fabsf(gx) < 5.0f && fabsf(gy) < 5.0f && fabsf(gz) < 5.0f) {
            gyro_bx += (gx - gyro_bx) * 0.02f;
            gyro_by += (gy - gyro_by) * 0.02f;
            gyro_bz += (gz - gyro_bz) * 0.02f;
        }

        float wx = gx - gyro_bx;
        float wy = gy - gyro_by;
        float wz = gz - gyro_bz;
        float mag = sqrtf(wx * wx + wy * wy + wz * wz);
        if (mag > gyro_peak_dps) gyro_peak_dps = mag;
    }
}

/* ---- Visual updates ---- */

static void update_crosshair(float ring_r, int32_t col)
{
    float r_in = ring_r - 9.0f;
    float r_out = ring_r + 7.0f;
    static const float dirs[4][2] = {{0.0f, -1.0f}, {1.0f, 0.0f}, {0.0f, 1.0f}, {-1.0f, 0.0f}};
    for (int i = 0; i < 4; i++) {
        int32_t x0 = cx + (int32_t)(dirs[i][0] * r_in);
        int32_t y0 = cy + (int32_t)(dirs[i][1] * r_in);
        int32_t x1 = cx + (int32_t)(dirs[i][0] * r_out);
        int32_t y1 = cy + (int32_t)(dirs[i][1] * r_out);
        set_line_seg(xhair[i], x0, y0, x1, y1, 3);
        ui_set(xhair[i], P_LINE_COLOR, col);
    }
}

static void update_safe_ring(float r_px, int32_t col, int force)
{
    int32_t d = (int32_t)(r_px * 2.0f);
    if (d < 64) d = 64;
    if (force || d != last_ring_d) {
        last_ring_d = d;
        ui_set(safe_ring, P_WIDTH, d);
        ui_set(safe_ring, P_HEIGHT, d);
        ui_set(ring_flash, P_WIDTH, d + 12);
        ui_set(ring_flash, P_HEIGHT, d + 12);
        ui_set(cut_arc, P_WIDTH, d + 18);
        ui_set(cut_arc, P_HEIGHT, d + 18);
        update_crosshair(r_px, col);
    }
    if (force || col != last_ring_col) {
        last_ring_col = col;
        ui_set(safe_ring, P_BORDER_COLOR, col);
        for (int i = 0; i < 4; i++) ui_set(xhair[i], P_LINE_COLOR, col);
    }
}

static void update_wires_visual(int32_t now_ms, int force)
{
    int hide_all = (mode == MODE_POTATO);
    int cur_wire = (game_state == ST_ARMED && active_step < wires_total) ? wire_order[active_step] : -1;

    for (int i = 0; i < MAX_WIRES; i++) {
        if (hide_all || !wires[i].active_slot) {
            if (force || wires[i].last_state != 0) {
                wires[i].last_state = 0;
                ui_set(wires[i].pad, P_HIDDEN, 1);
                ui_set(wires[i].halo, P_HIDDEN, 1);
                ui_set(wires[i].line, P_HIDDEN, 1);
            }
            continue;
        }

        int st;
        if (game_state == ST_DEFUSED || wires[i].cut) {
            st = 3; /* Disarmed */
        } else if (game_state == ST_BOOM) {
            st = 4; /* Blown */
        } else if (i == cur_wire) {
            st = (holding_wire == i) ? 2 : 1; /* Active pulsing or actively cutting */
        } else {
            st = 5; /* Pending armed */
        }

        /* Pulse halo opacity for active wire */
        if (st == 1 || st == 2) {
            float pulse = 0.5f + 0.5f * sinf((float)now_ms * (st == 2 ? 0.022f : 0.011f));
            int32_t hopa = (st == 2) ? (140 + (int32_t)(pulse * 110.0f)) : (55 + (int32_t)(pulse * 135.0f));
            ui_set(wires[i].halo, P_HIDDEN, 0);
            ui_set(wires[i].halo, P_BG_COLOR, WIRE_COLS[i]);
            ui_set(wires[i].halo, P_BG_OPA, hopa);
        }

        if (!force && wires[i].last_state == st) continue;
        wires[i].last_state = st;

        ui_set(wires[i].pad, P_HIDDEN, 0);
        ui_set(wires[i].line, P_HIDDEN, 0);

        if (st == 1 || st == 2) {
            /* Active target wire */
            ui_set(wires[i].pad, P_BG_COLOR, WIRE_COLS[i]);
            ui_set(wires[i].pad, P_BG_OPA, 255);
            ui_set(wires[i].pad, P_BORDER_WIDTH, 3);
            ui_set(wires[i].pad, P_BORDER_COLOR, 0xFFFFFF);
            ui_set(wires[i].line, P_LINE_COLOR, WIRE_COLS[i]);
            ui_set(wires[i].line, P_LINE_WIDTH, 4);
            ui_set(wires[i].line, P_LINE_OPA, 235);
        } else if (st == 3) {
            /* Snipped / safe */
            ui_set(wires[i].halo, P_HIDDEN, 1);
            ui_set(wires[i].pad, P_BG_COLOR, 0x0B2E20);
            ui_set(wires[i].pad, P_BG_OPA, 230);
            ui_set(wires[i].pad, P_BORDER_WIDTH, 2);
            ui_set(wires[i].pad, P_BORDER_COLOR, 0x22FF99);
            ui_set(wires[i].line, P_LINE_COLOR, 0x166534);
            ui_set(wires[i].line, P_LINE_WIDTH, 2);
            ui_set(wires[i].line, P_LINE_OPA, 110);
        } else if (st == 4) {
            /* Detonated */
            ui_set(wires[i].halo, P_HIDDEN, 1);
            ui_set(wires[i].pad, P_BG_COLOR, 0x3B0A14);
            ui_set(wires[i].pad, P_BG_OPA, 220);
            ui_set(wires[i].pad, P_BORDER_WIDTH, 2);
            ui_set(wires[i].pad, P_BORDER_COLOR, 0xFF3355);
            ui_set(wires[i].line, P_LINE_COLOR, 0x7F1D1D);
            ui_set(wires[i].line, P_LINE_WIDTH, 2);
            ui_set(wires[i].line, P_LINE_OPA, 140);
        } else {
            /* Armed pending */
            ui_set(wires[i].halo, P_HIDDEN, 1);
            ui_set(wires[i].pad, P_BG_COLOR, 0x181F2A);
            ui_set(wires[i].pad, P_BG_OPA, 235);
            ui_set(wires[i].pad, P_BORDER_WIDTH, 2);
            ui_set(wires[i].pad, P_BORDER_COLOR, WIRE_COLS[i]);
            ui_set(wires[i].line, P_LINE_COLOR, WIRE_COLS[i]);
            ui_set(wires[i].line, P_LINE_WIDTH, 2);
            ui_set(wires[i].line, P_LINE_OPA, 90);
        }
    }
}

static void update_arcs(int32_t now_ms)
{
    /* 1. Outer instability arc */
    int sweep_i = (int)(instability * 360.0f + 0.5f);
    if (game_state == ST_BOOM) sweep_i = 360;
    else if (game_state == ST_DEFUSED) sweep_i = 360;
    else if (game_state == ST_READY) sweep_i = 0;
    if (sweep_i < 0) sweep_i = 0;
    if (sweep_i > 360) sweep_i = 360;

    int32_t col_i;
    if (game_state == ST_DEFUSED) col_i = 0x22FF99;
    else if (game_state == ST_BOOM) col_i = 0xFF2244;
    else if (instability > 0.72f) col_i = 0xFF2244;
    else if (instability > 0.40f) col_i = 0xFF9F1C;
    else col_i = 0x00E5FF;

    if (sweep_i != last_instab_sweep) {
        last_instab_sweep = sweep_i;
        ui_set(instab_arc, P_HIDDEN, sweep_i <= 1 ? 1 : 0);
        if (sweep_i > 1) ui_set(instab_arc, P_END_ANGLE, sweep_i);
    }
    if (col_i != last_instab_col) {
        last_instab_col = col_i;
        ui_style(instab_arc, PART_INDICATOR, P_ARC_COLOR, col_i);
    }

    /* 2. Countdown fuse arc */
    int sweep_f = 360;
    int32_t col_f = 0xFFD166;
    if (game_state == ST_READY) {
        sweep_f = 360;
        col_f = (mode == MODE_POTATO) ? 0xFF5400 : 0x1E3A5F;
    } else if (game_state == ST_DEFUSED) {
        sweep_f = 360;
        col_f = 0x22FF99;
    } else if (game_state == ST_BOOM) {
        sweep_f = 360;
        col_f = 0xFF5400;
    } else if (mode == MODE_POTATO) {
        /* Hidden fuse: rotating menacing hazard arc instead of revealing time */
        sweep_f = 110;
        int32_t rot = (now_ms / 5) % 360;
        ui_set(fuse_arc, P_ROTATION, rot);
        col_f = (warn_flash_t > 0.0f) ? 0xFF2244 : 0xFF5400;
    } else {
        float frac = (fuse_total > 0.1f) ? clampf(fuse_left / fuse_total, 0.0f, 1.0f) : 0.0f;
        sweep_f = (int)(frac * 360.0f + 0.5f);
        if (fuse_left < 5.0f) col_f = 0xFF2244;
        else if (fuse_left < 10.0f) col_f = 0xFF9F1C;
        else col_f = 0xFFD166;
        ui_set(fuse_arc, P_ROTATION, 270);
    }

    if (sweep_f != last_fuse_sweep) {
        last_fuse_sweep = sweep_f;
        ui_set(fuse_arc, P_HIDDEN, sweep_f <= 1 ? 1 : 0);
        if (sweep_f > 1) ui_set(fuse_arc, P_END_ANGLE, sweep_f);
    }
    if (col_f != last_fuse_col) {
        last_fuse_col = col_f;
        ui_style(fuse_arc, PART_INDICATOR, P_ARC_COLOR, col_f);
    }

    /* 3. Wire-cut progress arc around the containment ring */
    int sweep_c = (game_state == ST_ARMED && mode == MODE_DEFUSE && cut_prog > 0.02f)
                      ? (int)(cut_prog * 360.0f + 0.5f)
                      : 0;
    if (sweep_c > 360) sweep_c = 360;
    int32_t col_c = 0x22FF99;
    if (active_step < wires_total) col_c = WIRE_COLS[wire_order[active_step]];

    if (sweep_c != last_cut_sweep) {
        last_cut_sweep = sweep_c;
        ui_set(cut_arc, P_HIDDEN, sweep_c <= 2 ? 1 : 0);
        if (sweep_c > 2) ui_set(cut_arc, P_END_ANGLE, sweep_c);
    }
    if (col_c != last_cut_col) {
        last_cut_col = col_c;
        ui_style(cut_arc, PART_INDICATOR, P_ARC_COLOR, col_c);
    }
}

static void update_core_visual(int32_t now_ms)
{
    int hide = (game_state == ST_BOOM) ? 1 : 0;
    if (hide != last_core_hidden) {
        last_core_hidden = hide;
        ui_set(core_halo, P_HIDDEN, hide);
        ui_set(core_orb, P_HIDDEN, hide);
    }
    if (hide) return;

    float dist = sqrtf(core_x * core_x + core_y * core_y);
    float edge_ratio = clampf(dist / (safe_r > 10.0f ? safe_r : 10.0f), 0.0f, 1.5f);

    /* Micro visual jitter when trembling */
    float jx = 0.0f, jy = 0.0f;
    if (game_state == ST_ARMED && tremor_level > 0.08f) {
        float jamp = tremor_level * 6.5f;
        jx = sinf((float)now_ms * 0.075f) * jamp;
        jy = cosf((float)now_ms * 0.091f) * jamp;
    }

    int32_t px = cx + (int32_t)(core_x + jx);
    int32_t py = cy + (int32_t)(core_y + jy);
    ui_set(core_halo, P_X, px - 19);
    ui_set(core_halo, P_Y, py - 19);
    ui_set(core_orb, P_X, px - 9);
    ui_set(core_orb, P_Y, py - 9);

    int32_t col;
    if (game_state == ST_DEFUSED) {
        col = 0x22FF99;
    } else if (game_state == ST_READY) {
        col = (mode == MODE_POTATO) ? 0xFF7B00 : 0x00F0FF;
    } else if (edge_ratio >= 0.92f || instability > 0.72f || warn_flash_t > 0.0f) {
        col = 0xFF2244;
    } else if (edge_ratio >= 0.65f || instability > 0.40f) {
        col = 0xFFAA00;
    } else if (cut_prog > 0.02f) {
        col = 0x22FF99;
    } else {
        col = 0x00F0FF;
    }

    if (col != last_core_col) {
        last_core_col = col;
        ui_set(core_halo, P_BG_COLOR, col);
        ui_set(core_orb, P_BORDER_COLOR, col);
    }

    float pulse = 0.5f + 0.5f * sinf((float)now_ms * (0.008f + instability * 0.018f));
    ui_set(core_halo, P_BG_OPA, 70 + (int32_t)(pulse * 105.0f));
}

static void update_hud(int32_t now_ms)
{
    const diff_cfg_t *dc = &DIFFS[diff_idx];

    /* Clock display (FONT_48 supports digits, '.', ':', '-', '%') */
    if (game_state == ST_READY) {
        if (hud_dirty) {
            if (mode == MODE_POTATO) {
                ui_set_text(clock_lbl, P_TEXT, "--.-");
                ui_set(clock_lbl, P_TEXT_COLOR, 0xFF7B00);
            } else {
                char cb[12];
                *put_tenths(cb, (int32_t)(dc->fuse_sec * 10.0f + 0.5f)) = 0;
                ui_set_text(clock_lbl, P_TEXT, cb);
                ui_set(clock_lbl, P_TEXT_COLOR, 0xFFD166);
            }
        }
    } else if (game_state == ST_ARMED) {
        if (mode == MODE_POTATO) {
            if (hud_dirty) {
                ui_set_text(clock_lbl, P_TEXT, "--.-");
                last_potato_blink = -1;
            }
            int blink = (now_ms / 240) & 1;
            if (blink != last_potato_blink) {
                last_potato_blink = blink;
                ui_set(clock_lbl, P_TEXT_COLOR, blink ? 0xFF3355 : 0xFF7B00);
            }
        } else {
            int32_t tenths = (int32_t)(fuse_left * 10.0f + 0.5f);
            if (tenths < 0) tenths = 0;
            if (tenths != last_clock_tenths || hud_dirty) {
                last_clock_tenths = tenths;
                char cb[12];
                *put_tenths(cb, tenths) = 0;
                ui_set_text(clock_lbl, P_TEXT, cb);
                int32_t cc = (fuse_left < 5.0f) ? 0xFF2244 : (fuse_left < 10.0f ? 0xFF9F1C : 0xFFFFFF);
                ui_set(clock_lbl, P_TEXT_COLOR, cc);
            }
        }
    } else if (game_state == ST_DEFUSED) {
        if (hud_dirty) {
            char cb[12];
            *put_tenths(cb, (defuse_time_ms + 50) / 100) = 0;
            ui_set_text(clock_lbl, P_TEXT, cb);
            ui_set(clock_lbl, P_TEXT_COLOR, 0x22FF99);
        }
    } else if (game_state == ST_BOOM) {
        if (hud_dirty) {
            ui_set_text(clock_lbl, P_TEXT, "00.0");
            ui_set(clock_lbl, P_TEXT_COLOR, 0xFF2244);
        }
    }

    /* Live stability percentage readout when armed */
    if (game_state == ST_ARMED) {
        int32_t stab = 100 - (int32_t)(instability * 100.0f + 0.5f);
        if (stab < 0) stab = 0;
        if (stab > 100) stab = 100;
        if (stab != last_stab_pct || hud_dirty) {
            last_stab_pct = stab;
            char sb[36];
            if (mode == MODE_POTATO) {
                char *sp = put_str(sb, "PASSES ");
                sp = put_int(sp, passes_count);
                sp = put_str(sp, "  |  STAB ");
                sp = put_int(sp, stab);
                *sp++ = '%';
                *sp = 0;
            } else {
                char *sp = put_str(sb, "WIRE ");
                sp = put_int(sp, active_step + 1);
                *sp++ = '/';
                sp = put_int(sp, wires_total);
                sp = put_str(sp, "  |  STAB ");
                sp = put_int(sp, stab);
                *sp++ = '%';
                *sp = 0;
            }
            ui_set_text(sub_lbl, P_TEXT, sb);
            ui_set(sub_lbl, P_TEXT_COLOR, stab < 35 ? 0xFF4D6D : 0x94A3B8);
        }
    }

    if (!hud_dirty) return;
    hud_dirty = 0;

    /* Top mode + difficulty badge */
    char mb[32];
    char *mp = put_str(mb, mode == MODE_POTATO ? "HOT POTATO - " : "DEFUSE - ");
    mp = put_str(mp, dc->short_name);
    *mp = 0;
    ui_set_text(mode_lbl, P_TEXT, mb);
    ui_set(mode_lbl, P_TEXT_COLOR, mode == MODE_POTATO ? 0xFF7B00 : 0x38BDF8);

    if (game_state == ST_READY) {
        ui_set(center_lbl, P_HIDDEN, 0);
        ui_set_text(center_lbl, P_TEXT, "TAP TO\nARM");
        ui_set(center_lbl, P_TEXT_COLOR, mode == MODE_POTATO ? 0xFF9F1C : 0x00F0FF);

        ui_set_text(status_lbl, P_TEXT,
                    mode == MODE_POTATO ? "PASS SMOOTHLY - NO JOLTS"
                                        : "HOLD STEADY - CUT GLOW NODE");
        ui_set(status_lbl, P_TEXT_COLOR, 0xE2E8F0);

        char sb[36];
        if (mode == MODE_POTATO) {
            if (best_passes > 0) {
                char *sp = put_str(sb, "BEST STREAK ");
                sp = put_int(sp, best_passes);
                sp = put_str(sp, " PASSES");
                *sp = 0;
            } else {
                *put_str(sb, "HOLD LEVEL & TAP TO START") = 0;
            }
        } else {
            if (best_ms[diff_idx] > 0) {
                char *sp = put_str(sb, "BEST ");
                sp = put_tenths(sp, (best_ms[diff_idx] + 50) / 100);
                sp = put_str(sp, "s  |  #");
                sp = put_int(sp, defused_total);
                *sp = 0;
            } else {
                *put_str(sb, has_accel ? "IMU STEADY-HAND READY" : "DRAG CENTER TO BALANCE") = 0;
            }
        }
        ui_set_text(sub_lbl, P_TEXT, sb);
        ui_set(sub_lbl, P_TEXT_COLOR, 0x94A3B8);
    } else if (game_state == ST_ARMED) {
        if (mode == MODE_POTATO) {
            ui_set(center_lbl, P_HIDDEN, 0);
            ui_set_text(center_lbl, P_TEXT, grace_t > 0.0f ? "CATCH\nOK" : "PASS!");
            ui_set(center_lbl, P_TEXT_COLOR, grace_t > 0.0f ? 0x22FF99 : 0xFF7B00);
            ui_set_text(status_lbl, P_TEXT, warn_flash_t > 0.0f ? "JOLT! FUSE BURNING!" : "TAP ON CATCH - KEEP STEADY");
            ui_set(status_lbl, P_TEXT_COLOR, warn_flash_t > 0.0f ? 0xFF3355 : 0xFFD166);
        } else {
            ui_set(center_lbl, P_HIDDEN, 1);
            if (warn_flash_t > 0.0f) {
                ui_set_text(status_lbl, P_TEXT, "SHAKY! HOLD STEADY!");
                ui_set(status_lbl, P_TEXT_COLOR, 0xFF3355);
            } else if (cut_prog > 0.02f) {
                ui_set_text(status_lbl, P_TEXT, "CUTTING WIRE... DON'T MOVE!");
                ui_set(status_lbl, P_TEXT_COLOR, 0x22FF99);
            } else {
                ui_set_text(status_lbl, P_TEXT, "HOLD GLOWING NODE");
                ui_set(status_lbl, P_TEXT_COLOR,
                            active_step < wires_total ? WIRE_COLS[wire_order[active_step]] : 0x00F0FF);
            }
        }
    } else if (game_state == ST_DEFUSED) {
        ui_set(center_lbl, P_HIDDEN, 0);
        ui_set_text(center_lbl, P_TEXT, "BOMB\nDEFUSED!");
        ui_set(center_lbl, P_TEXT_COLOR, 0x22FF99);

        ui_set_text(status_lbl, P_TEXT, "TAP TO PLAY AGAIN");
        ui_set(status_lbl, P_TEXT_COLOR, 0xE2E8F0);

        char sb[36];
        char *sp = put_str(sb, "BEST ");
        sp = put_tenths(sp, ((best_ms[diff_idx] > 0 ? best_ms[diff_idx] : defuse_time_ms) + 50) / 100);
        sp = put_str(sp, "s  |  #");
        sp = put_int(sp, defused_total);
        *sp = 0;
        ui_set_text(sub_lbl, P_TEXT, sb);
        ui_set(sub_lbl, P_TEXT_COLOR, 0x94A3B8);
    } else if (game_state == ST_BOOM) {
        ui_set(center_lbl, P_HIDDEN, 0);
        ui_set_text(center_lbl, P_TEXT, "BOOM!");
        ui_set(center_lbl, P_TEXT_COLOR, 0xFF3355);

        if (mode == MODE_POTATO) {
            char st[32];
            char *p = put_str(st, "SURVIVED ");
            p = put_int(p, passes_count);
            p = put_str(p, passes_count == 1 ? " PASS!" : " PASSES!");
            *p = 0;
            ui_set_text(status_lbl, P_TEXT, st);
        } else {
            ui_set_text(status_lbl, P_TEXT,
                        boom_by_tremor ? "CORE DESTABILIZED!" : "FUSE EXPIRED!");
        }
        ui_set(status_lbl, P_TEXT_COLOR, 0xFFD166);
        ui_set_text(sub_lbl, P_TEXT, "TAP TO TRY AGAIN");
        ui_set(sub_lbl, P_TEXT_COLOR, 0x94A3B8);
    }
}

/* ---- State transitions ---- */

static void setup_ready(int32_t now_ms)
{
    const diff_cfg_t *dc = &DIFFS[diff_idx];
    game_state = ST_READY;
    wires_total = dc->wires;
    active_step = 0;
    holding_wire = -1;
    touch_steer = 0;
    cut_prog = 0.0f;
    instability = 0.0f;
    tremor_level = 0.0f;
    warn_flash_t = 0.0f;
    grace_t = 0.0f;
    core_x = 0.0f;
    core_y = 0.0f;
    core_vx = 0.0f;
    core_vy = 0.0f;
    safe_r = (float)R * dc->ring_start_frac;
    target_safe_r = safe_r;
    fuse_total = dc->fuse_sec;
    fuse_left = dc->fuse_sec;

    /* Activate 3 or 4 wire slots */
    for (int i = 0; i < MAX_WIRES; i++) {
        wires[i].active_slot = (i < wires_total) ? 1 : 0;
        wires[i].cut = 0;
        wires[i].last_state = -1;
    }

    ui_set(shock_ring1, P_HIDDEN, 1);
    ui_set(shock_ring2, P_HIDDEN, 1);
    ui_set(ring_flash, P_HIDDEN, 1);

    last_clock_tenths = -9999;
    last_stab_pct = -1;
    hud_dirty = 1;

    update_safe_ring(safe_r, mode == MODE_POTATO ? 0xFF5400 : 0x00F0FF, 1);
    update_wires_visual(now_ms, 1);
    update_arcs(now_ms);
    update_core_visual(now_ms);
    update_hud(now_ms);
}

static void start_armed(int32_t now_ms)
{
    const diff_cfg_t *dc = &DIFFS[diff_idx];

    /* Calibrate current holding posture as neutral zero */
    if (has_accel) {
        zero_ax = raw_ax;
        zero_ay = raw_ay;
    }
    filt_tx = 0.0f;
    filt_ty = 0.0f;
    jerk_peak = 0.0f;
    gyro_peak_dps = 0.0f;

    game_state = ST_ARMED;
    wires_total = dc->wires;
    active_step = 0;
    holding_wire = -1;
    touch_steer = 0;
    cut_prog = 0.0f;
    instability = 0.0f;
    tremor_level = 0.0f;
    warn_flash_t = 0.0f;
    grace_t = 0.75f; /* Brief settle window right after tapping ARM */
    passes_count = 0;
    boom_by_tremor = 0;

    core_x = 0.0f;
    core_y = 0.0f;
    core_vx = 0.0f;
    core_vy = 0.0f;
    drift_phase = rand_01() * TWO_PI;

    safe_r = (float)R * dc->ring_start_frac;
    target_safe_r = safe_r;

    if (mode == MODE_POTATO) {
        fuse_total = dc->potato_min_sec + rand_01() * (dc->potato_max_sec - dc->potato_min_sec);
        fuse_left = fuse_total;
    } else {
        fuse_total = dc->fuse_sec;
        fuse_left = dc->fuse_sec;
    }

    /* Shuffle wire defusal order */
    for (int i = 0; i < MAX_WIRES; i++) {
        wires[i].active_slot = (i < wires_total) ? 1 : 0;
        wires[i].cut = 0;
        wires[i].last_state = -1;
        wire_order[i] = i;
    }
    for (int i = wires_total - 1; i > 0; i--) {
        int j = (int)(xorshift() % (uint32_t)(i + 1));
        int tmp = wire_order[i];
        wire_order[i] = wire_order[j];
        wire_order[j] = tmp;
    }

    arm_ms = now_ms;
    next_tick_ms = now_ms + 700;
    next_geiger_ms = now_ms + 300;
    next_cut_snd_ms = now_ms;

    ui_set(shock_ring1, P_HIDDEN, 1);
    ui_set(shock_ring2, P_HIDDEN, 1);
    ui_set(ring_flash, P_HIDDEN, 1);

    play_arm_sound();

    last_clock_tenths = -9999;
    last_stab_pct = -1;
    hud_dirty = 1;
    update_safe_ring(safe_r, mode == MODE_POTATO ? 0xFF7B00 : 0x00F0FF, 1);
    update_wires_visual(now_ms, 1);
    update_arcs(now_ms);
    update_core_visual(now_ms);
    update_hud(now_ms);
}

static void trigger_defused(int32_t now_ms)
{
    game_state = ST_DEFUSED;
    end_ms = now_ms;
    defuse_time_ms = now_ms - arm_ms;
    if (defuse_time_ms < 100) defuse_time_ms = 100;
    holding_wire = -1;
    cut_prog = 0.0f;
    instability = 0.0f;
    tremor_level = 0.0f;

    defused_total++;
    if (best_ms[diff_idx] == 0 || defuse_time_ms < best_ms[diff_idx]) {
        best_ms[diff_idx] = defuse_time_ms;
    }
    state_dirty = 1;
    save_stats();

    spawn_sparks((float)cx, (float)cy, 0x22FF99, MAX_SPARKS, 120.0f, 280.0f);
    play_defused_fanfare();

    ui_set(ring_flash, P_HIDDEN, 1);
    update_safe_ring(safe_r, 0x22FF99, 1);
    hud_dirty = 1;
    update_wires_visual(now_ms, 1);
    update_arcs(now_ms);
    update_core_visual(now_ms);
    update_hud(now_ms);
}

static void trigger_boom(int32_t now_ms, int by_tremor)
{
    game_state = ST_BOOM;
    end_ms = now_ms;
    boom_t = 0.0f;
    boom_stage = 0;
    boom_by_tremor = by_tremor;
    holding_wire = -1;
    cut_prog = 0.0f;

    if (mode == MODE_POTATO && passes_count > best_passes) {
        best_passes = passes_count;
        state_dirty = 1;
        save_stats();
    }

    ui_set(shock_ring1, P_HIDDEN, 0);
    ui_set(shock_ring2, P_HIDDEN, 0);
    ui_set(ring_flash, P_HIDDEN, 1);

    spawn_sparks((float)cx, (float)cy, 0xFF5400, 8, 130.0f, 320.0f);
    spawn_sparks((float)cx, (float)cy, 0xFFD166, 6, 90.0f, 240.0f);
    play_boom_stage(0);
    boom_stage = 1;

    update_safe_ring(safe_r, 0xFF2244, 1);
    hud_dirty = 1;
    update_wires_visual(now_ms, 1);
    update_arcs(now_ms);
    update_core_visual(now_ms);
    update_hud(now_ms);
}

static void complete_wire_cut(int32_t now_ms)
{
    const diff_cfg_t *dc = &DIFFS[diff_idx];
    int wi = wire_order[active_step];
    wires[wi].cut = 1;
    wires[wi].last_state = -1;
    holding_wire = -1;
    cut_prog = 0.0f;

    /* Calm instability slightly as reward for clean snip */
    instability -= 0.18f;
    if (instability < 0.0f) instability = 0.0f;

    spawn_sparks(wires[wi].x, wires[wi].y, WIRE_COLS[wi], 8, 85.0f, 210.0f);
    active_step++;

    if (active_step >= wires_total) {
        trigger_defused(now_ms);
    } else {
        play_wire_snipped(active_step - 1);
        /* Tighten the containment ring for the next wire */
        target_safe_r = (float)R * (dc->ring_start_frac - (float)active_step * dc->ring_shrink_step);
        if (target_safe_r < (float)R * 0.21f) target_safe_r = (float)R * 0.21f;
        hud_dirty = 1;
        update_wires_visual(now_ms, 1);
        update_hud(now_ms);
    }
}

/* ---- Hit testing ---- */

static int hit_active_wire(int32_t x, int32_t y, float pad_r)
{
    if (mode != MODE_DEFUSE || game_state != ST_ARMED || active_step >= wires_total) return -1;
    int wi = wire_order[active_step];
    float dx = (float)x - wires[wi].x;
    float dy = (float)y - wires[wi].y;
    if (dx * dx + dy * dy <= pad_r * pad_r) return wi;
    return -1;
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

    uint32_t seed = (uint32_t)sys_random();
    if (seed) rng_state ^= seed;

    ui_set(UI_ROOT, P_BG_COLOR, 0x000000);

    /* 1. Outer instability track + live instability arc + fuse arc */
    int32_t outer_d = (int32_t)((float)R * 1.93f);
    rim_track = make_arc(outer_d, 6, 0x131A26, 200, 360);
    instab_arc = make_arc(outer_d, 7, 0x00E5FF, 245, 0);
    ui_set(instab_arc, P_ROTATION, 270);
    ui_set(instab_arc, P_HIDDEN, 1);

    int32_t fuse_d = (int32_t)((float)R * 1.81f);
    fuse_arc = make_arc(fuse_d, 4, 0xFFD166, 225, 360);
    ui_set(fuse_arc, P_ROTATION, 270);

    /* 2. Circuit wire lines & rim pads */
    float r_pad = (float)R * 0.74f;
    float r_in_wire = (float)R * 0.42f;
    for (int i = 0; i < MAX_WIRES; i++) {
        float rad = WIRE_ANGLES_DEG[i] * DEG_TO_RAD;
        float ca = cosf(rad), sa = sinf(rad);
        wires[i].x = (float)cx + ca * r_pad;
        wires[i].y = (float)cy + sa * r_pad;

        wires[i].line = ui_create(W_LINE, UI_ROOT);
        ui_set(wires[i].line, P_LINE_WIDTH, 2);
        ui_set(wires[i].line, P_LINE_ROUNDED, 1);
        ui_set(wires[i].line, P_CLICKABLE, 0);
        set_line_seg(wires[i].line,
                     cx + (int32_t)(ca * r_in_wire),
                     cy + (int32_t)(sa * r_in_wire),
                     (int32_t)wires[i].x,
                     (int32_t)wires[i].y,
                     4);

        wires[i].halo = make_dot(54, WIRE_COLS[i], 90);
        ui_set(wires[i].halo, P_X, (int32_t)wires[i].x - 27);
        ui_set(wires[i].halo, P_Y, (int32_t)wires[i].y - 27);
        ui_set(wires[i].halo, P_HIDDEN, 1);

        wires[i].pad = make_dot(34, WIRE_COLS[i], 255);
        ui_set(wires[i].pad, P_X, (int32_t)wires[i].x - 17);
        ui_set(wires[i].pad, P_Y, (int32_t)wires[i].y - 17);
        wires[i].last_state = -1;
    }

    /* 3. Containment ring, warning flash halo, cut progress arc & crosshair ticks */
    ring_flash = make_dot(164, 0xFF2244, 55);
    ui_set(ring_flash, P_ALIGN, ALIGN_CENTER);
    ui_set(ring_flash, P_HIDDEN, 1);

    safe_ring = make_dot(154, 0x050911, 220);
    ui_set(safe_ring, P_ALIGN, ALIGN_CENTER);
    ui_set(safe_ring, P_BORDER_WIDTH, 3);
    ui_set(safe_ring, P_BORDER_COLOR, 0x00F0FF);
    ui_set(safe_ring, P_BORDER_OPA, 240);

    cut_arc = make_arc(172, 6, 0x22FF99, 250, 0);
    ui_set(cut_arc, P_ROTATION, 270);
    ui_set(cut_arc, P_HIDDEN, 1);

    for (int i = 0; i < 4; i++) {
        xhair[i] = ui_create(W_LINE, UI_ROOT);
        ui_set(xhair[i], P_LINE_WIDTH, 2);
        ui_set(xhair[i], P_LINE_OPA, 210);
        ui_set(xhair[i], P_LINE_ROUNDED, 1);
        ui_set(xhair[i], P_CLICKABLE, 0);
    }

    /* 4. Unstable glowing plasma core */
    core_halo = make_dot(38, 0x00F0FF, 110);
    core_orb = make_dot(18, 0xFFFFFF, 255);
    ui_set(core_orb, P_BORDER_WIDTH, 3);
    ui_set(core_orb, P_BORDER_COLOR, 0x00F0FF);

    /* 5. Detonation shockwave rings */
    shock_ring1 = make_arc(60, 8, 0xFF5400, 240, 360);
    ui_set(shock_ring1, P_HIDDEN, 1);
    shock_ring2 = make_arc(40, 5, 0xFFD166, 230, 360);
    ui_set(shock_ring2, P_HIDDEN, 1);

    /* 6. HUD labels */
    mode_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(mode_lbl, P_WIDTH, 240);
    ui_set(mode_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(mode_lbl, P_TEXT_FONT, FONT_14);
    ui_set(mode_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(mode_lbl, P_Y, -168);
    ui_set(mode_lbl, P_CLICKABLE, 0);

    clock_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(clock_lbl, P_WIDTH, 220);
    ui_set(clock_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(clock_lbl, P_TEXT_FONT, FONT_48);
    ui_set(clock_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(clock_lbl, P_Y, -122);
    ui_set(clock_lbl, P_CLICKABLE, 0);

    center_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(center_lbl, P_WIDTH, 160);
    ui_set(center_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(center_lbl, P_TEXT_FONT, FONT_20);
    ui_set(center_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(center_lbl, P_Y, 0);
    ui_set(center_lbl, P_CLICKABLE, 0);

    status_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(status_lbl, P_WIDTH, 280);
    ui_set(status_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(status_lbl, P_TEXT_FONT, FONT_16);
    ui_set(status_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(status_lbl, P_Y, 122);
    ui_set(status_lbl, P_CLICKABLE, 0);

    sub_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(sub_lbl, P_WIDTH, 260);
    ui_set(sub_lbl, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set(sub_lbl, P_TEXT_FONT, FONT_14);
    ui_set(sub_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(sub_lbl, P_Y, 150);
    ui_set(sub_lbl, P_CLICKABLE, 0);

    /* 7. Spark pool */
    for (int i = 0; i < MAX_SPARKS; i++) {
        sparks[i].obj = make_dot(8, 0xFFD166, 245);
        ui_set(sparks[i].obj, P_HIDDEN, 1);
    }

    /* 8. Bottom floating toast pill */
    toast_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(toast_lbl, P_ALIGN, ALIGN_BOTTOM_MID);
    ui_set(toast_lbl, P_Y, -26);
    ui_set(toast_lbl, P_TEXT_FONT, FONT_14);
    ui_set(toast_lbl, P_BG_COLOR, 0x0E131B);
    ui_set(toast_lbl, P_BG_OPA, 225);
    ui_set(toast_lbl, P_RADIUS, RADIUS_CIRCLE);
    ui_set(toast_lbl, P_PAD_LEFT, 14);
    ui_set(toast_lbl, P_PAD_RIGHT, 14);
    ui_set(toast_lbl, P_PAD_TOP, 5);
    ui_set(toast_lbl, P_PAD_BOTTOM, 5);
    ui_set(toast_lbl, P_CLICKABLE, 0);
    ui_set(toast_lbl, P_HIDDEN, 1);

    /* Open QMI8658 6-axis IMU (accel + gyro at 50 Hz) and locate ES8311 speaker */
    accel_dev = dev_find(DEV_ACCEL);
    if (accel_dev > 0 && dev_open(accel_dev, 50) >= 0) {
        has_accel = 1;
    }
    gyro_dev = dev_find(DEV_GYRO);
    if (gyro_dev > 0 && dev_open(gyro_dev, 50) >= 0) {
        has_gyro = 1;
    }
    speaker_dev = dev_find(DEV_SPEAKER);

    /* Load saved best stats asynchronously */
    int32_t op = state_load("stats", &load_buf, (int32_t)sizeof(load_buf));
    if (op > 0) load_op = op;

    last_frame_ms = sys_millis();
    poll_accel();
    setup_ready(last_frame_ms);
    show_toast("HOLD STEADY - TAP TO ARM", 0x00F0FF, last_frame_ms);
    sys_frame_rate(30);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    int32_t now = sys_millis();

    if (type == EV_DEV_DATA) {
        if (a == accel_dev) poll_accel();
        else if (a == gyro_dev) poll_gyro();
    } else if (type == EV_SCREEN && a == 1) {
        last_frame_ms = now;
    } else if (type == EV_DONE && a == load_op && load_op > 0) {
        load_op = 0;
        if (b == (int32_t)sizeof(save_data_t) && load_buf.magic == SAVE_MAGIC) {
            defused_total = load_buf.defused_total;
            for (int i = 0; i < NUM_DIFFS; i++) best_ms[i] = load_buf.best_ms[i];
            best_passes = load_buf.best_passes;
            if (load_buf.mode >= 0 && load_buf.mode < NUM_MODES) mode = load_buf.mode;
            if (load_buf.diff_idx >= 0 && load_buf.diff_idx < NUM_DIFFS) diff_idx = load_buf.diff_idx;
            if (game_state == ST_READY) setup_ready(now);
        }
    } else if (type == EV_TOUCH_DOWN) {
        touch_down = 1;

        if (game_state == ST_READY) {
            start_armed(now);
        } else if (game_state == ST_DEFUSED || game_state == ST_BOOM) {
            if (now - end_ms > 420) {
                start_armed(now);
            }
        } else if (game_state == ST_ARMED) {
            if (mode == MODE_POTATO) {
                /* Handoff tap: log a pass and grant brief catch grace */
                if (grace_t <= 0.05f) {
                    passes_count++;
                    grace_t = 0.55f;
                    instability *= 0.65f;
                    if (has_accel) {
                        zero_ax = raw_ax;
                        zero_ay = raw_ay;
                    }
                    play_handoff_chirp();
                    spawn_sparks((float)cx, (float)cy, 0x22FF99, 5, 70.0f, 150.0f);
                    hud_dirty = 1;
                }
            } else {
                int wi = hit_active_wire(a, b, 52.0f);
                if (wi >= 0) {
                    holding_wire = wi;
                    hud_dirty = 1;
                } else if (!has_accel) {
                    touch_steer = 1;
                    touch_gx = clampf((float)(a - cx) / (float)R, -1.0f, 1.0f);
                    touch_gy = clampf((float)(b - cy) / (float)R, -1.0f, 1.0f);
                }
            }
        }
    } else if (type == EV_TOUCH_MOVE) {
        if (!touch_down) return;

        if (game_state == ST_ARMED && mode == MODE_DEFUSE) {
            if (holding_wire >= 0) {
                /* Generous hold tolerance once engaged */
                if (hit_active_wire(a, b, 68.0f) < 0) {
                    holding_wire = -1;
                    hud_dirty = 1;
                }
            } else if (!touch_steer) {
                /* Allow sliding thumb onto active wire node */
                int wi = hit_active_wire(a, b, 52.0f);
                if (wi >= 0) {
                    holding_wire = wi;
                    hud_dirty = 1;
                }
            } else if (!has_accel) {
                touch_gx = clampf((float)(a - cx) / (float)R, -1.0f, 1.0f);
                touch_gy = clampf((float)(b - cy) / (float)R, -1.0f, 1.0f);
            }
        }
    } else if (type == EV_TOUCH_UP) {
        touch_down = 0;
        touch_steer = 0;
        touch_gx = 0.0f;
        touch_gy = 0.0f;
        if (holding_wire >= 0) {
            holding_wire = -1;
            hud_dirty = 1;
        }
    } else if (type == EV_BUTTON) {
        if (a == BUTTON_PRIMARY && b == BTN_UP) {
            start_armed(now);
        } else if (a == BUTTON_SECONDARY) {
            if (b == BTN_DOWN) {
                sec_long_fired = 0;
            } else if (b == BTN_LONG) {
                sec_long_fired = 1;
                diff_idx = (diff_idx + 1) % NUM_DIFFS;
                state_dirty = 1;
                setup_ready(now);
                play_ui_click(920.0f + (float)diff_idx * 240.0f);
                show_toast(DIFFS[diff_idx].toast_name, 0xFFD166, now);
            } else if (b == BTN_UP) {
                if (sec_long_fired) {
                    sec_long_fired = 0;
                } else {
                    mode = (mode + 1) % NUM_MODES;
                    state_dirty = 1;
                    setup_ready(now);
                    play_ui_click(mode == MODE_POTATO ? 1320.0f : 1040.0f);
                    show_toast(mode == MODE_POTATO ? "MODE: HOT POTATO" : "MODE: BOMB DEFUSAL",
                               mode == MODE_POTATO ? 0xFF7B00 : 0x00F0FF, now);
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

    poll_accel();
    poll_gyro();

    const diff_cfg_t *dc = &DIFFS[diff_idx];

    /* Consume peak tremor readings for this frame */
    float frame_jerk = jerk_peak;
    float frame_gyro = gyro_peak_dps;
    jerk_peak = 0.0f;
    gyro_peak_dps = 0.0f;

    /* Compute combined tremor signal in [0..1+] */
    float j_norm = (frame_jerk > 0.055f) ? (frame_jerk - 0.055f) * 2.6f : 0.0f;
    float g_norm = (frame_gyro > 14.0f) ? (frame_gyro - 14.0f) / 115.0f : 0.0f;
    float raw_tremor = j_norm + g_norm;
    if (raw_tremor > 2.0f) raw_tremor = 2.0f;
    tremor_level += (clampf(raw_tremor, 0.0f, 1.0f) - tremor_level) * 0.35f;

    if (game_state == ST_READY) {
        /* Gentle ambient core orbit on Ready screen */
        drift_phase += dt * 1.9f;
        core_x = cosf(drift_phase) * 10.0f;
        core_y = sinf(drift_phase * 1.3f) * 10.0f;
        update_core_visual(now_ms);
        update_wires_visual(now_ms, 0);
    } else if (game_state == ST_ARMED) {
        if (grace_t > 0.0f) {
            grace_t -= dt;
            if (grace_t <= 0.0f) {
                grace_t = 0.0f;
                hud_dirty = 1;
            }
        }
        if (warn_flash_t > 0.0f) {
            warn_flash_t -= dt;
            if (warn_flash_t <= 0.0f) {
                warn_flash_t = 0.0f;
                ui_set(ring_flash, P_HIDDEN, 1);
                hud_dirty = 1;
            }
        }

        /* Smoothly shrink containment ring toward target radius */
        if (fabsf(safe_r - target_safe_r) > 0.3f) {
            safe_r += (target_safe_r - safe_r) * (1.0f - expf(-6.0f * dt));
        }

        /* Tilt gravity vector relative to calibrated hand angle */
        float tx = 0.0f, ty = 0.0f;
        if (has_accel) {
            tx = clampf(raw_ax - zero_ax, -1.1f, 1.1f);
            ty = clampf(-(raw_ay - zero_ay), -1.1f, 1.1f);
        } else if (touch_steer) {
            tx = touch_gx;
            ty = touch_gy;
        }
        filt_tx += (tx - filt_tx) * 0.34f;
        filt_ty += (ty - filt_ty) * 0.34f;

        /* Subtle organic plasma instability drift so it can't be cheesed flat */
        drift_phase += dt * (1.55f + (float)active_step * 0.25f);
        float drift_fx = (sinf(drift_phase * 1.17f) + 0.55f * cosf(drift_phase * 2.41f)) * dc->drift_amp;
        float drift_fy = (cosf(drift_phase * 0.93f) - 0.55f * sinf(drift_phase * 2.13f)) * dc->drift_amp;

        /* Core spring-damped physics */
        float fx = filt_tx * dc->tilt_gain + drift_fx - core_x * 2.4f;
        float fy = filt_ty * dc->tilt_gain + drift_fy - core_y * 2.4f;
        if (grace_t > 0.0f) {
            fx *= 0.30f;
            fy *= 0.30f;
        }

        core_vx += fx * dt;
        core_vy += fy * dt;
        float damp = expf(-4.4f * dt);
        core_vx *= damp;
        core_vy *= damp;
        core_x += core_vx * dt;
        core_y += core_vy * dt;

        /* Keep core visually inside outer field */
        float max_r = (float)R * 0.62f;
        float dist = sqrtf(core_x * core_x + core_y * core_y);
        if (dist > max_r && dist > 0.001f) {
            float k = max_r / dist;
            core_x *= k;
            core_y *= k;
            core_vx *= 0.3f;
            core_vy *= 0.3f;
            dist = max_r;
        }

        int inside_ring = (dist <= safe_r - 5.0f);

        /* Instability & fuse dynamics */
        float instab_delta = 0.0f;
        if (grace_t <= 0.0f) {
            if (!inside_ring) {
                float over = (dist - (safe_r - 5.0f)) / 42.0f;
                instab_delta += (0.28f + over * 0.48f) * dc->tremor_sens * dt;
            }
            if (raw_tremor > 0.14f) {
                instab_delta += (raw_tremor - 0.14f) * 0.68f * dc->tremor_sens * dt;
            }
        }

        if (instab_delta > 0.0f) {
            instability += instab_delta;
        } else {
            /* Steady hands cool instability down */
            float cool = inside_ring ? 0.14f : 0.04f;
            instability -= cool * dt;
        }
        instability = clampf(instability, 0.0f, 1.0f);

        /* Countdown fuse */
        fuse_left -= dt;
        if (mode == MODE_POTATO && grace_t <= 0.0f) {
            /* In Hot Potato, sudden jolts burn extra hidden fuse time! */
            if (raw_tremor > 0.45f) {
                float burn = (raw_tremor - 0.45f) * dc->potato_jolt_burn * dt * 2.5f;
                fuse_left -= burn;
                warn_flash_t = 0.38f;
                ui_set(ring_flash, P_HIDDEN, 0);
                hud_dirty = 1;
            }
        }

        /* Wire cutting progression in Defuse mode */
        if (mode == MODE_DEFUSE) {
            if (holding_wire >= 0 && active_step < wires_total && holding_wire == wire_order[active_step]) {
                if (inside_ring && raw_tremor < 0.78f) {
                    float prev_p = cut_prog;
                    cut_prog += dt / dc->cut_sec;
                    if (prev_p <= 0.02f) hud_dirty = 1;
                    if (now_ms >= next_cut_snd_ms) {
                        play_cut_charge(clampf(cut_prog, 0.0f, 1.0f));
                        next_cut_snd_ms = now_ms + 120;
                    }
                    if (cut_prog >= 1.0f) {
                        complete_wire_cut(now_ms);
                    }
                } else {
                    /* Slipping out or jerking mid-cut aborts with sparks + buzz */
                    if (cut_prog > 0.08f) {
                        play_cut_abort(now_ms);
                        spawn_sparks(wires[holding_wire].x, wires[holding_wire].y, 0xFF3355, 5, 70.0f, 170.0f);
                        instability = clampf(instability + 0.08f, 0.0f, 1.0f);
                        warn_flash_t = 0.42f;
                        ui_set(ring_flash, P_HIDDEN, 0);
                        hud_dirty = 1;
                    }
                    cut_prog = 0.0f;
                }
            } else if (cut_prog > 0.0f) {
                cut_prog -= dt * 2.4f;
                if (cut_prog <= 0.0f) {
                    cut_prog = 0.0f;
                    hud_dirty = 1;
                }
            }
        }

        /* Check detonation conditions */
        if (game_state == ST_ARMED) {
            if (instability >= 1.0f) {
                trigger_boom(now_ms, 1);
            } else if (fuse_left <= 0.0f) {
                fuse_left = 0.0f;
                trigger_boom(now_ms, 0);
            }
        }

        if (game_state == ST_ARMED) {
            /* Audio: countdown tick + Geiger tremor clicks */
            float fuse_urg = clampf(1.0f - (fuse_left / (fuse_total > 1.0f ? fuse_total : 1.0f)), 0.0f, 1.0f);
            int32_t tick_gap;
            if (fuse_left < 2.5f) tick_gap = 210;
            else if (fuse_left < 5.0f) tick_gap = 380;
            else if (mode == MODE_POTATO) tick_gap = (int32_t)(950.0f - fuse_urg * 680.0f);
            else tick_gap = 1000;

            if (now_ms >= next_tick_ms) {
                play_countdown_beep(fuse_urg);
                next_tick_ms = now_ms + tick_gap;
            }

            float geiger_drive = fmaxf(instability, tremor_level * 0.9f);
            if (!inside_ring) geiger_drive = fmaxf(geiger_drive, 0.55f);
            if (geiger_drive > 0.16f && now_ms >= next_geiger_ms) {
                play_geiger_click(geiger_drive);
                int32_t ggap = (int32_t)(280.0f - geiger_drive * 225.0f);
                if (ggap < 55) ggap = 55;
                ggap += (int32_t)(rand_01() * 38.0f);
                next_geiger_ms = now_ms + ggap;
            }

            /* Update ring color & geometry */
            int32_t rcol;
            if (!inside_ring || warn_flash_t > 0.0f || instability > 0.72f) rcol = 0xFF2244;
            else if (cut_prog > 0.02f) rcol = 0x22FF99;
            else if (instability > 0.40f) rcol = 0xFF9F1C;
            else rcol = (mode == MODE_POTATO) ? 0xFF7B00 : 0x00F0FF;

            update_safe_ring(safe_r, rcol, 0);
            update_wires_visual(now_ms, 0);
            update_arcs(now_ms);
            update_core_visual(now_ms);
            update_hud(now_ms);
        }
    } else if (game_state == ST_BOOM) {
        boom_t += dt;
        if (boom_stage == 1 && boom_t > 0.24f) {
            play_boom_stage(1);
            boom_stage = 2;
        } else if (boom_stage == 2 && boom_t > 0.52f) {
            play_boom_stage(2);
            boom_stage = 3;
        }

        if (boom_t < 0.85f) {
            float u1 = clampf(boom_t / 0.65f, 0.0f, 1.0f);
            float e1 = 1.0f - (1.0f - u1) * (1.0f - u1);
            int32_t d1 = 44 + (int32_t)(e1 * (float)R * 1.92f);
            ui_set(shock_ring1, P_WIDTH, d1);
            ui_set(shock_ring1, P_HEIGHT, d1);
            ui_style(shock_ring1, PART_INDICATOR, P_ARC_OPA, (int32_t)((1.0f - u1) * 245.0f));

            float u2 = clampf((boom_t - 0.10f) / 0.70f, 0.0f, 1.0f);
            if (u2 > 0.0f) {
                float e2 = 1.0f - (1.0f - u2) * (1.0f - u2);
                int32_t d2 = 34 + (int32_t)(e2 * (float)R * 1.85f);
                ui_set(shock_ring2, P_WIDTH, d2);
                ui_set(shock_ring2, P_HEIGHT, d2);
                ui_style(shock_ring2, PART_INDICATOR, P_ARC_OPA, (int32_t)((1.0f - u2) * 220.0f));
            }
        } else {
            ui_set(shock_ring1, P_HIDDEN, 1);
            ui_set(shock_ring2, P_HIDDEN, 1);
        }
    } else if (game_state == ST_DEFUSED) {
        /* Calm green breathing core */
        drift_phase += dt * 1.4f;
        core_x = cosf(drift_phase) * 5.0f;
        core_y = sinf(drift_phase) * 5.0f;
        update_core_visual(now_ms);
    }

    /* Update sparks */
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
                ui_set(sparks[i].obj, P_X, (int32_t)sparks[i].x - 4);
                ui_set(sparks[i].obj, P_Y, (int32_t)sparks[i].y - 4);
            }
        }
    }
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    if (accel_dev > 0) dev_close(accel_dev);
    if (gyro_dev > 0) dev_close(gyro_dev);
    if (state_dirty) save_stats();
    sys_keep_awake(0);
}
