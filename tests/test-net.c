/* 核心逻辑验证:瓦片下载 / JSON 解析 / 搜索 / 路线(无 GTK 依赖的路径) */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "json.h"
#include "search.h"
#include "tile.h"

static int fail;

static void check(const char *what, int ok)
{
    printf("%-30s %s\n", what, ok ? "PASS" : "FAIL");
    if (!ok)
        fail = 1;
}

static void test_json(void)
{
    /* Nominatim 真实结构样例 */
    const char *s =
        "[{\"place_id\":1,\"lat\":\"39.90\",\"lon\":\"116.40\","
        "\"display_name\":\"北京西站, 北京市\"},"
        " {\"lat\":\"31.2\",\"lon\":\"121.5\",\"display_name\":\"上海\"}]";
    JVal *r = jparse(s, strlen(s));
    int ok = r && r->type == J_ARR && r->n == 2;
    if (ok) {
        JVal *p = jidx(r, 0);
        ok = !strcmp(jstr(jget(p, "display_name"), ""), "北京西站, 北京市") &&
             strtod(jstr(jget(p, "lat"), "0"), NULL) == 39.90;
        jfree(r);
    }
    check("json: nominatim 结构解析", ok);

    /* OSRM 样例 */
    const char *s2 =
        "{\"code\":\"Ok\",\"routes\":[{\"distance\":1234.5,\"duration\":98.7,"
        "\"geometry\":{\"coordinates\":[[116.39,39.91],[116.40,39.92]]}}]}";
    JVal *r2 = jparse(s2, strlen(s2));
    ok = r2 && jnum(jget(jidx(jget(r2, "routes"), 0), "distance"), -1) == 1234.5;
    JVal *coords = jget(jget(jidx(jget(r2, "routes"), 0), "geometry"), "coordinates");
    ok = ok && coords && coords->n == 2 &&
         jnum(jidx(jidx(coords, 0), 0), 0) == 116.39 &&
         jnum(jidx(jidx(coords, 1), 1), 0) == 39.92;
    if (r2)
        jfree(r2);
    check("json: osrm 结构解析", ok);

    /* 非法输入 */
    check("json: 坏输入返回 NULL", jparse("{oops", 6) == NULL);
    check("json: 尾部垃圾被拒", jparse("{} x", 5) == NULL);
}

int main(void)
{
    test_json();

    /* OSM 瓦片下载(2^3 共 64 块,取北京附近一块) */
    size_t len = 0;
    char url[160];
    snprintf(url, sizeof url, "https://tile.openstreetmap.org/%d/%d/%d.png", 6, 52, 24);
    char *png = http_fetch(url, &len);
    int ok = png && len > 1000 && !memcmp(png, "\x89PNG", 4);
    printf("%-30s %s (len=%zu)\n", "tile: OSM 瓦片下载", ok ? "PASS" : "FAIL", len);
    if (!ok)
        fail = 1;
    free(png);

    /* Nominatim 搜索 */
    Place *pl = NULL;
    int n = 0;
    int rc = search_places("北京西站", &pl, &n);
    ok = rc == 0 && n > 0;
    if (ok)
        printf("  首个结果: %s (%.4f,%.4f)\n", pl[0].name, pl[0].lat, pl[0].lon);
    check("search: nominatim 搜索", ok);
    double slat = ok ? pl[0].lat : 39.8949, slon = ok ? pl[0].lon : 116.3222;
    places_free(pl, n);

    /* OSRM 路线:北京西站 → 北京南站 */
    Route rt;
    rc = route_fetch(slat, slon, 39.8652, 116.3786, &rt);
    ok = rc == 0 && rt.n > 1 && rt.dist_m > 100;
    if (ok)
        printf("  路线: %d 点, %.1f km, %.0f 分钟\n",
               rt.n, rt.dist_m / 1000.0, rt.dur_s / 60.0);
    check("route: osrm 路线", ok);
    route_free(&rt);

    printf("\n%s\n", fail ? "存在失败项" : "全部通过");
    return fail;
}
