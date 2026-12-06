#ifndef GMAP_TILE_H
#define GMAP_TILE_H

#include <stddef.h>
#include <glib.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

typedef enum {
    TILE_STD = 0,       /* 高德高清标准地图 (scale=2, 512x512) */
    TILE_SAT = 1,       /* 高德卫星影像 (256x256) */
    TILE_SAT_LABEL = 2, /* 高德卫星中文路网标注 (256x256 透明 PNG) */
    TILE_TRAFFIC = 3    /* 高德实时路况 (256x256 透明 PNG) */
} TileLayer;

typedef struct TileCache TileCache;

/* 瓦片就绪回调(在主线程 idle 中调用; pb 为 NULL 表示失败) */
typedef void (*TileReady)(TileLayer layer, int z, int x, int y,
                          GdkPixbuf *pb, gpointer user);

/* 离线区域缓存进度回调(主线程 idle 调用) */
typedef void (*PrefetchProgress)(int done, int total, gboolean finished, gpointer user);

void tile_global_init(void);
void tile_global_cleanup(void);

TileCache *tile_cache_new(const char *db_path, TileReady cb, gpointer user);
void tile_cache_free(TileCache *tc);

/* 同步查内存; 未命中返回 NULL 并异步查 SQLite/网络下载 */
GdkPixbuf *tile_cache_get(TileCache *tc, TileLayer layer, int z, int x, int y);

/* 离线下载矩形区域(GCJ-02 经纬度范围, z_min..z_max) 到 SQLite */
void tile_cache_prefetch(TileCache *tc, TileLayer layer,
                         double min_lat, double min_lon,
                         double max_lat, double max_lon,
                         int z_min, int z_max,
                         PrefetchProgress cb, gpointer user);

/* 取消正在进行的离线缓存 */
void tile_cache_prefetch_cancel(TileCache *tc);

/* 统计 SQLite 中已缓存的瓦片数量 */
long tile_cache_count(TileCache *tc);

/* 共用 HTTP GET / POST JSON (工作线程调用), 返回 malloc 的 body, 失败 NULL */
char *http_fetch(const char *url, size_t *out_len);
char *http_post_json(const char *url, const char *json_body, size_t *out_len);

#endif
