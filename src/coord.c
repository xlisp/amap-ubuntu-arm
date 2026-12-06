#include "coord.h"
#include <math.h>
#include <stdlib.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const double GCJ_A  = 6378245.0;
static const double GCJ_EE = 0.00669342162296594323;

static int out_of_china(double lat, double lon)
{
    return (lon < 72.004 || lon > 137.8347 || lat < 0.8293 || lat > 55.8271);
}

static double transform_lat(double x, double y)
{
    double ret = -100.0 + 2.0 * x + 3.0 * y + 0.2 * y * y + 0.1 * x * y
                 + 0.2 * sqrt(fabs(x));
    ret += (20.0 * sin(6.0 * x * M_PI) + 20.0 * sin(2.0 * x * M_PI)) * 2.0 / 3.0;
    ret += (20.0 * sin(y * M_PI) + 40.0 * sin(y / 3.0 * M_PI)) * 2.0 / 3.0;
    ret += (160.0 * sin(y / 12.0 * M_PI) + 320.0 * sin(y * M_PI / 30.0)) * 2.0 / 3.0;
    return ret;
}

static double transform_lon(double x, double y)
{
    double ret = 300.0 + x + 2.0 * y + 0.1 * x * x + 0.1 * x * y
                 + 0.1 * sqrt(fabs(x));
    ret += (20.0 * sin(6.0 * x * M_PI) + 20.0 * sin(2.0 * x * M_PI)) * 2.0 / 3.0;
    ret += (20.0 * sin(x * M_PI) + 40.0 * sin(x / 3.0 * M_PI)) * 2.0 / 3.0;
    ret += (150.0 * sin(x / 12.0 * M_PI) + 300.0 * sin(x / 30.0 * M_PI)) * 2.0 / 3.0;
    return ret;
}

void wgs84_to_gcj02(double wlat, double wlon, double *glat, double *glon)
{
    if (out_of_china(wlat, wlon)) {
        *glat = wlat;
        *glon = wlon;
        return;
    }
    double dlat = transform_lat(wlon - 105.0, wlat - 35.0);
    double dlon = transform_lon(wlon - 105.0, wlat - 35.0);
    double radlat = wlat / 180.0 * M_PI;
    double magic = sin(radlat);
    magic = 1.0 - GCJ_EE * magic * magic;
    double sqrtmagic = sqrt(magic);
    dlat = (dlat * 180.0) / ((GCJ_A * (1.0 - GCJ_EE)) / (magic * sqrtmagic) * M_PI);
    dlon = (dlon * 180.0) / (GCJ_A / sqrtmagic * cos(radlat) * M_PI);
    *glat = wlat + dlat;
    *glon = wlon + dlon;
}

void gcj02_to_wgs84(double glat, double glon, double *wlat, double *wlon)
{
    if (out_of_china(glat, glon)) {
        *wlat = glat;
        *wlon = glon;
        return;
    }
    /* 迭代反解, 5 次迭代即可收敛至毫米级 */
    double lat = glat, lon = glon;
    for (int i = 0; i < 6; i++) {
        double tlat, tlon;
        wgs84_to_gcj02(lat, lon, &tlat, &tlon);
        double dlat = tlat - glat;
        double dlon = tlon - glon;
        lat -= dlat;
        lon -= dlon;
        if (fabs(dlat) < 1e-8 && fabs(dlon) < 1e-8)
            break;
    }
    *wlat = lat;
    *wlon = lon;
}

double haversine_m(double lat1, double lon1, double lat2, double lon2)
{
    const double R = 6371000.0;
    double dlat = (lat2 - lat1) * M_PI / 180.0;
    double dlon = (lon2 - lon1) * M_PI / 180.0;
    double a = sin(dlat / 2.0) * sin(dlat / 2.0) +
               cos(lat1 * M_PI / 180.0) * cos(lat2 * M_PI / 180.0) *
               sin(dlon / 2.0) * sin(dlon / 2.0);
    return 2.0 * R * atan2(sqrt(a), sqrt(fmax(0.0, 1.0 - a)));
}

double bearing_deg(double lat1, double lon1, double lat2, double lon2)
{
    double p1 = lat1 * M_PI / 180.0;
    double p2 = lat2 * M_PI / 180.0;
    double dl = (lon2 - lon1) * M_PI / 180.0;
    double y = sin(dl) * cos(p2);
    double x = cos(p1) * sin(p2) - sin(p1) * cos(p2) * cos(dl);
    double brng = atan2(y, x) * 180.0 / M_PI;
    return fmod(brng + 360.0, 360.0);
}

int decode_polyline6(const char *encoded, double **out_lats, double **out_lons, int *out_n)
{
    *out_lats = NULL;
    *out_lons = NULL;
    *out_n = 0;
    if (!encoded || !*encoded)
        return -1;

    int cap = 128, n = 0;
    double *lats = malloc((size_t)cap * sizeof(double));
    double *lons = malloc((size_t)cap * sizeof(double));
    if (!lats || !lons) {
        free(lats);
        free(lons);
        return -1;
    }

    long lat = 0, lon = 0;
    const char *p = encoded;
    while (*p) {
        long res = 0;
        int shift = 0, b;
        do {
            if (!*p) goto done;
            b = (unsigned char)(*p++) - 63;
            res |= (long)(b & 0x1f) << shift;
            shift += 5;
        } while (b >= 0x20 && shift < 60);
        lat += (res & 1) ? ~(res >> 1) : (res >> 1);

        res = 0;
        shift = 0;
        do {
            if (!*p) goto done;
            b = (unsigned char)(*p++) - 63;
            res |= (long)(b & 0x1f) << shift;
            shift += 5;
        } while (b >= 0x20 && shift < 60);
        lon += (res & 1) ? ~(res >> 1) : (res >> 1);

        if (n >= cap) {
            cap *= 2;
            double *nl = realloc(lats, (size_t)cap * sizeof(double));
            double *ng = realloc(lons, (size_t)cap * sizeof(double));
            if (!nl || !ng) {
                free(nl ? nl : lats);
                free(ng ? ng : lons);
                return -1;
            }
            lats = nl;
            lons = ng;
        }
        lats[n] = (double)lat * 1e-6;
        lons[n] = (double)lon * 1e-6;
        n++;
    }

done:
    if (n == 0) {
        free(lats);
        free(lons);
        return -1;
    }
    *out_lats = lats;
    *out_lons = lons;
    *out_n = n;
    return 0;
}

int project_on_route(double lat, double lon,
                     const double *lats, const double *lons, int n,
                     double *proj_lat, double *proj_lon,
                     double *off_dist_m, double *rem_dist_m)
{
    if (n <= 0) return -1;
    if (n == 1) {
        if (proj_lat) *proj_lat = lats[0];
        if (proj_lon) *proj_lon = lons[0];
        if (off_dist_m) *off_dist_m = haversine_m(lat, lon, lats[0], lons[0]);
        if (rem_dist_m) *rem_dist_m = 0.0;
        return 0;
    }

    double cos_lat = cos(lat * M_PI / 180.0);
    double best_d = 1e18;
    int best_seg = 0;
    double best_plat = lats[0], best_plon = lons[0];

    for (int i = 0; i < n - 1; i++) {
        double ax = (lons[i] - lon) * cos_lat;
        double ay = (lats[i] - lat);
        double bx = (lons[i + 1] - lon) * cos_lat;
        double by = (lats[i + 1] - lat);
        double dx = bx - ax, dy = by - ay;
        double len2 = dx * dx + dy * dy;
        double t = 0.0;
        if (len2 > 1e-18) {
            t = -(ax * dx + ay * dy) / len2;
            if (t < 0.0) t = 0.0;
            if (t > 1.0) t = 1.0;
        }
        double plat = lats[i] + t * (lats[i + 1] - lats[i]);
        double plon = lons[i] + t * (lons[i + 1] - lons[i]);
        double d = haversine_m(lat, lon, plat, plon);
        if (d < best_d) {
            best_d = d;
            best_seg = i;
            best_plat = plat;
            best_plon = plon;
        }
    }

    double rem = haversine_m(best_plat, best_plon, lats[best_seg + 1], lons[best_seg + 1]);
    for (int i = best_seg + 1; i < n - 1; i++) {
        rem += haversine_m(lats[i], lons[i], lats[i + 1], lons[i + 1]);
    }

    if (proj_lat) *proj_lat = best_plat;
    if (proj_lon) *proj_lon = best_plon;
    if (off_dist_m) *off_dist_m = best_d;
    if (rem_dist_m) *rem_dist_m = rem;
    return best_seg;
}
