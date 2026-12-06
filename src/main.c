#include <gtk/gtk.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "tile.h"
#include "search.h"

typedef struct {
    GtkWidget *win, *da, *entry, *results, *status;
    double clat, clon;
    int zoom;
    TileCache *tc;
    gboolean has_start, has_dest;
    double slat, slon, dlat, dlon;
    Route route;               /* route.n == 0 表示无路线 */
    gboolean route_pending;
    Place *places;             /* 上一次搜索结果,App 持有 */
    int n_places;
    /* 拖拽 */
    gboolean dragging;
    double drag_x, drag_y;
    gdouble pinch_last;
} App;

/* ---------- Web Mercator ---------- */

static double lon2px(double lon, int z)
{
    return (lon + 180.0) / 360.0 * (256.0 * (1 << z));
}

static double lat2px(double lat, int z)
{
    double l = lat * M_PI / 180.0;
    return (1.0 - asinh(tan(l)) / M_PI) / 2.0 * (256.0 * (1 << z));
}

static double px2lon(double x, int z)
{
    return x / (256.0 * (1 << z)) * 360.0 - 180.0;
}

static double px2lat(double y, int z)
{
    double n = 256.0 * (1 << z);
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

/* ---------- 绘制 ---------- */

static void draw_tile(cairo_t *cr, App *a, int z, int tx, int ty,
                      double dx, double dy)
{
    GdkPixbuf *pb = tile_cache_get(a->tc, z, tx, ty);
    if (pb) {
        gdk_cairo_set_source_pixbuf(cr, pb, dx, dy);
        cairo_paint(cr);
        g_object_unref(pb);
    } else {
        cairo_set_source_rgb(cr, 0.82, 0.82, 0.80);
        cairo_rectangle(cr, dx, dy, 256, 256);
        cairo_fill(cr);
    }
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

    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    for (int ty = ty0; ty <= ty1; ty++) {
        for (int tx = tx0; tx <= tx1; tx++) {
            int wx = tx & max_t;   /* 经度环绕;纬度越界仍画灰 */
            double dx = tx * 256.0 - px0, dy = ty * 256.0 - py0;
            if (ty < 0 || ty > max_t) {
                cairo_set_source_rgb(cr, 0.9, 0.9, 0.9);
                cairo_rectangle(cr, dx, dy, 256, 256);
                cairo_fill(cr);
                continue;
            }
            draw_tile(cr, a, z, wx, ty, dx, dy);
        }
    }

    /* 路线 */
    if (a->route.n > 1) {
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        cairo_set_line_width(cr, 9);
        cairo_set_source_rgba(cr, 1, 1, 1, 0.6);
        for (int pass = 0; pass < 2; pass++) {
            cairo_new_path(cr);
            for (int i = 0; i < a->route.n; i++) {
                double x = lon2px(a->route.lons[i], z) - px0;
                double y = lat2px(a->route.lats[i], z) - py0;
                if (i == 0)
                    cairo_move_to(cr, x, y);
                else
                    cairo_line_to(cr, x, y);
            }
            cairo_stroke(cr);
            cairo_set_line_width(cr, 5);
            cairo_set_source_rgb(cr, 0.20, 0.42, 0.92);
        }
    }

    /* 标记 */
    struct { gboolean has; double lat, lon; double r, g, b; } mk[2] = {
        { a->has_start, a->slat, a->slon, 0.1, 0.75, 0.2 },
        { a->has_dest, a->dlat, a->dlon, 0.9, 0.15, 0.15 },
    };
    for (int i = 0; i < 2; i++) {
        if (!mk[i].has)
            continue;
        double x = lon2px(mk[i].lon, z) - px0;
        double y = lat2px(mk[i].lat, z) - py0;
        cairo_arc(cr, x, y, 9, 0, 2 * M_PI);
        cairo_set_source_rgb(cr, mk[i].r, mk[i].g, mk[i].b);
        cairo_fill_preserve(cr);
        cairo_set_source_rgb(cr, 1, 1, 1);
        cairo_set_line_width(cr, 2.5);
        cairo_stroke(cr);
    }

    /* 归属信息,OSM 瓦片政策要求 */
    cairo_set_source_rgba(cr, 0, 0, 0, 0.55);
    cairo_rectangle(cr, 4, height - 18, 210, 14);
    cairo_fill(cr);
    cairo_set_source_rgba(cr, 1, 1, 1, 0.9);
    cairo_set_font_size(cr, 10);
    cairo_move_to(cr, 8, height - 7);
    cairo_show_text(cr, "map data © OpenStreetMap contributors");
    return FALSE;
}

static void tile_ready(int z, int x, int y, GdkPixbuf *pb, gpointer ud)
{
    App *a = ud;
    if (pb)
        gtk_widget_queue_draw(a->da);
    (void)z; (void)x; (void)y;
}

/* ---------- 交互 ---------- */

static gboolean on_button_press(GtkWidget *w, GdkEventButton *e, gpointer ud)
{
    App *a = ud;
    if (e->button == 1) {
        a->dragging = TRUE;
        a->drag_x = e->x;
        a->drag_y = e->y;
    }
    return FALSE;
}

static gboolean on_motion(GtkWidget *w, GdkEventMotion *e, gpointer ud)
{
    App *a = ud;
    if (!a->dragging)
        return FALSE;
    double dx = e->x - a->drag_x, dy = e->y - a->drag_y;
    a->drag_x = e->x;
    a->drag_y = e->y;
    double cx = lon2px(a->clon, a->zoom), cy = lat2px(a->clat, a->zoom);
    a->clon = px2lon(cx - dx, a->zoom);
    a->clat = px2lat(cy - dy, a->zoom);
    clamp_view(a);
    gtk_widget_queue_draw(a->da);
    return TRUE;
}

static gboolean on_button_release(GtkWidget *w, GdkEventButton *e, gpointer ud)
{
    ((App *)ud)->dragging = FALSE;
    return FALSE;
}

static gboolean on_scroll(GtkWidget *w, GdkEventScroll *e, gpointer ud)
{
    App *a = ud;
    if (e->direction == GDK_SCROLL_UP || e->direction == GDK_SCROLL_RIGHT)
        a->zoom++;
    else if (e->direction == GDK_SCROLL_DOWN || e->direction == GDK_SCROLL_LEFT)
        a->zoom--;
    clamp_view(a);
    gtk_widget_queue_draw(a->da);
    return TRUE;
}

static void on_pinch_scale(GtkGestureZoom *g, gdouble scale, gpointer ud)
{
    App *a = ud;
    if (scale > a->pinch_last * 1.25) {
        a->zoom++;
        a->pinch_last = scale;
    } else if (scale < a->pinch_last * 0.8) {
        a->zoom--;
        a->pinch_last = scale;
    }
    clamp_view(a);
    gtk_widget_queue_draw(a->da);
}

static void on_pinch_end(GtkGestureZoom *g, GdkEventSequence *s, gpointer ud)
{
    ((App *)ud)->pinch_last = 1.0;
}

/* ---------- 搜索与路线 ---------- */

typedef struct {
    App *a;
    char *query;
} SearchJob;

typedef struct {
    App *a;
    Place *places;
    int n, rc;
} SearchDone;

static gboolean search_done_idle(gpointer ud)
{
    SearchDone *m = ud;
    App *a = m->a;
    gtk_widget_set_sensitive(a->entry, TRUE);
    if (m->rc == 0) {
        places_free(a->places, a->n_places);
        a->places = m->places;
        a->n_places = m->n;
        gtk_container_foreach(GTK_CONTAINER(a->results),
                              (GtkCallback)gtk_widget_destroy, NULL);
        for (int i = 0; i < a->n_places; i++) {
            GtkWidget *row = gtk_list_box_row_new();
            GtkWidget *lbl = gtk_label_new(a->places[i].name);
            gtk_label_set_ellipsize(GTK_LABEL(lbl), PANGO_ELLIPSIZE_END);
            gtk_label_set_line_wrap(GTK_LABEL(lbl), TRUE);
            gtk_widget_set_halign(lbl, GTK_ALIGN_START);
            gtk_widget_set_margin_start(lbl, 6);
            gtk_widget_set_margin_end(lbl, 6);
            gtk_container_add(GTK_CONTAINER(row), lbl);
            g_object_set_data(G_OBJECT(row), "idx", GINT_TO_POINTER(i));
            gtk_list_box_insert(GTK_LIST_BOX(a->results), row, -1);
        }
        gtk_widget_show_all(a->results);
        gtk_label_set_text(GTK_LABEL(a->status),
                           a->n_places ? "点击结果:第一次设起点,第二次设终点"
                                        : "无搜索结果");
    } else {
        places_free(m->places, m->n);
        gtk_label_set_text(GTK_LABEL(a->status), "搜索失败(网络?)");
    }
    g_free(m);
    return G_SOURCE_REMOVE;
}

static gpointer search_thread(gpointer ud)
{
    SearchJob *j = ud;
    SearchDone *m = g_new0(SearchDone, 1);
    m->a = j->a;
    m->rc = search_places(j->query, &m->places, &m->n);
    g_free(j->query);
    g_free(j);
    g_idle_add(search_done_idle, m);
    return NULL;
}

static void on_search(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    const char *q = gtk_entry_get_text(GTK_ENTRY(a->entry));
    if (!q || !*q)
        return;
    gtk_widget_set_sensitive(a->entry, FALSE);
    gtk_label_set_text(GTK_LABEL(a->status), "搜索中…");
    SearchJob *j = g_new(SearchJob, 1);
    *j = (SearchJob){ a, g_strdup(q) };
    g_thread_new("search", search_thread, j);
}

typedef struct {
    App *a;
    Route r;
    int rc;
} RouteDone;

typedef struct {
    App *a;
} RouteJob;

static gboolean route_done_idle(gpointer ud)
{
    RouteDone *m = ud;
    m->a->route_pending = FALSE;
    if (m->rc == 0) {
        m->a->route = m->r;
        char buf[128];
        int mins = (int)(m->r.dur_s / 60.0);
        snprintf(buf, sizeof buf, "%.1f km · 约%d分钟",
                 m->r.dist_m / 1000.0, mins);
        gtk_label_set_text(GTK_LABEL(m->a->status), buf);
    } else {
        route_free(&m->r);
        gtk_label_set_text(GTK_LABEL(m->a->status), "路线规划失败");
    }
    gtk_widget_queue_draw(m->a->da);
    g_free(m);
    return G_SOURCE_REMOVE;
}

static gpointer route_thread(gpointer ud)
{
    RouteJob *j = ud;
    RouteDone *m = g_new(RouteDone, 1);
    m->a = j->a;
    m->rc = route_fetch(j->a->slat, j->a->slon, j->a->dlat, j->a->dlon, &m->r);
    g_free(j);
    g_idle_add(route_done_idle, m);
    return NULL;
}

static void activate_place(App *a, const Place *p);

static void on_result_activated(GtkListBox *box, GtkListBoxRow *row, gpointer ud)
{
    App *a = ud;
    int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(row), "idx"));
    if (idx < 0 || idx >= a->n_places)
        return;
    activate_place(a, &a->places[idx]);
}

static void clear_route(App *a)
{
    route_free(&a->route);
    a->route.n = 0;
}

static void activate_place(App *a, const Place *p)
{
    if (!a->has_start || a->has_dest) {
        /* 重新开始:新点击成为起点 */
        a->has_start = TRUE;
        a->slat = p->lat;
        a->slon = p->lon;
        a->has_dest = FALSE;
        clear_route(a);
        center_on(a, p->lat, p->lon, a->zoom < 13 ? 14 : a->zoom);
        gtk_label_set_text(GTK_LABEL(a->status),
                           "已设起点,再点一个结果设终点");
    } else {
        a->has_dest = TRUE;
        a->dlat = p->lat;
        a->dlon = p->lon;
        clear_route(a);
        a->route_pending = TRUE;
        gtk_label_set_text(GTK_LABEL(a->status), "路线规划中…");
        RouteJob *j = g_new(RouteJob, 1);
        j->a = a;
        g_thread_new("route", route_thread, j);
    }
    gtk_widget_queue_draw(a->da);
}

static void on_clear(GtkWidget *w, gpointer ud)
{
    App *a = ud;
    a->has_start = a->has_dest = FALSE;
    clear_route(a);
    gtk_label_set_text(GTK_LABEL(a->status), "已清除");
    gtk_widget_queue_draw(a->da);
}

/* ---------- UI ---------- */

static void activate(GtkApplication *gtkapp, gpointer ud)
{
    App *a = ud;
    a->win = gtk_application_window_new(gtkapp);
    gtk_window_set_title(GTK_WINDOW(a->win), "GMap");
    gtk_window_set_default_size(GTK_WINDOW(a->win), 420, 760);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    GtkWidget *top = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    a->entry = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(a->entry), "搜索地点,如:北京西站");
    gtk_entry_set_width_chars(GTK_ENTRY(a->entry), 18);
    GtkWidget *btn = gtk_button_new_with_label("搜");
    GtkWidget *clr = gtk_button_new_with_label("清除");
    gtk_box_pack_start(GTK_BOX(top), a->entry, TRUE, TRUE, 4);
    gtk_box_pack_start(GTK_BOX(top), btn, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(top), clr, FALSE, FALSE, 4);
    gtk_box_pack_start(GTK_BOX(box), top, FALSE, FALSE, 4);

    a->results = gtk_list_box_new();
    gtk_widget_set_size_request(a->results, -1, 90);
    gtk_box_pack_start(GTK_BOX(box), a->results, FALSE, FALSE, 0);

    a->da = gtk_drawing_area_new();
    gtk_widget_set_size_request(a->da, 200, 200);
    gtk_box_pack_start(GTK_BOX(box), a->da, TRUE, TRUE, 0);

    a->status = gtk_label_new("拖动平移 · 滚轮/双指缩放");
    gtk_widget_set_halign(a->status, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), a->status, FALSE, FALSE, 2);

    gtk_container_add(GTK_CONTAINER(a->win), box);

    g_signal_connect(a->da, "draw", G_CALLBACK(on_draw), a);
    g_signal_connect(a->da, "button-press-event", G_CALLBACK(on_button_press), a);
    g_signal_connect(a->da, "motion-notify-event", G_CALLBACK(on_motion), a);
    g_signal_connect(a->da, "button-release-event", G_CALLBACK(on_button_release), a);
    g_signal_connect(a->da, "scroll-event", G_CALLBACK(on_scroll), a);
    gtk_widget_add_events(a->da, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                 GDK_POINTER_MOTION_MASK | GDK_SCROLL_MASK |
                                 GDK_SMOOTH_SCROLL_MASK);

    GtkGesture *gz = gtk_gesture_zoom_new(a->da);
    gtk_event_controller_set_propagation_phase(GTK_EVENT_CONTROLLER(gz),
                                               GTK_PHASE_CAPTURE);
    g_signal_connect(gz, "scale-changed", G_CALLBACK(on_pinch_scale), a);
    g_signal_connect(gz, "end", G_CALLBACK(on_pinch_end), a);

    g_signal_connect(btn, "clicked", G_CALLBACK(on_search), a);
    g_signal_connect(a->entry, "activate", G_CALLBACK(on_search), a);
    g_signal_connect(clr, "clicked", G_CALLBACK(on_clear), a);
    g_signal_connect(a->results, "row-activated",
                     G_CALLBACK(on_result_activated), a);

    gtk_widget_show_all(a->win);
}

int main(int argc, char **argv)
{
    App a = { 0 };
    a.clat = 39.9042;   /* 默认北京 */
    a.clon = 116.4074;
    a.zoom = 12;
    a.pinch_last = 1.0;
    if (argc >= 3) {
        a.clat = strtod(argv[1], NULL);
        a.clon = strtod(argv[2], NULL);
    }
    if (argc >= 4)
        a.zoom = atoi(argv[3]);

    char cache[512];
    const char *home = getenv("HOME");
    snprintf(cache, sizeof cache, "%s/.cache/gmap-tiles", home ? home : ".");
    a.tc = tile_cache_new(cache, tile_ready, &a);

    GtkApplication *app = gtk_application_new("org.local.gmap",
                                             G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), &a);
    int rc = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    places_free(a.places, a.n_places);
    route_free(&a.route);
    tile_cache_free(a.tc);
    return rc;
}
