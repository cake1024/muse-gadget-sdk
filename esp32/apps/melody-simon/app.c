/*
 * Melody Simon: musical memory & ear-trainer game for round AMOLED.
 *
 * Four luminous curved bezel pads surround a glowing AMOLED hub. Play classic
 * progressive Simon sequences OR switch to Ear-Trainer mode to identify
 * musical intervals / mystery pitches by ear!
 *
 * Controls:
 *   - Tap a curved bezel quadrant: Play that note / submit answer
 *   - Tap center hub: Start game / Replay current motif / Retry
 *   - Top button short press: Replay motif (or restart on Game Over)
 *   - Bottom button short press: Toggle mode (SIMON / EAR)
 *   - Bottom button long press: Cycle scale pack (MAJOR / MINOR / PENTA)
 *   - Hold top button 2 s: Exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"melody-simon\",\"title\":\"Melody Simon\",\"icon\":\"pulse\",\"color\":\"teal\",\"uses\":[\"speaker\"]}");

#define PI_F 3.14159265f
#define MAX_SEQ 32
#define NUM_PADS 4

typedef enum {
    MODE_SIMON = 0,
    MODE_EAR = 1,
} mode_t;

typedef enum {
    PH_IDLE = 0,
    PH_PLAYBACK = 1,
    PH_INPUT = 2,
    PH_ROUND_OK = 3,
    PH_WRONG = 4,
    PH_GAMEOVER = 5,
} phase_t;

typedef struct {
    const char *name;
    float hz[NUM_PADS];
    const char *notes[NUM_PADS];
    const char *intervals[NUM_PADS];
} scale_t;

static const scale_t SCALES[] = {
    {"MAJOR", {261.63f, 329.63f, 392.00f, 523.25f}, {"C4", "E4", "G4", "C5"}, {"ROOT", "3RD", "5TH", "OCT"}},
    {"MINOR", {220.00f, 261.63f, 329.63f, 392.00f}, {"A3", "C4", "E4", "G4"}, {"ROOT", "m3",  "5TH", "m7"}},
    {"PENTA", {293.66f, 369.99f, 440.00f, 493.88f}, {"D4", "F#", "A4", "B4"}, {"ROOT", "M3",  "5TH", "M6"}},
};
#define NUM_SCALES ((int)(sizeof(SCALES) / sizeof(SCALES[0])))

/* Pad colors: Bright (active) / Dim (idle) */
static const int32_t PAD_BRIGHT[NUM_PADS] = {0x00E676, 0xFFD166, 0x00E5FF, 0xFF2E93};
static const int32_t PAD_DIM[NUM_PADS]    = {0x0A3320, 0x332609, 0x082D38, 0x330B20};
/* Quadrant arc ranges (LVGL: 0 deg = 3 o'clock, CW) */
static const int32_t PAD_START[NUM_PADS]  = {275, 5, 95, 185};
static const int32_t PAD_END[NUM_PADS]    = {355, 85, 175, 265};
/* Pad label center angles in radians */
static const float PAD_ANG[NUM_PADS]      = {-0.7854f, 0.7854f, 2.3562f, -2.3562f};

static int32_t W, H, cx, cy;
static int32_t pad_arcs[NUM_PADS], pad_lbls[NUM_PADS];
static int32_t pulse_arc, center_disc;
static int32_t mode_lbl, score_lbl, best_lbl, status_lbl, hint_lbl;

static int32_t speaker_dev = -1;
static mode_t mode = MODE_SIMON;
static phase_t phase = PH_IDLE;
static int scale_idx = 0;

static uint8_t seq[MAX_SEQ];
static int seq_len = 0;
static int input_pos = 0;
static int ear_target = 0;
static int ear_root_pad = 0;
static int score = 0;
static int best_simon = 0;
static int best_ear = 0;

/* Playback & visual timers */
static int pb_idx = 0;
static int pb_stage = 0;      /* 0=play note, 1=gap */
static int32_t next_step_ms = 0;
static float pad_glow[NUM_PADS];
static float pulse_t = 0.0f;
static int32_t pulse_col = 0x00E5FF;
static int32_t last_frame_ms = 0;

static uint32_t rng_state = 0x51A09C26u;

static uint32_t xorshift(void)
{
    uint32_t x = rng_state ^ (uint32_t)sys_random();
    if (!x) x = 0x9E3779B9u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    rng_state = x;
    return x;
}

static void append_str(char *dst, int *pos, int cap, const char *s)
{
    while (*s && *pos < cap - 1) dst[(*pos)++] = *s++;
    dst[*pos] = '\0';
}

static void append_int(char *dst, int *pos, int cap, int v)
{
    char tmp[12];
    int n = 0;
    if (v < 0) {
        if (*pos < cap - 1) dst[(*pos)++] = '-';
        v = -v;
    }
    if (v == 0) tmp[n++] = '0';
    while (v > 0 && n < 11) {
        tmp[n++] = (char)('0' + (v % 10));
        v /= 10;
    }
    while (n > 0 && *pos < cap - 1) dst[(*pos)++] = tmp[--n];
    dst[*pos] = '\0';
}

static void play_tone(float hz, float ms, float vol)
{
    if (speaker_dev <= 0) return;
    if (ms < 5.0f) ms = 5.0f;
    if (ms > 1500.0f) ms = 1500.0f;
    if (vol > 0.0f) {
        if (hz < 100.0f) hz = 100.0f;
        if (hz > 7600.0f) hz = 7600.0f;
    }
    float p[3] = {hz, ms, vol};
    dev_call(speaker_dev, DEV_SPEAKER_TONE, p, (int32_t)sizeof(p), "");
}

static int32_t lerp_color(int32_t a, int32_t b, float t)
{
    if (t <= 0.0f) return a;
    if (t >= 1.0f) return b;
    int ar = (a >> 16) & 0xFF, ag = (a >> 8) & 0xFF, ab = a & 0xFF;
    int br = (b >> 16) & 0xFF, bg = (b >> 8) & 0xFF, bb = b & 0xFF;
    int r = ar + (int)((br - ar) * t);
    int g = ag + (int)((bg - ag) * t);
    int bl = ab + (int)((bb - ab) * t);
    return (r << 16) | (g << 8) | bl;
}

static void trigger_pulse(int32_t color)
{
    pulse_col = color;
    pulse_t = 1.0f;
    ui_style(pulse_arc, PART_INDICATOR, P_ARC_COLOR, color);
}

static void flash_pad(int p, float ms, float vol)
{
    if (p < 0 || p >= NUM_PADS) return;
    pad_glow[p] = 1.0f;
    trigger_pulse(PAD_BRIGHT[p]);
    play_tone(SCALES[scale_idx].hz[p], ms, vol);
}

static void play_fanfare(void)
{
    const scale_t *s = &SCALES[scale_idx];
    play_tone(s->hz[0], 70.0f, 65.0f);
    play_tone(s->hz[1], 70.0f, 70.0f);
    play_tone(s->hz[2], 70.0f, 75.0f);
    play_tone(s->hz[3], 150.0f, 82.0f);
}

static void play_fail_buzz(void)
{
    play_tone(185.0f, 160.0f, 75.0f);
    play_tone(130.0f, 260.0f, 80.0f);
}

static void update_hud(void)
{
    char mb[28];
    int mp = 0;
    mb[0] = '\0';
    append_str(mb, &mp, sizeof(mb), mode == MODE_SIMON ? "SIMON | " : "EAR | ");
    append_str(mb, &mp, sizeof(mb), SCALES[scale_idx].name);
    ui_set_text(mode_lbl, P_TEXT, mb);

    char sb[16];
    int sp = 0;
    sb[0] = '\0';
    append_int(sb, &sp, sizeof(sb), score);
    ui_set_text(score_lbl, P_TEXT, sb);

    char bb[20];
    int bp = 0;
    bb[0] = '\0';
    append_str(bb, &bp, sizeof(bb), "BEST ");
    append_int(bb, &bp, sizeof(bb), mode == MODE_SIMON ? best_simon : best_ear);
    ui_set_text(best_lbl, P_TEXT, bb);

    const scale_t *s = &SCALES[scale_idx];
    for (int i = 0; i < NUM_PADS; i++) {
        ui_set_text(pad_lbls[i], P_TEXT, mode == MODE_EAR ? s->intervals[i] : s->notes[i]);
    }
}

static void start_simon_playback(int32_t now_ms)
{
    phase = PH_PLAYBACK;
    pb_idx = 0;
    pb_stage = 0;
    next_step_ms = now_ms + 320;
    ui_set_text(status_lbl, P_TEXT, "LISTEN");
    ui_set_text(hint_lbl, P_TEXT, "WATCH & HEAR");
}

static void start_ear_question(int32_t now_ms, int pick_new)
{
    if (pick_new) {
        ear_root_pad = 0;
        /* Avoid picking identical target 3x; pick from 0..3 */
        int next = (int)(xorshift() % NUM_PADS);
        if (next == ear_target && (xorshift() % 2 == 0)) {
            next = (next + 1) % NUM_PADS;
        }
        ear_target = next;
    }
    phase = PH_PLAYBACK;
    pb_idx = 0;
    pb_stage = 0;
    next_step_ms = now_ms + 260;
    ui_set_text(status_lbl, P_TEXT, "LISTEN");
    ui_set_text(hint_lbl, P_TEXT, "ROOT -> ?");
}

static void start_new_game(int32_t now_ms)
{
    score = 0;
    input_pos = 0;
    if (mode == MODE_SIMON) {
        seq_len = 1;
        seq[0] = (uint8_t)(xorshift() % NUM_PADS);
        start_simon_playback(now_ms);
    } else {
        start_ear_question(now_ms, 1);
    }
    update_hud();
}

static void set_center_color(int32_t col)
{
    ui_style(center_disc, PART_MAIN, P_BORDER_COLOR, col);
}

static void handle_pad_press(int p, int32_t now_ms)
{
    if (phase == PH_IDLE || phase == PH_GAMEOVER) {
        flash_pad(p, 160.0f, 75.0f);
        return;
    }
    if (phase != PH_INPUT) {
        return;
    }

    if (mode == MODE_SIMON) {
        flash_pad(p, 210.0f, 80.0f);
        if (p == (int)seq[input_pos]) {
            input_pos++;
            if (input_pos >= seq_len) {
                score = seq_len;
                if (score > best_simon) best_simon = score;
                update_hud();
                if (seq_len < MAX_SEQ) {
                    seq[seq_len++] = (uint8_t)(xorshift() % NUM_PADS);
                }
                phase = PH_ROUND_OK;
                next_step_ms = now_ms + 680;
                set_center_color(0x00E676);
                ui_set_text(status_lbl, P_TEXT, "NICE!");
                ui_set_text(hint_lbl, P_TEXT, "NEXT ROUND");
            } else {
                char hb[20];
                int hp = 0;
                hb[0] = '\0';
                append_int(hb, &hp, sizeof(hb), input_pos);
                append_str(hb, &hp, sizeof(hb), " / ");
                append_int(hb, &hp, sizeof(hb), seq_len);
                ui_set_text(hint_lbl, P_TEXT, hb);
            }
        } else {
            play_fail_buzz();
            pad_glow[seq[input_pos]] = 1.0f;
            trigger_pulse(0xEF4444);
            set_center_color(0xEF4444);
            phase = PH_GAMEOVER;
            ui_set_text(status_lbl, P_TEXT, "OOPS!");
            ui_set_text(hint_lbl, P_TEXT, "TAP CENTER");
        }
    } else {
        /* EAR TRAINER MODE */
        flash_pad(p, 260.0f, 80.0f);
        if (p == ear_target) {
            score++;
            if (score > best_ear) best_ear = score;
            update_hud();
            phase = PH_ROUND_OK;
            next_step_ms = now_ms + 820;
            set_center_color(0x00E676);
            ui_set_text(status_lbl, P_TEXT, "PERFECT!");
            ui_set_text(hint_lbl, P_TEXT, SCALES[scale_idx].intervals[ear_target]);
        } else {
            score = 0;
            update_hud();
            play_fail_buzz();
            pad_glow[ear_target] = 1.0f;
            trigger_pulse(0xEF4444);
            set_center_color(0xEF4444);
            phase = PH_WRONG;
            next_step_ms = now_ms + 1150;
            ui_set_text(status_lbl, P_TEXT, "TRY AGAIN");
            char hb[20];
            int hp = 0;
            hb[0] = '\0';
            append_str(hb, &hp, sizeof(hb), "WAS ");
            append_str(hb, &hp, sizeof(hb), SCALES[scale_idx].intervals[ear_target]);
            ui_set_text(hint_lbl, P_TEXT, hb);
        }
    }
}

GADGET_EXPORT(on_start) void on_start(void)
{
    sys_keep_awake(1);
    W = sys_info(INFO_SCREEN_WIDTH);
    H = sys_info(INFO_SCREEN_HEIGHT);
    cx = W / 2;
    cy = H / 2;

    int32_t root = UI_ROOT;
    ui_style(root, PART_MAIN, P_BG_COLOR, 0x05070B);
    ui_style(root, PART_MAIN, P_BG_OPA, OPA_COVER);

    /* Four curved neon bezel quadrant pads */
    int32_t pad_d = W - 24;
    for (int i = 0; i < NUM_PADS; i++) {
        int32_t a = ui_create(W_ARC, root);
        ui_set(a, P_WIDTH, pad_d);
        ui_set(a, P_HEIGHT, pad_d);
        ui_set(a, P_X, cx - pad_d / 2);
        ui_set(a, P_Y, cy - pad_d / 2);
        ui_set(a, P_MIN_VALUE, 0);
        ui_set(a, P_MAX_VALUE, 100);
        ui_set(a, P_VALUE, 100);
        ui_set(a, P_BG_START_ANGLE, PAD_START[i]);
        ui_set(a, P_BG_END_ANGLE, PAD_END[i]);
        ui_set(a, P_START_ANGLE, PAD_START[i]);
        ui_set(a, P_END_ANGLE, PAD_END[i]);
        ui_style(a, PART_MAIN, P_ARC_WIDTH, 0);
        ui_style(a, PART_MAIN, P_ARC_OPA, OPA_TRANSP);
        ui_style(a, PART_INDICATOR, P_ARC_WIDTH, 46);
        ui_style(a, PART_INDICATOR, P_ARC_COLOR, PAD_DIM[i]);
        ui_style(a, PART_INDICATOR, P_ARC_OPA, OPA_COVER);
        ui_style(a, PART_INDICATOR, P_ARC_ROUNDED, 1);
        ui_style(a, PART_KNOB, P_BG_OPA, OPA_TRANSP);
        ui_set(a, P_CLICKABLE, 0);
        pad_arcs[i] = a;

        /* Note / interval label centered on each quadrant */
        float r_lbl = (float)pad_d * 0.5f - 23.0f;
        int32_t lx = cx + (int32_t)(cosf(PAD_ANG[i]) * r_lbl) - 28;
        int32_t ly = cy + (int32_t)(sinf(PAD_ANG[i]) * r_lbl) - 11;
        int32_t l = ui_create(W_LABEL, root);
        ui_set(l, P_WIDTH, 56);
        ui_set(l, P_X, lx);
        ui_set(l, P_Y, ly);
        ui_set(l, P_TEXT_FONT, FONT_16);
        ui_style(l, PART_MAIN, P_TEXT_COLOR, 0xE2E8F0);
        ui_style(l, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
        pad_lbls[i] = l;
    }

    /* Expanding pulse ring inside pads */
    int32_t pd = 264;
    pulse_arc = ui_create(W_ARC, root);
    ui_set(pulse_arc, P_WIDTH, pd);
    ui_set(pulse_arc, P_HEIGHT, pd);
    ui_set(pulse_arc, P_X, cx - pd / 2);
    ui_set(pulse_arc, P_Y, cy - pd / 2);
    ui_set(pulse_arc, P_MIN_VALUE, 0);
    ui_set(pulse_arc, P_MAX_VALUE, 100);
    ui_set(pulse_arc, P_VALUE, 100);
    ui_set(pulse_arc, P_BG_START_ANGLE, 0);
    ui_set(pulse_arc, P_BG_END_ANGLE, 360);
    ui_set(pulse_arc, P_START_ANGLE, 0);
    ui_set(pulse_arc, P_END_ANGLE, 360);
    ui_style(pulse_arc, PART_MAIN, P_ARC_WIDTH, 0);
    ui_style(pulse_arc, PART_MAIN, P_ARC_OPA, OPA_TRANSP);
    ui_style(pulse_arc, PART_INDICATOR, P_ARC_WIDTH, 6);
    ui_style(pulse_arc, PART_INDICATOR, P_ARC_COLOR, 0x00E5FF);
    ui_style(pulse_arc, PART_INDICATOR, P_ARC_OPA, 0);
    ui_style(pulse_arc, PART_KNOB, P_BG_OPA, OPA_TRANSP);
    ui_set(pulse_arc, P_CLICKABLE, 0);

    /* Center hub disc */
    int32_t cd = 236;
    center_disc = ui_create(W_OBJ, root);
    ui_set(center_disc, P_WIDTH, cd);
    ui_set(center_disc, P_HEIGHT, cd);
    ui_set(center_disc, P_X, cx - cd / 2);
    ui_set(center_disc, P_Y, cy - cd / 2);
    ui_set(center_disc, P_RADIUS, RADIUS_CIRCLE);
    ui_style(center_disc, PART_MAIN, P_BG_COLOR, 0x0D121C);
    ui_style(center_disc, PART_MAIN, P_BG_OPA, OPA_COVER);
    ui_style(center_disc, PART_MAIN, P_BORDER_WIDTH, 3);
    ui_style(center_disc, PART_MAIN, P_BORDER_COLOR, 0x334155);
    ui_set(center_disc, P_SCROLLABLE, 0);
    ui_set(center_disc, P_CLICKABLE, 0);

    /* Hub text stack */
    mode_lbl = ui_create(W_LABEL, root);
    ui_set(mode_lbl, P_WIDTH, 180);
    ui_set(mode_lbl, P_X, cx - 90);
    ui_set(mode_lbl, P_Y, cy - 72);
    ui_set(mode_lbl, P_TEXT_FONT, FONT_14);
    ui_style(mode_lbl, PART_MAIN, P_TEXT_COLOR, 0x94A3B8);
    ui_style(mode_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);

    score_lbl = ui_create(W_LABEL, root);
    ui_set(score_lbl, P_WIDTH, 160);
    ui_set(score_lbl, P_X, cx - 80);
    ui_set(score_lbl, P_Y, cy - 46);
    ui_set(score_lbl, P_TEXT_FONT, FONT_48);
    ui_style(score_lbl, PART_MAIN, P_TEXT_COLOR, 0xFFFFFF);
    ui_style(score_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);

    status_lbl = ui_create(W_LABEL, root);
    ui_set(status_lbl, P_WIDTH, 180);
    ui_set(status_lbl, P_X, cx - 90);
    ui_set(status_lbl, P_Y, cy + 18);
    ui_set(status_lbl, P_TEXT_FONT, FONT_20);
    ui_style(status_lbl, PART_MAIN, P_TEXT_COLOR, 0x00E5FF);
    ui_style(status_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set_text(status_lbl, P_TEXT, "TAP START");

    hint_lbl = ui_create(W_LABEL, root);
    ui_set(hint_lbl, P_WIDTH, 180);
    ui_set(hint_lbl, P_X, cx - 90);
    ui_set(hint_lbl, P_Y, cy + 48);
    ui_set(hint_lbl, P_TEXT_FONT, FONT_14);
    ui_style(hint_lbl, PART_MAIN, P_TEXT_COLOR, 0x94A3B8);
    ui_style(hint_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set_text(hint_lbl, P_TEXT, "4-PAD MEMORY");

    best_lbl = ui_create(W_LABEL, root);
    ui_set(best_lbl, P_WIDTH, 140);
    ui_set(best_lbl, P_X, cx - 70);
    ui_set(best_lbl, P_Y, cy + 74);
    ui_set(best_lbl, P_TEXT_FONT, FONT_14);
    ui_style(best_lbl, PART_MAIN, P_TEXT_COLOR, 0x64748B);
    ui_style(best_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);

    speaker_dev = dev_find(DEV_SPEAKER);
    last_frame_ms = sys_millis();
    update_hud();
    sys_frame_rate(30);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    int32_t now = sys_millis();

    if (type == EV_TOUCH_DOWN) {
        int32_t dx = a - cx;
        int32_t dy = b - cy;
        float dist = sqrtf((float)(dx * dx + dy * dy));

        if (dist <= 118.0f) {
            /* Center hub tapped */
            if (phase == PH_IDLE || phase == PH_GAMEOVER) {
                start_new_game(now);
            } else if (phase == PH_INPUT && mode == MODE_EAR) {
                start_ear_question(now, 0);
            } else if (phase == PH_INPUT && mode == MODE_SIMON) {
                start_simon_playback(now);
            }
        } else {
            /* Determine quadrant (0:TR, 1:BR, 2:BL, 3:TL) */
            int quad;
            if (dx >= 0 && dy < 0) quad = 0;
            else if (dx >= 0 && dy >= 0) quad = 1;
            else if (dx < 0 && dy >= 0) quad = 2;
            else quad = 3;
            handle_pad_press(quad, now);
        }
    } else if (type == EV_BUTTON) {
        if (a == BUTTON_PRIMARY && b == BTN_UP) {
            if (phase == PH_IDLE || phase == PH_GAMEOVER) {
                start_new_game(now);
            } else if (mode == MODE_EAR) {
                start_ear_question(now, 0);
            } else {
                start_simon_playback(now);
            }
        } else if (a == BUTTON_SECONDARY && b == BTN_UP) {
            mode = (mode == MODE_SIMON) ? MODE_EAR : MODE_SIMON;
            set_center_color(0x334155);
            phase = PH_IDLE;
            score = 0;
            update_hud();
            ui_set_text(status_lbl, P_TEXT, "TAP START");
            ui_set_text(hint_lbl, P_TEXT, mode == MODE_EAR ? "IDENTIFY NOTE" : "4-PAD MEMORY");
            play_tone(SCALES[scale_idx].hz[mode == MODE_EAR ? 2 : 0], 45.0f, 65.0f);
        } else if (a == BUTTON_SECONDARY && b == BTN_LONG) {
            scale_idx = (scale_idx + 1) % NUM_SCALES;
            update_hud();
            play_fanfare();
            ui_set_text(hint_lbl, P_TEXT, SCALES[scale_idx].name);
        }
    }
}

GADGET_EXPORT(on_frame) void on_frame(int32_t now_ms)
{
    float dt = (float)(now_ms - last_frame_ms) * 0.001f;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.12f) dt = 0.12f;
    last_frame_ms = now_ms;

    /* State machine for playback & round transitions */
    if (phase == PH_PLAYBACK && now_ms >= next_step_ms) {
        if (mode == MODE_SIMON) {
            if (pb_idx < seq_len) {
                int speed_cut = (seq_len > 10) ? 140 : seq_len * 14;
                int tone_ms = 390 - speed_cut;
                int gap_ms = 140 - (seq_len * 5);
                if (tone_ms < 190) tone_ms = 190;
                if (gap_ms < 65) gap_ms = 65;

                if (pb_stage == 0) {
                    flash_pad(seq[pb_idx], (float)tone_ms, 78.0f);
                    pb_stage = 1;
                    next_step_ms = now_ms + tone_ms;
                } else {
                    pb_stage = 0;
                    pb_idx++;
                    next_step_ms = now_ms + gap_ms;
                }
            } else {
                phase = PH_INPUT;
                input_pos = 0;
                set_center_color(0x00E5FF);
                ui_set_text(status_lbl, P_TEXT, "YOUR TURN");
                char hb[20];
                int hp = 0;
                hb[0] = '\0';
                append_str(hb, &hp, sizeof(hb), "0 / ");
                append_int(hb, &hp, sizeof(hb), seq_len);
                ui_set_text(hint_lbl, P_TEXT, hb);
            }
        } else {
            /* EAR mode: play root pad (lit!) then mystery note (NO light!) */
            if (pb_idx == 0) {
                flash_pad(ear_root_pad, 360.0f, 75.0f);
                pb_idx = 1;
                next_step_ms = now_ms + 500;
            } else if (pb_idx == 1) {
                /* Play mystery pitch WITHOUT lighting its pad! */
                trigger_pulse(0x38BDF8);
                play_tone(SCALES[scale_idx].hz[ear_target], 440.0f, 82.0f);
                pb_idx = 2;
                next_step_ms = now_ms + 480;
            } else {
                phase = PH_INPUT;
                set_center_color(0x00E5FF);
                ui_set_text(status_lbl, P_TEXT, "WHICH?");
                ui_set_text(hint_lbl, P_TEXT, "TAP HUB=REPLAY");
            }
        }
    } else if (phase == PH_ROUND_OK && now_ms >= next_step_ms) {
        set_center_color(0x334155);
        if (mode == MODE_SIMON) {
            start_simon_playback(now_ms);
        } else {
            start_ear_question(now_ms, 1);
        }
    } else if (phase == PH_WRONG && now_ms >= next_step_ms) {
        set_center_color(0x334155);
        start_ear_question(now_ms, 1);
    }

    /* Smooth decay of pad glow & pulse ring */
    for (int i = 0; i < NUM_PADS; i++) {
        pad_glow[i] *= powf(0.05f, dt);
        if (pad_glow[i] < 0.01f) pad_glow[i] = 0.0f;
        int32_t col = lerp_color(PAD_DIM[i], PAD_BRIGHT[i], pad_glow[i]);
        ui_style(pad_arcs[i], PART_INDICATOR, P_ARC_COLOR, col);
        ui_style(pad_lbls[i], PART_MAIN, P_TEXT_COLOR, pad_glow[i] > 0.35f ? 0x05070B : 0xE2E8F0);
    }

    if (pulse_t > 0.0f) {
        pulse_t -= dt * 2.2f;
        if (pulse_t < 0.0f) pulse_t = 0.0f;
        ui_style(pulse_arc, PART_INDICATOR, P_ARC_OPA, (int32_t)(pulse_t * 200.0f));
    }
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    sys_keep_awake(0);
}
