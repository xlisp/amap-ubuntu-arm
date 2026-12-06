#ifndef GMAP_COORD_H
#define GMAP_COORD_H

/* WGS-84 (GPS / OSM / Valhalla) <-> GCJ-02 (高德地图瓦片) 精确互转 */
void wgs84_to_gcj02(double wlat, double wlon, double *glat, double *glon);
void gcj02_to_wgs84(double glat, double glon, double *wlat, double *wlon);

/* 球面距离(米)与初始方位角(度, 正北为 0, 顺时针 0..360) */
double haversine_m(double lat1, double lon1, double lat2, double lon2);
double bearing_deg(double lat1, double lon1, double lat2, double lon2);

/* 解码 Valhalla Polyline6 (1e-6 精度), 返回 0 成功, 调用方 free(*out_lats 和 *out_lons) */
int decode_polyline6(const char *encoded, double **out_lats, double **out_lons, int *out_n);

/* 点到折线的最近投影: 返回最近线段索引, 输出垂足经纬度、偏航距离(米)、剩余路线距离(米) */
int project_on_route(double lat, double lon,
                     const double *lats, const double *lons, int n,
                     double *proj_lat, double *proj_lon,
                     double *off_dist_m, double *rem_dist_m);

#endif
