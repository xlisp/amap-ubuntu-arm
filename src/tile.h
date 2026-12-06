#ifndef GMAP_TILE_H
#define GMAP_TILE_H
#include <glib.h>
#include <gdk-pixbuf/gdk-pixbuf.h>

typedef struct TileCache TileCache;

/* 瓦片就绪回调(在主线程 idle 中调用;pb 为 NULL 表示失败) */
typedef void (*TileReady)(int z, int x, int y, GdkPixbuf *pb, gpointer user);

TileCache *tile_cache_new(const char *dir, TileReady cb, gpointer user);
void tile_cache_free(TileCache *tc);

/* 同步读:内存命中或磁盘命中;未命中返回 NULL 并异步下载 */
GdkPixbuf *tile_cache_get(TileCache *tc, int z, int x, int y);

/* 仅发起异步下载(不读内存) */
void tile_cache_request(TileCache *tc, int z, int x, int y);

/* 共用 HTTP GET(工作线程调用),返回 malloc 的 body,失败 NULL */
char *http_fetch(const char *url, size_t *out_len);

#endif
