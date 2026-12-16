/*
 * Interactive 3D Hologram Toy (high-FPS native LVGL edition) for round AMOLED.
 *
 * Renders 3D & 4D holographic geometry directly with native LVGL W_LINE
 * polylines, W_OBJ vertex nodes, and W_ARC scanner rings (zero 434 KB offscreen
 * canvas), achieving silky 20-30 fps flick-to-spin physics.
 *   - Drag / flick anywhere: spin in 3D with inertia
 *   - Quick tap or Top button: cycle shape
 *       (Icosahedron -> 4D Tesseract -> Torus Knot -> Merkaba)
 *   - Bottom button: cycle neon theme & thick/laser style
 *   - Hold top button 2 s: exit
 */
#include <math.h>
#include <stdint.h>
#include "gadget.h"

GADGET_MANIFEST("{\"api\":\"1.3\",\"name\":\"holo-3d\",\"title\":\"Holo 3D\",\"icon\":\"globe\",\"color\":\"teal\"}");

enum {
    SHAPE_ICO = 0,
    SHAPE_TESSERACT = 1,
    SHAPE_KNOT = 2,
    SHAPE_MERKABA = 3,
    NUM_SHAPES = 4
};

static const char *SHAPE_NAMES[NUM_SHAPES] = {
    "ICOSAHEDRON",
    "4D TESSERACT",
    "TORUS KNOT",
    "MERKABA 3D",
};

typedef struct {
    const char *name;
    int32_t primary;
    int32_t secondary;
    int32_t rim;
} theme_t;

static const theme_t THEMES[] = {
    {"CYAN HOLO",  0x00F0FF, 0xA855F7, 0x0E3A4D},
    {"CYBER PINK", 0xFF2E93, 0x00F5D4, 0x3D0C2E},
    {"MATRIX",     0x00FF88, 0x38BDF8, 0x083B28},
    {"SOLAR GOLD", 0xFFD166, 0xFF5400, 0x452208},
};
#define NUM_THEMES ((int)(sizeof(THEMES) / sizeof(THEMES[0])))

typedef struct { float x, y, z; } v3_t;

#define PHI 1.6180339887f
static const v3_t ICO_VERTS[12] = {
    {-1,  PHI, 0}, { 1,  PHI, 0}, {-1, -PHI, 0}, { 1, -PHI, 0},
    { 0, -1,  PHI}, { 0,  1,  PHI}, { 0, -1, -PHI}, { 0,  1, -PHI},
    { PHI, 0, -1}, { PHI, 0,  1}, {-PHI, 0, -1}, {-PHI, 0,  1},
};
static const uint8_t ICO_EDGES[30][2] = {
    {0,1},{0,5},{0,7},{0,10},{0,11},
    {1,5},{1,7},{1,8},{1,9},
    {2,3},{2,4},{2,6},{2,10},{2,11},
    {3,4},{3,6},{3,8},{3,9},
    {4,5},{4,9},{4,11},
    {5,9},{5,11},
    {6,7},{6,8},{6,10},
    {7,8},{7,10},
    {8,9},{10,11},
};

static const v3_t MERK_VERTS[8] = {
    { 1,  1,  1}, { 1, -1, -1}, {-1,  1, -1}, {-1, -1,  1},
    {-1, -1, -1}, {-1,  1,  1}, { 1, -1,  1}, { 1,  1, -1},
};
static const uint8_t MERK_EDGES[12][2] = {
    {0,1},{0,2},{0,3},{1,2},{1,3},{2,3},
    {4,5},{4,6},{4,7},{5,6},{5,7},{6,7},
};

#define MAX_LINES 32
#define MAX_NODES 16

static int32_t W, H, cx, cy, R;
static int32_t rim_outer, rim_inner, scan_a, scan_b, hud_label;
static int32_t edge_lines[MAX_LINES];
static int32_t node_dots[MAX_NODES];

static int shape_idx = SHAPE_ICO;
static int theme_idx = 0;
static int bold_mode = 1;
static int32_t hud_until_ms = 0;

static float rot_x = 0.45f, rot_y = 0.65f, rot_w = 0.0f;
static float vel_x = 0.35f, vel_y = 0.72f;
static int dragging = 0;
static int32_t drag_x = 0, drag_y = 0;
static int32_t down_x = 0, down_y = 0, down_ms = 0;
static int32_t last_frame_ms = 0;
static int32_t last_scan_deg = -999;

static void show_hud(const char *txt, int32_t now_ms)
{
    ui_set_text(hud_label, P_TEXT, txt);
    ui_set(hud_label, P_HIDDEN, 0);
    hud_until_ms = now_ms + 2000;
}

static int32_t make_arc(int32_t diam, int32_t width, int32_t color, int32_t opa, int32_t sweep)
{
    int32_t a = ui_create(W_ARC, UI_ROOT);
    ui_set(a, P_WIDTH, diam);
    ui_set(a, P_HEIGHT, diam);
    ui_set(a, P_ALIGN, ALIGN_CENTER);
    ui_set(a, P_CLICKABLE, 0);
    ui_set(a, P_ARC_OPA, OPA_TRANSP);
    ui_set(a, P_START_ANGLE, 0);
    ui_set(a, P_END_ANGLE, sweep);
    ui_style(a, PART_INDICATOR, P_ARC_WIDTH, width);
    ui_style(a, PART_INDICATOR, P_ARC_COLOR, color);
    ui_style(a, PART_INDICATOR, P_ARC_OPA, opa);
    ui_style(a, PART_INDICATOR, P_ARC_ROUNDED, 1);
    ui_style(a, PART_KNOB, P_BG_OPA, OPA_TRANSP);
    return a;
}

static void apply_theme(void)
{
    const theme_t *th = &THEMES[theme_idx];
    ui_style(rim_outer, PART_INDICATOR, P_ARC_COLOR, th->rim);
    ui_style(rim_inner, PART_INDICATOR, P_ARC_COLOR, th->rim);
    ui_style(scan_a, PART_INDICATOR, P_ARC_COLOR, th->primary);
    ui_style(scan_b, PART_INDICATOR, P_ARC_COLOR, th->secondary);
}

static void hide_unused(int used_lines, int used_nodes)
{
    for (int i = used_lines; i < MAX_LINES; i++) {
        ui_set(edge_lines[i], P_HIDDEN, 1);
    }
    for (int i = used_nodes; i < MAX_NODES; i++) {
        ui_set(node_dots[i], P_HIDDEN, 1);
    }
}

static v3_t rotate_xy(v3_t p, float ax, float ay)
{
    float cy_ = cosf(ay), sy_ = sinf(ay);
    float x1 = p.x * cy_ + p.z * sy_;
    float z1 = -p.x * sy_ + p.z * cy_;
    float cx_ = cosf(ax), sx_ = sinf(ax);
    float y2 = p.y * cx_ - z1 * sx_;
    float z2 = p.y * sx_ + z1 * cx_;
    v3_t out = {x1, y2, z2};
    return out;
}

static void project(v3_t p, float scale, float cam_dist, int32_t *sx, int32_t *sy)
{
    float persp = cam_dist / (cam_dist - p.z);
    *sx = cx + (int32_t)(p.x * scale * persp);
    *sy = cy - (int32_t)(p.y * scale * persp);
}

static void render_poly(const v3_t *verts, int nv, const uint8_t edges[][2], int ne,
                        float norm_scale, int dual_color)
{
    const theme_t *th = &THEMES[theme_idx];
    v3_t rv[16];
    int32_t px[16], py[16];
    float scale = (float)R * 0.58f * norm_scale;

    for (int i = 0; i < nv; i++) {
        rv[i] = rotate_xy(verts[i], rot_x, rot_y);
        project(rv[i], scale, 5.2f / norm_scale, &px[i], &py[i]);
    }

    for (int i = 0; i < ne; i++) {
        int i0 = edges[i][0], i1 = edges[i][1];
        float mz = (rv[i0].z + rv[i1].z) * 0.5f * norm_scale;
        float depth = (mz + 1.5f) / 3.0f;
        if (depth < 0.18f) depth = 0.18f;
        if (depth > 1.0f) depth = 1.0f;
        int32_t col = (dual_color && i >= 6) ? th->secondary : th->primary;
        int32_t w = bold_mode ? (depth > 0.6f ? 4 : 2) : (depth > 0.65f ? 2 : 1);
        int32_t opa = (int32_t)(75.0f + 180.0f * depth);
        int32_t pts[4] = {px[i0], py[i0], px[i1], py[i1]};
        ui_set(edge_lines[i], P_HIDDEN, 0);
        ui_set(edge_lines[i], P_LINE_COLOR, col);
        ui_set(edge_lines[i], P_LINE_WIDTH, w);
        ui_set(edge_lines[i], P_LINE_OPA, opa);
        ui_line_points(edge_lines[i], pts, (int32_t)sizeof(pts));
    }

    for (int i = 0; i < nv; i++) {
        float depth = (rv[i].z * norm_scale + 1.5f) / 3.0f;
        if (depth < 0.2f) depth = 0.2f;
        if (depth > 1.0f) depth = 1.0f;
        int32_t col = (dual_color && i >= 4) ? th->secondary : th->primary;
        ui_set(node_dots[i], P_HIDDEN, 0);
        ui_set(node_dots[i], P_BG_COLOR, depth > 0.72f ? 0xFFFFFF : col);
        ui_set(node_dots[i], P_BORDER_COLOR, col);
        ui_set(node_dots[i], P_BG_OPA, (int32_t)(110.0f + 145.0f * depth));
        ui_set(node_dots[i], P_X, px[i] - 4);
        ui_set(node_dots[i], P_Y, py[i] - 4);
    }
    hide_unused(ne, nv);
}

static void render_tesseract(void)
{
    const theme_t *th = &THEMES[theme_idx];
    v3_t rv[16];
    int32_t px[16], py[16];
    float cw = cosf(rot_w), sw = sinf(rot_w);
    float cw2 = cosf(rot_w * 0.61f), sw2 = sinf(rot_w * 0.61f);
    float scale = (float)R * 0.64f;

    for (int i = 0; i < 16; i++) {
        float x = (i & 1) ? 1.0f : -1.0f;
        float y = (i & 2) ? 1.0f : -1.0f;
        float z = (i & 4) ? 1.0f : -1.0f;
        float w = (i & 8) ? 1.0f : -1.0f;
        float x1 = x * cw - w * sw;
        float w1 = x * sw + w * cw;
        float z1 = z * cw2 - w1 * sw2;
        float w2 = z * sw2 + w1 * cw2;
        float k4 = 2.65f / (3.25f - w2);
        v3_t p3 = {x1 * k4, y * k4, z1 * k4};
        rv[i] = rotate_xy(p3, rot_x, rot_y);
        project(rv[i], scale, 5.2f, &px[i], &py[i]);
    }

    int ei = 0;
    for (int i = 0; i < 16; i++) {
        for (int bit = 0; bit < 4; bit++) {
            if (i & (1 << bit)) continue;
            int j = i | (1 << bit);
            float mz = (rv[i].z + rv[j].z) * 0.5f;
            float depth = (mz + 1.8f) / 3.6f;
            if (depth < 0.2f) depth = 0.2f;
            if (depth > 1.0f) depth = 1.0f;
            int32_t col = (bit == 3) ? th->secondary : th->primary;
            int32_t w = (bit == 3) ? 2 : (bold_mode ? 3 : 2);
            int32_t pts[4] = {px[i], py[i], px[j], py[j]};
            ui_set(edge_lines[ei], P_HIDDEN, 0);
            ui_set(edge_lines[ei], P_LINE_COLOR, col);
            ui_set(edge_lines[ei], P_LINE_WIDTH, w);
            ui_set(edge_lines[ei], P_LINE_OPA, (int32_t)(85.0f + 170.0f * depth));
            ui_line_points(edge_lines[ei], pts, (int32_t)sizeof(pts));
            ei++;
        }
    }

    for (int i = 0; i < 16; i++) {
        int32_t col = (i & 8) ? th->primary : th->secondary;
        ui_set(node_dots[i], P_HIDDEN, 0);
        ui_set(node_dots[i], P_BG_COLOR, col);
        ui_set(node_dots[i], P_BORDER_COLOR, 0xFFFFFF);
        ui_set(node_dots[i], P_BG_OPA, 235);
        ui_set(node_dots[i], P_X, px[i] - 4);
        ui_set(node_dots[i], P_Y, py[i] - 4);
    }
}

static void render_torus_knot(void)
{
    const theme_t *th = &THEMES[theme_idx];
    /* 8 smooth polylines x 7 segments = 56 segments in just 8 W_LINE widgets! */
    const int STRIPS = 8;
    const int SEGS = 7;
    const int N = STRIPS * SEGS;
    v3_t rv[56];
    int32_t px[56], py[56];
    float scale = (float)R * 0.35f;

    for (int i = 0; i < N; i++) {
        float u = (float)i * (6.2831853f / (float)N);
        float r = 1.35f + 0.55f * cosf(3.0f * u);
        v3_t p = {
            r * cosf(2.0f * u),
            r * sinf(2.0f * u),
            0.78f * sinf(3.0f * u)
        };
        rv[i] = rotate_xy(p, rot_x, rot_y);
        project(rv[i], scale, 6.2f, &px[i], &py[i]);
    }

    for (int s = 0; s < STRIPS; s++) {
        int32_t pts[(SEGS + 1) * 2];
        float zsum = 0.0f;
        for (int k = 0; k <= SEGS; k++) {
            int idx = (s * SEGS + k) % N;
            pts[k * 2] = px[idx];
            pts[k * 2 + 1] = py[idx];
            zsum += rv[idx].z;
        }
        float depth = (zsum / (float)(SEGS + 1) + 1.8f) / 3.6f;
        if (depth < 0.2f) depth = 0.2f;
        if (depth > 1.0f) depth = 1.0f;
        int32_t col = (s & 1) ? th->secondary : th->primary;
        ui_set(edge_lines[s], P_HIDDEN, 0);
        ui_set(edge_lines[s], P_LINE_COLOR, col);
        ui_set(edge_lines[s], P_LINE_WIDTH, bold_mode ? (int32_t)(3.0f + 5.0f * depth) : 3);
        ui_set(edge_lines[s], P_LINE_OPA, (int32_t)(95.0f + 160.0f * depth));
        ui_line_points(edge_lines[s], pts, (int32_t)sizeof(pts));
    }

    /* 8 glowing bead markers orbiting along the knot */
    for (int i = 0; i < 8; i++) {
        int idx = (i * 7 + (int)(rot_w * 6.0f)) % N;
        if (idx < 0) idx += N;
        ui_set(node_dots[i], P_HIDDEN, 0);
        ui_set(node_dots[i], P_BG_COLOR, 0xFFFFFF);
        ui_set(node_dots[i], P_BORDER_COLOR, (i & 1) ? th->secondary : th->primary);
        ui_set(node_dots[i], P_BG_OPA, 240);
        ui_set(node_dots[i], P_X, px[idx] - 4);
        ui_set(node_dots[i], P_Y, py[idx] - 4);
    }
    hide_unused(STRIPS, 8);
}

GADGET_EXPORT(on_start) void on_start(void)
{
    sys_keep_awake(1);
    W = sys_info(INFO_SCREEN_WIDTH);
    H = sys_info(INFO_SCREEN_HEIGHT);
    cx = W / 2;
    cy = H / 2;
    R = (W < H ? W : H) / 2;

    ui_set(UI_ROOT, P_BG_COLOR, 0x000000);

    rim_outer = make_arc(R * 2 - 8, 2, 0x0E3A4D, 150, 360);
    rim_inner = make_arc(R * 2 - 36, 1, 0x0E3A4D, 85, 360);
    scan_a = make_arc(R * 2 - 8, 3, 0x00F0FF, 200, 42);
    scan_b = make_arc(R * 2 - 8, 3, 0xA855F7, 200, 42);

    for (int i = 0; i < MAX_LINES; i++) {
        int32_t l = ui_create(W_LINE, UI_ROOT);
        ui_set(l, P_LINE_ROUNDED, 1);
        ui_set(l, P_CLICKABLE, 0);
        ui_set(l, P_HIDDEN, 1);
        edge_lines[i] = l;
    }

    for (int i = 0; i < MAX_NODES; i++) {
        int32_t d = ui_create(W_OBJ, UI_ROOT);
        ui_set(d, P_WIDTH, 9);
        ui_set(d, P_HEIGHT, 9);
        ui_set(d, P_RADIUS, RADIUS_CIRCLE);
        ui_set(d, P_BORDER_WIDTH, 2);
        ui_set(d, P_SCROLLABLE, 0);
        ui_set(d, P_CLICKABLE, 0);
        ui_set(d, P_HIDDEN, 1);
        node_dots[i] = d;
    }

    hud_label = ui_create(W_LABEL, UI_ROOT);
    ui_set(hud_label, P_ALIGN, ALIGN_BOTTOM_MID);
    ui_set(hud_label, P_Y, -34);
    ui_set(hud_label, P_TEXT_FONT, FONT_16);
    ui_set(hud_label, P_TEXT_COLOR, 0xE2E8F0);
    ui_set(hud_label, P_BG_COLOR, 0x0D1420);
    ui_set(hud_label, P_BG_OPA, 195);
    ui_set(hud_label, P_RADIUS, RADIUS_CIRCLE);
    ui_set(hud_label, P_PAD_LEFT, 14);
    ui_set(hud_label, P_PAD_RIGHT, 14);
    ui_set(hud_label, P_PAD_TOP, 5);
    ui_set(hud_label, P_PAD_BOTTOM, 5);
    ui_set(hud_label, P_CLICKABLE, 0);

    apply_theme();
    last_frame_ms = sys_millis();
    show_hud("FLICK TO SPIN  |  TAP SHAPE", last_frame_ms);
    sys_frame_rate(30);
}

GADGET_EXPORT(on_event) void on_event(int32_t type, int32_t a, int32_t b)
{
    int32_t now = sys_millis();
    if (type == EV_TOUCH_DOWN) {
        dragging = 1;
        drag_x = down_x = a;
        drag_y = down_y = b;
        down_ms = now;
    } else if (type == EV_TOUCH_MOVE) {
        if (!dragging) {
            dragging = 1;
            drag_x = a;
            drag_y = b;
            return;
        }
        float dx = (float)(a - drag_x);
        float dy = (float)(b - drag_y);
        rot_y += dx * 0.011f;
        rot_x += dy * 0.011f;
        vel_y = dx * 0.24f;
        vel_x = dy * 0.24f;
        if (vel_y > 8.0f) vel_y = 8.0f;
        if (vel_y < -8.0f) vel_y = -8.0f;
        if (vel_x > 8.0f) vel_x = 8.0f;
        if (vel_x < -8.0f) vel_x = -8.0f;
        drag_x = a;
        drag_y = b;
    } else if (type == EV_TOUCH_UP) {
        dragging = 0;
        int32_t dx = a - down_x, dy = b - down_y;
        if ((now - down_ms) < 280 && dx * dx + dy * dy < 18 * 18) {
            shape_idx = (shape_idx + 1) % NUM_SHAPES;
            show_hud(SHAPE_NAMES[shape_idx], now);
        }
    } else if (type == EV_BUTTON && b == BTN_UP) {
        if (a == BUTTON_PRIMARY) {
            shape_idx = (shape_idx + 1) % NUM_SHAPES;
            show_hud(SHAPE_NAMES[shape_idx], now);
        } else if (a == BUTTON_SECONDARY) {
            theme_idx = (theme_idx + 1) % NUM_THEMES;
            if (theme_idx == 0) bold_mode = !bold_mode;
            apply_theme();
            show_hud(THEMES[theme_idx].name, now);
        }
    }
}

GADGET_EXPORT(on_frame) void on_frame(int32_t now_ms)
{
    float dt = (float)(now_ms - last_frame_ms) * 0.001f;
    if (dt < 0.004f) dt = 0.004f;
    if (dt > 0.1f) dt = 0.1f;
    last_frame_ms = now_ms;

    if (hud_until_ms && now_ms > hud_until_ms) {
        ui_set(hud_label, P_HIDDEN, 1);
        hud_until_ms = 0;
    }

    if (!dragging) {
        rot_x += vel_x * dt;
        rot_y += vel_y * dt;
        vel_x += (0.28f - vel_x) * (1.8f * dt);
        vel_y += (0.58f - vel_y) * (1.8f * dt);
    }
    rot_w += 0.72f * dt;

    int32_t scan = ((int32_t)(rot_w * 48.0f)) % 360;
    if (scan < 0) scan += 360;
    if (scan != last_scan_deg) {
        last_scan_deg = scan;
        ui_set(scan_a, P_ROTATION, scan);
        ui_set(scan_b, P_ROTATION, (scan + 180) % 360);
    }

    if (shape_idx == SHAPE_ICO) {
        render_poly(ICO_VERTS, 12, ICO_EDGES, 30, 0.62f, 0);
    } else if (shape_idx == SHAPE_TESSERACT) {
        render_tesseract();
    } else if (shape_idx == SHAPE_KNOT) {
        render_torus_knot();
    } else {
        render_poly(MERK_VERTS, 8, MERK_EDGES, 12, 0.85f, 1);
    }
}

GADGET_EXPORT(on_stop) void on_stop(int32_t reason)
{
    (void)reason;
    sys_keep_awake(0);
}
