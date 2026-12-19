/*
 * Vinyl Jukebox: spinning turntable chiptune music box for round AMOLED.
 *
 * Features a 30 fps spinning vinyl record with dynamic groove & specular sheen
 * arcs, color-coded spinning center labels, an articulated tonearm that swings
 * onto the platter and tracks inward with playback progress, an outer progress
 * ring, 8 pitch-reactive equalizer bars, and 6 classic/original melodies via
 * the "speaker" capability.
 *
 * Controls:
 *   - Tap record: Play / Pause (smooth spin-up / spin-down inertia)
 *   - Drag circularly on platter/rim: Scrub track position with scratch ticks
 *   - Swipe Left/Right or Top button short press: Next / previous track
 *   - Bottom button short press: Cycle tempo (0.8x / 1.0x / 1.25x)
 *   - Bottom button long press: Cycle volume (40% / 70% / 95%)
 *   - Hold top button 2 s: Exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"vinyl-jukebox\",\"title\":\"Vinyl Jukebox\",\"icon\":\"music\",\"color\":\"pink\",\"uses\":[\"speaker\"]}");

#define PI_F 3.14159265f
#define TWO_PI 6.28318530f

#define EQ_BARS 8
#define GROOVE_ARCS 4
#define MAX_TITLE 28

/* MIDI note numbers (0 = rest) */
#define R   0
#define E3  52
#define F3  53
#define G3  55
#define GS3 56
#define A3  57
#define B3  59
#define C4  60
#define CS4 61
#define D4  62
#define DS4 63
#define E4  64
#define F4  65
#define FS4 66
#define G4  67
#define GS4 68
#define A4  69
#define AS4 70
#define B4  71
#define C5  72
#define CS5 73
#define D5  74
#define DS5 75
#define E5  76
#define F5  77
#define FS5 78
#define G5  79
#define GS5 80
#define A5  81
#define B5  83
#define C6  84

typedef struct {
    uint8_t midi;
    uint8_t len;   /* duration in 16th-note ticks */
} note_t;

typedef struct {
    const char *title;
    const char *artist;
    int32_t label_col;
    int32_t accent_col;
    int bpm;
    const note_t *notes;
    int count;
} track_t;

/* 1. Korobeiniki (Tetris Theme A) */
static const note_t SONG_TETRIS[] = {
    {E5,4},{B4,2},{C5,2},{D5,4},{C5,2},{B4,2},
    {A4,4},{A4,2},{C5,2},{E5,4},{D5,2},{C5,2},
    {B4,4},{B4,2},{C5,2},{D5,4},{E5,4},
    {C5,4},{A4,4},{A4,4},{R,4},
    {R,2},{D5,4},{F5,2},{A5,4},{G5,2},{F5,2},
    {E5,6},{C5,2},{E5,4},{D5,2},{C5,2},
    {B4,4},{B4,2},{C5,2},{D5,4},{E5,4},
    {C5,4},{A4,4},{A4,4},{R,4},
    {E5,8},{C5,8},{D5,8},{B4,8},
    {C5,8},{A4,8},{GS4,8},{B4,4},{R,4},
    {E5,8},{C5,8},{D5,8},{B4,8},
    {C5,4},{E5,4},{A5,8},{GS5,8},{R,8},
};

/* 2. Ode to Joy (Beethoven 9th) */
static const note_t SONG_ODE[] = {
    {E4,4},{E4,4},{F4,4},{G4,4},{G4,4},{F4,4},{E4,4},{D4,4},
    {C4,4},{C4,4},{D4,4},{E4,4},{E4,6},{D4,2},{D4,8},
    {E4,4},{E4,4},{F4,4},{G4,4},{G4,4},{F4,4},{E4,4},{D4,4},
    {C4,4},{C4,4},{D4,4},{E4,4},{D4,6},{C4,2},{C4,8},
    {D4,4},{D4,4},{E4,4},{C4,4},{D4,4},{E4,2},{F4,2},{E4,4},{C4,4},
    {D4,4},{E4,2},{F4,2},{E4,4},{D4,4},{C4,4},{D4,4},{G3,8},
    {E4,4},{E4,4},{F4,4},{G4,4},{G4,4},{F4,4},{E4,4},{D4,4},
    {C4,4},{C4,4},{D4,4},{E4,4},{D4,6},{C4,2},{C4,8},
};

/* 3. Fur Elise (Beethoven) */
static const note_t SONG_ELISE[] = {
    {E5,2},{DS5,2},{E5,2},{DS5,2},{E5,2},{B4,2},{D5,2},{C5,2},{A4,4},{R,2},
    {C4,2},{E4,2},{A4,2},{B4,4},{R,2},{E4,2},{GS4,2},{B4,2},{C5,4},{R,2},
    {E4,2},{E5,2},{DS5,2},{E5,2},{DS5,2},{E5,2},{B4,2},{D5,2},{C5,2},{A4,4},{R,2},
    {C4,2},{E4,2},{A4,2},{B4,4},{R,2},{E4,2},{C5,2},{B4,2},{A4,6},{R,2},
    {B4,2},{C5,2},{D5,2},{E5,6},{G4,2},{F5,2},{E5,2},{D5,6},
    {F4,2},{E5,2},{D5,2},{C5,6},{E4,2},{D5,2},{C5,2},{B4,6},{R,2},
};

/* 4. Starlight Arpeggio (Twinkle Variation) */
static const note_t SONG_STAR[] = {
    {C4,2},{G4,2},{C5,2},{G4,2},{C4,2},{G4,2},{C5,2},{G4,2},
    {A4,2},{C5,2},{A4,2},{F4,2},{G4,6},{R,2},
    {F4,2},{A4,2},{F4,2},{D4,2},{E4,2},{G4,2},{E4,2},{C4,2},
    {D4,2},{F4,2},{D4,2},{B3,2},{C4,6},{R,2},
    {G4,2},{C5,2},{G4,2},{E4,2},{F4,2},{A4,2},{F4,2},{D4,2},
    {E4,2},{G4,2},{E4,2},{C4,2},{D4,2},{G4,2},{D4,2},{G3,2},
    {C4,2},{E4,2},{G4,2},{C5,2},{E5,2},{C5,2},{G4,2},{E4,2},
    {F4,2},{D4,2},{B3,2},{G3,2},{C4,8},
};

/* 5. Greensleeves */
static const note_t SONG_GREEN[] = {
    {A4,2},{C5,4},{D5,2},{E5,3},{F5,1},{E5,2},{D5,4},{B4,2},{G4,3},{A4,1},{B4,2},
    {C5,4},{A4,2},{A4,3},{GS4,1},{A4,2},{B4,4},{GS4,2},{E4,4},{R,2},
    {A4,2},{C5,4},{D5,2},{E5,3},{F5,1},{E5,2},{D5,4},{B4,2},{G4,3},{A4,1},{B4,2},
    {C5,3},{B4,1},{A4,2},{GS4,3},{FS4,1},{GS4,2},{A4,6},{R,2},
    {G5,6},{G5,3},{FS5,1},{E5,2},{D5,4},{B4,2},{G4,3},{A4,1},{B4,2},
    {C5,4},{A4,2},{A4,3},{GS4,1},{A4,2},{B4,4},{GS4,2},{E4,4},{R,2},
    {G5,6},{G5,3},{FS5,1},{E5,2},{D5,4},{B4,2},{G4,3},{A4,1},{B4,2},
    {C5,3},{B4,1},{A4,2},{GS4,3},{FS4,1},{GS4,2},{A4,6},{R,2},
};

/* 6. Neon Run (Original Chiptune Loop) */
static const note_t SONG_NEON[] = {
    {A4,2},{C5,2},{E5,2},{A5,2},{G5,2},{E5,2},{C5,2},{E5,2},
    {F4,2},{A4,2},{C5,2},{F5,2},{E5,2},{C5,2},{A4,2},{C5,2},
    {G4,2},{B4,2},{D5,2},{G5,2},{FS5,2},{D5,2},{B4,2},{D5,2},
    {E4,2},{GS4,2},{B4,2},{E5,2},{D5,2},{B4,2},{GS4,2},{B4,2},
    {A5,2},{E5,2},{C5,2},{E5,2},{A5,2},{B5,2},{C6,4},
    {G5,2},{D5,2},{B4,2},{D5,2},{G5,2},{A5,2},{B5,4},
    {F5,2},{C5,2},{A4,2},{C5,2},{F5,2},{E5,2},{D5,2},{C5,2},
    {E5,4},{B4,2},{GS4,2},{A4,6},{R,2},
};

#define MK_TRACK(title, artist, lcol, acol, bpm, arr) \
    { title, artist, lcol, acol, bpm, arr, (int)(sizeof(arr) / sizeof((arr)[0])) }

static const track_t TRACKS[] = {
    MK_TRACK("KOROBEINIKI", "8-BIT CLASSIC", 0xFF2E93, 0x00F0FF, 148, SONG_TETRIS),
    MK_TRACK("ODE TO JOY",  "BEETHOVEN",     0xF59E0B, 0xFFD166, 132, SONG_ODE),
    MK_TRACK("FUR ELISE",   "BEETHOVEN",     0x7C3AED, 0xC084FC, 120, SONG_ELISE),
    MK_TRACK("STARLIGHT",   "MUSIC BOX",     0x0284C7, 0x00FFAA, 126, SONG_STAR),
    MK_TRACK("GREENSLEEVES","OLD LUTE",      0x059669, 0xFCD34D, 118, SONG_GREEN),
    MK_TRACK("NEON RUN",    "SYNTHWAVE",     0xEC4899, 0x38BDF8, 152, SONG_NEON),
};
#define NUM_TRACKS ((int)(sizeof(TRACKS) / sizeof(TRACKS[0])))

static const float TEMPO_MULTS[] = {0.8f, 1.0f, 1.25f};
static const char *TEMPO_LABELS[] = {"0.8X", "1.0X", "1.25X"};
static const int VOL_LEVELS[] = {40, 70, 95};

/* Screen geometry & widgets */
static int32_t W, H, cx, cy, platter_r;
static int32_t prog_arc, groove_arcs[GROOVE_ARCS], sheen_a, sheen_b;
static int32_t vinyl_disc, label_disc, label_ring, label_dot, spindle;
static int32_t arm_pivot, arm_line, arm_head;
static int32_t title_lbl, info_lbl, status_lbl, note_lbl;
static int32_t eq_objs[EQ_BARS];

/* Playback state */
static int32_t speaker_dev = -1;
static int track_idx = 0;
static int note_idx = 0;
static int playing = 1;
static int tempo_idx = 1;
static int vol_idx = 1;
static int total_ticks = 1;
static int elapsed_ticks = 0;
static int32_t next_note_ms = 0;
static int32_t last_frame_ms = 0;
static int last_midi = 0;
static float note_env = 0.0f;

/* Platter & tonearm physics */
static float spin_angle = 0.0f;     /* degrees */
static float spin_speed = 0.0f;     /* deg / sec */
static float arm_angle = -28.0f;    /* deg from vertical pivot */
static float eq_h[EQ_BARS];

/* Touch / scrub tracking */
static int touching = 0;
static int scrubbing = 0;
static int swiped = 0;
static int32_t down_x = 0, down_y = 0, down_ms = 0;
static float last_touch_ang = 0.0f;
static float scrub_accum = 0.0f;
static int32_t last_scratch_ms = 0;
static int32_t toast_until_ms = 0;

/* Fast integer formatting (no stdio in Wasm) */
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

static float midi_to_hz(int midi)
{
    if (midi <= 0) return 0.0f;
    return 440.0f * powf(2.0f, ((float)midi - 69.0f) / 12.0f);
}

static void play_tone(float hz, float ms, float vol_pct)
{
    if (speaker_dev <= 0) return;
    if (ms < 5.0f) ms = 5.0f;
    if (ms > 1800.0f) ms = 1800.0f;
    if (vol_pct > 0.0f) {
        if (hz < 100.0f) hz = 100.0f;
        if (hz > 7600.0f) hz = 7600.0f;
    }
    float p[3] = {hz, ms, vol_pct};
    dev_call(speaker_dev, DEV_SPEAKER_TONE, p, (int32_t)sizeof(p), "");
}

static int compute_total_ticks(int idx)
{
    const track_t *t = &TRACKS[idx];
    int sum = 0;
    for (int i = 0; i < t->count; i++) sum += t->notes[i].len;
    return sum > 0 ? sum : 1;
}

static int compute_elapsed_ticks(int idx, int n_idx)
{
    const track_t *t = &TRACKS[idx];
    int sum = 0;
    if (n_idx > t->count) n_idx = t->count;
    for (int i = 0; i < n_idx; i++) sum += t->notes[i].len;
    return sum;
}

static void update_info_label(void)
{
    const track_t *t = &TRACKS[track_idx];
    char buf[48];
    int p = 0;
    buf[0] = '\0';
    append_int(buf, &p, sizeof(buf), track_idx + 1);
    append_str(buf, &p, sizeof(buf), "/");
    append_int(buf, &p, sizeof(buf), NUM_TRACKS);
    append_str(buf, &p, sizeof(buf), " | ");
    append_str(buf, &p, sizeof(buf), t->artist);
    ui_set_text(info_lbl, P_TEXT, buf);
}

static void show_toast(const char *msg, int32_t now_ms, int32_t dur_ms)
{
    ui_set_text(status_lbl, P_TEXT, msg);
    toast_until_ms = now_ms + dur_ms;
}

static void apply_track_theme(int idx)
{
    const track_t *t = &TRACKS[idx];
    ui_set_text(title_lbl, P_TEXT, t->title);
    ui_style(title_lbl, PART_MAIN, P_TEXT_COLOR, t->accent_col);
    ui_style(label_disc, PART_MAIN, P_BG_COLOR, t->label_col);
    ui_style(label_ring, PART_MAIN, P_BORDER_COLOR, t->accent_col);
    ui_style(prog_arc, PART_INDICATOR, P_ARC_COLOR, t->accent_col);
    ui_style(arm_head, PART_MAIN, P_BG_COLOR, t->accent_col);
    for (int i = 0; i < EQ_BARS; i++) {
        ui_style(eq_objs[i], PART_MAIN, P_BG_COLOR, (i % 2 == 0) ? t->accent_col : t->label_col);
    }
    update_info_label();
}

static void select_track(int idx, int32_t now_ms)
{
    if (idx < 0) idx = NUM_TRACKS - 1;
    if (idx >= NUM_TRACKS) idx = 0;
    track_idx = idx;
    note_idx = 0;
    total_ticks = compute_total_ticks(track_idx);
    elapsed_ticks = 0;
    next_note_ms = now_ms + 120;
    last_midi = 0;
    note_env = 0.0f;
    apply_track_theme(track_idx);
    ui_set(prog_arc, P_VALUE, 0);
}

static void set_obj_pos(int32_t obj, int32_t x, int32_t y)
{
    ui_set(obj, P_X, x);
    ui_set(obj, P_Y, y);
}

static int32_t make_circle(int32_t parent, int32_t d, int32_t color, int32_t opa, int32_t bw, int32_t bcol)
{
    int32_t o = ui_create(W_OBJ, parent);
    ui_set(o, P_WIDTH, d);
    ui_set(o, P_HEIGHT, d);
    ui_set(o, P_RADIUS, RADIUS_CIRCLE);
    ui_style(o, PART_MAIN, P_BG_COLOR, color);
    ui_style(o, PART_MAIN, P_BG_OPA, opa);
    ui_style(o, PART_MAIN, P_BORDER_WIDTH, bw);
    ui_style(o, PART_MAIN, P_BORDER_COLOR, bcol);
    ui_style(o, PART_MAIN, P_BORDER_OPA, bw ? OPA_COVER : OPA_TRANSP);
    ui_style(o, PART_MAIN, P_PAD_ALL, 0);
    ui_set(o, P_SCROLLABLE, 0);
    ui_set(o, P_CLICKABLE, 0);
    return o;
}

static int32_t make_arc(int32_t parent, int32_t d, int32_t width, int32_t color, int32_t opa)
{
    int32_t a = ui_create(W_ARC, parent);
    ui_set(a, P_WIDTH, d);
    ui_set(a, P_HEIGHT, d);
    ui_set(a, P_X, cx - d / 2);
    ui_set(a, P_Y, cy - d / 2);
    ui_set(a, P_MIN_VALUE, 0);
    ui_set(a, P_MAX_VALUE, 1000);
    ui_set(a, P_VALUE, 1000);
    ui_style(a, PART_MAIN, P_ARC_WIDTH, 0);
    ui_style(a, PART_MAIN, P_ARC_OPA, OPA_TRANSP);
    ui_style(a, PART_INDICATOR, P_ARC_WIDTH, width);
    ui_style(a, PART_INDICATOR, P_ARC_COLOR, color);
    ui_style(a, PART_INDICATOR, P_ARC_OPA, opa);
    ui_style(a, PART_INDICATOR, P_ARC_ROUNDED, 1);
    ui_style(a, PART_KNOB, P_BG_OPA, OPA_TRANSP);
    ui_set(a, P_CLICKABLE, 0);
    return a;
}

static void update_platter_visuals(float progress, int32_t now_ms)
{
    /* Rotate specular light reflection wedges with subtle wobble */
    int a1 = ((int)spin_angle) % 360;
    if (a1 < 0) a1 += 360;
    int s1 = (a1 + 35) % 360;
    int s2 = (a1 + 215) % 360;
    ui_set(sheen_a, P_START_ANGLE, s1);
    ui_set(sheen_a, P_END_ANGLE, s1 + 42);
    ui_set(sheen_b, P_START_ANGLE, s2);
    ui_set(sheen_b, P_END_ANGLE, s2 + 42);

    /* Subtle rotating groove arcs */
    for (int i = 0; i < GROOVE_ARCS; i++) {
        int ga = (a1 * (i % 2 == 0 ? 1 : 1) + i * 77 + 12) % 360;
        ui_set(groove_arcs[i], P_START_ANGLE, ga);
        ui_set(groove_arcs[i], P_END_ANGLE, ga + 58 + (i * 11));
    }

    /* Orbiting marker dot on the center label so rotation reads unmistakably */
    float rad = spin_angle * PI_F / 180.0f;
    float dot_r = 34.0f;
    int32_t dx = cx + (int32_t)(cosf(rad) * dot_r) - 6;
    int32_t dy = cy + (int32_t)(sinf(rad) * dot_r) - 6;
    set_obj_pos(label_dot, dx, dy);

    /* Articulated tonearm: pivot at upper-right bezel */
    float px = (float)cx + 128.0f;
    float py = (float)cy - 116.0f;
    float target_arm = (playing && !scrubbing) ? (19.0f + progress * 17.5f) : -6.0f;
    arm_angle += (target_arm - arm_angle) * 0.14f;

    float arm_rad = (arm_angle + 90.0f) * PI_F / 180.0f;
    float len1 = 108.0f;
    float bend_x = px + cosf(arm_rad) * len1;
    float bend_y = py + sinf(arm_rad) * len1;
    float head_rad = arm_rad + 0.34f;
    float len2 = 42.0f;
    float hx = bend_x + cosf(head_rad) * len2;
    float hy = bend_y + sinf(head_rad) * len2;

    int32_t pts[6] = {
        (int32_t)px, (int32_t)py,
        (int32_t)bend_x, (int32_t)bend_y,
        (int32_t)hx, (int32_t)hy
    };
    ui_line_points(arm_line, pts, (int32_t)sizeof(pts));
    set_obj_pos(arm_head, (int32_t)hx - 8, (int32_t)hy - 8);

    /* Outer progress arc */
    int pv = (int)(progress * 1000.0f);
    if (pv < 0) pv = 0;
    if (pv > 1000) pv = 1000;
    ui_set(prog_arc, P_VALUE, pv);

    /* Equalizer bars along bottom */
    int active_bin = (last_midi > 0) ? ((last_midi - 48) * EQ_BARS) / 36 : -1;
    if (active_bin < 0 && last_midi > 0) active_bin = 0;
    if (active_bin >= EQ_BARS) active_bin = EQ_BARS - 1;

    float phase = (float)now_ms * 0.011f;
    for (int i = 0; i < EQ_BARS; i++) {
        float target = 4.0f;
        if (playing && note_env > 0.05f && last_midi > 0) {
            int dist = i - active_bin;
            if (dist < 0) dist = -dist;
            float bell = (dist == 0) ? 1.0f : (dist == 1 ? 0.72f : (dist == 2 ? 0.42f : 0.18f));
            float shimmer = 0.78f + 0.22f * sinf(phase + (float)i * 1.1f);
            target = 5.0f + 26.0f * note_env * bell * shimmer;
        } else if (!playing) {
            target = 4.0f;
        }
        eq_h[i] += (target - eq_h[i]) * 0.32f;
        int32_t h = (int32_t)(eq_h[i] + 0.5f);
        if (h < 4) h = 4;
        if (h > 32) h = 32;
        int32_t bx = cx - 54 + i * 14;
        int32_t by = cy + 168 - h;
        ui_set(eq_objs[i], P_HEIGHT, h);
        ui_set(eq_objs[i], P_X, bx);
        ui_set(eq_objs[i], P_Y, by);
    }

    /* Update subtle live note readout or status toast */
    if (now_ms >= toast_until_ms) {
        if (!playing) {
            ui_set_text(status_lbl, P_TEXT, "PAUSED | TAP PLAY");
        } else if (scrubbing) {
            ui_set_text(status_lbl, P_TEXT, "SCRUBBING");
        } else {
            char sb[24];
            int sp = 0;
            sb[0] = '\0';
            append_str(sb, &sp, sizeof(sb), TEMPO_LABELS[tempo_idx]);
            append_str(sb, &sp, sizeof(sb), " | VOL ");
            append_int(sb, &sp, sizeof(sb), VOL_LEVELS[vol_idx]);
            append_str(sb, &sp, sizeof(sb), "%");
            ui_set_text(status_lbl, P_TEXT, sb);
        }
    }
}

static void note_name(int midi, char *out)
{
    static const char *NAMES[12] = {"C","C#","D","D#","E","F","F#","G","G#","A","A#","B"};
    if (midi <= 0) {
        out[0] = '-';
        out[1] = '\0';
        return;
    }
    const char *n = NAMES[midi % 12];
    int oct = (midi / 12) - 1;
    int p = 0;
    out[p++] = n[0];
    if (n[1]) out[p++] = n[1];
    out[p++] = (char)('0' + (oct >= 0 && oct <= 9 ? oct : 4));
    out[p] = '\0';
}

static void step_sequencer(int32_t now_ms)
{
    if (!playing || scrubbing) return;
    if (now_ms < next_note_ms) return;

    const track_t *t = &TRACKS[track_idx];
    if (note_idx >= t->count) {
        note_idx = 0;
        elapsed_ticks = 0;
    }
    note_t nt = t->notes[note_idx++];
    float bpm = (float)t->bpm * TEMPO_MULTS[tempo_idx];
    float tick_ms = (60000.0f / bpm) * 0.25f;   /* 16th-note duration */
    float dur_ms = (float)nt.len * tick_ms;
    elapsed_ticks = compute_elapsed_ticks(track_idx, note_idx);

    if (nt.midi > 0) {
        float hz = midi_to_hz(nt.midi);
        float gate_ms = dur_ms * 0.86f;
        float gap_ms = dur_ms - gate_ms;
        if (gate_ms < 25.0f) gate_ms = dur_ms;
        play_tone(hz, gate_ms, (float)VOL_LEVELS[vol_idx]);
        if (gap_ms >= 8.0f) {
            play_tone(200.0f, gap_ms, 0.0f);
        }
        last_midi = nt.midi;
        note_env = 1.0f;
        char nb[8];
        note_name(nt.midi, nb);
        ui_set_text(note_lbl, P_TEXT, nb);
    } else {
        play_tone(200.0f, dur_ms, 0.0f);
        last_midi = 0;
        note_env = 0.0f;
        ui_set_text(note_lbl, P_TEXT, "...");
    }

    next_note_ms = now_ms + (int32_t)dur_ms;
}

GADGET_EXPORT(on_start) void on_start(void)
{
    sys_keep_awake(1);
    W = sys_info(INFO_SCREEN_WIDTH);
    H = sys_info(INFO_SCREEN_HEIGHT);
    cx = W / 2;
    cy = H / 2;
    platter_r = (W < H ? W : H) / 2 - 42;

    int32_t root = UI_ROOT;
    ui_style(root, PART_MAIN, P_BG_COLOR, 0x05060A);
    ui_style(root, PART_MAIN, P_BG_OPA, OPA_COVER);

    /* Subtle metallic deck rim */
    int32_t deck = make_circle(root, platter_r * 2 + 22, 0x0D111A, OPA_COVER, 2, 0x1E2636);
    set_obj_pos(deck, cx - (platter_r + 11), cy - (platter_r + 11));

    /* Outer glowing track progress ring */
    prog_arc = make_arc(root, W - 26, 8, 0x00F0FF, OPA_COVER);
    ui_set(prog_arc, P_BG_START_ANGLE, 130);
    ui_set(prog_arc, P_BG_END_ANGLE, 410);
    ui_set(prog_arc, P_START_ANGLE, 130);
    ui_set(prog_arc, P_END_ANGLE, 410);
    ui_style(prog_arc, PART_MAIN, P_ARC_WIDTH, 6);
    ui_style(prog_arc, PART_MAIN, P_ARC_COLOR, 0x171D2B);
    ui_style(prog_arc, PART_MAIN, P_ARC_OPA, OPA_COVER);
    ui_set(prog_arc, P_VALUE, 0);

    /* Glossy vinyl disc */
    vinyl_disc = make_circle(root, platter_r * 2, 0x10131A, OPA_COVER, 3, 0x262C3A);
    set_obj_pos(vinyl_disc, cx - platter_r, cy - platter_r);

    /* Concentric rotating groove rings */
    static const int32_t GROOVE_OFF[GROOVE_ARCS] = {24, 52, 82, 114};
    for (int i = 0; i < GROOVE_ARCS; i++) {
        groove_arcs[i] = make_arc(root, platter_r * 2 - GROOVE_OFF[i], 2, 0x333C4F, 150);
    }

    /* Opposite rotating specular sheen wedges */
    sheen_a = make_arc(root, platter_r * 2 - 44, 24, 0x6B7A99, 55);
    sheen_b = make_arc(root, platter_r * 2 - 44, 24, 0x6B7A99, 45);

    /* Spinning vinyl center label + border ring + marker dot + spindle */
    int32_t ld = 104;
    label_disc = make_circle(root, ld, 0xFF2E93, OPA_COVER, 0, 0);
    set_obj_pos(label_disc, cx - ld / 2, cy - ld / 2);

    label_ring = make_circle(root, ld - 16, 0x000000, OPA_TRANSP, 2, 0x00F0FF);
    set_obj_pos(label_ring, cx - (ld - 16) / 2, cy - (ld - 16) / 2);

    label_dot = make_circle(root, 12, 0xFFFFFF, OPA_COVER, 0, 0);
    spindle = make_circle(root, 16, 0x080A10, OPA_COVER, 2, 0x94A3B8);
    set_obj_pos(spindle, cx - 8, cy - 8);

    /* Center note badge inside label ring */
    note_lbl = ui_create(W_LABEL, root);
    ui_set(note_lbl, P_WIDTH, 72);
    ui_set(note_lbl, P_X, cx - 36);
    ui_set(note_lbl, P_Y, cy + 16);
    ui_set(note_lbl, P_TEXT_FONT, FONT_14);
    ui_style(note_lbl, PART_MAIN, P_TEXT_COLOR, 0xFFFFFF);
    ui_style(note_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);
    ui_set_text(note_lbl, P_TEXT, "--");

    /* Articulated tonearm */
    arm_line = ui_create(W_LINE, root);
    ui_style(arm_line, PART_MAIN, P_LINE_WIDTH, 7);
    ui_style(arm_line, PART_MAIN, P_LINE_COLOR, 0xCBD5E1);
    ui_style(arm_line, PART_MAIN, P_LINE_ROUNDED, 1);
    ui_set(arm_line, P_CLICKABLE, 0);

    arm_pivot = make_circle(root, 34, 0x1E293B, OPA_COVER, 3, 0x94A3B8);
    set_obj_pos(arm_pivot, cx + 128 - 17, cy - 116 - 17);

    arm_head = make_circle(root, 16, 0x00F0FF, OPA_COVER, 2, 0xFFFFFF);

    /* Top track info & title */
    title_lbl = ui_create(W_LABEL, root);
    ui_set(title_lbl, P_WIDTH, 260);
    ui_set(title_lbl, P_X, cx - 130);
    ui_set(title_lbl, P_Y, cy - 174);
    ui_set(title_lbl, P_TEXT_FONT, FONT_20);
    ui_style(title_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);

    info_lbl = ui_create(W_LABEL, root);
    ui_set(info_lbl, P_WIDTH, 240);
    ui_set(info_lbl, P_X, cx - 120);
    ui_set(info_lbl, P_Y, cy - 146);
    ui_set(info_lbl, P_TEXT_FONT, FONT_14);
    ui_style(info_lbl, PART_MAIN, P_TEXT_COLOR, 0x94A3B8);
    ui_style(info_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);

    /* Bottom equalizer bars */
    for (int i = 0; i < EQ_BARS; i++) {
        eq_objs[i] = ui_create(W_OBJ, root);
        ui_set(eq_objs[i], P_WIDTH, 10);
        ui_set(eq_objs[i], P_HEIGHT, 6);
        ui_set(eq_objs[i], P_RADIUS, 4);
        ui_style(eq_objs[i], PART_MAIN, P_BG_COLOR, 0x00F0FF);
        ui_style(eq_objs[i], PART_MAIN, P_BG_OPA, OPA_COVER);
        ui_style(eq_objs[i], PART_MAIN, P_BORDER_WIDTH, 0);
        ui_set(eq_objs[i], P_CLICKABLE, 0);
        eq_h[i] = 6.0f;
    }

    /* Status / toast label */
    status_lbl = ui_create(W_LABEL, root);
    ui_set(status_lbl, P_WIDTH, 240);
    ui_set(status_lbl, P_X, cx - 120);
    ui_set(status_lbl, P_Y, cy + 178);
    ui_set(status_lbl, P_TEXT_FONT, FONT_14);
    ui_style(status_lbl, PART_MAIN, P_TEXT_COLOR, 0xCBD5E1);
    ui_style(status_lbl, PART_MAIN, P_TEXT_ALIGN, TEXT_ALIGN_CENTER);

    speaker_dev = dev_find(DEV_SPEAKER);

    int32_t now = sys_millis();
    last_frame_ms = now;
    select_track(0, now);
    update_platter_visuals(0.0f, now);
    sys_frame_rate(30);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    int32_t now = sys_millis();

    if (type == EV_TOUCH_DOWN) {
        touching = 1;
        scrubbing = 0;
        swiped = 0;
        down_x = a;
        down_y = b;
        down_ms = now;
        last_touch_ang = atan2f((float)(b - cy), (float)(a - cx));
        scrub_accum = 0.0f;
    } else if (type == EV_TOUCH_MOVE && touching) {
        int32_t dx = a - cx;
        int32_t dy = b - cy;
        float dist = sqrtf((float)(dx * dx + dy * dy));
        float move_dist = sqrtf((float)((a - down_x) * (a - down_x) + (b - down_y) * (b - down_y)));

        /* Circular drag on the platter or rim scrubs the track! */
        if (dist > 65.0f && (scrubbing || move_dist > 22.0f)) {
            float ang = atan2f((float)dy, (float)dx);
            float delta = ang - last_touch_ang;
            if (delta > PI_F) delta -= TWO_PI;
            if (delta < -PI_F) delta += TWO_PI;
            last_touch_ang = ang;

            if (scrubbing || fabsf(delta) > 0.03f) {
                scrubbing = 1;
                spin_angle += delta * 180.0f / PI_F;
                scrub_accum += delta;
                if (fabsf(scrub_accum) >= 0.24f) {
                    int step = (scrub_accum > 0.0f) ? 1 : -1;
                    scrub_accum = 0.0f;
                    note_idx += step;
                    const track_t *t = &TRACKS[track_idx];
                    if (note_idx < 0) note_idx = t->count - 1;
                    if (note_idx >= t->count) note_idx = 0;
                    elapsed_ticks = compute_elapsed_ticks(track_idx, note_idx);
                    if (now - last_scratch_ms >= 55) {
                        int m = t->notes[note_idx].midi;
                        if (m > 0) {
                            play_tone(midi_to_hz(m) * (step > 0 ? 1.08f : 0.92f), 28.0f,
                                      (float)VOL_LEVELS[vol_idx] * 0.7f);
                        }
                        last_scratch_ms = now;
                    }
                }
            }
        }
    } else if (type == EV_GESTURE) {
        swiped = 1;
        if (!scrubbing) {
            if (a == GESTURE_LEFT) {
                select_track(track_idx + 1, now);
                show_toast("NEXT TRACK", now, 900);
            } else if (a == GESTURE_RIGHT) {
                select_track(track_idx - 1, now);
                show_toast("PREV TRACK", now, 900);
            }
        }
    } else if (type == EV_TOUCH_UP) {
        int was_scrubbing = scrubbing;
        touching = 0;
        scrubbing = 0;
        if (was_scrubbing) {
            next_note_ms = now + 80;
            return;
        }
        int32_t mv = (a - down_x) * (a - down_x) + (b - down_y) * (b - down_y);
        if (!swiped && mv < 28 * 28 && (now - down_ms) < 550) {
            playing = !playing;
            if (playing) {
                next_note_ms = now + 60;
                play_tone(523.25f, 22.0f, (float)VOL_LEVELS[vol_idx] * 0.5f);
                show_toast("PLAYING", now, 700);
            } else {
                play_tone(329.63f, 22.0f, (float)VOL_LEVELS[vol_idx] * 0.45f);
                show_toast("PAUSED", now, 700);
            }
        }
    } else if (type == EV_BUTTON) {
        if (a == BUTTON_PRIMARY && b == BTN_UP) {
            select_track(track_idx + 1, now);
            show_toast("NEXT TRACK", now, 900);
        } else if (a == BUTTON_SECONDARY && b == BTN_UP) {
            tempo_idx = (tempo_idx + 1) % 3;
            char tb[20];
            int tp = 0;
            tb[0] = '\0';
            append_str(tb, &tp, sizeof(tb), "TEMPO ");
            append_str(tb, &tp, sizeof(tb), TEMPO_LABELS[tempo_idx]);
            show_toast(tb, now, 1100);
        } else if (a == BUTTON_SECONDARY && b == BTN_LONG) {
            vol_idx = (vol_idx + 1) % 3;
            char vb[20];
            int vp = 0;
            vb[0] = '\0';
            append_str(vb, &vp, sizeof(vb), "VOL ");
            append_int(vb, &vp, sizeof(vb), VOL_LEVELS[vol_idx]);
            append_str(vb, &vp, sizeof(vb), "%");
            show_toast(vb, now, 1100);
            play_tone(659.25f, 30.0f, (float)VOL_LEVELS[vol_idx] * 0.6f);
        }
    }
}

GADGET_EXPORT(on_frame) void on_frame(int32_t now_ms)
{
    float dt = (float)(now_ms - last_frame_ms) * 0.001f;
    if (dt < 0.001f) dt = 0.001f;
    if (dt > 0.12f) dt = 0.12f;
    last_frame_ms = now_ms;

    step_sequencer(now_ms);

    /* Smooth turntable inertia (33.3 RPM = 200 deg/s, scaled by tempo) */
    float target_speed = (playing && !scrubbing) ? (135.0f * TEMPO_MULTS[tempo_idx]) : 0.0f;
    spin_speed += (target_speed - spin_speed) * (playing ? 0.08f : 0.06f);
    if (!scrubbing) {
        spin_angle += spin_speed * dt;
        if (spin_angle >= 3600.0f) spin_angle -= 3600.0f;
    }

    note_env *= powf(0.18f, dt);
    if (note_env < 0.01f) note_env = 0.0f;

    float prog = (float)elapsed_ticks / (float)(total_ticks > 0 ? total_ticks : 1);
    update_platter_visuals(prog, now_ms);
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    sys_keep_awake(0);
}
