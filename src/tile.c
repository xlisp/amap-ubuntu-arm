#include "tile.h"
#include <curl/curl.h>
#include <stdio.h>
#include <string.h>

#define TILE_URL "https://tile.openstreetmap.org/%d/%d/%d.png"
#define USER_AGENT "gmap-ubuntu/0.1 (personal OSM tile viewer)"

/* ---------- HTTP ---------- */

struct membuf {
    char *data;
    size_t len, cap;
};

static size_t wr_cb(char *ptr, size_t sz, size_t nm, void *ud)
{
    struct membuf *b = ud;
    size_t total = sz * nm;
    if (b->len + total > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : 1 << 16;
        while (nc < b->len + total)
            nc *= 2;
        char *nd = realloc(b->data, nc);
        if (!nd)
            return 0;
        b->data = nd;
        b->cap = nc;
    }
    memcpy(b->data + b->len, ptr, total);
    b->len += total;
    return total;
}

char *http_fetch(const char *url, size_t *out_len)
{
    CURL *c = curl_easy_init();
    if (!c)
        return NULL;
    struct membuf b = { 0 };
    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 10L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 30L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    curl_easy_cleanup(c);
    if (rc != CURLE_OK || status != 200 || b.len == 0) {
        free(b.data);
        return NULL;
    }
    if (out_len)
        *out_len = b.len;
    return b.data;
}

/* ---------- 瓦片缓存 ---------- */

typedef struct {
    int z, x, y;
    TileCache *tc;   /* 提升引用,防 cache 先于任务释放 */
} TileTask;

typedef enum { TS_QUEUED, TS_HAVE } TState;

struct TileCache {
    GMutex lock;
    GHashTable *mem;      /* "z/x/y" -> GdkPixbuf(引用归哈希表) */
    GHashTable *state;    /* "z/x/y" -> TState*  */
    char dir[512];
    TileReady cb;
    gpointer user;
    GThreadPool *pool;
};

static char *tkey(int z, int x, int y)
{
    char *s = malloc(32);
    if (s)
        snprintf(s, 32, "%d/%d/%d", z, x, y);
    return s;
}

static void pixbuf_unref_cb(gpointer p)
{
    if (p)
        g_object_unref(p);
}

static void state_free_cb(gpointer p)
{
    g_free(p);
}

/* 主线程 idle:把下载结果交给回调 */
typedef struct {
    TileCache *tc;
    int z, x, y;
    GdkPixbuf *pb;
} ReadyItem;

static gboolean ready_idle(gpointer ud)
{
    ReadyItem *r = ud;
    if (r->tc->cb)
        r->tc->cb(r->z, r->x, r->y, r->pb, r->tc->user);
    if (r->pb) {
        char *k = tkey(r->z, r->x, r->y);
        g_mutex_lock(&r->tc->lock);
        g_hash_table_replace(r->tc->mem, k, r->pb);  /* 键被哈希表接管 */
        g_mutex_unlock(&r->tc->lock);
    }
    g_free(r);
    return G_SOURCE_REMOVE;
}

static void tile_task(gpointer data, gpointer user)
{
    (void)user;
    TileTask *t = data;

    g_mutex_lock(&t->tc->lock);
    /* 磁盘命中? */
    char path[1024], *k = tkey(t->z, t->x, t->y);
    snprintf(path, sizeof path, "%s/%s.png", t->tc->dir, k);
    TState *st = g_hash_table_lookup(t->tc->state, k);
    gboolean have = g_file_test(path, G_FILE_TEST_EXISTS);
    if (have) {
        g_hash_table_remove(t->tc->state, k);   /* 移除 QUEUED 标记 */
        g_free(k);
        g_mutex_unlock(&t->tc->lock);
        GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, NULL);
        ReadyItem *r = g_new(ReadyItem, 1);
        *r = (ReadyItem){ t->tc, t->z, t->x, t->y, pb };
        g_free(t);
        g_idle_add(ready_idle, r);
        return;
    }
    g_free(k);
    g_mutex_unlock(&t->tc->lock);

    /* 下载 */
    char url[160];
    snprintf(url, sizeof url, TILE_URL, t->z, t->x, t->y);
    size_t len = 0;
    char *data = http_fetch(url, &len);

    g_mutex_lock(&t->tc->lock);
    k = tkey(t->z, t->x, t->y);
    st = g_hash_table_lookup(t->tc->state, k);
    if (st)
        g_hash_table_remove(t->tc->state, k);
    g_free(k);
    g_mutex_unlock(&t->tc->lock);

    GdkPixbuf *pb = NULL;
    if (data) {
        GdkPixbufLoader *ld = gdk_pixbuf_loader_new();
        if (gdk_pixbuf_loader_write(ld, (guchar *)data, len, NULL))
            gdk_pixbuf_loader_close(ld, NULL);
        pb = gdk_pixbuf_loader_get_pixbuf(ld);
        if (pb) {
            g_object_ref(pb);
            /* 写入磁盘缓存 */
            char *slash = strrchr(path, '/');
            if (slash) {
                *slash = '\0';
                g_mkdir_with_parents(path, 0755);
                *slash = '/';
                gdk_pixbuf_save(pb, path, "png", NULL, NULL);
            }
        }
        g_object_unref(ld);
        free(data);
    }
    ReadyItem *r = g_new(ReadyItem, 1);
    *r = (ReadyItem){ t->tc, t->z, t->x, t->y, pb };
    g_free(t);
    g_idle_add(ready_idle, r);
}

TileCache *tile_cache_new(const char *dir, TileReady cb, gpointer user)
{
    TileCache *tc = g_new0(TileCache, 1);
    g_mutex_init(&tc->lock);
    tc->mem = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, pixbuf_unref_cb);
    tc->state = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, state_free_cb);
    snprintf(tc->dir, sizeof tc->dir, "%s", dir);
    g_mkdir_with_parents(dir, 0755);
    tc->cb = cb;
    tc->user = user;
    tc->pool = g_thread_pool_new(tile_task, tc, 2, FALSE, NULL);
    return tc;
}

void tile_cache_free(TileCache *tc)
{
    if (!tc)
        return;
    g_thread_pool_free(tc->pool, FALSE, TRUE);  /* 等任务跑完 */
    g_hash_table_destroy(tc->mem);
    g_hash_table_destroy(tc->state);
    g_mutex_clear(&tc->lock);
    g_free(tc);
}

GdkPixbuf *tile_cache_get(TileCache *tc, int z, int x, int y)
{
    char *k = tkey(z, x, y);
    g_mutex_lock(&tc->lock);
    GdkPixbuf *pb = g_hash_table_lookup(tc->mem, k);
    if (pb)
        g_object_ref(pb);
    gboolean queued = g_hash_table_contains(tc->state, k);
    g_mutex_unlock(&tc->lock);
    g_free(k);
    if (pb)
        return pb;
    if (!queued)
        tile_cache_request(tc, z, x, y);
    return NULL;
}

void tile_cache_request(TileCache *tc, int z, int x, int y)
{
    char *k = tkey(z, x, y);
    g_mutex_lock(&tc->lock);
    if (g_hash_table_contains(tc->state, k)) {
        g_mutex_unlock(&tc->lock);
        g_free(k);
        return;
    }
    TState *st = g_new(TState, 1);
    *st = TS_QUEUED;
    g_hash_table_insert(tc->state, k, st);   /* 键被接管 */
    g_mutex_unlock(&tc->lock);

    TileTask *t = g_new(TileTask, 1);
    *t = (TileTask){ z, x, y, tc };
    g_thread_pool_push(tc->pool, t, NULL);
}
