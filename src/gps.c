#include "gps.h"
#include "coord.h"
#include <arpa/inet.h>
#include <gio/gio.h>
#include <math.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>

struct GpsListener {
    int sock;
    int port;
    gint stop;
    gint refresh_req;
    GThread *udp_thread;
#ifdef __linux__
    GThread *native_thread;
#endif
    GpsCallback cb;
    gpointer user;

    GMutex status_lock;
    GpsStatus status;
};

typedef struct {
    GpsCallback cb;
    gpointer user;
    GpsFix fix;
} GpsIdleMsg;

static gboolean gps_idle(gpointer ud)
{
    GpsIdleMsg *m = ud;
    if (m->cb)
        m->cb(&m->fix, m->user);
    g_free(m);
    return G_SOURCE_REMOVE;
}

static void emit_fix(GpsListener *g, const GpsFix *fix)
{
    if (!g || !fix || !fix->valid || g_atomic_int_get(&g->stop))
        return;
    GpsIdleMsg *m = g_new(GpsIdleMsg, 1);
    *m = (GpsIdleMsg){ g->cb, g->user, *fix };
    g_idle_add(gps_idle, m);
}

static double nmea_to_deg(const char *s, char hemi)
{
    if (!s || !*s) return 0.0;
    double v = strtod(s, NULL);
    int deg = (int)(v / 100.0);
    double mins = v - deg * 100.0;
    double dec = deg + mins / 60.0;
    if (hemi == 'S' || hemi == 'W') dec = -dec;
    return dec;
}

typedef struct {
    int sv_gp, sv_gl, sv_ga, sv_gb;
    int sats_used;
    char utc[16];
    gboolean got_nmea;
} NmeaStats;

static int parse_nmea_line(const char *line, const char *src_name, GpsFix *out, NmeaStats *stats)
{
    memset(out, 0, sizeof *out);
    out->bearing = -1.0;
    out->accuracy_m = -1.0;
    out->satellites = -1;

    if (!line || line[0] != '$')
        return -1;

    char copy[256];
    snprintf(copy, sizeof copy, "%s", line);
    char *star = strchr(copy, '*');
    if (star) *star = '\0';

    char *f[24] = { 0 };
    int nf = 0;
    char *p = copy;
    while (p && nf < 24) {
        f[nf++] = p;
        char *c = strchr(p, ',');
        if (c) { *c = '\0'; p = c + 1; }
        else break;
    }
    if (nf < 3)
        return -1;

    if (stats)
        stats->got_nmea = TRUE;

    /* GSV: 统计各星座可见卫星总数 */
    if (strstr(f[0], "GSV") != NULL && nf >= 4) {
        int sv = atoi(f[3]);
        if (stats && sv >= 0 && sv < 100) {
            if (strncmp(f[0], "$GP", 3) == 0)      stats->sv_gp = sv;
            else if (strncmp(f[0], "$GL", 3) == 0) stats->sv_gl = sv;
            else if (strncmp(f[0], "$GA", 3) == 0) stats->sv_ga = sv;
            else if (strncmp(f[0], "$GB", 3) == 0 || strncmp(f[0], "$BD", 3) == 0) stats->sv_gb = sv;
        }
        return -1;
    }

    /* RMC ($GPRMC / $GNRMC / $GARMC) */
    if (nf >= 9 && strstr(f[0], "RMC") != NULL) {
        if (stats && f[1][0])
            snprintf(stats->utc, sizeof stats->utc, "%.10s", f[1]);
        if (f[2][0] != 'A') return -1;
        double wlat = nmea_to_deg(f[3], f[4][0]);
        double wlon = nmea_to_deg(f[5], f[6][0]);
        if (fabs(wlat) < 0.0001 && fabs(wlon) < 0.0001) return -1;
        wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
        out->speed_mps = strtod(f[7], NULL) * 0.514444;
        if (f[8][0]) out->bearing = strtod(f[8], NULL);
        out->accuracy_m = 10.0;
        out->quality = LOC_SRC_GPS;
        out->valid = TRUE;
        snprintf(out->source, sizeof out->source, "%s", src_name);
        return 0;
    }

    /* GGA ($GPGGA / $GNGGA / $GAGGA) */
    if (nf >= 9 && strstr(f[0], "GGA") != NULL) {
        if (stats && f[1][0])
            snprintf(stats->utc, sizeof stats->utc, "%.10s", f[1]);
        int fixq = atoi(f[6]);
        int sats = atoi(f[7]);
        if (stats && sats >= 0)
            stats->sats_used = sats;
        if (fixq <= 0) return -1;
        double wlat = nmea_to_deg(f[2], f[3][0]);
        double wlon = nmea_to_deg(f[4], f[5][0]);
        if (fabs(wlat) < 0.0001 && fabs(wlon) < 0.0001) return -1;
        wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
        double hdop = f[8][0] ? strtod(f[8], NULL) : 0.0;
        out->accuracy_m = (hdop > 0.1 && hdop < 50.0) ? (hdop * 5.0) : 12.0;
        out->satellites = sats;
        out->quality = LOC_SRC_GPS;
        out->valid = TRUE;
        snprintf(out->source, sizeof out->source, "%s", src_name);
        return 0;
    }

    /* GNS ($GNGNS) */
    if (nf >= 9 && strstr(f[0], "GNS") != NULL) {
        if (stats && f[1][0])
            snprintf(stats->utc, sizeof stats->utc, "%.10s", f[1]);
        /* mode indicator: any char != 'N' means valid fix */
        gboolean has_fix = FALSE;
        for (const char *m = f[6]; *m; m++) {
            if (*m != 'N') { has_fix = TRUE; break; }
        }
        int sats = atoi(f[7]);
        if (stats && sats > stats->sats_used)
            stats->sats_used = sats;
        if (!has_fix) return -1;
        double wlat = nmea_to_deg(f[2], f[3][0]);
        double wlon = nmea_to_deg(f[4], f[5][0]);
        if (fabs(wlat) < 0.0001 && fabs(wlon) < 0.0001) return -1;
        wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
        double hdop = f[8][0] ? strtod(f[8], NULL) : 0.0;
        out->accuracy_m = (hdop > 0.1 && hdop < 50.0) ? (hdop * 5.0) : 12.0;
        out->satellites = sats;
        out->quality = LOC_SRC_GPS;
        out->valid = TRUE;
        snprintf(out->source, sizeof out->source, "%s", src_name);
        return 0;
    }

    return -1;
}

static int parse_nmea_or_csv(const char *line, GpsFix *out)
{
    if (line && line[0] == '$')
        return parse_nmea_line(line, "UDP/NMEA", out, NULL);

    memset(out, 0, sizeof *out);
    out->bearing = -1.0;
    out->accuracy_m = 10.0;
    out->satellites = -1;

    /* 简易 CSV 格式: "lat,lon[,speed_mps[,bearing]]" (WGS-84) */
    double wlat = 0, wlon = 0, spd = 0, brg = -1.0;
    int got = sscanf(line, "%lf,%lf,%lf,%lf", &wlat, &wlon, &spd, &brg);
    if (got >= 2 && wlat >= -90.0 && wlat <= 90.0 && wlon >= -180.0 && wlon <= 180.0) {
        wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
        out->speed_mps = (got >= 3) ? spd : 0.0;
        out->bearing = (got >= 4) ? brg : -1.0;
        out->quality = LOC_SRC_GPS;
        out->valid = TRUE;
        snprintf(out->source, sizeof out->source, "外部GPS");
        return 0;
    }
    return -1;
}

/* ---------- UDP:5001 外部 GPS 线程 ---------- */

static gpointer gps_udp_thread(gpointer ud)
{
    GpsListener *g = ud;
    char buf[1024];

    while (!g_atomic_int_get(&g->stop)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(g->sock, &rfds);
        struct timeval tv = { 0, 500000 };
        int r = select(g->sock + 1, &rfds, NULL, NULL, &tv);
        if (r <= 0)
            continue;
        ssize_t n = recvfrom(g->sock, buf, sizeof(buf) - 1, 0, NULL, NULL);
        if (n <= 0)
            continue;
        buf[n] = '\0';

        char *saveptr = NULL;
        for (char *line = strtok_r(buf, "\r\n", &saveptr);
             line;
             line = strtok_r(NULL, "\r\n", &saveptr)) {
            GpsFix fix;
            if (parse_nmea_or_csv(line, &fix) == 0)
                emit_fix(g, &fix);
        }
    }
    return NULL;
}

/* ---------- Linux 本机 ModemManager + GeoClue2 D-Bus 定位线程 ---------- */

#ifdef __linux__

#define MM_LOC_SOURCE_3GPP_LAC_CI (1u << 0)
#define MM_LOC_SOURCE_GPS_RAW     (1u << 1)
#define MM_LOC_SOURCE_GPS_NMEA    (1u << 2)

static char *mm_find_modem_path(GDBusConnection *bus)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus,
        "org.freedesktop.ModemManager1",
        "/org/freedesktop/ModemManager1",
        "org.freedesktop.DBus.ObjectManager",
        "GetManagedObjects",
        NULL,
        G_VARIANT_TYPE("(a{oa{sa{sv}}})"),
        G_DBUS_CALL_FLAGS_NONE,
        3000, NULL, NULL);
    if (!res)
        return NULL;

    char *found = NULL;
    GVariantIter *obj_iter = NULL;
    g_variant_get(res, "(a{oa{sa{sv}}})", &obj_iter);
    const char *obj_path = NULL;
    GVariant *ifaces = NULL;
    while (g_variant_iter_loop(obj_iter, "{&o@a{sa{sv}}}", &obj_path, &ifaces)) {
        GVariant *loc_props = g_variant_lookup_value(
            ifaces, "org.freedesktop.ModemManager1.Modem.Location", G_VARIANT_TYPE("a{sv}"));
        if (loc_props) {
            found = g_strdup(obj_path);
            g_variant_unref(loc_props);
            g_variant_unref(ifaces);
            break;
        }
    }
    g_variant_iter_free(obj_iter);
    g_variant_unref(res);
    return found;
}

static guint32 mm_get_enabled_sources(GDBusConnection *bus, const char *modem_path)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus,
        "org.freedesktop.ModemManager1",
        modem_path,
        "org.freedesktop.DBus.Properties",
        "Get",
        g_variant_new("(ss)", "org.freedesktop.ModemManager1.Modem.Location", "Enabled"),
        G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE,
        2000, NULL, NULL);
    if (!res)
        return 0;
    GVariant *val = NULL;
    g_variant_get(res, "(v)", &val);
    guint32 enabled = g_variant_get_uint32(val);
    g_variant_unref(val);
    g_variant_unref(res);
    return enabled;
}

static gboolean mm_setup_gps(GDBusConnection *bus, const char *modem_path,
                             guint32 sources, gboolean signal_loc)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus,
        "org.freedesktop.ModemManager1",
        modem_path,
        "org.freedesktop.ModemManager1.Modem.Location",
        "Setup",
        g_variant_new("(ub)", sources, signal_loc),
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        5000, NULL, NULL);
    if (!res)
        return FALSE;
    g_variant_unref(res);
    return TRUE;
}

static void mm_set_refresh_rate(GDBusConnection *bus, const char *modem_path, guint32 secs)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus,
        "org.freedesktop.ModemManager1",
        modem_path,
        "org.freedesktop.ModemManager1.Modem.Location",
        "SetGpsRefreshRate",
        g_variant_new("(u)", secs),
        NULL,
        G_DBUS_CALL_FLAGS_NONE,
        2000, NULL, NULL);
    if (res)
        g_variant_unref(res);
}

static void mm_poll_location(GpsListener *g, GDBusConnection *bus, const char *modem_path)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus,
        "org.freedesktop.ModemManager1",
        modem_path,
        "org.freedesktop.ModemManager1.Modem.Location",
        "GetLocation",
        NULL,
        G_VARIANT_TYPE("(a{uv})"),
        G_DBUS_CALL_FLAGS_NONE,
        2000, NULL, NULL);
    if (!res)
        return;

    GVariantIter *iter = NULL;
    g_variant_get(res, "(a{uv})", &iter);

    guint32 src_id = 0;
    GVariant *val = NULL;
    GpsFix best = { 0 };
    NmeaStats stats = { 0 };

    while (g_variant_iter_loop(iter, "{uv}", &src_id, &val)) {
        if (src_id == MM_LOC_SOURCE_GPS_RAW && g_variant_is_of_type(val, G_VARIANT_TYPE("a{sv}"))) {
            double wlat = 0.0, wlon = 0.0;
            gboolean has_lat = g_variant_lookup(val, "latitude", "d", &wlat);
            gboolean has_lon = g_variant_lookup(val, "longitude", "d", &wlon);
            if (has_lat && has_lon && (fabs(wlat) > 0.0001 || fabs(wlon) > 0.0001)) {
                memset(&best, 0, sizeof best);
                wgs84_to_gcj02(wlat, wlon, &best.lat, &best.lon);
                best.bearing = -1.0;
                best.accuracy_m = 10.0;
                best.satellites = -1;
                best.quality = LOC_SRC_GPS;
                best.valid = TRUE;
                snprintf(best.source, sizeof best.source, "本机GPS");
            }
        } else if (src_id == MM_LOC_SOURCE_GPS_NMEA && g_variant_is_of_type(val, G_VARIANT_TYPE_STRING)) {
            const char *nmea_str = g_variant_get_string(val, NULL);
            if (nmea_str && *nmea_str) {
                char *dup = g_strdup(nmea_str);
                char *saveptr = NULL;
                for (char *line = strtok_r(dup, "\r\n", &saveptr);
                     line;
                     line = strtok_r(NULL, "\r\n", &saveptr)) {
                    GpsFix nf;
                    if (parse_nmea_line(line, "本机GPS", &nf, &stats) == 0) {
                        /* 优先保留带速度/航向的 RMC，或更新的 GGA/GNS */
                        if (!best.valid || nf.bearing >= 0.0 || nf.satellites > best.satellites) {
                            if (best.valid && nf.satellites < 0)
                                nf.satellites = best.satellites;
                            if (best.valid && nf.bearing < 0.0)
                                nf.bearing = best.bearing;
                            if (best.valid && nf.speed_mps <= 0.0)
                                nf.speed_mps = best.speed_mps;
                            best = nf;
                        }
                    }
                }
                g_free(dup);
            }
        }
    }
    g_variant_iter_free(iter);
    g_variant_unref(res);

    int sv_total = stats.sv_gp + stats.sv_gl + stats.sv_ga + stats.sv_gb;
    if (best.valid && best.satellites < 0 && stats.sats_used > 0)
        best.satellites = stats.sats_used;

    g_mutex_lock(&g->status_lock);
    g->status.modem_available = TRUE;
    g->status.gps_active = TRUE;
    g->status.nmea_receiving = stats.got_nmea;
    g->status.satellites_in_view = sv_total;
    g->status.satellites_used = stats.sats_used;
    if (stats.utc[0])
        snprintf(g->status.last_utc, sizeof g->status.last_utc, "%s", stats.utc);
    if (best.valid) {
        g->status.has_gps_fix = TRUE;
        snprintf(g->status.status_text, sizeof g->status.status_text,
                 "本机GPS已定位 (使用 %d 颗星)", stats.sats_used);
    } else if (stats.got_nmea) {
        snprintf(g->status.status_text, sizeof g->status.status_text,
                 "本机GPS搜星中 (可见 %d 颗星，室外空旷处更易定位)", sv_total);
    } else {
        snprintf(g->status.status_text, sizeof g->status.status_text,
                 "本机GPS已启动，等待卫星数据…");
    }
    g_mutex_unlock(&g->status_lock);

    if (best.valid)
        emit_fix(g, &best);
}

static char *geoclue_start_client(GDBusConnection *bus)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus,
        "org.freedesktop.GeoClue2",
        "/org/freedesktop/GeoClue2/Manager",
        "org.freedesktop.GeoClue2.Manager",
        "GetClient",
        NULL,
        G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE,
        3000, NULL, NULL);
    if (!res)
        return NULL;

    char *cpath = NULL;
    g_variant_get(res, "(o)", &cpath);
    g_variant_unref(res);
    if (!cpath)
        return NULL;

    /* Set DesktopId = "org.local.gmap", RequestedAccuracyLevel = 8 (EXACT) */
    GVariant *r1 = g_dbus_connection_call_sync(
        bus, "org.freedesktop.GeoClue2", cpath,
        "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.freedesktop.GeoClue2.Client", "DesktopId",
                      g_variant_new_string("org.local.gmap")),
        NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    if (r1) g_variant_unref(r1);

    GVariant *r2 = g_dbus_connection_call_sync(
        bus, "org.freedesktop.GeoClue2", cpath,
        "org.freedesktop.DBus.Properties", "Set",
        g_variant_new("(ssv)", "org.freedesktop.GeoClue2.Client", "RequestedAccuracyLevel",
                      g_variant_new_uint32(8)),
        NULL, G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    if (r2) g_variant_unref(r2);

    GVariant *r3 = g_dbus_connection_call_sync(
        bus, "org.freedesktop.GeoClue2", cpath,
        "org.freedesktop.GeoClue2.Client", "Start",
        NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 3000, NULL, NULL);
    if (!r3) {
        g_free(cpath);
        return NULL;
    }
    g_variant_unref(r3);
    return cpath;
}

static void geoclue_poll_location(GpsListener *g, GDBusConnection *bus,
                                  const char *client_path, char *last_loc_path, size_t last_sz)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus, "org.freedesktop.GeoClue2", client_path,
        "org.freedesktop.DBus.Properties", "Get",
        g_variant_new("(ss)", "org.freedesktop.GeoClue2.Client", "Location"),
        G_VARIANT_TYPE("(v)"),
        G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    if (!res)
        return;

    GVariant *val = NULL;
    g_variant_get(res, "(v)", &val);
    const char *loc_path = g_variant_get_string(val, NULL);
    gboolean is_new = (loc_path && loc_path[0] == '/' &&
                       strcmp(loc_path, "/") != 0 &&
                       strcmp(loc_path, last_loc_path) != 0);
    char *lpath_dup = is_new ? g_strdup(loc_path) : NULL;
    g_variant_unref(val);
    g_variant_unref(res);

    if (!lpath_dup)
        return;

    GVariant *props_res = g_dbus_connection_call_sync(
        bus, "org.freedesktop.GeoClue2", lpath_dup,
        "org.freedesktop.DBus.Properties", "GetAll",
        g_variant_new("(s)", "org.freedesktop.GeoClue2.Location"),
        G_VARIANT_TYPE("(a{sv})"),
        G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    if (props_res) {
        GVariant *dict = NULL;
        g_variant_get(props_res, "(@a{sv})", &dict);
        double wlat = 0.0, wlon = 0.0, acc = -1.0, spd = 0.0, hdg = -1.0;
        gboolean ok_lat = g_variant_lookup(dict, "Latitude", "d", &wlat);
        gboolean ok_lon = g_variant_lookup(dict, "Longitude", "d", &wlon);
        g_variant_lookup(dict, "Accuracy", "d", &acc);
        g_variant_lookup(dict, "Speed", "d", &spd);
        g_variant_lookup(dict, "Heading", "d", &hdg);
        g_variant_unref(dict);
        g_variant_unref(props_res);

        if (ok_lat && ok_lon && (fabs(wlat) > 0.0001 || fabs(wlon) > 0.0001)) {
            snprintf(last_loc_path, last_sz, "%s", lpath_dup);
            GpsFix fix = { 0 };
            wgs84_to_gcj02(wlat, wlon, &fix.lat, &fix.lon);
            fix.speed_mps = (spd > 0.0) ? spd : 0.0;
            fix.bearing = (hdg >= 0.0 && hdg <= 360.0) ? hdg : -1.0;
            fix.accuracy_m = acc;
            fix.satellites = -1;
            fix.valid = TRUE;
            if (acc > 0.0 && acc <= 200.0) {
                fix.quality = LOC_SRC_GPS;
                snprintf(fix.source, sizeof fix.source, "本机GPS/GeoClue");
            } else {
                fix.quality = LOC_SRC_NETWORK;
                snprintf(fix.source, sizeof fix.source, "网络粗略定位");
            }
            emit_fix(g, &fix);
        }
    }
    g_free(lpath_dup);
}

static gpointer gps_native_thread(gpointer ud)
{
    GpsListener *g = ud;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, NULL);
    if (!bus) {
        g_mutex_lock(&g->status_lock);
        snprintf(g->status.status_text, sizeof g->status.status_text, "无法连接系统 D-Bus");
        g_mutex_unlock(&g->status_lock);
        return NULL;
    }

    char *modem_path = NULL;
    guint32 orig_sources = 0;
    gboolean mm_we_enabled = FALSE;
    char *gc_client = NULL;
    char gc_last_loc[128] = { 0 };
    int tick = 0;

    while (!g_atomic_int_get(&g->stop)) {
        gboolean force_refresh = g_atomic_int_compare_and_exchange(&g->refresh_req, 1, 0);

        /* 1. 连接并启用 ModemManager GPS */
        if (!modem_path && (tick % 5 == 0 || force_refresh)) {
            modem_path = mm_find_modem_path(bus);
            if (modem_path) {
                orig_sources = mm_get_enabled_sources(bus, modem_path);
                guint32 want = orig_sources | MM_LOC_SOURCE_GPS_RAW | MM_LOC_SOURCE_GPS_NMEA;
                if (mm_setup_gps(bus, modem_path, want, TRUE)) {
                    mm_set_refresh_rate(bus, modem_path, 1);
                    mm_we_enabled = ((orig_sources & (MM_LOC_SOURCE_GPS_RAW | MM_LOC_SOURCE_GPS_NMEA)) == 0);
                    g_mutex_lock(&g->status_lock);
                    g->status.modem_available = TRUE;
                    g->status.gps_active = TRUE;
                    snprintf(g->status.status_text, sizeof g->status.status_text,
                             "本机GPS已启动，正在搜星…");
                    g_mutex_unlock(&g->status_lock);
                }
            }
        } else if (modem_path && force_refresh) {
            guint32 cur = mm_get_enabled_sources(bus, modem_path);
            if ((cur & (MM_LOC_SOURCE_GPS_RAW | MM_LOC_SOURCE_GPS_NMEA)) !=
                (MM_LOC_SOURCE_GPS_RAW | MM_LOC_SOURCE_GPS_NMEA)) {
                mm_setup_gps(bus, modem_path, cur | MM_LOC_SOURCE_GPS_RAW | MM_LOC_SOURCE_GPS_NMEA, TRUE);
                mm_set_refresh_rate(bus, modem_path, 1);
            }
        }

        if (modem_path)
            mm_poll_location(g, bus, modem_path);

        /* 2. 连接 GeoClue2 作为融合补充 */
        if (!gc_client && (tick % 10 == 0 || force_refresh))
            gc_client = geoclue_start_client(bus);
        if (gc_client && (tick % 2 == 0 || force_refresh)) {
            if (force_refresh)
                gc_last_loc[0] = '\0';
            geoclue_poll_location(g, bus, gc_client, gc_last_loc, sizeof gc_last_loc);
        }

        tick++;
        /* 分段睡眠 1 秒，确保停止或刷新请求能快速响应 */
        for (int i = 0; i < 10; i++) {
            if (g_atomic_int_get(&g->stop) || g_atomic_int_get(&g->refresh_req))
                break;
            g_usleep(100000);
        }
    }

    /* 退出时清理：停止 GeoClue 客户端，若 GPS 由本程序开启则自动恢复省电 */
    if (gc_client) {
        GVariant *r = g_dbus_connection_call_sync(
            bus, "org.freedesktop.GeoClue2", gc_client,
            "org.freedesktop.GeoClue2.Client", "Stop",
            NULL, NULL, G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
        if (r) g_variant_unref(r);
        g_free(gc_client);
    }
    if (modem_path) {
        if (mm_we_enabled) {
            mm_setup_gps(bus, modem_path, orig_sources ? orig_sources : MM_LOC_SOURCE_3GPP_LAC_CI, FALSE);
            mm_set_refresh_rate(bus, modem_path, 30);
        }
        g_free(modem_path);
    }
    g_object_unref(bus);
    return NULL;
}
#endif

GpsListener *gps_listener_start(int udp_port, GpsCallback cb, gpointer user)
{
    GpsListener *g = g_new0(GpsListener, 1);
    g->sock = -1;
    g->port = udp_port;
    g->cb = cb;
    g->user = user;
    g_mutex_init(&g->status_lock);
    snprintf(g->status.status_text, sizeof g->status.status_text, "正在初始化本机GPS…");

    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock >= 0) {
        int reuse = 1;
        setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);

        struct sockaddr_in addr = { 0 };
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons((uint16_t)udp_port);

        if (bind(sock, (struct sockaddr *)&addr, sizeof addr) == 0) {
            g->sock = sock;
            g->udp_thread = g_thread_new("gps-udp", gps_udp_thread, g);
        } else {
            close(sock);
        }
    }

#ifdef __linux__
    g->native_thread = g_thread_new("gps-native", gps_native_thread, g);
#endif
    return g;
}

void gps_listener_request_refresh(GpsListener *g)
{
    if (!g)
        return;
    g_atomic_int_set(&g->refresh_req, 1);
}

void gps_listener_get_status(GpsListener *g, GpsStatus *out)
{
    if (!out)
        return;
    memset(out, 0, sizeof *out);
    if (!g)
        return;
    g_mutex_lock(&g->status_lock);
    *out = g->status;
    g_mutex_unlock(&g->status_lock);
}

void gps_listener_stop(GpsListener *g)
{
    if (!g)
        return;
    g_atomic_int_set(&g->stop, 1);
    if (g->udp_thread)
        g_thread_join(g->udp_thread);
#ifdef __linux__
    if (g->native_thread)
        g_thread_join(g->native_thread);
#endif
    if (g->sock >= 0)
        close(g->sock);
    g_mutex_clear(&g->status_lock);
    g_free(g);
}
