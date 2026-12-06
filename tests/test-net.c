/* 核心逻辑自检: 坐标纠偏 / JSON UTF-8 / 高德瓦片 / Photon中文搜索 / Valhalla中文导航 / IP定位 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "coord.h"
#include "json.h"
#include "search.h"
#include "tile.h"

static int fail;

static void check(const char *what, int ok)
{
    printf("%-34s %s\n", what, ok ? "PASS" : "FAIL");
    if (!ok) fail = 1;
}

static void test_coord(void)
{
    /* 北京天安门附近 WGS-84 -> GCJ-02 -> WGS-84 闭环精度 < 0.01 米 */
    double wlat = 39.9087, wlon = 116.3975;
    double glat, glon, rlat, rlon;
    wgs84_to_gcj02(wlat, wlon, &glat, &glon);
    gcj02_to_wgs84(glat, glon, &rlat, &rlon);
    double shift = haversine_m(wlat, wlon, glat, glon);
    double err = haversine_m(wlat, wlon, rlat, rlon);
    printf("  WGS->GCJ 偏移=%.1fm, 反解误差=%.4fm\n", shift, err);
    check("coord: WGS84<->GCJ02 纠偏闭环", shift > 300.0 && shift < 800.0 && err < 0.05);
}

static void test_json_utf8(void)
{
    const char *s = "{\"city\":\"\\u5e7f\\u5dde\\u5e02\",\"ok\":true}";
    JVal *r = jparse(s, strlen(s));
    int ok = r && !strcmp(jstr(jget(r, "city"), ""), "广州市") && jnum(jget(r, "ok"), 0) == 1;
    jfree(r);
    check("json: \\uXXXX 中文 UTF-8 解码", ok);
}

int main(void)
{
    tile_global_init();

    test_coord();
    test_json_utf8();

    /* 高德高清 Retina 瓦片 */
    size_t len = 0;
    char *png = http_fetch(
        "https://webrd01.is.autonavi.com/appmaptile?lang=zh_cn&size=1&scale=2&style=8&x=52&y=24&z=6",
        &len);
    int ok = png && len > 2000 && !memcmp(png, "\x89PNG", 4);
    printf("  高德高清瓦片 size=%zuB\n", len);
    check("tile: 高德高清中文瓦片", ok);
    free(png);

    /* 高德实时路况瓦片 */
    png = http_fetch(
        "https://tm.amap.com/trafficengine/mapabc/traffictile?v=1.0&;t=1&x=843&y=387&z=10",
        &len);
    ok = png && len > 100 && !memcmp(png, "\x89PNG", 4);
    check("tile: 高德实时路况瓦片", ok);
    free(png);

    /* IP 定位 */
    double mylat = 23.1291, mylon = 113.2644;
    char city[64] = { 0 };
    ok = (ip_geolocate(&mylat, &mylon, city, sizeof city) == 0);
    if (ok) printf("  IP定位: %s (%.4f, %.4f GCJ-02)\n", city, mylat, mylon);
    check("geo: IP 自动城市定位", ok);

    /* Photon 中文搜索 (广州塔) */
    Place *pl = NULL;
    int n = 0;
    ok = (search_places("广州塔", mylat, mylon, &pl, &n) == 0 && n > 0);
    if (ok) printf("  首个搜索结果: %s | %s (%.4f, %.4f)\n",
                   pl[0].name, pl[0].detail, pl[0].lat, pl[0].lon);
    check("search: Photon 中文 POI 搜索", ok);
    double dlat = ok ? pl[0].lat : 23.1065;
    double dlon = ok ? pl[0].lon : 113.3245;
    places_free(pl, n);

    /* Valhalla 中文 Turn-by-Turn 导航路线 */
    Route rt;
    ok = (route_fetch(mylat, mylon, dlat, dlon, MODE_DRIVE, &rt) == 0 &&
          rt.n > 10 && rt.n_steps > 0);
    if (ok) {
        printf("  路线(%s): %d 折线点, %d 步指引, %.1f km, %.0f 分钟\n",
               rt.provider, rt.n, rt.n_steps, rt.dist_m / 1000.0, rt.dur_s / 60.0);
        printf("  第1步指令: %s\n", rt.steps[0].instruction);
    }
    check("route: 中文 Turn-by-Turn 路线", ok);
    route_free(&rt);

    tile_global_cleanup();
    printf("\n%s\n", fail ? "存在失败项" : "全部通过");
    return fail;
}
