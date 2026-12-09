#include "gps.h"
#include "coord.h"
#include <arpa/inet.h>
#include <curl/curl.h>
#include <gio/gio.h>
#include <math.h>
#include <netinet/in.h>
#include <stdint.h>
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

/* ---------- Wi-Fi BSSID 室内精准定位 (NetworkManager D-Bus + Apple WPS) ---------- */

typedef struct {
    uint8_t mac[6];
    char mac_str[18];
    int strength; /* 0..100 */
} WifiAp;

static gboolean parse_mac_bytes(const char *s, uint8_t out[6])
{
    unsigned int b[6] = { 0 };
    if (!s || sscanf(s, "%x:%x:%x:%x:%x:%x",
                     &b[0], &b[1], &b[2], &b[3], &b[4], &b[5]) != 6)
        return FALSE;
    for (int i = 0; i < 6; i++)
        out[i] = (uint8_t)(b[i] & 0xFF);
    return TRUE;
}

static int nm_collect_wifi_aps(GDBusConnection *bus, WifiAp *out, int max_aps, gboolean req_scan)
{
    GVariant *res = g_dbus_connection_call_sync(
        bus, "org.freedesktop.NetworkManager", "/org/freedesktop/NetworkManager",
        "org.freedesktop.NetworkManager", "GetDevices",
        NULL, G_VARIANT_TYPE("(ao)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
    if (!res)
        return 0;

    int count = 0;
    GVariantIter *dev_iter = NULL;
    g_variant_get(res, "(ao)", &dev_iter);
    const char *dev_path = NULL;
    while (g_variant_iter_loop(dev_iter, "&o", &dev_path)) {
        GVariant *tres = g_dbus_connection_call_sync(
            bus, "org.freedesktop.NetworkManager", dev_path,
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.freedesktop.NetworkManager.Device", "DeviceType"),
            G_VARIANT_TYPE("(v)"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
        if (!tres)
            continue;
        GVariant *tval = NULL;
        g_variant_get(tres, "(v)", &tval);
        guint32 dtype = g_variant_get_uint32(tval);
        g_variant_unref(tval);
        g_variant_unref(tres);
        if (dtype != 2) /* NM_DEVICE_TYPE_WIFI */
            continue;

        if (req_scan) {
            GVariantBuilder b;
            g_variant_builder_init(&b, G_VARIANT_TYPE("a{sv}"));
            GVariant *sres = g_dbus_connection_call_sync(
                bus, "org.freedesktop.NetworkManager", dev_path,
                "org.freedesktop.NetworkManager.Device.Wireless", "RequestScan",
                g_variant_new("(a{sv})", &b),
                NULL, G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
            if (sres) g_variant_unref(sres);
        }

        GVariant *apres = g_dbus_connection_call_sync(
            bus, "org.freedesktop.NetworkManager", dev_path,
            "org.freedesktop.NetworkManager.Device.Wireless", "GetAllAccessPoints",
            NULL, G_VARIANT_TYPE("(ao)"), G_DBUS_CALL_FLAGS_NONE, 2000, NULL, NULL);
        if (!apres)
            continue;

        GVariantIter *ap_iter = NULL;
        g_variant_get(apres, "(ao)", &ap_iter);
        const char *ap_path = NULL;
        while (count < max_aps && g_variant_iter_loop(ap_iter, "&o", &ap_path)) {
            GVariant *pres = g_dbus_connection_call_sync(
                bus, "org.freedesktop.NetworkManager", ap_path,
                "org.freedesktop.DBus.Properties", "GetAll",
                g_variant_new("(s)", "org.freedesktop.NetworkManager.AccessPoint"),
                G_VARIANT_TYPE("(a{sv})"), G_DBUS_CALL_FLAGS_NONE, 1500, NULL, NULL);
            if (!pres)
                continue;
            GVariant *dict = NULL;
            g_variant_get(pres, "(@a{sv})", &dict);
            const char *hw = NULL;
            guchar strength = 0;
            gboolean ok_hw = g_variant_lookup(dict, "HwAddress", "&s", &hw);
            g_variant_lookup(dict, "Strength", "y", &strength);
            uint8_t mac[6];
            if (ok_hw && parse_mac_bytes(hw, mac)) {
                /* 去重：同一 BSSID 保留信号更强的一条 */
                int dup_idx = -1;
                for (int i = 0; i < count; i++) {
                    if (memcmp(out[i].mac, mac, 6) == 0) { dup_idx = i; break; }
                }
                if (dup_idx >= 0) {
                    if ((int)strength > out[dup_idx].strength)
                        out[dup_idx].strength = (int)strength;
                } else {
                    memcpy(out[count].mac, mac, 6);
                    snprintf(out[count].mac_str, sizeof out[count].mac_str,
                             "%02x:%02x:%02x:%02x:%02x:%02x",
                             mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);
                    out[count].strength = (int)strength;
                    count++;
                }
            }
            g_variant_unref(dict);
            g_variant_unref(pres);
        }
        g_variant_iter_free(ap_iter);
        g_variant_unref(apres);
    }
    g_variant_iter_free(dev_iter);
    g_variant_unref(res);

    /* 按信号强度降序排列 */
    for (int i = 0; i < count; i++) {
        for (int j = i + 1; j < count; j++) {
            if (out[j].strength > out[i].strength) {
                WifiAp tmp = out[i];
                out[i] = out[j];
                out[j] = tmp;
            }
        }
    }
    return count;
}

typedef struct {
    uint8_t *data;
    size_t len;
    size_t cap;
} ByteBuf;

static void bb_append(ByteBuf *b, const void *src, size_t n)
{
    if (b->len + n > b->cap) {
        size_t ncap = b->cap ? b->cap * 2 : 512;
        while (ncap < b->len + n) ncap *= 2;
        uint8_t *p = realloc(b->data, ncap);
        if (!p) return;
        b->data = p;
        b->cap = ncap;
    }
    memcpy(b->data + b->len, src, n);
    b->len += n;
}

static void bb_varint(ByteBuf *b, uint64_t v)
{
    uint8_t tmp[10];
    size_t n = 0;
    do {
        uint8_t byte = (uint8_t)(v & 0x7F);
        v >>= 7;
        if (v) byte |= 0x80;
        tmp[n++] = byte;
    } while (v && n < sizeof tmp);
    bb_append(b, tmp, n);
}

static void bb_pb_bytes(ByteBuf *b, uint32_t field, const void *data, size_t len)
{
    bb_varint(b, ((uint64_t)field << 3) | 2u);
    bb_varint(b, (uint64_t)len);
    bb_append(b, data, len);
}

static void bb_pb_varint(ByteBuf *b, uint32_t field, uint64_t val)
{
    bb_varint(b, ((uint64_t)field << 3) | 0u);
    bb_varint(b, val);
}

static size_t wps_curl_write(void *ptr, size_t sz, size_t nmemb, void *ud)
{
    ByteBuf *b = ud;
    size_t total = sz * nmemb;
    if (b->len + total > 512 * 1024)
        return 0;
    bb_append(b, ptr, total);
    return total;
}

static gboolean pb_read_varint(const uint8_t *buf, size_t len, size_t *pos, uint64_t *out)
{
    uint64_t val = 0;
    int shift = 0;
    while (*pos < len && shift < 64) {
        uint8_t byte = buf[(*pos)++];
        val |= (uint64_t)(byte & 0x7F) << shift;
        if (!(byte & 0x80)) {
            *out = val;
            return TRUE;
        }
        shift += 7;
    }
    return FALSE;
}

static gboolean pb_skip_field(const uint8_t *buf, size_t len, size_t *pos, uint32_t wt)
{
    uint64_t v = 0;
    if (wt == 0) return pb_read_varint(buf, len, pos, &v);
    if (wt == 1) { if (*pos + 8 > len) return FALSE; *pos += 8; return TRUE; }
    if (wt == 2) {
        if (!pb_read_varint(buf, len, pos, &v) || *pos + v > len) return FALSE;
        *pos += (size_t)v;
        return TRUE;
    }
    if (wt == 5) { if (*pos + 4 > len) return FALSE; *pos += 4; return TRUE; }
    return FALSE;
}

static gboolean wifi_wps_geolocate(const WifiAp *aps, int n_aps, GpsFix *out)
{
    if (!aps || n_aps <= 0 || !out)
        return FALSE;

    int send_n = n_aps > 24 ? 24 : n_aps;
    ByteBuf pb = { 0 };
    for (int i = 0; i < send_n; i++) {
        ByteBuf dev = { 0 };
        bb_pb_bytes(&dev, 1, aps[i].mac_str, strlen(aps[i].mac_str));
        bb_pb_bytes(&pb, 2, dev.data, dev.len);
        free(dev.data);
    }
    bb_pb_varint(&pb, 3, 0);
    bb_pb_varint(&pb, 4, 100);

    static const uint8_t kHdr[] = {
        0x00, 0x01, 0x00, 0x05, 'e', 'n', '_', 'U', 'S',
        0x00, 0x13, 'c', 'o', 'm', '.', 'a', 'p', 'p', 'l', 'e', '.', 'l', 'o', 'c', 'a', 't', 'i', 'o', 'n', 'd',
        0x00, 0x0a, '8', '.', '1', '.', '1', '2', 'B', '4', '1', '1',
        0x00, 0x00, 0x00, 0x01, 0x00, 0x00
    };
    ByteBuf req = { 0 };
    bb_append(&req, kHdr, sizeof kHdr);
    uint8_t len_be[2] = { (uint8_t)((pb.len >> 8) & 0xFF), (uint8_t)(pb.len & 0xFF) };
    bb_append(&req, len_be, 2);
    bb_append(&req, pb.data, pb.len);
    free(pb.data);

    static const char *urls[] = {
        "https://gs-loc-cn.apple.com/clls/wloc",
        "https://gs-loc.apple.com/clls/wloc"
    };

    gboolean ok = FALSE;
    for (int u = 0; u < 2 && !ok; u++) {
        CURL *c = curl_easy_init();
        if (!c)
            break;
        ByteBuf resp = { 0 };
        struct curl_slist *hdrs = NULL;
        hdrs = curl_slist_append(hdrs, "Content-Type: application/x-www-form-urlencoded");
        curl_easy_setopt(c, CURLOPT_URL, urls[u]);
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
        curl_easy_setopt(c, CURLOPT_USERAGENT, "locationd/1753.17 CFNetwork/711.1.12 Darwin/14.0.0");
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, req.data);
        curl_easy_setopt(c, CURLOPT_POSTFIELDSIZE, (long)req.len);
        curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wps_curl_write);
        curl_easy_setopt(c, CURLOPT_WRITEDATA, &resp);
        curl_easy_setopt(c, CURLOPT_TIMEOUT, 6L);
        curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 4L);
        curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);

        CURLcode rc = curl_easy_perform(c);
        long http_code = 0;
        curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &http_code);
        curl_slist_free_all(hdrs);
        curl_easy_cleanup(c);

        if (rc == CURLE_OK && http_code == 200 && resp.len > 10) {
            const uint8_t *buf = resp.data + 10;
            size_t blen = resp.len - 10;
            size_t pos = 0;

            double sum_w = 0.0, sum_lat = 0.0, sum_lon = 0.0;
            double best_acc = 1e9;
            int hits = 0;

            while (pos < blen) {
                uint64_t tag = 0;
                if (!pb_read_varint(buf, blen, &pos, &tag))
                    break;
                uint32_t fn = (uint32_t)(tag >> 3), wt = (uint32_t)(tag & 7);
                if (fn == 2 && wt == 2) {
                    uint64_t mlen = 0;
                    if (!pb_read_varint(buf, blen, &pos, &mlen) || pos + mlen > blen)
                        break;
                    const uint8_t *mbuf = buf + pos;
                    size_t mpos = 0, msz = (size_t)mlen;
                    pos += msz;

                    uint8_t rmac[6] = { 0 };
                    gboolean has_mac = FALSE;
                    double rlat = -180.0, rlon = -180.0, racc = 100.0;

                    while (mpos < msz) {
                        uint64_t ctag = 0;
                        if (!pb_read_varint(mbuf, msz, &mpos, &ctag))
                            break;
                        uint32_t cfn = (uint32_t)(ctag >> 3), cwt = (uint32_t)(ctag & 7);
                        if (cfn == 1 && cwt == 2) {
                            uint64_t slen = 0;
                            if (!pb_read_varint(mbuf, msz, &mpos, &slen) || mpos + slen > msz)
                                break;
                            char mstr[32] = { 0 };
                            size_t cpy = slen < sizeof(mstr) - 1 ? (size_t)slen : sizeof(mstr) - 1;
                            memcpy(mstr, mbuf + mpos, cpy);
                            mpos += (size_t)slen;
                            has_mac = parse_mac_bytes(mstr, rmac);
                        } else if (cfn == 2 && cwt == 2) {
                            uint64_t llen = 0;
                            if (!pb_read_varint(mbuf, msz, &mpos, &llen) || mpos + llen > msz)
                                break;
                            const uint8_t *lbuf = mbuf + mpos;
                            size_t lpos = 0, lsz = (size_t)llen;
                            mpos += lsz;
                            while (lpos < lsz) {
                                uint64_t ltag = 0;
                                if (!pb_read_varint(lbuf, lsz, &lpos, &ltag))
                                    break;
                                uint32_t lfn = (uint32_t)(ltag >> 3), lwt = (uint32_t)(ltag & 7);
                                if (lwt == 0 && (lfn == 1 || lfn == 2 || lfn == 3)) {
                                    uint64_t v = 0;
                                    if (!pb_read_varint(lbuf, lsz, &lpos, &v))
                                        break;
                                    int64_t sv = (int64_t)v;
                                    if (lfn == 1) rlat = (double)sv * 1e-8;
                                    else if (lfn == 2) rlon = (double)sv * 1e-8;
                                    else if (lfn == 3 && sv > 0) racc = (double)sv;
                                } else if (!pb_skip_field(lbuf, lsz, &lpos, lwt)) {
                                    break;
                                }
                            }
                        } else if (!pb_skip_field(mbuf, msz, &mpos, cwt)) {
                            break;
                        }
                    }

                    if (has_mac && rlat > -90.0 && rlat < 90.0 && rlon > -180.0 && rlon < 180.0 &&
                        (fabs(rlat) > 0.001 || fabs(rlon) > 0.001)) {
                        for (int i = 0; i < send_n; i++) {
                            if (memcmp(aps[i].mac, rmac, 6) == 0) {
                                double w = pow(10.0, ((double)aps[i].strength - 100.0) / 25.0);
                                if (racc > 10.0)
                                    w /= (racc / 50.0);
                                sum_w += w;
                                sum_lat += rlat * w;
                                sum_lon += rlon * w;
                                if (racc < best_acc)
                                    best_acc = racc;
                                hits++;
                                break;
                            }
                        }
                    }
                } else if (!pb_skip_field(buf, blen, &pos, wt)) {
                    break;
                }
            }

            if (hits > 0 && sum_w > 0.0) {
                double wlat = sum_lat / sum_w;
                double wlon = sum_lon / sum_w;
                double est_acc = best_acc / sqrt((double)hits);
                if (est_acc < 15.0) est_acc = 15.0;
                memset(out, 0, sizeof *out);
                wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
                out->bearing = -1.0;
                out->accuracy_m = est_acc;
                out->satellites = hits; /* 复用记录匹配的 Wi-Fi 数量 */
                out->quality = LOC_SRC_WIFI;
                out->valid = TRUE;
                snprintf(out->source, sizeof out->source, "Wi-Fi定位");
                ok = TRUE;
            }
        }
        free(resp.data);
    }

    free(req.data);
    return ok;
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

        /* 1. Wi-Fi BSSID 室内精准定位 (启动立即执行 + 刷新立即执行 + 无GPS时每30秒刷新) */
        gboolean have_gps = FALSE;
        g_mutex_lock(&g->status_lock);
        have_gps = g->status.has_gps_fix;
        g_mutex_unlock(&g->status_lock);

        if ((!have_gps && (tick == 0 || tick % 30 == 0)) || force_refresh) {
            WifiAp aps[32];
            int naps = nm_collect_wifi_aps(bus, aps, 32, force_refresh);
            if (naps > 0) {
                GpsFix wfix;
                if (wifi_wps_geolocate(aps, naps, &wfix))
                    emit_fix(g, &wfix);
            }
        }

        /* 2. 连接并启用 ModemManager GPS */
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

        /* 3. 连接 GeoClue2 作为融合补充 */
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
