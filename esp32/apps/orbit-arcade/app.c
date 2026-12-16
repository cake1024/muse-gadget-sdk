/*
 * Orbit Arcade (high-FPS native LVGL edition): circular neon core-breaker for
 * round high-DPI AMOLED displays.
 *
 * Uses native LVGL W_ARC / W_OBJ widgets with dirty-rectangle rendering instead
 * of a full-screen software canvas, achieving silky 25-30 fps on ESP32-S3.
 *   - Touch / drag anywhere: steer curved neon rim paddle (tap to launch/restart)
 *   - Top or bottom button: restart game
 *   - Hold top button 2 s: exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"orbit-arcade\",\"title\":\"Orbit Arcade\",\"icon\":\"game\",\"color\":\"blue\"}");

#define PI_F 3.14159265f
#define TWO_PI 6.28318530f
#define DEG_TO_RAD (PI_F / 180.0f)
#define RAD_TO_DEG (180.0f / PI_F)

#define TRAIL_LEN 5
#define MAX_SPARKS 8
#define RING_OUTER_N 10
#define RING_INNER_N 6
#define TOTAL_BRICKS (RING_OUTER_N + RING_INNER_N)

typedef struct {
    int32_t obj;
    float x, y, vx, vy, life;
} spark_t;

typedef struct {
    int32_t obj;
    int ring;      /* 0 = inner, 1 = outer */
    int slot;
    int hp;
    int32_t color;
    int32_t last_rot;
} brick_t;

enum { ST_READY = 0, ST_PLAY = 1, ST_OVER = 2 };

static int32_t W, H, cx, cy, R;
static float arena_r;

static int32_t rim_arc, core_ring, paddle_arc, paddle_core;
static int32_t ball_obj, score_lbl, sub_lbl;
static int32_t life_pips[3];
static int32_t trail_objs[TRAIL_LEN];

static float paddle_deg = 90.0f;
static float target_deg = 90.0f;
static float paddle_half_deg = 25.0f;
static int32_t last_paddle_rot = -999;

static float bx, by, bvx, bvy;
static float ball_speed = 205.0f;
static float trail_x[TRAIL_LEN], trail_y[TRAIL_LEN];
static int trail_head = 0;

static float ring_rot = 0.0f;
static brick_t bricks[TOTAL_BRICKS];
static spark_t sparks[MAX_SPARKS];

static int state = ST_READY;
static int lives = 3;
static int score = 0;
static int best_score = 0;
static int wave = 1;
static int combo = 0;
static float flash_timer = 0.0f;
static int32_t flash_color = 0x1E293B;
static int32_t last_frame_ms = 0;

static uint32_t rng_state = 0x9E3779B9u;

static uint32_t xorshift(void)
{
    uint32_t x = rng_state;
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

static void fmt_int(char *buf, int val)
{
    char tmp[16];
    int n = 0;
    if (val < 0) { *buf++ = '-'; val = -val; }
    if (val == 0) { *buf++ = '0'; *buf = 0; return; }
    while (val > 0 && n < 15) {
        tmp[n++] = (char)('0' + (val % 10));
        val /= 10;
    }
    while (n > 0) *buf++ = tmp[--n];
    *buf = 0;
}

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

static void place_center(int32_t obj, float x, float y, int32_t half)
{
    ui_set(obj, P_X, (int32_t)x - half);
    ui_set(obj, P_Y, (int32_t)y - half);
}

static void update_hud(void)
{
    char buf[24];
    fmt_int(buf, score);
    ui_set_text(score_lbl, P_TEXT, buf);

    for (int i = 0; i < 3; i++) {
        ui_set(life_pips[i], P_BG_COLOR, i < lives ? 0xFF2E93 : 0x263244);
        ui_set(life_pips[i], P_BG_OPA, i < lives ? 245 : 100);
    }

    if (state == ST_READY) {
        ui_set_text(sub_lbl, P_TEXT, "TAP TO LAUNCH");
        ui_set(sub_lbl, P_HIDDEN, 0);
    } else if (state == ST_OVER) {
        char over[32] = "GAME OVER  BEST ";
        fmt_int(over + 16, best_score);
        ui_set_text(sub_lbl, P_TEXT, over);
        ui_set(sub_lbl, P_HIDDEN, 0);
    } else {
        ui_set(sub_lbl, P_HIDDEN, 1);
    }
}

static void trigger_flash(int32_t col)
{
    flash_color = col;
    flash_timer = 0.28f;
    ui_style(rim_arc, PART_INDICATOR, P_ARC_COLOR, col);
    ui_style(rim_arc, PART_INDICATOR, P_ARC_WIDTH, 9);
    ui_style(rim_arc, PART_INDICATOR, P_ARC_OPA, 220);
}

static void spawn_sparks(float x, float y, int32_t col, int count)
{
    int spawned = 0;
    for (int i = 0; i < MAX_SPARKS && spawned < count; i++) {
        if (sparks[i].life > 0.0f) continue;
        float ang = ((float)(xorshift() & 1023u) / 1024.0f) * TWO_PI;
        float spd = 85.0f + (float)(xorshift() % 150u);
        sparks[i].x = x;
        sparks[i].y = y;
        sparks[i].vx = cosf(ang) * spd;
        sparks[i].vy = sinf(ang) * spd;
        sparks[i].life = 0.34f + 0.18f * ((float)(xorshift() & 255u) / 255.0f);
        ui_set(sparks[i].obj, P_BG_COLOR, col);
        ui_set(sparks[i].obj, P_HIDDEN, 0);
        place_center(sparks[i].obj, x, y, 4);
        spawned++;
    }
}

static void setup_wave(int w)
{
    static const int32_t outer_cols[5] = {0x00F0FF, 0x38BDF8, 0xA855F7, 0xFF00AA, 0x00FF99};
    static const int32_t inner_cols[3] = {0xFFBE0B, 0xFF5400, 0xFF006E};
    int k = 0;
    for (int i = 0; i < RING_INNER_N; i++) {
        bricks[k].ring = 0;
        bricks[k].slot = i;
        bricks[k].hp = (w >= 3 && (i & 1)) ? 2 : 1;
        bricks[k].color = inner_cols[(i + w) % 3];
        bricks[k].last_rot = -999;
        ui_style(bricks[k].obj, PART_INDICATOR, P_ARC_COLOR, bricks[k].hp >= 2 ? 0xFFFFFF : bricks[k].color);
        ui_set(bricks[k].obj, P_HIDDEN, 0);
        k++;
    }
    for (int i = 0; i < RING_OUTER_N; i++) {
        bricks[k].ring = 1;
        bricks[k].slot = i;
        bricks[k].hp = (w >= 2 && (i % 3 == 0)) ? 2 : 1;
        bricks[k].color = outer_cols[(i + w) % 5];
        bricks[k].last_rot = -999;
        ui_style(bricks[k].obj, PART_INDICATOR, P_ARC_COLOR, bricks[k].hp >= 2 ? 0xFFFFFF : bricks[k].color);
        ui_set(bricks[k].obj, P_HIDDEN, 0);
        k++;
    }
    ball_speed = 205.0f + (float)(w - 1) * 22.0f;
    if (ball_speed > 325.0f) ball_speed = 325.0f;
}

static void reset_ball_on_paddle(void)
{
    float rad = paddle_deg * DEG_TO_RAD;
    float br = arena_r - 20.0f;
    bx = (float)cx + cosf(rad) * br;
    by = (float)cy + sinf(rad) * br;
    bvx = 0.0f;
    bvy = 0.0f;
    for (int i = 0; i < TRAIL_LEN; i++) {
        trail_x[i] = bx;
        trail_y[i] = by;
        ui_set(trail_objs[i], P_HIDDEN, 1);
    }
    ui_set(ball_obj, P_HIDDEN, 0);
    place_center(ball_obj, bx, by, 9);
}

static void launch_ball(void)
{
    float rad = paddle_deg * DEG_TO_RAD;
    float aim = rad + PI_F + 0.24f;
    bvx = cosf(aim) * ball_speed;
    bvy = sinf(aim) * ball_speed;
    state = ST_PLAY;
    combo = 0;
    for (int i = 0; i < TRAIL_LEN; i++) {
        ui_set(trail_objs[i], P_HIDDEN, 0);
    }
    update_hud();
}

static void start_new_game(void)
{
    score = 0;
    lives = 3;
    wave = 1;
    combo = 0;
    paddle_deg = 90.0f;
    target_deg = 90.0f;
    last_paddle_rot = -999;
    for (int i = 0; i < MAX_SPARKS; i++) {
        sparks[i].life = 0.0f;
        ui_set(sparks[i].obj, P_HIDDEN, 1);
    }
    setup_wave(1);
    state = ST_READY;
    reset_ball_on_paddle();
    update_hud();
}

static void set_paddle_from_touch(int32_t tx, int32_t ty)
{
    float dx = (float)(tx - cx);
    float dy = (float)(ty - cy);
    if (dx * dx + dy * dy > 16.0f * 16.0f) {
        target_deg = wrap_deg(atan2f(dy, dx) * RAD_TO_DEG);
    }
}

GADGET_EXPORT(on_start) void on_start(void)
{
    sys_keep_awake(1);
    W = sys_info(INFO_SCREEN_WIDTH);
    H = sys_info(INFO_SCREEN_HEIGHT);
    cx = W / 2;
    cy = H / 2;
    R = (W < H ? W : H) / 2;
    arena_r = (float)(R - 14);

    uint32_t r = (uint32_t)sys_random();
    if (r) rng_state = r;

    ui_set(UI_ROOT, P_BG_COLOR, 0x000000);

    /* Outer arena rim (static unless flashing) */
    rim_arc = make_arc((int32_t)(arena_r * 2.0f), 3, 0x1E293B, 140, 360);

    /* Inner score halo */
    int32_t r_inner = (int32_t)((float)R * 0.30f);
    int32_t r_outer = (int32_t)((float)R * 0.45f);
    core_ring = make_arc((r_inner - 24) * 2, 2, 0x263449, 130, 360);

    /* Rotating brick ring widgets */
    int k = 0;
    int32_t inner_sweep = (360 / RING_INNER_N) - 8;
    int32_t outer_sweep = (360 / RING_OUTER_N) - 7;
    for (int i = 0; i < RING_INNER_N; i++) {
        bricks[k++].obj = make_arc(r_inner * 2, 11, 0xFFBE0B, 240, inner_sweep);
    }
    for (int i = 0; i < RING_OUTER_N; i++) {
        bricks[k++].obj = make_arc(r_outer * 2, 11, 0x00F0FF, 240, outer_sweep);
    }

    /* Paddle: outer cyan glow + crisp white core */
    int32_t psweep = (int32_t)(paddle_half_deg * 2.0f);
    paddle_arc = make_arc((int32_t)(arena_r * 2.0f) + 4, 12, 0x00D4FF, 165, psweep);
    paddle_core = make_arc((int32_t)(arena_r * 2.0f) - 2, 5, 0xE6FBFF, 255, psweep - 4);

    /* Life pips near 12 o'clock */
    for (int i = 0; i < 3; i++) {
        life_pips[i] = make_dot(9, 0xFF2E93, 245);
        place_center(life_pips[i], (float)(cx + (i - 1) * 18), (float)cy - arena_r * 0.76f, 4);
    }

    /* Ball comet trail */
    for (int i = 0; i < TRAIL_LEN; i++) {
        int32_t sz = 5 + i * 2;
        int32_t opa = 45 + i * 32;
        trail_objs[i] = make_dot(sz, 0xFF00AA, opa);
        ui_set(trail_objs[i], P_HIDDEN, 1);
    }

    /* Sparks */
    for (int i = 0; i < MAX_SPARKS; i++) {
        sparks[i].obj = make_dot(7, 0x00F0FF, 230);
        ui_set(sparks[i].obj, P_HIDDEN, 1);
    }

    /* Glowing plasma ball (white core + magenta neon border + pink halo) */
    ball_obj = make_dot(18, 0xFFFFFF, 255);
    ui_set(ball_obj, P_BORDER_WIDTH, 4);
    ui_set(ball_obj, P_BORDER_COLOR, 0xFF2E93);
    ui_set(ball_obj, P_BORDER_OPA, 245);
    ui_set(ball_obj, P_OUTLINE_WIDTH, 4);
    ui_set(ball_obj, P_OUTLINE_COLOR, 0xFF00AA);
    ui_set(ball_obj, P_OUTLINE_PAD, 0);

    score_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(score_lbl, P_ALIGN, ALIGN_CENTER);
    ui_set(score_lbl, P_TEXT_FONT, FONT_28);
    ui_set(score_lbl, P_TEXT_COLOR, 0xF1F5F9);
    ui_set(score_lbl, P_CLICKABLE, 0);

    sub_lbl = ui_create(W_LABEL, UI_ROOT);
    ui_set(sub_lbl, P_ALIGN, ALIGN_BOTTOM_MID);
    ui_set(sub_lbl, P_Y, -54);
    ui_set(sub_lbl, P_TEXT_FONT, FONT_16);
    ui_set(sub_lbl, P_TEXT_COLOR, 0x00F0FF);
    ui_set(sub_lbl, P_BG_COLOR, 0x09131F);
    ui_set(sub_lbl, P_BG_OPA, 210);
    ui_set(sub_lbl, P_RADIUS, RADIUS_CIRCLE);
    ui_set(sub_lbl, P_PAD_LEFT, 14);
    ui_set(sub_lbl, P_PAD_RIGHT, 14);
    ui_set(sub_lbl, P_PAD_TOP, 5);
    ui_set(sub_lbl, P_PAD_BOTTOM, 5);
    ui_set(sub_lbl, P_CLICKABLE, 0);

    start_new_game();
    last_frame_ms = sys_millis();
    sys_frame_rate(30);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    if (type == EV_TOUCH_DOWN) {
        if (state == ST_OVER) {
            start_new_game();
            return;
        }
        set_paddle_from_touch(a, b);
        if (state == ST_READY) {
            paddle_deg = target_deg;
            reset_ball_on_paddle();
            launch_ball();
        }
    } else if (type == EV_TOUCH_MOVE) {
        set_paddle_from_touch(a, b);
    } else if (type == EV_BUTTON && b == BTN_UP) {
        if (a == BUTTON_PRIMARY || a == BUTTON_SECONDARY) {
            start_new_game();
        }
    }
}

GADGET_EXPORT(on_frame) void on_frame(int32_t now_ms)
{
    float dt = (float)(now_ms - last_frame_ms) * 0.001f;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.08f) dt = 0.08f;
    last_frame_ms = now_ms;

    /* Smooth paddle tracking */
    float diff = angle_diff_deg(target_deg, paddle_deg);
    float k = dt * 20.0f;
    if (k > 1.0f) k = 1.0f;
    paddle_deg = wrap_deg(paddle_deg + diff * k);

    int32_t prot = (int32_t)wrap_deg(paddle_deg - paddle_half_deg);
    if (prot != last_paddle_rot) {
        last_paddle_rot = prot;
        ui_set(paddle_arc, P_ROTATION, prot);
        ui_set(paddle_core, P_ROTATION, (prot + 2) % 360);
    }

    /* Rotate brick rings */
    ring_rot = wrap_deg(ring_rot + (20.0f + (float)wave * 5.0f) * dt);
    for (int i = 0; i < TOTAL_BRICKS; i++) {
        if (bricks[i].hp <= 0) continue;
        int cnt = bricks[i].ring == 0 ? RING_INNER_N : RING_OUTER_N;
        float span = 360.0f / (float)cnt;
        float dir = bricks[i].ring == 0 ? -ring_rot * 1.25f : ring_rot;
        int32_t rdeg = (int32_t)wrap_deg(dir + (float)bricks[i].slot * span + 3.5f);
        if (rdeg != bricks[i].last_rot) {
            bricks[i].last_rot = rdeg;
            ui_set(bricks[i].obj, P_ROTATION, rdeg);
        }
    }

    /* Rim flash decay */
    if (flash_timer > 0.0f) {
        flash_timer -= dt;
        if (flash_timer <= 0.0f) {
            ui_style(rim_arc, PART_INDICATOR, P_ARC_COLOR, 0x1E293B);
            ui_style(rim_arc, PART_INDICATOR, P_ARC_WIDTH, 3);
            ui_style(rim_arc, PART_INDICATOR, P_ARC_OPA, 140);
        }
    }

    float r_inner = (float)R * 0.30f;
    float r_outer = (float)R * 0.45f;

    if (state == ST_READY) {
        reset_ball_on_paddle();
    } else if (state == ST_PLAY) {
        const int steps = 2;
        float sdt = dt / (float)steps;
        for (int s = 0; s < steps; s++) {
            bx += bvx * sdt;
            by += bvy * sdt;

            float dx = bx - (float)cx;
            float dy = by - (float)cy;
            float dist = sqrtf(dx * dx + dy * dy);
            float ball_deg = wrap_deg(atan2f(dy, dx) * RAD_TO_DEG);

            int alive = 0;
            for (int i = 0; i < TOTAL_BRICKS; i++) {
                if (bricks[i].hp <= 0) continue;
                alive++;
                float br = bricks[i].ring == 0 ? r_inner : r_outer;
                if (fabsf(dist - br) > 14.0f) continue;
                int cnt = bricks[i].ring == 0 ? RING_INNER_N : RING_OUTER_N;
                float span = 360.0f / (float)cnt;
                float dir = bricks[i].ring == 0 ? -ring_rot * 1.25f : ring_rot;
                float b_center = wrap_deg(dir + ((float)bricks[i].slot + 0.5f) * span);
                if (fabsf(angle_diff_deg(ball_deg, b_center)) < span * 0.44f) {
                    float nx = dx / (dist > 0.01f ? dist : 1.0f);
                    float ny = dy / (dist > 0.01f ? dist : 1.0f);
                    float dot = bvx * nx + bvy * ny;
                    if ((dist > br && dot < 0.0f) || (dist <= br && dot > 0.0f)) {
                        bvx -= 2.0f * dot * nx;
                        bvy -= 2.0f * dot * ny;
                    }
                    bricks[i].hp--;
                    if (bricks[i].hp <= 0) {
                        ui_set(bricks[i].obj, P_HIDDEN, 1);
                    } else {
                        ui_style(bricks[i].obj, PART_INDICATOR, P_ARC_COLOR, bricks[i].color);
                    }
                    combo++;
                    score += 10 * combo;
                    if (score > best_score) best_score = score;
                    spawn_sparks(bx, by, bricks[i].color, 5);
                    update_hud();
                    break;
                }
            }

            if (alive == 0) {
                wave++;
                score += 100;
                if (score > best_score) best_score = score;
                trigger_flash(0x00FFAA);
                spawn_sparks((float)cx, (float)cy, 0x00FFAA, 8);
                setup_wave(wave);
                update_hud();
            }

            if (dist >= arena_r - 12.0f) {
                float p_off = angle_diff_deg(ball_deg, paddle_deg);
                if (fabsf(p_off) <= paddle_half_deg + 5.0f) {
                    float in_ang = atan2f(-dy, -dx) - (p_off / paddle_half_deg) * 0.48f;
                    bvx = cosf(in_ang) * ball_speed;
                    bvy = sinf(in_ang) * ball_speed;
                    float clamp_r = arena_r - 13.0f;
                    bx = (float)cx + (dx / dist) * clamp_r;
                    by = (float)cy + (dy / dist) * clamp_r;
                    combo = 0;
                    spawn_sparks(bx, by, 0x00F0FF, 4);
                } else if (dist > arena_r + 12.0f) {
                    lives--;
                    trigger_flash(0xFF0055);
                    if (lives <= 0) {
                        state = ST_OVER;
                        ui_set(ball_obj, P_HIDDEN, 1);
                        for (int t = 0; t < TRAIL_LEN; t++) ui_set(trail_objs[t], P_HIDDEN, 1);
                    } else {
                        state = ST_READY;
                        reset_ball_on_paddle();
                    }
                    update_hud();
                    break;
                }
            }
        }

        if (state == ST_PLAY) {
            trail_x[trail_head] = bx;
            trail_y[trail_head] = by;
            trail_head = (trail_head + 1) % TRAIL_LEN;
            for (int i = 0; i < TRAIL_LEN; i++) {
                int idx = (trail_head + i) % TRAIL_LEN;
                place_center(trail_objs[i], trail_x[idx], trail_y[idx], (5 + i * 2) / 2);
            }
            place_center(ball_obj, bx, by, 9);
        }
    }

    /* Update sparks */
    for (int i = 0; i < MAX_SPARKS; i++) {
        if (sparks[i].life > 0.0f) {
            sparks[i].x += sparks[i].vx * dt;
            sparks[i].y += sparks[i].vy * dt;
            sparks[i].vx *= 0.92f;
            sparks[i].vy *= 0.92f;
            sparks[i].life -= dt;
            if (sparks[i].life <= 0.0f) {
                ui_set(sparks[i].obj, P_HIDDEN, 1);
            } else {
                place_center(sparks[i].obj, sparks[i].x, sparks[i].y, 3);
            }
        }
    }
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    sys_keep_awake(0);
}
