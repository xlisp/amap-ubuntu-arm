#include "gps.h"
#include "coord.h"
#include <arpa/inet.h>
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
    GThread *thread;
    GpsCallback cb;
    gpointer user;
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

static int parse_nmea_or_csv(const char *line, GpsFix *out)
{
    memset(out, 0, sizeof *out);
    out->bearing = -1.0;

    if (line[0] == '$') {
        char copy[256];
        snprintf(copy, sizeof copy, "%s", line);
        char *star = strchr(copy, '*');
        if (star) *star = '\0';

        char *f[20] = { 0 };
        int nf = 0;
        char *p = copy;
        while (p && nf < 20) {
            f[nf++] = p;
            char *c = strchr(p, ',');
            if (c) { *c = '\0'; p = c + 1; }
            else break;
        }
        if (nf >= 9 && (strstr(f[0], "RMC") != NULL)) {
            if (f[2][0] != 'A') return -1;
            double wlat = nmea_to_deg(f[3], f[4][0]);
            double wlon = nmea_to_deg(f[5], f[6][0]);
            if (wlat == 0.0 && wlon == 0.0) return -1;
            wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
            out->speed_mps = strtod(f[7], NULL) * 0.514444;
            if (f[8][0]) out->bearing = strtod(f[8], NULL);
            out->valid = TRUE;
            snprintf(out->source, sizeof out->source, "GPS/NMEA");
            return 0;
        }
        if (nf >= 7 && (strstr(f[0], "GGA") != NULL)) {
            if (atoi(f[6]) <= 0) return -1;
            double wlat = nmea_to_deg(f[2], f[3][0]);
            double wlon = nmea_to_deg(f[4], f[5][0]);
            if (wlat == 0.0 && wlon == 0.0) return -1;
            wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
            out->valid = TRUE;
            snprintf(out->source, sizeof out->source, "GPS/NMEA");
            return 0;
        }
        return -1;
    }

    /* 简易 CSV 格式: "lat,lon[,speed_mps[,bearing]]" (WGS-84) */
    double wlat = 0, wlon = 0, spd = 0, brg = -1.0;
    int got = sscanf(line, "%lf,%lf,%lf,%lf", &wlat, &wlon, &spd, &brg);
    if (got >= 2 && wlat >= -90.0 && wlat <= 90.0 && wlon >= -180.0 && wlon <= 180.0) {
        wgs84_to_gcj02(wlat, wlon, &out->lat, &out->lon);
        out->speed_mps = (got >= 3) ? spd : 0.0;
        out->bearing = (got >= 4) ? brg : -1.0;
        out->valid = TRUE;
        snprintf(out->source, sizeof out->source, "手机GPS");
        return 0;
    }
    return -1;
}

static gpointer gps_thread(gpointer ud)
{
    GpsListener *g = ud;
    char buf[1024];

    while (!g_atomic_int_get(&g->stop)) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(g->sock, &rfds);
        struct timeval tv = { 0, 500000 }; /* 500ms */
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
            if (parse_nmea_or_csv(line, &fix) == 0 && !g_atomic_int_get(&g->stop)) {
                GpsIdleMsg *m = g_new(GpsIdleMsg, 1);
                *m = (GpsIdleMsg){ g->cb, g->user, fix };
                g_idle_add(gps_idle, m);
            }
        }
    }
    return NULL;
}

GpsListener *gps_listener_start(int udp_port, GpsCallback cb, gpointer user)
{
    int sock = socket(AF_INET, SOCK_DGRAM, 0);
    if (sock < 0)
        return NULL;

    int reuse = 1;
    setsockopt(sock, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof reuse);

    struct sockaddr_in addr = { 0 };
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_ANY);
    addr.sin_port = htons((uint16_t)udp_port);

    if (bind(sock, (struct sockaddr *)&addr, sizeof addr) != 0) {
        close(sock);
        return NULL;
    }

    GpsListener *g = g_new0(GpsListener, 1);
    g->sock = sock;
    g->port = udp_port;
    g->cb = cb;
    g->user = user;
    g->thread = g_thread_new("gps-udp", gps_thread, g);
    return g;
}

void gps_listener_stop(GpsListener *g)
{
    if (!g)
        return;
    g_atomic_int_set(&g->stop, 1);
    if (g->thread)
        g_thread_join(g->thread);
    if (g->sock >= 0)
        close(g->sock);
    g_free(g);
}
