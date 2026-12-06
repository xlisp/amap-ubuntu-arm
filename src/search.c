#include "search.h"
#include "json.h"
#include "tile.h"
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <ctype.h>

static char *url_encode(const char *s)
{
    size_t cap = strlen(s) * 3 + 1;
    char *out = malloc(cap);
    if (!out)
        return NULL;
    char *o = out;
    for (const unsigned char *p = (const void *)s; *p; p++) {
        if (isalnum(*p) || strchr("-_.~", *p))
            *o++ = *p;
        else
            o += sprintf(o, "%%%02X", *p);
    }
    *o = '\0';
    return out;
}

void places_free(Place *p, int n)
{
    if (!p)
        return;
    for (int i = 0; i < n; i++)
        free(p[i].name);
    free(p);
}

int search_places(const char *query, Place **out, int *out_n)
{
    *out = NULL;
    *out_n = 0;
    char *q = url_encode(query);
    if (!q)
        return -1;
    char url[512];
    snprintf(url, sizeof url,
             "https://nominatim.openstreetmap.org/search?q=%s&format=json&limit=8", q);
    free(q);
    size_t len = 0;
    char *body = http_fetch(url, &len);
    if (!body)
        return -1;
    JVal *root = jparse(body, len);
    free(body);
    if (!root || root->type != J_ARR) {
        jfree(root);
        return -1;
    }
    Place *pl = calloc((int)root->n, sizeof(Place));
    int n = 0;
    for (size_t i = 0; i < root->n; i++) {
        JVal *it = jidx(root, i);
        const char *lat = jstr(jget(it, "lat"), NULL);
        const char *lon = jstr(jget(it, "lon"), NULL);
        const char *name = jstr(jget(it, "display_name"), "");
        if (!lat || !lon)
            continue;
        pl[n].lat = strtod(lat, NULL);
        pl[n].lon = strtod(lon, NULL);
        pl[n].name = strdup(name);
        if (!pl[n].name) {
            pl[n].name = strdup("");
            if (!pl[n].name)
                break;
        }
        n++;
    }
    jfree(root);
    if (n == 0) {
        free(pl);
        return 1;   /* 无结果 */
    }
    *out = pl;
    *out_n = n;
    return 0;
}

void route_free(Route *r)
{
    if (!r)
        return;
    free(r->lats);
    free(r->lons);
    r->lats = r->lons = NULL;
    r->n = 0;
}

int route_fetch(double lat1, double lon1, double lat2, double lon2, Route *r)
{
    memset(r, 0, sizeof *r);
    char url[512];
    snprintf(url, sizeof url,
             "https://router.project-osrm.org/route/v1/driving/"
             "%.6f,%.6f;%.6f,%.6f?overview=simplified&geometries=geojson",
             lon1, lat1, lon2, lat2);
    size_t len = 0;
    char *body = http_fetch(url, &len);
    if (!body)
        return -1;
    JVal *root = jparse(body, len);
    free(body);
    if (!root)
        return -1;
    JVal *routes = jget(root, "routes");
    JVal *rt = jidx(routes, 0);
    JVal *geom = jget(rt, "geometry");
    JVal *coords = jget(geom, "coordinates");
    if (!coords || coords->type != J_ARR) {
        jfree(root);
        return -1;
    }
    int n = (int)coords->n;
    r->lats = malloc(n * sizeof(double));
    r->lons = malloc(n * sizeof(double));
    if (!r->lats || !r->lons) {
        route_free(r);
        jfree(root);
        return -1;
    }
    for (int i = 0; i < n; i++) {
        JVal *pt = jidx(coords, i);
        JVal *lonv = jidx(pt, 0);
        JVal *latv = jidx(pt, 1);
        if (!lonv || !latv) {
            route_free(r);
            jfree(root);
            return -1;
        }
        r->lons[i] = jnum(lonv, 0);
        r->lats[i] = jnum(latv, 0);
    }
    r->n = n;
    r->dist_m = jnum(jget(rt, "distance"), 0);
    r->dur_s = jnum(jget(rt, "duration"), 0);
    jfree(root);
    return 0;
}
