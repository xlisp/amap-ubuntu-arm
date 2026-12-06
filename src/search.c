#include "search.h"
#include "coord.h"
#include "json.h"
#include "tile.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static char *url_encode(const char *s)
{
    size_t cap = strlen(s) * 3 + 1;
    char *out = malloc(cap);
    if (!out)
        return NULL;
    char *o = out;
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (isalnum(*p) || strchr("-_.~", *p))
            *o++ = (char)*p;
        else
            o += sprintf(o, "%%%02X", *p);
    }
    *o = '\0';
    return out;
}

static void append_part(char *buf, size_t sz, const char *part)
{
    if (!part || !*part)
        return;
    /* 避免重复片段 */
    if (strstr(buf, part))
        return;
    size_t len = strlen(buf);
    if (len > 0 && len + 4 < sz) {
        strcat(buf, " · ");
        len += 3;
    }
    if (len + 1 < sz)
        strncat(buf, part, sz - len - 1);
}

void places_free(Place *p, int n)
{
    if (!p)
        return;
    for (int i = 0; i < n; i++) {
        free(p[i].name);
        free(p[i].detail);
    }
    free(p);
}

int search_places(const char *query, double bias_lat, double bias_lon,
                  Place **out, int *out_n)
{
    *out = NULL;
    *out_n = 0;
    if (!query || !*query)
        return -1;

    char *q = url_encode(query);
    if (!q)
        return -1;

    double wlat = 0, wlon = 0;
    char url[1024];
    if (fabs(bias_lat) > 0.1 || fabs(bias_lon) > 0.1) {
        gcj02_to_wgs84(bias_lat, bias_lon, &wlat, &wlon);
        snprintf(url, sizeof url,
                 "https://photon.komoot.io/api/?q=%s&lat=%.5f&lon=%.5f&limit=12",
                 q, wlat, wlon);
    } else {
        snprintf(url, sizeof url,
                 "https://photon.komoot.io/api/?q=%s&limit=12", q);
    }
    free(q);

    size_t len = 0;
    char *body = http_fetch(url, &len);
    if (!body)
        return -1;

    JVal *root = jparse(body, len);
    free(body);
    if (!root)
        return -1;

    JVal *feats = jget(root, "features");
    if (!feats || feats->type != J_ARR) {
        jfree(root);
        return -1;
    }

    Place *pl = calloc(feats->n ? feats->n : 1, sizeof(Place));
    if (!pl) {
        jfree(root);
        return -1;
    }

    int n = 0;
    for (size_t i = 0; i < feats->n; i++) {
        JVal *f = jidx(feats, i);
        JVal *props = jget(f, "properties");
        JVal *geom = jget(f, "geometry");
        JVal *coords = jget(geom, "coordinates");
        if (!props || !coords || coords->n < 2)
            continue;

        double lon_wgs = jnum(jidx(coords, 0), 999.0);
        double lat_wgs = jnum(jidx(coords, 1), 999.0);
        if (lon_wgs > 180.0 || lat_wgs > 90.0)
            continue;

        double glat, glon;
        wgs84_to_gcj02(lat_wgs, lon_wgs, &glat, &glon);

        const char *name = jstr(jget(props, "name"), NULL);
        const char *street = jstr(jget(props, "street"), NULL);
        const char *district = jstr(jget(props, "district"), NULL);
        const char *locality = jstr(jget(props, "locality"), NULL);
        const char *city = jstr(jget(props, "city"), NULL);
        const char *state = jstr(jget(props, "state"), NULL);
        const char *country = jstr(jget(props, "country"), NULL);

        const char *main_name = name ? name : (street ? street : (city ? city : "未知地点"));

        /* 去重: 同名且距离 < 150 米的结果合并 */
        int dup = 0;
        for (int k = 0; k < n; k++) {
            if (!strcmp(pl[k].name, main_name) &&
                haversine_m(pl[k].lat, pl[k].lon, glat, glon) < 150.0) {
                dup = 1;
                break;
            }
        }
        if (dup)
            continue;

        char detail[256] = { 0 };
        if (street && strcmp(street, main_name) != 0) append_part(detail, sizeof detail, street);
        append_part(detail, sizeof detail, locality);
        append_part(detail, sizeof detail, district);
        append_part(detail, sizeof detail, city);
        append_part(detail, sizeof detail, state);
        if (!detail[0]) append_part(detail, sizeof detail, country);

        pl[n].name = strdup(main_name);
        pl[n].detail = strdup(detail[0] ? detail : "中国");
        pl[n].lat = glat;
        pl[n].lon = glon;
        if (!pl[n].name || !pl[n].detail) {
            free(pl[n].name);
            free(pl[n].detail);
            break;
        }
        n++;
        if (n >= 8)
            break;
    }

    jfree(root);
    if (n == 0) {
        free(pl);
        return 1; /* 无结果 */
    }
    *out = pl;
    *out_n = n;
    return 0;
}

int reverse_geocode(double lat_gcj, double lon_gcj, char *out, size_t out_sz)
{
    double wlat, wlon;
    gcj02_to_wgs84(lat_gcj, lon_gcj, &wlat, &wlon);

    char url[256];
    snprintf(url, sizeof url,
             "https://photon.komoot.io/reverse?lat=%.6f&lon=%.6f", wlat, wlon);

    size_t len = 0;
    char *body = http_fetch(url, &len);
    if (!body)
        return -1;

    JVal *root = jparse(body, len);
    free(body);
    if (!root)
        return -1;

    JVal *f = jidx(jget(root, "features"), 0);
    JVal *props = jget(f, "properties");
    if (!props) {
        jfree(root);
        return -1;
    }

    const char *name = jstr(jget(props, "name"), NULL);
    const char *street = jstr(jget(props, "street"), NULL);
    const char *district = jstr(jget(props, "district"), NULL);
    const char *city = jstr(jget(props, "city"), NULL);

    out[0] = '\0';
    if (name) append_part(out, out_sz, name);
    if (street) append_part(out, out_sz, street);
    if (district) append_part(out, out_sz, district);
    if (city) append_part(out, out_sz, city);

    jfree(root);
    return out[0] ? 0 : -1;
}

void route_free(Route *r)
{
    if (!r)
        return;
    free(r->lats);
    free(r->lons);
    for (int i = 0; i < r->n_steps; i++) {
        free(r->steps[i].instruction);
        free(r->steps[i].verbal);
        free(r->steps[i].street);
    }
    free(r->steps);
    memset(r, 0, sizeof *r);
}

/* ---------- Valhalla 中文导航路线 ---------- */

static int route_fetch_valhalla(double slat_wgs, double slon_wgs,
                                double dlat_wgs, double dlon_wgs,
                                TravelMode mode, Route *r)
{
    const char *costing = "auto";
    if (mode == MODE_WALK) costing = "pedestrian";
    else if (mode == MODE_BIKE) costing = "bicycle";

    char req[512];
    snprintf(req, sizeof req,
             "{\"locations\":[{\"lat\":%.6f,\"lon\":%.6f},{\"lat\":%.6f,\"lon\":%.6f}],"
             "\"costing\":\"%s\",\"language\":\"zh-CN\","
             "\"directions_options\":{\"units\":\"kilometers\"}}",
             slat_wgs, slon_wgs, dlat_wgs, dlon_wgs, costing);

    size_t len = 0;
    char *body = http_post_json("https://valhalla1.openstreetmap.de/route", req, &len);
    if (!body)
        return -1;

    JVal *root = jparse(body, len);
    free(body);
    if (!root)
        return -1;

    JVal *trip = jget(root, "trip");
    JVal *leg = jidx(jget(trip, "legs"), 0);
    const char *shape = jstr(jget(leg, "shape"), NULL);
    if (!shape) {
        jfree(root);
        return -1;
    }

    double *lats = NULL, *lons = NULL;
    int n = 0;
    if (decode_polyline6(shape, &lats, &lons, &n) != 0 || n < 2) {
        free(lats);
        free(lons);
        jfree(root);
        return -1;
    }

    /* 整条折线从 WGS-84 精确纠偏到 GCJ-02 */
    for (int i = 0; i < n; i++) {
        double glat, glon;
        wgs84_to_gcj02(lats[i], lons[i], &glat, &glon);
        lats[i] = glat;
        lons[i] = glon;
    }

    r->lats = lats;
    r->lons = lons;
    r->n = n;
    r->mode = mode;
    snprintf(r->provider, sizeof r->provider, "Valhalla");

    JVal *summary = jget(trip, "summary");
    r->dist_m = jnum(jget(summary, "length"), 0.0) * 1000.0;
    r->dur_s = jnum(jget(summary, "time"), 0.0);

    JVal *mans = jget(leg, "maneuvers");
    if (mans && mans->type == J_ARR && mans->n > 0) {
        r->steps = calloc(mans->n, sizeof(Maneuver));
        if (r->steps) {
            int ns = 0;
            for (size_t i = 0; i < mans->n; i++) {
                JVal *m = jidx(mans, i);
                if (!m) continue;
                Maneuver *st = &r->steps[ns];
                st->type = (int)jnum(jget(m, "type"), 8);
                const char *inst = jstr(jget(m, "instruction"), "沿当前道路行驶");
                const char *verb = jstr(jget(m, "verbal_pre_transition_instruction"), NULL);
                if (!verb) verb = jstr(jget(m, "verbal_transition_alert_instruction"), inst);
                JVal *snames = jget(m, "street_names");
                const char *sname = jstr(jidx(snames, 0), "");

                st->instruction = strdup(inst);
                st->verbal = strdup(verb);
                st->street = strdup(sname);
                st->dist_m = jnum(jget(m, "length"), 0.0) * 1000.0;
                st->dur_s = jnum(jget(m, "time"), 0.0);
                st->begin_idx = (int)jnum(jget(m, "begin_shape_index"), 0);
                st->end_idx = (int)jnum(jget(m, "end_shape_index"), n - 1);
                if (st->begin_idx < 0) st->begin_idx = 0;
                if (st->begin_idx >= n) st->begin_idx = n - 1;
                if (st->end_idx < st->begin_idx) st->end_idx = st->begin_idx;
                if (st->end_idx >= n) st->end_idx = n - 1;
                ns++;
            }
            r->n_steps = ns;
        }
    }

    jfree(root);
    return 0;
}

/* ---------- OSRM 备选引擎 ---------- */

static int osrm_type_to_valhalla(const char *type, const char *mod)
{
    if (!type) return 8;
    if (!strcmp(type, "depart")) return 1;
    if (!strcmp(type, "arrive")) return 4;
    if (!strcmp(type, "roundabout") || !strcmp(type, "rotary")) return 26;
    if (mod) {
        if (!strcmp(mod, "left")) return 15;
        if (!strcmp(mod, "slight left")) return 16;
        if (!strcmp(mod, "sharp left")) return 14;
        if (!strcmp(mod, "right")) return 10;
        if (!strcmp(mod, "slight right")) return 9;
        if (!strcmp(mod, "sharp right")) return 11;
        if (!strcmp(mod, "uturn")) return 13;
    }
    return 8;
}

static void osrm_zh_instruction(int vtype, const char *road, char *buf, size_t sz)
{
    const char *act = "直行";
    switch (vtype) {
    case 1:  act = "出发"; break;
    case 4:  act = "到达目的地"; break;
    case 9:  act = "向右前方行驶"; break;
    case 10: act = "右转"; break;
    case 11: act = "向右后方转弯"; break;
    case 13: act = "掉头"; break;
    case 14: act = "向左后方转弯"; break;
    case 15: act = "左转"; break;
    case 16: act = "向左前方行驶"; break;
    case 26: act = "进入环岛"; break;
    default: act = "直行"; break;
    }
    if (vtype == 4)
        snprintf(buf, sz, "到达目的地");
    else if (road && *road)
        snprintf(buf, sz, "%s，进入%s", act, road);
    else
        snprintf(buf, sz, "%s", act);
}

static int route_fetch_osrm(double slat_wgs, double slon_wgs,
                            double dlat_wgs, double dlon_wgs,
                            TravelMode mode, Route *r)
{
    char url[512];
    if (mode == MODE_WALK) {
        snprintf(url, sizeof url,
                 "https://routing.openstreetmap.de/routed-foot/route/v1/foot/"
                 "%.6f,%.6f;%.6f,%.6f?overview=full&geometries=geojson&steps=true",
                 slon_wgs, slat_wgs, dlon_wgs, dlat_wgs);
    } else {
        snprintf(url, sizeof url,
                 "https://router.project-osrm.org/route/v1/driving/"
                 "%.6f,%.6f;%.6f,%.6f?overview=full&geometries=geojson&steps=true",
                 slon_wgs, slat_wgs, dlon_wgs, dlat_wgs);
    }

    size_t len = 0;
    char *body = http_fetch(url, &len);
    if (!body)
        return -1;

    JVal *root = jparse(body, len);
    free(body);
    if (!root)
        return -1;

    JVal *rt = jidx(jget(root, "routes"), 0);
    JVal *coords = jget(jget(rt, "geometry"), "coordinates");
    if (!coords || coords->type != J_ARR || coords->n < 2) {
        jfree(root);
        return -1;
    }

    int n = (int)coords->n;
    r->lats = malloc((size_t)n * sizeof(double));
    r->lons = malloc((size_t)n * sizeof(double));
    if (!r->lats || !r->lons) {
        route_free(r);
        jfree(root);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        JVal *pt = jidx(coords, (size_t)i);
        double wlon = jnum(jidx(pt, 0), 0);
        double wlat = jnum(jidx(pt, 1), 0);
        wgs84_to_gcj02(wlat, wlon, &r->lats[i], &r->lons[i]);
    }
    r->n = n;
    r->dist_m = jnum(jget(rt, "distance"), 0);
    r->dur_s = jnum(jget(rt, "duration"), 0);
    r->mode = mode;
    snprintf(r->provider, sizeof r->provider, "OSRM");

    JVal *steps = jget(jidx(jget(rt, "legs"), 0), "steps");
    if (steps && steps->type == J_ARR && steps->n > 0) {
        r->steps = calloc(steps->n, sizeof(Maneuver));
        if (r->steps) {
            int ns = 0;
            for (size_t i = 0; i < steps->n; i++) {
                JVal *s = jidx(steps, i);
                JVal *man = jget(s, "maneuver");
                const char *mtype = jstr(jget(man, "type"), "continue");
                const char *mmod = jstr(jget(man, "modifier"), NULL);
                const char *road = jstr(jget(s, "name"), "");
                int vt = osrm_type_to_valhalla(mtype, mmod);
                char txt[256];
                osrm_zh_instruction(vt, road, txt, sizeof txt);

                /* 找到与该 maneuver 坐标最近的折线索引 */
                int bidx = 0;
                JVal *loc = jget(man, "location");
                if (loc && loc->n >= 2) {
                    double glat, glon;
                    wgs84_to_gcj02(jnum(jidx(loc, 1), 0), jnum(jidx(loc, 0), 0), &glat, &glon);
                    bidx = project_on_route(glat, glon, r->lats, r->lons, n, NULL, NULL, NULL, NULL);
                    if (bidx < 0) bidx = 0;
                }

                r->steps[ns].type = vt;
                r->steps[ns].instruction = strdup(txt);
                r->steps[ns].verbal = strdup(txt);
                r->steps[ns].street = strdup(road);
                r->steps[ns].dist_m = jnum(jget(s, "distance"), 0);
                r->steps[ns].dur_s = jnum(jget(s, "duration"), 0);
                r->steps[ns].begin_idx = bidx;
                r->steps[ns].end_idx = n - 1;
                if (ns > 0)
                    r->steps[ns - 1].end_idx = bidx;
                ns++;
            }
            r->n_steps = ns;
        }
    }

    jfree(root);
    return 0;
}

int route_fetch(double slat_gcj, double slon_gcj,
                double dlat_gcj, double dlon_gcj,
                TravelMode mode, Route *r)
{
    memset(r, 0, sizeof *r);
    double slat_wgs, slon_wgs, dlat_wgs, dlon_wgs;
    gcj02_to_wgs84(slat_gcj, slon_gcj, &slat_wgs, &slon_wgs);
    gcj02_to_wgs84(dlat_gcj, dlon_gcj, &dlat_wgs, &dlon_wgs);

    if (route_fetch_valhalla(slat_wgs, slon_wgs, dlat_wgs, dlon_wgs, mode, r) == 0)
        return 0;
    route_free(r);
    return route_fetch_osrm(slat_wgs, slon_wgs, dlat_wgs, dlon_wgs, mode, r);
}

int ip_geolocate(double *lat_gcj, double *lon_gcj, char *city, size_t city_sz)
{
    size_t len = 0;
    char *body = http_fetch("http://ip-api.com/json/?lang=zh-CN", &len);
    if (!body)
        return -1;
    JVal *root = jparse(body, len);
    free(body);
    if (!root)
        return -1;

    const char *st = jstr(jget(root, "status"), "");
    if (strcmp(st, "success") != 0) {
        jfree(root);
        return -1;
    }
    double wlat = jnum(jget(root, "lat"), 0);
    double wlon = jnum(jget(root, "lon"), 0);
    if (fabs(wlat) < 0.01 && fabs(wlon) < 0.01) {
        jfree(root);
        return -1;
    }
    wgs84_to_gcj02(wlat, wlon, lat_gcj, lon_gcj);
    if (city && city_sz > 0) {
        const char *c = jstr(jget(root, "city"), "");
        const char *reg = jstr(jget(root, "regionName"), "");
        if (*c) snprintf(city, city_sz, "%s", c);
        else if (*reg) snprintf(city, city_sz, "%s", reg);
        else city[0] = '\0';
    }
    jfree(root);
    return 0;
}
