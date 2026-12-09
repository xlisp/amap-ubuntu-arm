#include <gtk/gtk.h>
#include <pango/pangocairo.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "coord.h"
#include "gps.h"
#include "search.h"
#include "tile.h"
#include "tts.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

typedef enum {
    NAV_OFF = 0,
    NAV_REAL = 1,
    NAV_SIM = 2
} NavState;

typedef struct {
    GtkWidget *win;
    GtkWidget *da;

    /* 顶部搜索栏 + 导航 HUD */
    GtkWidget *search_panel;
    GtkWidget *entry;
    GtkWidget *results_scroll;
    GtkWidget *results_box;
    GtkWidget *mode_btns[3];

    GtkWidget *nav_hud;
    GtkWidget *nav_icon_da;
    GtkWidget *nav_dist_lbl;
    GtkWidget *nav_inst_lbl;
    GtkWidget *nav_sub_lbl;

    /* 右侧浮动按钮 */
    GtkWidget *btn_layer;
    GtkWidget *btn_traffic;
    GtkWidget *btn_cache;
    GtkWidget *btn_tts;
    GtkWidget *btn_follow;

    /* 底部浮动卡片 + 路线步骤列表 */
    GtkWidget *bottom_card;
    GtkWidget *card_title;
    GtkWidget *card_sub;
    GtkWidget *card_actions;
    GtkWidget *steps_scroll;
    GtkWidget *steps_box;

    /* 状态提示条 */
    GtkWidget *toast_lbl;

    /* 地图状态 (所有地图经纬度均为 GCJ-02) */
    double clat, clon;
    int zoom;
    gboolean sat_mode;
    gboolean show_traffic;
    gboolean follow_me;

    /* 我的位置 */
    gboolean has_me;
    double my_lat, my_lon;
    double my_bearing;
    double my_speed_mps;
    double my_accuracy_m;
    int my_satellites;
    LocQuality my_quality;
    char my_source[32];
    char my_city[64];
    gboolean pending_center_on_gps;

    /* 选中点 (点击地图或搜索结果) */
    gboolean has_pick;
    double pick_lat, pick_lon;
    char pick_name[256];

    /* 起点 / 终点 / 路线 */
    gboolean has_start, has_dest;
    double slat, slon, dlat, dlon;
    char start_name[256], dest_name[256];
    TravelMode mode;
    Route route;
    gboolean route_pending;
    gboolean show_steps;

    /* 导航状态 */
    NavState nav_state;
    int nav_seg;            /* 当前路线点索引 */
    double nav_seg_t;       /* 线段内插值 0..1 */
    int nav_step_idx;       /* 当前 Maneuver 索引 */
    int nav_spoken_step;    /* 已语音播报的 Maneuver 索引 */
    double nav_rem_m;       /* 剩余总距离(米) */
    double nav_next_m;      /* 距下一转向距离(米) */
    guint nav_timer_id;

    /* 搜索结果 */
    Place *places;
    int n_places;

    /* 离线缓存状态 */
    gboolean prefetching;

    /* 引擎 */
    TileCache *tc;
    GpsListener *gps;
    TtsEngine *tts;

    /* 触摸与鼠标手势 */
    gboolean pressing;
    gboolean dragging;
    double press_x, press_y;
    double drag_x, drag_y;
    guint32 last_click_time;
    double last_click_x, last_click_y;
    gdouble pinch_last;
} App;

/* ---------- CSS 样式 ---------- */

static const char *APP_CSS =
    "* { font-family: 'WenQuanYi Micro Hei', 'Noto Sans CJK SC', Sans; }"
    ".search-card {"
    "  background: rgba(255, 255, 255, 0.96);"
    "  border-radius: 14px;"
    "  padding: 6px 10px;"
    "  border: 1px solid rgba(0, 0, 0, 0.10);"
    "  box-shadow: 0 3px 12px rgba(0, 0, 0, 0.16);"
    "}"
    ".search-entry {"
    "  border: none;"
    "  background: transparent;"
    "  font-size: 16px;"
    "  min-height: 36px;"
    "  color: #1A1A1A;"
    "}"
    ".mode-btn {"
    "  border-radius: 14px;"
    "  padding: 4px 12px;"
    "  font-size: 13px;"
    "  background: #F0F3F8;"
    "  color: #333333;"
    "  border: none;"
    "  min-height: 28px;"
    "}"
    ".mode-btn-active {"
    "  background: #1677FF;"
    "  color: #FFFFFF;"
    "  font-weight: bold;"
    "}"
    ".results-card {"
    "  background: rgba(255, 255, 255, 0.98);"
    "  border-radius: 12px;"
    "  border: 1px solid rgba(0, 0, 0, 0.10);"
    "  box-shadow: 0 4px 14px rgba(0, 0, 0, 0.18);"
    "}"
    ".fab-btn {"
    "  background: rgba(255, 255, 255, 0.95);"
    "  color: #222222;"
    "  border-radius: 12px;"
    "  border: 1px solid rgba(0, 0, 0, 0.12);"
    "  box-shadow: 0 2px 8px rgba(0, 0, 0, 0.16);"
    "  font-size: 13px;"
    "  font-weight: bold;"
    "  min-width: 46px;"
    "  min-height: 46px;"
    "  padding: 2px;"
    "}"
    ".fab-btn-active {"
    "  background: #1677FF;"
    "  color: #FFFFFF;"
    "  border-color: #1677FF;"
    "}"
    ".nav-hud {"
    "  background: rgba(14, 138, 78, 0.96);"
    "  border-radius: 16px;"
    "  padding: 10px 14px;"
    "  box-shadow: 0 4px 16px rgba(0, 0, 0, 0.28);"
    "}"
    ".nav-dist { color: #FFFFFF; font-size: 24px; font-weight: bold; }"
    ".nav-inst { color: #E8FFF2; font-size: 15px; font-weight: bold; }"
    ".nav-sub  { color: #B8F2D2; font-size: 12px; }"
    ".bottom-card {"
    "  background: rgba(255, 255, 255, 0.97);"
    "  border-radius: 18px 18px 0 0;"
    "  padding: 12px 14px 14px 14px;"
    "  border-top: 1px solid rgba(0, 0, 0, 0.08);"
    "  box-shadow: 0 -3px 16px rgba(0, 0, 0, 0.16);"
    "}"
    ".card-title { font-size: 17px; font-weight: bold; color: #111111; }"
    ".card-sub   { font-size: 13px; color: #555555; }"
    ".btn-primary {"
    "  background: #1677FF;"
    "  color: #FFFFFF;"
    "  border-radius: 20px;"
    "  border: none;"
    "  font-size: 14px;"
    "  font-weight: bold;"
    "  padding: 8px 16px;"
    "  min-height: 40px;"
    "}"
    ".btn-green {"
    "  background: #0E9F5A;"
    "  color: #FFFFFF;"
    "  border-radius: 20px;"
    "  border: none;"
    "  font-size: 14px;"
    "  font-weight: bold;"
    "  padding: 8px 16px;"
    "  min-height: 40px;"
    "}"
    ".btn-danger {"
    "  background: #E53935;"
    "  color: #FFFFFF;"
    "  border-radius: 20px;"
    "  border: none;"
    "  font-size: 14px;"
    "  font-weight: bold;"
    "  padding: 8px 16px;"
    "  min-height: 40px;"
    "}"
    ".btn-secondary {"
    "  background: #EEF2F7;"
    "  color: #222222;"
    "  border-radius: 20px;"
    "  border: none;"
    "  font-size: 14px;"
    "  padding: 8px 14px;"
    "  min-height: 40px;"
    "}"
    ".toast {"
    "  background: rgba(25, 28, 34, 0.85);"
    "  color: #FFFFFF;"
    "  border-radius: 16px;"
    "  padding: 5px 12px;"
    "  font-size: 12px;"
    "}";

/* ---------- Web Mercator ---------- */

static double lon2px(double lon, int z)
{
    return (lon + 180.0) / 360.0 * (256.0 * (double)(1 << z));
}

static double lat2px(double lat, int z)
{
    double l = lat * M_PI / 180.0;
    return (1.0 - asinh(tan(l)) / M_PI) / 2.0 * (256.0 * (double)(1 << z));
}

static double px2lon(double x, int z)
{
    return x / (256.0 * (double)(1 << z)) * 360.0 - 180.0;
}

static double px2lat(double y, int z)
{
    double n = 256.0 * (double)(1 << z);
    return atan(sinh(M_PI * (1.0 - 2.0 * y / n))) * 180.0 / M_PI;
}

static void clamp_view(App *a)
{
    if (a->clat > 85.0) a->clat = 85.0;
    if (a->clat < -85.0) a->clat = -85.0;
    if (a->clon > 180.0) a->clon = 180.0;
    if (a->clon < -180.0) a->clon = -180.0;
    if (a->zoom < 3) a->zoom = 3;
    if (a->zoom > 18) a->zoom = 18;
}

static void center_on(App *a, double lat, double lon, int zoom)
{
    a->clat = lat;
    a->clon = lon;
    if (zoom > 0)
        a->zoom = zoom;
    clamp_view(a);
    gtk_widget_queue_draw(a->da);
}

static void set_toast(App *a, const char *msg)
{
    if (!a->toast_lbl) return;
    if (msg && *msg) {
        gtk_label_set_text(GTK_LABEL(a->toast_lbl), msg);
        gtk_widget_show(a->toast_lbl);
    } else {
        gtk_widget_hide(a->toast_lbl);
    }
}

static void format_dist(double meters, char *buf, size_t sz)
{
    if (meters < 1000.0) {
        int m = (int)round(meters / 10.0) * 10;
        if (m < 10) m = (int)round(meters);
        snprintf(buf, sz, "%d 米", m);
    } else if (meters < 100000.0) {
        snprintf(buf, sz, "%.1f 公里", meters / 1000.0);
    } else {
        snprintf(buf, sz, "%.0f 公里", meters / 1000.0);
    }
}

static void format_dur(double sec, char *buf, size_t sz)
{
    int mins = (int)ceil(sec / 60.0);
    if (mins < 1) mins = 1;
    if (mins < 60)
        snprintf(buf, sz, "%d 分钟", mins);
    else
        snprintf(buf, sz, "%d 小时 %d 分", mins / 60, mins % 60);
}

static void destroy_child_cb(GtkWidget *w, gpointer ud)
{
    (void)ud;
    gtk_widget_destroy(w);
}

static void set_btn_active(GtkWidget *btn, const char *cls, gboolean active)
{
    GtkStyleContext *sc = gtk_widget_get_style_context(btn);
    if (active) gtk_style_context_add_class(sc, cls);
    else gtk_style_context_remove_class(sc, cls);
}

/* ---------- 前向声明 ---------- */
static void update_bottom_card(App *a);
static void start_route_fetch(App *a);
static void stop_navigation(App *a, gboolean speak);

/* ---------- PangoCairo 中文绘图辅助 ---------- */

static void draw_pango_text(cairo_t *cr, const char *text, double x, double y,
                            double font_pt, gboolean bold,
                            double r, double g, double b, double alpha,
                            gboolean center_x, gboolean center_y)
{
    PangoLayout *layout = pango_cairo_create_layout(cr);
    PangoFontDescription *desc = pango_font_description_new();
    pango_font_description_set_family(desc, "WenQuanYi Micro Hei, Sans");
    pango_font_description_set_size(desc, (int)(font_pt * PANGO_SCALE));
    if (bold) pango_font_description_set_weight(desc, PANGO_WEIGHT_BOLD);
    pango_layout_set_font_description(layout, desc);
    pango_layout_set_text(layout, text, -1);

    int tw = 0, th = 0;
    pango_layout_get_pixel_size(layout, &tw, &th);
    double dx = center_x ? (x - tw / 2.0) : x;
    double dy = center_y ? (y - th / 2.0) : y;

    cairo_save(cr);
    cairo_set_source_rgba(cr, r, g, b, alpha);
    cairo_move_to(cr, dx, dy);
    pango_cairo_show_layout(cr, layout);
    cairo_restore(cr);

    pango_font_description_free(desc);
    g_object_unref(layout);
}

/* ---------- 转向图标绘制 (导航 HUD 左侧 60x60) ---------- */

static gboolean on_draw_nav_icon(GtkWidget *w, cairo_t *cr, gpointer ud)
{
    App *a = ud;
    int W = gtk_widget_get_allocated_width(w);
    int H = gtk_widget_get_allocated_height(w);
    double cx = W / 2.0, cy = H / 2.0;

    int mtype = 8;
    if (a->route.n_steps > 0 && a->nav_step_idx >= 0 && a->nav_step_idx < a->route.n_steps)
        mtype = a->route.steps[a->nav_step_idx].type;

    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_set_line_width(cr, 5.5);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

    if (mtype == 4 || mtype == 5 || mtype == 6) {
        /* 目的地旗帜/圆点 */
        cairo_arc(cr, cx, cy - 4, 12, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_arc(cr, cx, cy - 4, 4.5, 0, 2 * M_PI);
        cairo_fill(cr);
        cairo_move_to(cr, cx, cy + 8);
        cairo_line_to(cr, cx, cy + 20);
        cairo_stroke(cr);
        return FALSE;
    }

    if (mtype == 12 || mtype == 13) {
        /* 掉头 */
        double dir = (mtype == 12) ? 1.0 : -1.0;
        cairo_move_to(cr, cx - dir * 8, cy + 20);
        cairo_line_to(cr, cx - dir * 8, cy - 6);
        cairo_arc(cr, cx, cy - 6, 8, (dir > 0 ? M_PI : 0), (dir > 0 ? 0 : M_PI));
        if (dir < 0) {
            cairo_new_path(cr);
            cairo_move_to(cr, cx + 8, cy + 20);
            cairo_line_to(cr, cx + 8, cy - 6);
            cairo_arc_negative(cr, cx, cy - 6, 8, 0, M_PI);
            cairo_line_to(cr, cx - 8, cy + 12);
        } else {
            cairo_line_to(cr, cx + 8, cy + 12);
        }
        cairo_stroke(cr);
        /* 向下箭头 */
        double ax = cx + dir * 8, ay = cy + 14;
        cairo_move_to(cr, ax - 7, ay - 7);
        cairo_line_to(cr, ax, ay + 2);
        cairo_line_to(cr, ax + 7, ay - 7);
        cairo_stroke(cr);
        return FALSE;
    }

    if (mtype == 26 || mtype == 27) {
        /* 环岛 */
        cairo_arc(cr, cx, cy, 12, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_move_to(cr, cx, cy + 22);
        cairo_line_to(cr, cx, cy + 12);
        cairo_move_to(cr, cx, cy - 12);
        cairo_line_to(cr, cx, cy - 22);
        cairo_stroke(cr);
        return FALSE;
    }

    if (mtype == 14 || mtype == 15 || mtype == 16) {
        /* 左转 */
        cairo_move_to(cr, cx + 8, cy + 20);
        cairo_line_to(cr, cx + 8, cy - 2);
        cairo_line_to(cr, cx - 14, cy - 2);
        cairo_stroke(cr);
        cairo_move_to(cr, cx - 6, cy - 11);
        cairo_line_to(cr, cx - 16, cy - 2);
        cairo_line_to(cr, cx - 6, cy + 7);
        cairo_stroke(cr);
        return FALSE;
    }

    if (mtype == 9 || mtype == 10 || mtype == 11) {
        /* 右转 */
        cairo_move_to(cr, cx - 8, cy + 20);
        cairo_line_to(cr, cx - 8, cy - 2);
        cairo_line_to(cr, cx + 14, cy - 2);
        cairo_stroke(cr);
        cairo_move_to(cr, cx + 6, cy - 11);
        cairo_line_to(cr, cx + 16, cy - 2);
        cairo_line_to(cr, cx + 6, cy + 7);
        cairo_stroke(cr);
        return FALSE;
    }

    /* 默认: 直行 */
    cairo_move_to(cr, cx, cy + 20);
    cairo_line_to(cr, cx, cy - 16);
    cairo_stroke(cr);
    cairo_move_to(cr, cx - 11, cy - 5);
    cairo_line_to(cr, cx, cy - 18);
    cairo_line_to(cr, cx + 11, cy - 5);
    cairo_stroke(cr);
    return FALSE;
}

/* ---------- 地图绘制 ---------- */

static void draw_tile_layer(cairo_t *cr, App *a, TileLayer layer,
                            int z, int tx, int ty, double dx, double dy,
                            gboolean fallback_bg)
{
    GdkPixbuf *pb = tile_cache_get(a->tc, layer, z, tx, ty);
    if (pb) {
        int pw = gdk_pixbuf_get_width(pb);
        int ph = gdk_pixbuf_get_height(pb);
        cairo_save(cr);
        cairo_translate(cr, dx, dy);
        if (pw != 256 || ph != 256)
            cairo_scale(cr, 256.0 / (double)pw, 256.0 / (double)ph);
        gdk_cairo_set_source_pixbuf(cr, pb, 0, 0);
        cairo_paint(cr);
        cairo_restore(cr);
        g_object_unref(pb);
    } else if (fallback_bg) {
        cairo_set_source_rgb(cr, 0.93, 0.94, 0.92);
        cairo_rectangle(cr, dx, dy, 256, 256);
        cairo_fill(cr);
        /* 细网格 */
        cairo_set_source_rgba(cr, 0.84, 0.85, 0.83, 0.6);
        cairo_set_line_width(cr, 0.5);
        cairo_rectangle(cr, dx, dy, 256, 256);
        cairo_stroke(cr);
    }
}

static void draw_pin(cairo_t *cr, double x, double y,
                     double r, double g, double b, const char *glyph)
{
    /* 阴影 */
    cairo_set_source_rgba(cr, 0, 0, 0, 0.25);
    cairo_arc(cr, x, y + 2, 7, 0, 2 * M_PI);
    cairo_fill(cr);

    /* 气泡针 */
    double cy = y - 22;
    cairo_move_to(cr, x, y);
    cairo_line_to(cr, x - 11, cy + 5);
    cairo_arc(cr, x, cy, 13, M_PI * 0.82, M_PI * 2.18);
    cairo_close_path(cr);
    cairo_set_source_rgb(cr, r, g, b);
    cairo_fill_preserve(cr);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_set_line_width(cr, 2.2);
    cairo_stroke(cr);

    draw_pango_text(cr, glyph, x, cy, 10.5, TRUE, 1, 1, 1, 1, TRUE, TRUE);
}

static void draw_me_marker(cairo_t *cr, double x, double y, double bearing,
                           gboolean nav_arrow, double acc_px, LocQuality quality)
{
    /* 蓝色定位精度光晕 (按真实精度绘制，上限限制在 120px 免遮挡全屏) */
    double halo = nav_arrow ? 26.0 : 20.0;
    if (acc_px > halo)
        halo = acc_px > 120.0 ? 120.0 : acc_px;

    gboolean is_precise = (quality >= LOC_SRC_WIFI);
    if (is_precise) {
        cairo_set_source_rgba(cr, 0.09, 0.47, 1.0, 0.20);
    } else {
        /* 粗略网络/IP定位使用淡橙色大圈提醒非精确GPS */
        cairo_set_source_rgba(cr, 1.0, 0.55, 0.0, 0.16);
    }
    cairo_arc(cr, x, y, halo, 0, 2 * M_PI);
    cairo_fill(cr);
    if (halo > 28.0) {
        cairo_set_source_rgba(cr, is_precise ? 0.09 : 1.0,
                              is_precise ? 0.47 : 0.55,
                              is_precise ? 1.0 : 0.0, 0.45);
        cairo_set_line_width(cr, 1.5);
        cairo_arc(cr, x, y, halo, 0, 2 * M_PI);
        cairo_stroke(cr);
    }

    if (nav_arrow && bearing >= 0.0) {
        cairo_save(cr);
        cairo_translate(cr, x, y);
        cairo_rotate(cr, bearing * M_PI / 180.0);
        cairo_move_to(cr, 0, -16);
        cairo_line_to(cr, 12, 13);
        cairo_line_to(cr, 0, 7);
        cairo_line_to(cr, -12, 13);
        cairo_close_path(cr);
        cairo_set_source_rgb(cr, 0.09, 0.47, 1.0);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 2.8);
        cairo_stroke(cr);
        cairo_restore(cr);
    } else {
        cairo_arc(cr, x, y, 9, 0, 2 * M_PI);
        if (is_precise)
            cairo_set_source_rgb(cr, 0.09, 0.47, 1.0);
        else
            cairo_set_source_rgb(cr, 0.95, 0.52, 0.05);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 3.0);
        cairo_stroke(cr);
    }
}

static void draw_scale_bar(cairo_t *cr, double clat, int zoom, int height)
{
    double m_per_px = 156543.03392 * cos(clat * M_PI / 180.0) / (double)(1 << zoom);
    static const double nice[] = { 10, 20, 50, 100, 200, 500, 1000, 2000, 5000,
                                   10000, 20000, 50000, 100000, 200000, 500000 };
    double target_m = m_per_px * 90.0;
    double chosen = nice[0];
    for (size_t i = 0; i < sizeof(nice) / sizeof(nice[0]); i++) {
        if (nice[i] <= target_m * 1.4) chosen = nice[i];
    }
    double bar_w = chosen / m_per_px;
    if (bar_w < 36) bar_w = 36;
    if (bar_w > 130) bar_w = 130;

    char lbl[32];
    if (chosen >= 1000.0) snprintf(lbl, sizeof lbl, "%.0f km", chosen / 1000.0);
    else snprintf(lbl, sizeof lbl, "%.0f m", chosen);

    double bx = 14, by = height - 24;
    cairo_set_source_rgba(cr, 1, 1, 1, 0.85);
    cairo_rectangle(cr, bx - 5, by - 18, bar_w + 10, 24);
    cairo_fill(cr);

    cairo_set_source_rgb(cr, 0.15, 0.15, 0.15);
    cairo_set_line_width(cr, 2.0);
    cairo_move_to(cr, bx, by - 5);
    cairo_line_to(cr, bx, by);
    cairo_line_to(cr, bx + bar_w, by);
    cairo_line_to(cr, bx + bar_w, by - 5);
    cairo_stroke(cr);

    draw_pango_text(cr, lbl, bx + bar_w / 2.0, by - 11, 9.5, TRUE, 0.15, 0.15, 0.15, 1.0, TRUE, TRUE);
}

static gboolean on_draw(GtkWidget *w, cairo_t *cr, gpointer ud)
{
    App *a = ud;
    int width = gtk_widget_get_allocated_width(w);
    int height = gtk_widget_get_allocated_height(w);
    int z = a->zoom;
    int max_t = (1 << z) - 1;

    double cx = lon2px(a->clon, z), cy = lat2px(a->clat, z);
    double px0 = cx - width / 2.0, py0 = cy - height / 2.0;

    int tx0 = (int)floor(px0 / 256.0), ty0 = (int)floor(py0 / 256.0);
    int tx1 = (int)floor((px0 + width) / 256.0);
    int ty1 = (int)floor((py0 + height) / 256.0);

    cairo_set_source_rgb(cr, 0.93, 0.94, 0.92);
    cairo_paint(cr);

    /* 1. 底图瓦片 */
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            int wx = tx & max_t;
            double dx = tx * 256.0 - px0, dy = ty * 256.0 - py0;
            if (ty < 0 || ty > max_t)
                continue;
            if (a->sat_mode) {
                draw_tile_layer(cr, a, TILE_SAT, z, wx, ty, dx, dy, TRUE);
                draw_tile_layer(cr, a, TILE_SAT_LABEL, z, wx, ty, dx, dy, FALSE);
            } else {
                draw_tile_layer(cr, a, TILE_STD, z, wx, ty, dx, dy, TRUE);
            }
            if (a->show_traffic && z >= 8) {
                draw_tile_layer(cr, a, TILE_TRAFFIC, z, wx, ty, dx, dy, FALSE);
            }
        }
    }

    /* 2. 导航路线折线 */
    if (a->route.n > 1) {
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

        int split = (a->nav_state != NAV_OFF) ? a->nav_seg : 0;
        if (split < 0) split = 0;
        if (split >= a->route.n - 1) split = a->route.n - 2;

        /* 已走过的灰色路线 */
        if (a->nav_state != NAV_OFF && split > 0) {
            cairo_new_path(cr);
            for (int i = 0; i <= split; i++) {
                double x = lon2px(a->route.lons[i], z) - px0;
                double y = lat2px(a->route.lats[i], z) - py0;
                if (i == 0) cairo_move_to(cr, x, y);
                else cairo_line_to(cr, x, y);
            }
            cairo_set_line_width(cr, 8.0);
            cairo_set_source_rgba(cr, 0.55, 0.62, 0.70, 0.75);
            cairo_stroke(cr);
        }

        /* 剩余主路线: 白色描边 + 高德绿/蓝主线 */
        for (int pass = 0; pass < 2; pass++) {
            cairo_new_path(cr);
            for (int i = split; i < a->route.n; i++) {
                double x = lon2px(a->route.lons[i], z) - px0;
                double y = lat2px(a->route.lats[i], z) - py0;
                if (i == split) cairo_move_to(cr, x, y);
                else cairo_line_to(cr, x, y);
            }
            if (pass == 0) {
                cairo_set_line_width(cr, 11.0);
                cairo_set_source_rgba(cr, 1, 1, 1, 0.92);
            } else {
                cairo_set_line_width(cr, 6.8);
                if (a->nav_state != NAV_OFF)
                    cairo_set_source_rgb(cr, 0.05, 0.72, 0.42); /* 高德导航绿 */
                else
                    cairo_set_source_rgb(cr, 0.09, 0.47, 1.0);  /* 高德规划蓝 */
            }
            cairo_stroke(cr);
        }

        /* 路线上的白色方向小箭头 */
        double acc = 30.0;
        for (int i = split; i < a->route.n - 1; i++) {
            double x1 = lon2px(a->route.lons[i], z) - px0;
            double y1 = lat2px(a->route.lats[i], z) - py0;
            double x2 = lon2px(a->route.lons[i + 1], z) - px0;
            double y2 = lat2px(a->route.lats[i + 1], z) - py0;
            double seg_len = hypot(x2 - x1, y2 - y1);
            if (seg_len < 1.0) continue;
            acc += seg_len;
            if (acc >= 64.0) {
                acc = 0.0;
                double mx = (x1 + x2) * 0.5, my = (y1 + y2) * 0.5;
                if (mx >= -10 && mx <= width + 10 && my >= -10 && my <= height + 10) {
                    double ang = atan2(y2 - y1, x2 - x1);
                    cairo_save(cr);
                    cairo_translate(cr, mx, my);
                    cairo_rotate(cr, ang);
                    cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
                    cairo_set_line_width(cr, 1.8);
                    cairo_move_to(cr, -3.5, -3.2);
                    cairo_line_to(cr, 2.5, 0);
                    cairo_line_to(cr, -3.5, 3.2);
                    cairo_stroke(cr);
                    cairo_restore(cr);
                }
            }
        }
    }

    /* 3. 起终点与选点标记 */
    if (a->has_start) {
        double x = lon2px(a->slon, z) - px0;
        double y = lat2px(a->slat, z) - py0;
        draw_pin(cr, x, y, 0.06, 0.68, 0.36, "起");
    }
    if (a->has_dest) {
        double x = lon2px(a->dlon, z) - px0;
        double y = lat2px(a->dlat, z) - py0;
        draw_pin(cr, x, y, 0.90, 0.22, 0.21, "终");
    }
    if (a->has_pick && a->nav_state == NAV_OFF) {
        double x = lon2px(a->pick_lon, z) - px0;
        double y = lat2px(a->pick_lat, z) - py0;
        draw_pin(cr, x, y, 1.0, 0.52, 0.0, "●");
    }

    /* 4. 我的位置 / 导航箭头 */
    if (a->has_me) {
        double x = lon2px(a->my_lon, z) - px0;
        double y = lat2px(a->my_lat, z) - py0;
        double m_per_px = 156543.03392 * cos(a->my_lat * M_PI / 180.0) / (double)(1 << z);
        double acc_px = (a->my_accuracy_m > 0.0 && m_per_px > 0.0) ? (a->my_accuracy_m / m_per_px) : 0.0;
        draw_me_marker(cr, x, y, a->my_bearing, a->nav_state != NAV_OFF, acc_px, a->my_quality);
    }

    /* 5. 比例尺 (仅当底部卡片隐藏时贴底, 否则上移) */
    int scale_bottom = gtk_widget_get_visible(a->bottom_card) ? (height - 150) : height;
    if (scale_bottom > 140)
        draw_scale_bar(cr, a->clat, z, scale_bottom);

    return FALSE;
}

static void on_tile_ready(TileLayer layer, int z, int x, int y,
                          GdkPixbuf *pb, gpointer ud)
{
    App *a = ud;
    if (pb)
        gtk_widget_queue_draw(a->da);
    (void)layer; (void)z; (void)x; (void)y;
}

/* ---------- 异步逆地理编码 (点选地图) ---------- */

typedef struct {
    App *a;
    double lat, lon;
    char name[256];
} RevGeoMsg;

static gboolean revgeo_done_idle(gpointer ud)
{
    RevGeoMsg *m = ud;
    App *a = m->a;
    if (a->has_pick && fabs(a->pick_lat - m->lat) < 1e-5 && fabs(a->pick_lon - m->lon) < 1e-5) {
        if (m->name[0])
            snprintf(a->pick_name, sizeof a->pick_name, "%s", m->name);
        else
            snprintf(a->pick_name, sizeof a->pick_name, "地图选点 (%.4f, %.4f)", m->lat, m->lon);
        update_bottom_card(a);
    }
    g_free(m);
    return G_SOURCE_REMOVE;
}

static gpointer revgeo_thread(gpointer ud)
{
    RevGeoMsg *m = ud;
    m->name[0] = '\0';
    reverse_geocode(m->lat, m->lon, m->name, sizeof m->name);
    g_idle_add(revgeo_done_idle, m);
    return NULL;
}

static void pick_map_point(App *a, double lat, double lon)
{
    if (a->nav_state != NAV_OFF)
        return;
    a->has_pick = TRUE;
    a->pick_lat = lat;
    a->pick_lon = lon;
    snprintf(a->pick_name, sizeof a->pick_name, "正在获取地名…");
    gtk_widget_hide(a->results_scroll);
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);

    RevGeoMsg *m = g_new0(RevGeoMsg, 1);
    m->a = a;
    m->lat = lat;
    m->lon = lon;
    g_thread_new("revgeo", revgeo_thread, m);
}

/* ---------- 地图交互 (拖拽 / 点击选点 / 双击缩放 / 双指捏合 / 滚轮) ---------- */

static gboolean on_button_press(GtkWidget *w, GdkEventButton *e, gpointer ud)
{
    App *a = ud;
    (void)w;
    if (e->button == 1 && e->type == GDK_BUTTON_PRESS) {
        a->pressing = TRUE;
        a->dragging = FALSE;
        a->press_x = a->drag_x = e->x;
        a->press_y = a->drag_y = e->y;
        /* 点击地图收起搜索下拉和键盘焦点 */
        gtk_widget_hide(a->results_scroll);
        gtk_widget_grab_focus(a->da);
    }
    return TRUE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer ud)
{
    App *a = ud;
    (void)w;
    if (!a->pressing)
        return FALSE;
    double move = hypot(e->x - a->press_x, e->y - a->press_y);
    if (!a->dragging && move > 8.0)
        a->dragging = TRUE;
    if (!a->dragging)
        return TRUE;

    double dx = e->x - a->drag_x, dy = e->y - a->drag_y;
    a->drag_x = e->x;
    a->drag_y = e->y;
    double cx = lon2px(a->clon, a->zoom), cy = lat2px(a->clat, a->zoom);
    a->clon = px2lon(cx - dx, a->zoom);
    a->clat = px2lat(cy - dy, a->zoom);
    clamp_view(a);

    if (a->follow_me) {
        a->follow_me = FALSE;
        set_btn_active(a->btn_follow, "fab-btn-active", FALSE);
    }
    gtk_widget_queue_draw(a->da);
    return TRUE;
}

static gboolean on_button_release(GtkWidget *w, GdkEventButton *e, gpointer ud)
{
    App *a = ud;
    if (e->button != 1 || !a->pressing)
        return FALSE;
    a->pressing = FALSE;

    if (!a->dragging) {
        /* 判断双击缩放还是单击选点 */
        int width = gtk_widget_get_allocated_width(w);
        int height = gtk_widget_get_allocated_height(w);
        double cx = lon2px(a->clon, a->zoom), cy = lat2px(a->clat, a->zoom);
        double tap_lon = px2lon(cx - width / 2.0 + e->x, a->zoom);
        double tap_lat = px2lat(cy - height / 2.0 + e->y, a->zoom);

        if (e->time - a->last_click_time < 320 &&
            hypot(e->x - a->last_click_x, e->y - a->last_click_y) < 35.0) {
            a->last_click_time = 0;
            center_on(a, tap_lat, tap_lon, a->zoom + 1);
        } else {
            a->last_click_time = e->time;
            a->last_click_x = e->x;
            a->last_click_y = e->y;
            pick_map_point(a, tap_lat, tap_lon);
        }
    }
    a->dragging = FALSE;
    return TRUE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer ud)
{
    App *a = ud;
    int old_z = a->zoom;
    int dir = 0;
    if (e->direction == GDK_SCROLL_UP) dir = 1;
    else if (e->direction == GDK_SCROLL_DOWN) dir = -1;
    else if (e->direction == GDK_SCROLL_SMOOTH) {
        double dx, dy;
        if (gdk_event_get_scroll_deltas((GdkEvent *)e, &dx, &dy)) {
            if (dy < -0.1) dir = 1;
            else if (dy > 0.1) dir = -1;
        }
    }
    if (dir == 0) return FALSE;

    int width = gtk_widget_get_allocated_width(w);
    int height = gtk_widget_get_allocated_height(w);
    double cx = lon2px(a->clon, old_z), cy = lat2px(a->clat, old_z);
    double cursor_lon = px2lon(cx - width / 2.0 + e->x, old_z);
    double cursor_lat = px2lat(cy - height / 2.0 + e->y, old_z);

    a->zoom += dir;
    clamp_view(a);
    if (a->zoom != old_z) {
        /* 保持鼠标下方的地理点不动 */
        double ncx = lon2px(cursor_lon, a->zoom) - (e->x - width / 2.0);
        double ncy = lat2px(cursor_lat, a->zoom) - (e->y - height / 2.0);
        a->clon = px2lon(ncx, a->zoom);
        a->clat = px2lat(ncy, a->zoom);
        clamp_view(a);
        gtk_widget_queue_draw(a->da);
    }
    return TRUE;
}

static void on_pinch_scale(GtkGestureZoom *g, gdouble scale, gpointer ud)
{
    App *a = ud;
    (void)g;
    if (scale > a->pinch_last * 1.28) {
        a->zoom++;
        a->pinch_last = scale;
        clamp_view(a);
        gtk_widget_queue_draw(a->da);
    } else if (scale < a->pinch_last * 0.78) {
        a->zoom--;
        a->pinch_last = scale;
        clamp_view(a);
        gtk_widget_queue_draw(a->da);
    }
}

static void on_pinch_end(GtkGestureZoom *g, GdkEventSequence *s, gpointer ud)
{
    (void)g; (void)s;
    ((App *)ud)->pinch_last = 1.0;
}

/* ---------- 导航与模拟驾驶引擎 ---------- */

static void update_nav_hud(App *a)
{
    if (a->nav_state == NAV_OFF || a->route.n < 2) {
        gtk_widget_hide(a->nav_hud);
        gtk_widget_show(a->search_panel);
        return;
    }

    gtk_widget_hide(a->search_panel);
    gtk_widget_hide(a->results_scroll);
    gtk_widget_show(a->nav_hud);

    char dnext[64], drem[64], trem[64], sub[256];
    if (a->nav_next_m < 35.0)
        snprintf(dnext, sizeof dnext, "即将转向");
    else {
        format_dist(a->nav_next_m, dnext, sizeof dnext);
        strncat(dnext, "后", sizeof(dnext) - strlen(dnext) - 1);
    }

    const char *inst = "沿当前道路继续行驶";
    if (a->route.n_steps > 0 && a->nav_step_idx >= 0 && a->nav_step_idx < a->route.n_steps)
        inst = a->route.steps[a->nav_step_idx].instruction;

    double avg_spd = (a->route.dur_s > 1.0) ? (a->route.dist_m / a->route.dur_s) : 10.0;
    if (avg_spd < 1.0) avg_spd = 1.0;
    double rem_s = a->nav_rem_m / avg_spd;
    format_dist(a->nav_rem_m, drem, sizeof drem);
    format_dur(rem_s, trem, sizeof trem);

    time_t eta = time(NULL) + (time_t)rem_s;
    struct tm tm_eta;
    localtime_r(&eta, &tm_eta);
    int kmh = (int)round(a->my_speed_mps * 3.6);

    snprintf(sub, sizeof sub, "%s · 剩余 %s (%s) · %02d:%02d到达 · %d km/h",
             a->nav_state == NAV_SIM ? "模拟导航" : "实时导航",
             drem, trem, tm_eta.tm_hour, tm_eta.tm_min, kmh);

    gtk_label_set_text(GTK_LABEL(a->nav_dist_lbl), dnext);
    gtk_label_set_text(GTK_LABEL(a->nav_inst_lbl), inst);
    gtk_label_set_text(GTK_LABEL(a->nav_sub_lbl), sub);
    gtk_widget_queue_draw(a->nav_icon_da);
}

static void nav_advance_maneuver(App *a, int seg_idx, double cur_lat, double cur_lon)
{
    if (a->route.n_steps <= 0)
        return;

    /* 找当前所在的 step, 显示"下一个即将发生的转向" */
    int cur = 0;
    for (int i = 0; i < a->route.n_steps; i++) {
        if (seg_idx >= a->route.steps[i].begin_idx)
            cur = i;
    }
    int next = (cur + 1 < a->route.n_steps) ? (cur + 1) : cur;
    a->nav_step_idx = next;

    /* 计算当前位置到 next.begin_idx 的沿线距离 */
    int target_idx = a->route.steps[next].begin_idx;
    double d = 0.0;
    if (seg_idx < target_idx) {
        d += haversine_m(cur_lat, cur_lon, a->route.lats[seg_idx + 1], a->route.lons[seg_idx + 1]);
        for (int i = seg_idx + 1; i < target_idx && i < a->route.n - 1; i++)
            d += haversine_m(a->route.lats[i], a->route.lons[i],
                             a->route.lats[i + 1], a->route.lons[i + 1]);
    }
    a->nav_next_m = d;

    /* 接近转向点 (<260米 驾车 / <80米 步行) 触发一次中文语音播报 */
    double alert_m = (a->route.mode == MODE_WALK) ? 70.0 : 280.0;
    if (next != a->nav_spoken_step && d <= alert_m) {
        a->nav_spoken_step = next;
        const char *v = a->route.steps[next].verbal;
        if (v && *v)
            tts_speak(a->tts, v);
    }
}

static gboolean on_sim_nav_tick(gpointer ud)
{
    App *a = ud;
    if (a->nav_state != NAV_SIM || a->route.n < 2) {
        a->nav_timer_id = 0;
        return G_SOURCE_REMOVE;
    }

    /* 模拟行驶速度(100ms 步进): 驾车 72km/h 演练, 骑行 25km/h, 步行 9km/h */
    double sim_spd = (a->route.mode == MODE_DRIVE) ? 20.0
                   : (a->route.mode == MODE_BIKE)  ? 7.0 : 2.6;
    double step_m = sim_spd * 0.1;

    while (step_m > 0.0 && a->nav_seg < a->route.n - 1) {
        double lat1 = a->route.lats[a->nav_seg];
        double lon1 = a->route.lons[a->nav_seg];
        double lat2 = a->route.lats[a->nav_seg + 1];
        double lon2 = a->route.lons[a->nav_seg + 1];
        double seg_len = haversine_m(lat1, lon1, lat2, lon2);
        double left_in_seg = seg_len * (1.0 - a->nav_seg_t);

        if (seg_len < 0.5 || step_m >= left_in_seg) {
            step_m -= left_in_seg;
            a->nav_seg++;
            a->nav_seg_t = 0.0;
        } else {
            a->nav_seg_t += step_m / seg_len;
            step_m = 0.0;
        }
    }

    if (a->nav_seg >= a->route.n - 1) {
        /* 到达终点 */
        a->nav_timer_id = 0; /* 由本函数返回 G_SOURCE_REMOVE 回收定时器 */
        a->my_lat = a->route.lats[a->route.n - 1];
        a->my_lon = a->route.lons[a->route.n - 1];
        a->nav_rem_m = 0;
        a->nav_next_m = 0;
        set_toast(a, "已到达目的地！");
        stop_navigation(a, FALSE);
        tts_speak(a->tts, "已到达目的地，本次导航结束。");
        gtk_widget_queue_draw(a->da);
        return G_SOURCE_REMOVE;
    }

    double lat1 = a->route.lats[a->nav_seg];
    double lon1 = a->route.lons[a->nav_seg];
    double lat2 = a->route.lats[a->nav_seg + 1];
    double lon2 = a->route.lons[a->nav_seg + 1];
    a->has_me = TRUE;
    a->my_lat = lat1 + a->nav_seg_t * (lat2 - lat1);
    a->my_lon = lon1 + a->nav_seg_t * (lon2 - lon1);
    a->my_bearing = bearing_deg(lat1, lon1, lat2, lon2);
    a->my_speed_mps = sim_spd;

    /* 计算剩余总距离 */
    double rem = haversine_m(a->my_lat, a->my_lon, lat2, lon2);
    for (int i = a->nav_seg + 1; i < a->route.n - 1; i++)
        rem += haversine_m(a->route.lats[i], a->route.lons[i],
                           a->route.lats[i + 1], a->route.lons[i + 1]);
    a->nav_rem_m = rem;

    nav_advance_maneuver(a, a->nav_seg, a->my_lat, a->my_lon);
    update_nav_hud(a);
    update_bottom_card(a);

    if (a->follow_me) {
        a->clat = a->my_lat;
        a->clon = a->my_lon;
    }
    gtk_widget_queue_draw(a->da);
    return G_SOURCE_CONTINUE;
}

static void start_navigation(App *a, NavState mode)
{
    if (a->route.n < 2)
        return;
    stop_navigation(a, FALSE);
    a->nav_state = mode;
    a->nav_seg = 0;
    a->nav_seg_t = 0.0;
    a->nav_step_idx = 0;
    a->nav_spoken_step = -1;
    a->nav_rem_m = a->route.dist_m;
    a->nav_next_m = (a->route.n_steps > 0) ? a->route.steps[0].dist_m : a->route.dist_m;
    a->follow_me = TRUE;
    a->show_steps = FALSE;
    set_btn_active(a->btn_follow, "fab-btn-active", TRUE);

    if (mode == NAV_SIM) {
        a->has_me = TRUE;
        a->my_lat = a->route.lats[0];
        a->my_lon = a->route.lons[0];
        a->my_bearing = bearing_deg(a->route.lats[0], a->route.lons[0],
                                    a->route.lats[1], a->route.lons[1]);
        center_on(a, a->my_lat, a->my_lon, a->zoom < 16 ? 16 : a->zoom);
        a->nav_timer_id = g_timeout_add(100, on_sim_nav_tick, a);
    } else if (a->has_me) {
        center_on(a, a->my_lat, a->my_lon, a->zoom < 16 ? 16 : a->zoom);
    }

    if (a->route.n_steps > 0 && a->route.steps[0].verbal) {
        char intro[384];
        snprintf(intro, sizeof intro, "开始导航。%s", a->route.steps[0].verbal);
        tts_speak(a->tts, intro);
        a->nav_spoken_step = 0;
    } else {
        tts_speak(a->tts, "开始导航。");
    }

    update_nav_hud(a);
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);
}

static void stop_navigation(App *a, gboolean speak)
{
    if (a->nav_timer_id) {
        g_source_remove(a->nav_timer_id);
        a->nav_timer_id = 0;
    }
    gboolean was_on = (a->nav_state != NAV_OFF);
    a->nav_state = NAV_OFF;
    if (was_on && speak)
        tts_speak(a->tts, "已退出导航。");
    update_nav_hud(a);
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);
}

/* ---------- 多源 GPS / GeoClue / UDP 回调 ---------- */

static void on_gps_fix(const GpsFix *fix, gpointer ud)
{
    App *a = ud;
    if (!fix || !fix->valid)
        return;
    /* 模拟导航期间忽略真实 GPS 覆盖位置 */
    if (a->nav_state == NAV_SIM)
        return;
    /* 低精度源(网络/IP)绝不覆盖已获得的高精度 GPS 定位 */
    if (fix->quality < a->my_quality)
        return;

    gboolean upgraded_precise = (fix->quality >= LOC_SRC_WIFI && fix->quality > a->my_quality);
    gboolean first_fix = (!a->has_me);

    a->has_me = TRUE;
    a->my_lat = fix->lat;
    a->my_lon = fix->lon;
    a->my_speed_mps = fix->speed_mps;
    a->my_accuracy_m = fix->accuracy_m;
    a->my_satellites = fix->satellites;
    a->my_quality = fix->quality;
    snprintf(a->my_source, sizeof a->my_source, "%s", fix->source);
    if (fix->bearing >= 0.0)
        a->my_bearing = fix->bearing;

    if (a->nav_state == NAV_REAL && a->route.n > 1) {
        double plat, plon, off_m, rem_m;
        int seg = project_on_route(a->my_lat, a->my_lon,
                                   a->route.lats, a->route.lons, a->route.n,
                                   &plat, &plon, &off_m, &rem_m);
        if (seg >= 0) {
            a->nav_seg = seg;
            a->nav_rem_m = rem_m;
            if (off_m < 30.0) {
                /* 轻度吸附到道路 */
                a->my_lat = plat;
                a->my_lon = plon;
            }
            if (rem_m < 30.0) {
                set_toast(a, "已到达目的地！");
                stop_navigation(a, FALSE);
                tts_speak(a->tts, "已到达目的地，本次导航结束。");
            } else {
                nav_advance_maneuver(a, seg, a->my_lat, a->my_lon);
                update_nav_hud(a);
                update_bottom_card(a);
            }
        }
    }

    if (upgraded_precise || (fix->quality >= LOC_SRC_WIFI && a->pending_center_on_gps)) {
        a->pending_center_on_gps = FALSE;
        a->follow_me = TRUE;
        set_btn_active(a->btn_follow, "fab-btn-active", TRUE);
        center_on(a, a->my_lat, a->my_lon, a->zoom < 16 ? 16 : a->zoom);
        char msg[160];
        if (fix->quality == LOC_SRC_WIFI) {
            snprintf(msg, sizeof msg, "已定位 (%s · 精度约 %.0fm)",
                     fix->source, fix->accuracy_m > 0.0 ? fix->accuracy_m : 80.0);
        } else if (fix->accuracy_m > 0.0 && fix->satellites > 0) {
            snprintf(msg, sizeof msg, "已定位 (%s · 精度约 %.0fm · %d星)",
                     fix->source, fix->accuracy_m, fix->satellites);
        } else if (fix->accuracy_m > 0.0) {
            snprintf(msg, sizeof msg, "已定位 (%s · 精度约 %.0fm)",
                     fix->source, fix->accuracy_m);
        } else {
            snprintf(msg, sizeof msg, "已定位 (%s)", fix->source);
        }
        set_toast(a, msg);
    } else if (first_fix && fix->quality == LOC_SRC_NETWORK) {
        center_on(a, a->my_lat, a->my_lon, 13);
        char msg[160];
        if (fix->accuracy_m >= 1000.0)
            snprintf(msg, sizeof msg, "网络粗略定位 (±%.1fkm)，本机GPS搜星中…",
                     fix->accuracy_m / 1000.0);
        else
            snprintf(msg, sizeof msg, "网络定位 (±%.0fm)，本机GPS搜星中…",
                     fix->accuracy_m > 0 ? fix->accuracy_m : 500.0);
        set_toast(a, msg);
    } else if (a->follow_me) {
        a->clat = a->my_lat;
        a->clon = a->my_lon;
    }
    gtk_widget_queue_draw(a->da);
}

/* ---------- 异步搜索 / 路线 / IP 定位 ---------- */

typedef struct {
    App *a;
    char *query;
    double blat, blon;
} SearchJob;

typedef struct {
    App *a;
    Place *places;
    int n, rc;
} SearchDone;

static void on_result_activated(GtkListBox *box, GtkListBoxRow *row, gpointer ud)
{
    App *a = ud;
    (void)box;
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "idx"));
    if (idx < 0 || idx >= a->n_places)
        return;
    Place *p = &a->places[idx];
    a->has_pick = TRUE;
    a->pick_lat = p->lat;
    a->pick_lon = p->lon;
    snprintf(a->pick_name, sizeof a->pick_name, "%s", p->name);
    gtk_widget_hide(a->results_scroll);
    center_on(a, p->lat, p->lon, a->zoom < 14 ? 15 : a->zoom);
    update_bottom_card(a);
}

static gboolean search_done_idle(gpointer ud)
{
    SearchDone *m = ud;
    App *a = m->a;
    gtk_widget_set_sensitive(a->entry, TRUE);
    if (m->rc == 0 && m->n > 0) {
        places_free(a->places, a->n_places);
        a->places = m->places;
        a->n_places = m->n;
        gtk_container_foreach(GTK_CONTAINER(a->results_box),
                              destroy_child_cb, NULL);
        for (int i = 0; i < a->n_places; i++) {
            GtkWidget *row = gtk_list_box_row_new();
            GtkWidget *vb = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
            gtk_widget_set_margin_start(vb, 10);
            gtk_widget_set_margin_end(vb, 10);
            gtk_widget_set_margin_top(vb, 6);
            gtk_widget_set_margin_bottom(vb, 6);

            GtkWidget *l1 = gtk_label_new(a->places[i].name);
            gtk_label_set_ellipsize(GTK_LABEL(l1), PANGO_ELLIPSIZE_END);
            gtk_widget_set_halign(l1, GTK_ALIGN_START);
            gtk_style_context_add_class(gtk_widget_get_style_context(l1), "card-title");

            GtkWidget *l2 = gtk_label_new(a->places[i].detail);
            gtk_label_set_ellipsize(GTK_LABEL(l2), PANGO_ELLIPSIZE_END);
            gtk_widget_set_halign(l2, GTK_ALIGN_START);
            gtk_style_context_add_class(gtk_widget_get_style_context(l2), "card-sub");

            gtk_box_pack_start(GTK_BOX(vb), l1, FALSE, FALSE, 0);
            gtk_box_pack_start(GTK_BOX(vb), l2, FALSE, FALSE, 0);
            gtk_container_add(GTK_CONTAINER(row), vb);
            g_object_set_data(G_OBJECT(row), "idx", GINT_TO_POINTER(i));
            gtk_list_box_insert(GTK_LIST_BOX(a->results_box), row, -1);
        }
        gtk_widget_show_all(a->results_scroll);
        set_toast(a, NULL);
    } else {
        places_free(m->places, m->n);
        gtk_widget_hide(a->results_scroll);
        set_toast(a, m->rc == 1 ? "未找到相关地点" : "搜索失败，请检查网络");
    }
    g_free(m);
    return G_SOURCE_REMOVE;
}

static gpointer search_thread(gpointer ud)
{
    SearchJob *j = ud;
    SearchDone *m = g_new0(SearchDone, 1);
    m->a = j->a;
    m->rc = search_places(j->query, j->blat, j->blon, &m->places, &m->n);
    g_free(j->query);
    g_free(j);
    g_idle_add(search_done_idle, m);
    return NULL;
}

static void on_search(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    const char *q = gtk_entry_get_text(GTK_ENTRY(a->entry));
    if (!q || !*q) return;
    gtk_widget_set_sensitive(a->entry, FALSE);
    set_toast(a, "正在搜索地点…");
    SearchJob *j = g_new(SearchJob, 1);
    *j = (SearchJob){ a, g_strdup(q), a->clat, a->clon };
    g_thread_new("search", search_thread, j);
}

/* 路线规划线程 */
typedef struct {
    App *a;
    double slat, slon, dlat, dlon;
    TravelMode mode;
} RouteJob;

typedef struct {
    App *a;
    Route r;
    int rc;
} RouteDone;

static void fit_route_view(App *a)
{
    if (a->route.n < 2) return;
    double min_lat = 90, max_lat = -90, min_lon = 180, max_lon = -180;
    for (int i = 0; i < a->route.n; i++) {
        if (a->route.lats[i] < min_lat) min_lat = a->route.lats[i];
        if (a->route.lats[i] > max_lat) max_lat = a->route.lats[i];
        if (a->route.lons[i] < min_lon) min_lon = a->route.lons[i];
        if (a->route.lons[i] > max_lon) max_lon = a->route.lons[i];
    }
    a->clat = (min_lat + max_lat) * 0.5;
    a->clon = (min_lon + max_lon) * 0.5;
    int w = gtk_widget_get_allocated_width(a->da);
    int h = gtk_widget_get_allocated_height(a->da);
    if (w < 100) w = 640;
    if (h < 100) h = 900;
    for (int z = 17; z >= 4; z--) {
        double dx = fabs(lon2px(max_lon, z) - lon2px(min_lon, z));
        double dy = fabs(lat2px(max_lat, z) - lat2px(min_lat, z));
        if (dx < w * 0.72 && dy < h * 0.55) {
            a->zoom = z;
            break;
        }
    }
    clamp_view(a);
}

static void populate_steps_list(App *a)
{
    gtk_container_foreach(GTK_CONTAINER(a->steps_box),
                          destroy_child_cb, NULL);
    for (int i = 0; i < a->route.n_steps; i++) {
        Maneuver *s = &a->route.steps[i];
        char dist[48], line[320];
        format_dist(s->dist_m, dist, sizeof dist);
        snprintf(line, sizeof line, "%d. %s  (%s)", i + 1, s->instruction, dist);
        GtkWidget *lbl = gtk_label_new(line);
        gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
        gtk_widget_set_halign(lbl, GTK_ALIGN_START);
        gtk_widget_set_margin_start(lbl, 8);
        gtk_widget_set_margin_end(lbl, 8);
        gtk_widget_set_margin_top(lbl, 4);
        gtk_widget_set_margin_bottom(lbl, 4);
        GtkWidget *row = gtk_list_box_row_new();
        gtk_container_add(GTK_CONTAINER(row), lbl);
        gtk_list_box_insert(GTK_LIST_BOX(a->steps_box), row, -1);
    }
    gtk_widget_show_all(a->steps_box);
}

static gboolean route_done_idle(gpointer ud)
{
    RouteDone *m = ud;
    App *a = m->a;
    a->route_pending = FALSE;
    if (m->rc == 0) {
        route_free(&a->route);
        a->route = m->r;
        a->has_pick = FALSE;
        populate_steps_list(a);
        fit_route_view(a);
        set_toast(a, NULL);
    } else {
        route_free(&m->r);
        set_toast(a, "路线规划失败，请重试");
    }
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);
    g_free(m);
    return G_SOURCE_REMOVE;
}

static gpointer route_thread(gpointer ud)
{
    RouteJob *j = ud;
    RouteDone *m = g_new0(RouteDone, 1);
    m->a = j->a;
    m->rc = route_fetch(j->slat, j->slon, j->dlat, j->dlon, j->mode, &m->r);
    g_free(j);
    g_idle_add(route_done_idle, m);
    return NULL;
}

static void start_route_fetch(App *a)
{
    if (!a->has_start || !a->has_dest)
        return;
    a->route_pending = TRUE;
    set_toast(a, "正在规划最优路线…");
    RouteJob *j = g_new(RouteJob, 1);
    *j = (RouteJob){ a, a->slat, a->slon, a->dlat, a->dlon, a->mode };
    g_thread_new("route", route_thread, j);
}

/* IP 定位线程 */
typedef struct {
    App *a;
    double lat, lon;
    char city[64];
    int rc;
} IpGeoMsg;

static gboolean ipgeo_done_idle(gpointer ud)
{
    IpGeoMsg *m = ud;
    App *a = m->a;
    /* 仅当尚未获得 GPS 或网络定位时才使用 IP 城市级兜底 */
    if (m->rc == 0 && a->my_quality < LOC_SRC_IP) {
        a->has_me = TRUE;
        a->my_lat = m->lat;
        a->my_lon = m->lon;
        a->my_accuracy_m = 15000.0;
        a->my_quality = LOC_SRC_IP;
        snprintf(a->my_source, sizeof a->my_source, "IP粗略定位");
        snprintf(a->my_city, sizeof a->my_city, "%s", m->city);
        center_on(a, m->lat, m->lon, 12);
        GpsStatus st;
        gps_listener_get_status(a->gps, &st);
        char msg[256];
        snprintf(msg, sizeof msg, "IP城市级定位: %s (%s)",
                 m->city[0] ? m->city : "粗略区域",
                 st.status_text[0] ? st.status_text : "本机GPS搜星中…");
        set_toast(a, msg);
    }
    g_free(m);
    return G_SOURCE_REMOVE;
}

static gpointer ipgeo_thread(gpointer ud)
{
    App *a = ud;
    IpGeoMsg *m = g_new0(IpGeoMsg, 1);
    m->a = a;
    m->rc = ip_geolocate(&m->lat, &m->lon, m->city, sizeof m->city);
    g_idle_add(ipgeo_done_idle, m);
    return NULL;
}

/* ---------- 底部卡片动作按钮 ---------- */

static void on_pick_set_start(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    if (!a->has_pick) return;
    a->has_start = TRUE;
    a->slat = a->pick_lat;
    a->slon = a->pick_lon;
    snprintf(a->start_name, sizeof a->start_name, "%s", a->pick_name);
    a->has_pick = FALSE;
    if (a->has_dest)
        start_route_fetch(a);
    else
        set_toast(a, "已设起点，再点击或搜索一个终点");
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);
}

static void on_pick_go_here(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    if (!a->has_pick) return;
    a->has_dest = TRUE;
    a->dlat = a->pick_lat;
    a->dlon = a->pick_lon;
    snprintf(a->dest_name, sizeof a->dest_name, "%s", a->pick_name);

    if (!a->has_start) {
        if (a->has_me) {
            a->has_start = TRUE;
            a->slat = a->my_lat;
            a->slon = a->my_lon;
            snprintf(a->start_name, sizeof a->start_name, "我的位置");
        } else {
            a->has_start = TRUE;
            a->slat = a->clat;
            a->slon = a->clon;
            snprintf(a->start_name, sizeof a->start_name, "当前视野中心");
        }
    }
    a->has_pick = FALSE;
    start_route_fetch(a);
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);
}

static void on_pick_close(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    a->has_pick = FALSE;
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);
}

static void on_start_sim_nav(GtkWidget *w, gpointer ud)
{
    (void)w;
    start_navigation((App *)ud, NAV_SIM);
}

static void on_start_real_nav(GtkWidget *w, gpointer ud)
{
    (void)w;
    start_navigation((App *)ud, NAV_REAL);
}

static void on_stop_nav(GtkWidget *w, gpointer ud)
{
    (void)w;
    stop_navigation((App *)ud, TRUE);
}

static void on_toggle_steps(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    a->show_steps = !a->show_steps;
    update_bottom_card(a);
}

static void on_clear_route(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    stop_navigation(a, FALSE);
    a->has_start = a->has_dest = a->has_pick = FALSE;
    a->show_steps = FALSE;
    route_free(&a->route);
    set_toast(a, "已清除路线");
    update_bottom_card(a);
    gtk_widget_queue_draw(a->da);
}

static GtkWidget *make_btn(const char *label, const char *css_class, GCallback cb, App *a)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_style_context_add_class(gtk_widget_get_style_context(b), css_class);
    g_signal_connect(b, "clicked", cb, a);
    return b;
}

static void update_bottom_card(App *a)
{
    gtk_container_foreach(GTK_CONTAINER(a->card_actions),
                          destroy_child_cb, NULL);

    /* 1. 正在导航中 */
    if (a->nav_state != NAV_OFF) {
        char drem[48], trem[48], title[128], sub[384];
        format_dist(a->nav_rem_m, drem, sizeof drem);
        double avg = (a->route.dur_s > 1.0) ? (a->route.dist_m / a->route.dur_s) : 10.0;
        if (avg < 1.0) avg = 1.0;
        format_dur(a->nav_rem_m / avg, trem, sizeof trem);
        snprintf(title, sizeof title, "剩余 %s · 约 %s", drem, trem);
        snprintf(sub, sizeof sub, "前往: %s (%s)",
                 a->dest_name[0] ? a->dest_name : "目的地",
                 a->nav_state == NAV_SIM ? "模拟行驶中" : "等待/接收 GPS 定位");
        gtk_label_set_text(GTK_LABEL(a->card_title), title);
        gtk_label_set_text(GTK_LABEL(a->card_sub), sub);

        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn("退出导航", "btn-danger", G_CALLBACK(on_stop_nav), a),
                           TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn(a->show_steps ? "收起详情" : "路线详情", "btn-secondary",
                                    G_CALLBACK(on_toggle_steps), a),
                           FALSE, FALSE, 0);
        gtk_widget_set_visible(a->steps_scroll, a->show_steps);
        gtk_widget_show_all(a->card_actions);
        gtk_widget_show(a->bottom_card);
        return;
    }

    /* 2. 已选点 (点选地图或搜索结果) */
    if (a->has_pick) {
        char sub[128];
        if (a->has_me) {
            char dist[48];
            format_dist(haversine_m(a->my_lat, a->my_lon, a->pick_lat, a->pick_lon),
                        dist, sizeof dist);
            snprintf(sub, sizeof sub, "距我直线 %s · %.5f, %.5f",
                     dist, a->pick_lat, a->pick_lon);
        } else {
            snprintf(sub, sizeof sub, "坐标 %.5f, %.5f", a->pick_lat, a->pick_lon);
        }
        gtk_label_set_text(GTK_LABEL(a->card_title), a->pick_name);
        gtk_label_set_text(GTK_LABEL(a->card_sub), sub);

        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn("到这里去", "btn-primary", G_CALLBACK(on_pick_go_here), a),
                           TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn("设为起点", "btn-secondary", G_CALLBACK(on_pick_set_start), a),
                           FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn("取消", "btn-secondary", G_CALLBACK(on_pick_close), a),
                           FALSE, FALSE, 0);
        gtk_widget_hide(a->steps_scroll);
        gtk_widget_show_all(a->card_actions);
        gtk_widget_show(a->bottom_card);
        return;
    }

    /* 3. 已规划路线 */
    if (a->route.n > 1) {
        char dist[48], dur[48], title[128], sub[640];
        const char *mstr = (a->route.mode == MODE_DRIVE) ? "驾车"
                         : (a->route.mode == MODE_WALK)  ? "步行" : "骑行";
        format_dist(a->route.dist_m, dist, sizeof dist);
        format_dur(a->route.dur_s, dur, sizeof dur);
        snprintf(title, sizeof title, "%s %s · 约 %s", mstr, dist, dur);
        snprintf(sub, sizeof sub, "%s → %s (%d 步指引 · %s)",
                 a->start_name[0] ? a->start_name : "起点",
                 a->dest_name[0] ? a->dest_name : "终点",
                 a->route.n_steps, a->route.provider);
        gtk_label_set_text(GTK_LABEL(a->card_title), title);
        gtk_label_set_text(GTK_LABEL(a->card_sub), sub);

        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn("模拟导航", "btn-green", G_CALLBACK(on_start_sim_nav), a),
                           TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn("实景导航", "btn-primary", G_CALLBACK(on_start_real_nav), a),
                           TRUE, TRUE, 0);
        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn(a->show_steps ? "收起" : "详情", "btn-secondary",
                                    G_CALLBACK(on_toggle_steps), a),
                           FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(a->card_actions),
                           make_btn("清除", "btn-secondary", G_CALLBACK(on_clear_route), a),
                           FALSE, FALSE, 0);

        gtk_widget_set_visible(a->steps_scroll, a->show_steps);
        gtk_widget_show_all(a->card_actions);
        gtk_widget_show(a->bottom_card);
        return;
    }

    gtk_widget_hide(a->steps_scroll);
    gtk_widget_hide(a->bottom_card);
}

/* ---------- 顶部模式与右侧工具栏按钮 ---------- */

static void on_mode_clicked(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    TravelMode m = (TravelMode)GPOINTER_TO_INT(g_object_get_data(G_OBJECT(w), "mode"));
    if (a->mode == m) return;
    a->mode = m;
    for (int i = 0; i < 3; i++)
        set_btn_active(a->mode_btns[i], "mode-btn-active", i == (int)m);
    if (a->has_start && a->has_dest)
        start_route_fetch(a);
}

static void on_toggle_layer(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    a->sat_mode = !a->sat_mode;
    gtk_button_set_label(GTK_BUTTON(a->btn_layer), a->sat_mode ? "标准" : "卫星");
    set_btn_active(a->btn_layer, "fab-btn-active", a->sat_mode);
    gtk_widget_queue_draw(a->da);
}

static void on_toggle_traffic(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    a->show_traffic = !a->show_traffic;
    set_btn_active(a->btn_traffic, "fab-btn-active", a->show_traffic);
    set_toast(a, a->show_traffic ? "已开启高德实时路况" : "已关闭实时路况");
    gtk_widget_queue_draw(a->da);
}

static void on_prefetch_progress(int done, int total, gboolean finished, gpointer ud)
{
    App *a = ud;
    char msg[128];
    if (finished) {
        a->prefetching = FALSE;
        set_btn_active(a->btn_cache, "fab-btn-active", FALSE);
        snprintf(msg, sizeof msg, "离线缓存完成 (累计 %ld 块瓦片)", tile_cache_count(a->tc));
    } else {
        snprintf(msg, sizeof msg, "正在缓存离线地图… %d/%d", done, total);
    }
    set_toast(a, msg);
}

static void on_cache_area(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    if (a->prefetching) {
        tile_cache_prefetch_cancel(a->tc);
        a->prefetching = FALSE;
        set_btn_active(a->btn_cache, "fab-btn-active", FALSE);
        set_toast(a, "已停止离线缓存");
        return;
    }
    int width = gtk_widget_get_allocated_width(a->da);
    int height = gtk_widget_get_allocated_height(a->da);
    double cx = lon2px(a->clon, a->zoom), cy = lat2px(a->clat, a->zoom);
    double min_lon = px2lon(cx - width / 2.0, a->zoom);
    double max_lon = px2lon(cx + width / 2.0, a->zoom);
    double max_lat = px2lat(cy - height / 2.0, a->zoom);
    double min_lat = px2lat(cy + height / 2.0, a->zoom);
    int zmin = a->zoom;
    int zmax = a->zoom + 2;
    if (zmax > 16) zmax = 16;
    if (zmin > zmax) zmin = zmax;

    a->prefetching = TRUE;
    set_btn_active(a->btn_cache, "fab-btn-active", TRUE);
    set_toast(a, "开始缓存当前视野离线地图…");
    tile_cache_prefetch(a->tc, a->sat_mode ? TILE_SAT : TILE_STD,
                        min_lat, min_lon, max_lat, max_lon,
                        zmin, zmax, on_prefetch_progress, a);
}

static void on_toggle_tts(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    gboolean en = !tts_is_enabled(a->tts);
    tts_set_enabled(a->tts, en);
    gtk_button_set_label(GTK_BUTTON(a->btn_tts), en ? "语音" : "静音");
    set_btn_active(a->btn_tts, "fab-btn-active", en);
    set_toast(a, en ? "语音播报已开启" : "语音播报已静音");
}

static void on_zoom_in(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    a->zoom++;
    clamp_view(a);
    gtk_widget_queue_draw(a->da);
}

static void on_zoom_out(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    a->zoom--;
    clamp_view(a);
    gtk_widget_queue_draw(a->da);
}

static void on_center_me(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    a->follow_me = TRUE;
    a->pending_center_on_gps = TRUE;
    set_btn_active(a->btn_follow, "fab-btn-active", TRUE);

    /* 主动请求本机 ModemManager GPS / GeoClue 刷新定位 */
    gps_listener_request_refresh(a->gps);

    if (a->has_me && a->my_quality >= LOC_SRC_WIFI) {
        a->pending_center_on_gps = FALSE;
        center_on(a, a->my_lat, a->my_lon, a->zoom < 16 ? 16 : a->zoom);
        char msg[160];
        if (a->my_accuracy_m > 0.0)
            snprintf(msg, sizeof msg, "当前位置 · %s (精度约 %.0fm · %.5f, %.5f)",
                     a->my_source[0] ? a->my_source : "精准定位",
                     a->my_accuracy_m, a->my_lat, a->my_lon);
        else
            snprintf(msg, sizeof msg, "当前位置 · %s (%.5f, %.5f)",
                     a->my_source[0] ? a->my_source : "精准定位",
                     a->my_lat, a->my_lon);
        set_toast(a, msg);
        return;
    }

    GpsStatus st;
    gps_listener_get_status(a->gps, &st);
    if (a->has_me) {
        center_on(a, a->my_lat, a->my_lon, a->zoom < 13 ? 13 : a->zoom);
        char msg[256];
        snprintf(msg, sizeof msg, "暂为%s，%s",
                 a->my_source[0] ? a->my_source : "粗略定位",
                 st.status_text[0] ? st.status_text : "正在获取本机GPS…");
        set_toast(a, msg);
    } else {
        set_toast(a, st.status_text[0] ? st.status_text : "正在获取本机 GPS 定位…");
        g_thread_new("ipgeo", ipgeo_thread, a);
    }
}

static void on_entry_clear(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    (void)w;
    gtk_entry_set_text(GTK_ENTRY(a->entry), "");
    gtk_widget_hide(a->results_scroll);
}

/* ---------- UI 构建 ---------- */

static GtkWidget *make_fab(const char *label, GCallback cb, App *a)
{
    GtkWidget *b = gtk_button_new_with_label(label);
    gtk_style_context_add_class(gtk_widget_get_style_context(b), "fab-btn");
    g_signal_connect(b, "clicked", cb, a);
    return b;
}

static void activate(GtkApplication *gtkapp, gpointer ud)
{
    App *a = ud;

    GtkCssProvider *css = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css, APP_CSS, -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(), GTK_STYLE_PROVIDER(css),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    g_object_unref(css);

    a->win = gtk_application_window_new(gtkapp);
    gtk_window_set_title(GTK_WINDOW(a->win), "高德原生导航");
    gtk_window_set_default_size(GTK_WINDOW(a->win), 720, 1480);

    GtkWidget *overlay = gtk_overlay_new();
    gtk_container_add(GTK_CONTAINER(a->win), overlay);

    /* 底层: 全屏地图画布 */
    a->da = gtk_drawing_area_new();
    gtk_widget_set_can_focus(a->da, TRUE);
    gtk_widget_add_events(a->da,
                          GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                          GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
                          GDK_SMOOTH_SCROLL_MASK);
    g_signal_connect(a->da, "draw", G_CALLBACK(on_draw), a);
    g_signal_connect(a->da, "button-press-event", G_CALLBACK(on_button_press), a);
    g_signal_connect(a->da, "motion-notify-event", G_CALLBACK(on_motion), a);
    g_signal_connect(a->da, "button-release-event", G_CALLBACK(on_button_release), a);
    g_signal_connect(a->da, "scroll-event", G_CALLBACK(on_scroll), a);

    GtkGesture *gz = gtk_gesture_zoom_new(a->da);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(gz), GTK_PHASE_CAPTURE);
    g_signal_connect(gz, "scale-changed", G_CALLBACK(on_pinch_scale), a);
    g_signal_connect(gz, "end", G_CALLBACK(on_pinch_end), a);

    gtk_container_add(GTK_CONTAINER(overlay), a->da);

    /* 顶部覆盖层容器: 搜索面板 + 搜索结果 + 导航绿条 HUD */
    GtkWidget *top_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_widget_set_halign(top_box, GTK_ALIGN_FILL);
    gtk_widget_set_valign(top_box, GTK_ALIGN_START);
    gtk_widget_set_margin_top(top_box, 10);
    gtk_widget_set_margin_start(top_box, 10);
    gtk_widget_set_margin_end(top_box, 10);

    /* 搜索卡片 */
    a->search_panel = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->search_panel), "search-card");

    GtkWidget *srow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    a->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(a->entry), "搜地点 / 点地图任意处导航");
    gtk_style_context_add_class(gtk_widget_get_style_context(a->entry), "search-entry");
    g_signal_connect(a->entry, "activate", G_CALLBACK(on_search), a);

    GtkWidget *btn_clr_e = gtk_button_new_with_label("×");
    gtk_style_context_add_class(gtk_widget_get_style_context(btn_clr_e), "mode-btn");
    g_signal_connect(btn_clr_e, "clicked", G_CALLBACK(on_entry_clear), a);

    GtkWidget *btn_go = gtk_button_new_with_label("搜索");
    gtk_style_context_add_class(gtk_widget_get_style_context(btn_go), "btn-primary");
    g_signal_connect(btn_go, "clicked", G_CALLBACK(on_search), a);

    gtk_box_pack_start(GTK_BOX(srow), a->entry, TRUE, TRUE, 2);
    gtk_box_pack_start(GTK_BOX(srow), btn_clr_e, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(srow), btn_go, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(a->search_panel), srow, FALSE, FALSE, 0);

    /* 出行方式切换行: 驾车 / 步行 / 骑行 */
    GtkWidget *mrow = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);
    static const char *mnames[3] = { "驾车", "步行", "骑行" };
    for (int i = 0; i < 3; i++) {
        a->mode_btns[i] = gtk_button_new_with_label(mnames[i]);
        gtk_style_context_add_class(gtk_widget_get_style_context(a->mode_btns[i]), "mode-btn");
        if (i == 0) set_btn_active(a->mode_btns[i], "mode-btn-active", TRUE);
        g_object_set_data(G_OBJECT(a->mode_btns[i]), "mode", GINT_TO_POINTER(i));
        g_signal_connect(a->mode_btns[i], "clicked", G_CALLBACK(on_mode_clicked), a);
        gtk_box_pack_start(GTK_BOX(mrow), a->mode_btns[i], TRUE, TRUE, 0);
    }
    gtk_box_pack_start(GTK_BOX(a->search_panel), mrow, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(top_box), a->search_panel, FALSE, FALSE, 0);

    /* 搜索结果下拉卡片 */
    a->results_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(a->results_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(a->results_scroll), 340);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(a->results_scroll), TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->results_scroll), "results-card");
    a->results_box = gtk_list_box_new();
    gtk_list_box_set_activate_on_single_click(GTK_LIST_BOX(a->results_box), TRUE);
    g_signal_connect(a->results_box, "row-activated", G_CALLBACK(on_result_activated), a);
    gtk_container_add(GTK_CONTAINER(a->results_scroll), a->results_box);
    gtk_box_pack_start(GTK_BOX(top_box), a->results_scroll, FALSE, FALSE, 0);

    /* 高德风格绿色导航 HUD */
    a->nav_hud = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->nav_hud), "nav-hud");
    a->nav_icon_da = gtk_drawing_area_new();
    gtk_widget_set_size_request(a->nav_icon_da, 58, 58);
    g_signal_connect(a->nav_icon_da, "draw", G_CALLBACK(on_draw_nav_icon), a);

    GtkWidget *nav_txt = gtk_box_new(GTK_ORIENTATION_VERTICAL, 2);
    a->nav_dist_lbl = gtk_label_new("沿道路行驶");
    gtk_widget_set_halign(a->nav_dist_lbl, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->nav_dist_lbl), "nav-dist");

    a->nav_inst_lbl = gtk_label_new("");
    gtk_label_set_line_wrap(GTK_LABEL(a->nav_inst_lbl), TRUE);
    gtk_widget_set_halign(a->nav_inst_lbl, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->nav_inst_lbl), "nav-inst");

    a->nav_sub_lbl = gtk_label_new("");
    gtk_widget_set_halign(a->nav_sub_lbl, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->nav_sub_lbl), "nav-sub");

    gtk_box_pack_start(GTK_BOX(nav_txt), a->nav_dist_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(nav_txt), a->nav_inst_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(nav_txt), a->nav_sub_lbl, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(a->nav_hud), a->nav_icon_da, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(a->nav_hud), nav_txt, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(top_box), a->nav_hud, FALSE, FALSE, 0);

    /* 轻量 Toast 提示 */
    a->toast_lbl = gtk_label_new("");
    gtk_widget_set_halign(a->toast_lbl, GTK_ALIGN_CENTER);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->toast_lbl), "toast");
    gtk_box_pack_start(GTK_BOX(top_box), a->toast_lbl, FALSE, FALSE, 2);

    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), top_box);
    gtk_overlay_set_overlay_pass_through(GTK_OVERLAY(overlay), top_box, FALSE);

    /* 右侧浮动按钮列 */
    GtkWidget *fab_col = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_halign(fab_col, GTK_ALIGN_END);
    gtk_widget_set_valign(fab_col, GTK_ALIGN_CENTER);
    gtk_widget_set_margin_end(fab_col, 10);

    a->btn_layer   = make_fab("卫星", G_CALLBACK(on_toggle_layer), a);
    a->btn_traffic = make_fab("路况", G_CALLBACK(on_toggle_traffic), a);
    a->btn_cache   = make_fab("缓存", G_CALLBACK(on_cache_area), a);
    a->btn_tts     = make_fab("语音", G_CALLBACK(on_toggle_tts), a);
    set_btn_active(a->btn_tts, "fab-btn-active", TRUE);
    GtkWidget *btn_zi = make_fab("＋", G_CALLBACK(on_zoom_in), a);
    GtkWidget *btn_zo = make_fab("－", G_CALLBACK(on_zoom_out), a);
    a->btn_follow  = make_fab("定位", G_CALLBACK(on_center_me), a);

    gtk_box_pack_start(GTK_BOX(fab_col), a->btn_layer, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fab_col), a->btn_traffic, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fab_col), a->btn_cache, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fab_col), a->btn_tts, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fab_col), btn_zi, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fab_col), btn_zo, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(fab_col), a->btn_follow, FALSE, FALSE, 0);
    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), fab_col);

    /* 底部浮动卡片 */
    a->bottom_card = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_widget_set_halign(a->bottom_card, GTK_ALIGN_FILL);
    gtk_widget_set_valign(a->bottom_card, GTK_ALIGN_END);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->bottom_card), "bottom-card");

    a->card_title = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->card_title), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(a->card_title, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->card_title), "card-title");

    a->card_sub = gtk_label_new("");
    gtk_label_set_ellipsize(GTK_LABEL(a->card_sub), PANGO_ELLIPSIZE_END);
    gtk_widget_set_halign(a->card_sub, GTK_ALIGN_START);
    gtk_style_context_add_class(gtk_widget_get_style_context(a->card_sub), "card-sub");

    a->card_actions = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 8);

    a->steps_scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(a->steps_scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_max_content_height(GTK_SCROLLED_WINDOW(a->steps_scroll), 240);
    gtk_scrolled_window_set_propagate_natural_height(GTK_SCROLLED_WINDOW(a->steps_scroll), TRUE);
    a->steps_box = gtk_list_box_new();
    gtk_container_add(GTK_CONTAINER(a->steps_scroll), a->steps_box);

    gtk_box_pack_start(GTK_BOX(a->bottom_card), a->card_title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(a->bottom_card), a->card_sub, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(a->bottom_card), a->card_actions, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(a->bottom_card), a->steps_scroll, FALSE, FALSE, 0);

    gtk_overlay_add_overlay(GTK_OVERLAY(overlay), a->bottom_card);

    gtk_window_maximize(GTK_WINDOW(a->win));
    gtk_widget_show_all(a->win);
    gtk_widget_hide(a->results_scroll);
    gtk_widget_hide(a->nav_hud);
    gtk_widget_hide(a->bottom_card);
    gtk_widget_hide(a->toast_lbl);
    /* 启动默认焦点给地图画布, 避免自动弹出屏幕虚拟键盘遮挡地图 */
    gtk_widget_grab_focus(a->da);

    /* 启动自动定位 */
    if (!a->has_me)
        g_thread_new("ipgeo", ipgeo_thread, a);
}

int main(int argc, char **argv)
{
    tile_global_init();

    App a = { 0 };
    a.clat = 23.1291;   /* 默认广州 (GCJ-02), 启动后 IP/GPS 自动刷新 */
    a.clon = 113.2644;
    a.zoom = 13;
    a.my_bearing = -1.0;
    a.pinch_last = 1.0;

    if (argc >= 3) {
        a.clat = strtod(argv[1], NULL);
        a.clon = strtod(argv[2], NULL);
        a.has_me = TRUE;
        a.my_lat = a.clat;
        a.my_lon = a.clon;
        a.my_quality = LOC_SRC_GPS;
        snprintf(a.my_source, sizeof a.my_source, "指定坐标");
    }
    if (argc >= 4)
        a.zoom = atoi(argv[3]);

    char db_path[512];
    const char *home = getenv("HOME");
    snprintf(db_path, sizeof db_path, "%s/.cache/gmap/tiles.db", home ? home : ".");
    a.tc = tile_cache_new(db_path, on_tile_ready, &a);
    a.tts = tts_new();
    a.gps = gps_listener_start(5001, on_gps_fix, &a);

    GtkApplication *app = gtk_application_new("org.local.gmap",
                                              G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), &a);
    int rc = g_application_run(G_APPLICATION(app), 1, argv);

    stop_navigation(&a, FALSE);
    g_object_unref(app);
    gps_listener_stop(a.gps);
    tts_free(a.tts);
    places_free(a.places, a.n_places);
    route_free(&a.route);
    tile_cache_free(a.tc);
    tile_global_cleanup();
    return rc;
}
