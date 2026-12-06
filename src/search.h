#ifndef GMAP_SEARCH_H
#define GMAP_SEARCH_H

#include <stddef.h>

typedef enum {
    MODE_DRIVE = 0,
    MODE_WALK  = 1,
    MODE_BIKE  = 2
} TravelMode;

/* 地点搜索结果 (坐标均为 GCJ-02, 可直接画在高德地图上) */
typedef struct {
    char *name;      /* 主名称, 如 "北京西站" */
    char *detail;    /* 地址详情, 如 "太平桥街道 · 北京市" */
    double lat, lon; /* GCJ-02 */
} Place;

/* 单步转向指引 (Valhalla zh-CN / OSRM) */
typedef struct {
    int type;            /* Valhalla maneuver type */
    char *instruction;   /* 屏幕显示中文指令 */
    char *verbal;        /* 语音播报中文指令 */
    char *street;        /* 道路名 */
    double dist_m;       /* 本段长度(米) */
    double dur_s;        /* 本段耗时(秒) */
    int begin_idx;       /* 在 Route.lats/lons 中的起始点索引 */
    int end_idx;         /* 结束点索引 */
} Maneuver;

/* 完整导航路线 (折线坐标均为 GCJ-02) */
typedef struct {
    double *lats, *lons;
    int n;
    Maneuver *steps;
    int n_steps;
    double dist_m;       /* 总距离(米) */
    double dur_s;        /* 总耗时(秒) */
    TravelMode mode;
    char provider[32];   /* "Valhalla" / "OSRM" */
} Route;

/* 中文 POI 搜索 (带视野中心就近偏置, 输入输出均为 GCJ-02) */
int search_places(const char *query, double bias_lat, double bias_lon,
                  Place **out, int *out_n);
void places_free(Place *p, int n);

/* 逆地理编码: 输入 GCJ-02, 输出中文地名/路名 */
int reverse_geocode(double lat_gcj, double lon_gcj, char *out, size_t out_sz);

/* 路线规划 (支持驾车/步行/骑行, 输入输出均为 GCJ-02) */
int route_fetch(double slat_gcj, double slon_gcj,
                double dlat_gcj, double dlon_gcj,
                TravelMode mode, Route *r);
void route_free(Route *r);

/* IP 定位当前城市 (输出 GCJ-02) */
int ip_geolocate(double *lat_gcj, double *lon_gcj, char *city, size_t city_sz);

#endif
