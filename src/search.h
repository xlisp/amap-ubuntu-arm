#ifndef GMAP_SEARCH_H
#define GMAP_SEARCH_H

/* 地点搜索结果(Nominatim) */
typedef struct {
    char *name;      /* display_name */
    double lat, lon;
} Place;

/* 路线(OSRM):折线点 + 汇总 */
typedef struct {
    double *lats, *lons;
    int n;
    double dist_m;   /* 米 */
    double dur_s;    /* 秒 */
} Route;

/* 成功返回 0,并给 *out 分配 n 个 Place(调用方 places_free) */
int search_places(const char *query, Place **out, int *out_n);
void places_free(Place *p, int n);

/* 成功返回 0,r 由调用方 route_free */
int route_fetch(double lat1, double lon1, double lat2, double lon2, Route *r);
void route_free(Route *r);

#endif
