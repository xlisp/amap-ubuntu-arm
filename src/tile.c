#include "tile.h"
#include <curl/curl.h>
#include <sqlite3.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define USER_AGENT "Mozilla/5.0 (Linux; Ubuntu Thor; aarch64) GMap/1.0"
#define MAX_MEM_TILES 320
#define TRAFFIC_TTL_SEC 180

void tile_global_init(void)
{
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

void tile_global_cleanup(void)
{
    curl_global_cleanup();
}

/* ---------- HTTP ---------- */

struct membuf {
    char *data;
    size_t len, cap;
};

static size_t wr_cb(char *ptr, size_t sz, size_t nm, void *ud)
{
    struct membuf *b = ud;
    size_t total = sz * nm;
    if (b->len + total + 1 > b->cap) {
        size_t nc = b->cap ? b->cap * 2 : (1u << 15);
        while (nc < b->len + total + 1)
            nc *= 2;
        char *nd = realloc(b->data, nc);
        if (!nd)
            return 0;
        b->data = nd;
        b->cap = nc;
    }
    memcpy(b->data + b->len, ptr, total);
    b->len += total;
    b->data[b->len] = '\0';
    return total;
}

static char *http_request(const char *url, const char *post_json, size_t *out_len)
{
    CURL *c = curl_easy_init();
    if (!c)
        return NULL;
    struct membuf b = { 0 };
    struct curl_slist *hdrs = NULL;

    curl_easy_setopt(c, CURLOPT_URL, url);
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, wr_cb);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
    curl_easy_setopt(c, CURLOPT_USERAGENT, USER_AGENT);
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
    curl_easy_setopt(c, CURLOPT_TIMEOUT, 20L);
    curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);

    if (post_json) {
        hdrs = curl_slist_append(hdrs, "Content-Type: application/json");
        curl_easy_setopt(c, CURLOPT_HTTPHEADER, hdrs);
        curl_easy_setopt(c, CURLOPT_POSTFIELDS, post_json);
    }

    CURLcode rc = curl_easy_perform(c);
    long status = 0;
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &status);
    if (hdrs)
        curl_slist_free_all(hdrs);
    curl_easy_cleanup(c);

    if (rc != CURLE_OK || status < 200 || status >= 300 || b.len == 0) {
        free(b.data);
        return NULL;
    }
    if (out_len)
        *out_len = b.len;
    return b.data;
}

char *http_fetch(const char *url, size_t *out_len)
{
    return http_request(url, NULL, out_len);
}

char *http_post_json(const char *url, const char *json_body, size_t *out_len)
{
    return http_request(url, json_body, out_len);
}

/* ---------- 瓦片 URL ---------- */

static void build_tile_url(char *buf, size_t sz, TileLayer layer, int z, int x, int y)
{
    int sub = ((x + y) & 3) + 1; /* 1..4 负载均衡 */
    switch (layer) {
    case TILE_STD:
        /* 高德矢量风格高清瓦片 (512x512 Retina, 中文标注) */
        snprintf(buf, sz,
                 "https://webrd0%d.is.autonavi.com/appmaptile?"
                 "lang=zh_cn&size=1&scale=2&style=8&x=%d&y=%d&z=%d",
                 sub, x, y, z);
        break;
    case TILE_SAT:
        snprintf(buf, sz,
                 "https://webst0%d.is.autonavi.com/appmaptile?"
                 "style=6&x=%d&y=%d&z=%d",
                 sub, x, y, z);
        break;
    case TILE_SAT_LABEL:
        snprintf(buf, sz,
                 "https://webst0%d.is.autonavi.com/appmaptile?"
                 "style=8&x=%d&y=%d&z=%d",
                 sub, x, y, z);
        break;
    case TILE_TRAFFIC:
        snprintf(buf, sz,
                 "https://tm.amap.com/trafficengine/mapabc/traffictile?"
                 "v=1.0&;t=1&x=%d&y=%d&z=%d",
                 x, y, z);
        break;
    }
}

/* ---------- SQLite + 内存缓存 ---------- */

typedef struct {
    TileLayer layer;
    int z, x, y;
    TileCache *tc;
} TileTask;

struct TileCache {
    GMutex lock;
    GMutex db_lock;
    sqlite3 *db;
    GHashTable *mem;     /* "L/z/x/y" -> GdkPixbuf* */
    GHashTable *queued;  /* "L/z/x/y" -> GINT_TO_POINTER(1) */
    GHashTable *failed;  /* "L/z/x/y" -> gint64 fail_time_us (短时退避) */
    TileReady cb;
    gpointer user;
    GThreadPool *pool;
    gint closing;
    gint prefetch_cancel;
};

static char *tkey(TileLayer layer, int z, int x, int y)
{
    char *s = g_malloc(40);
    snprintf(s, 40, "%d/%d/%d/%d", (int)layer, z, x, y);
    return s;
}

static void pixbuf_unref_cb(gpointer p)
{
    if (p)
        g_object_unref(p);
}

static unsigned char *db_load_tile(TileCache *tc, TileLayer layer, int z, int x, int y, size_t *out_len)
{
    if (!tc->db)
        return NULL;
    g_mutex_lock(&tc->db_lock);
    sqlite3_stmt *st = NULL;
    const char *sql = "SELECT data, ts FROM tiles WHERE layer=?1 AND z=?2 AND x=?3 AND y=?4";
    unsigned char *res = NULL;
    if (sqlite3_prepare_v2(tc->db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, (int)layer);
        sqlite3_bind_int(st, 2, z);
        sqlite3_bind_int(st, 3, x);
        sqlite3_bind_int(st, 4, y);
        if (sqlite3_step(st) == SQLITE_ROW) {
            sqlite3_int64 ts = sqlite3_column_int64(st, 1);
            time_t now = time(NULL);
            int expired = (layer == TILE_TRAFFIC && (now - (time_t)ts) > TRAFFIC_TTL_SEC);
            if (!expired) {
                const void *blob = sqlite3_column_blob(st, 0);
                int bytes = sqlite3_column_bytes(st, 0);
                if (blob && bytes > 0) {
                    res = malloc((size_t)bytes);
                    if (res) {
                        memcpy(res, blob, (size_t)bytes);
                        *out_len = (size_t)bytes;
                    }
                }
            }
        }
        sqlite3_finalize(st);
    }
    g_mutex_unlock(&tc->db_lock);
    return res;
}

static void db_save_tile(TileCache *tc, TileLayer layer, int z, int x, int y,
                         const void *data, size_t len)
{
    if (!tc->db || !data || len == 0)
        return;
    g_mutex_lock(&tc->db_lock);
    sqlite3_stmt *st = NULL;
    const char *sql = "INSERT OR REPLACE INTO tiles(layer,z,x,y,ts,data) VALUES(?1,?2,?3,?4,?5,?6)";
    if (sqlite3_prepare_v2(tc->db, sql, -1, &st, NULL) == SQLITE_OK) {
        sqlite3_bind_int(st, 1, (int)layer);
        sqlite3_bind_int(st, 2, z);
        sqlite3_bind_int(st, 3, x);
        sqlite3_bind_int(st, 4, y);
        sqlite3_bind_int64(st, 5, (sqlite3_int64)time(NULL));
        sqlite3_bind_blob(st, 6, data, (int)len, SQLITE_STATIC);
        sqlite3_step(st);
        sqlite3_finalize(st);
    }
    g_mutex_unlock(&tc->db_lock);
}

static GdkPixbuf *decode_pixbuf(const unsigned char *raw, size_t len)
{
    GdkPixbufLoader *ld = gdk_pixbuf_loader_new();
    GdkPixbuf *pb = NULL;
    if (gdk_pixbuf_loader_write(ld, raw, len, NULL)) {
        gdk_pixbuf_loader_close(ld, NULL);
        pb = gdk_pixbuf_loader_get_pixbuf(ld);
        if (pb)
            g_object_ref(pb);
    } else {
        gdk_pixbuf_loader_close(ld, NULL);
    }
    g_object_unref(ld);
    return pb;
}

typedef struct {
    TileCache *tc;
    TileLayer layer;
    int z, x, y;
    GdkPixbuf *pb;
} ReadyItem;

static gboolean ready_idle(gpointer ud)
{
    ReadyItem *r = ud;
    if (g_atomic_int_get(&r->tc->closing)) {
        if (r->pb) g_object_unref(r->pb);
        g_free(r);
        return G_SOURCE_REMOVE;
    }
    if (r->pb) {
        char *k = tkey(r->layer, r->z, r->x, r->y);
        g_mutex_lock(&r->tc->lock);
        if (g_hash_table_size(r->tc->mem) >= MAX_MEM_TILES) {
            /* 简单快速淘汰一半旧缓存, 防止移动端 OOM */
            GHashTableIter it;
            gpointer kk, vv;
            int to_drop = MAX_MEM_TILES / 2;
            g_hash_table_iter_init(&it, r->tc->mem);
            while (to_drop > 0 && g_hash_table_iter_next(&it, &kk, &vv)) {
                g_hash_table_iter_remove(&it);
                to_drop--;
            }
        }
        g_hash_table_replace(r->tc->mem, k, g_object_ref(r->pb));
        g_mutex_unlock(&r->tc->lock);
    }
    if (r->tc->cb)
        r->tc->cb(r->layer, r->z, r->x, r->y, r->pb, r->tc->user);
    if (r->pb)
        g_object_unref(r->pb);
    g_free(r);
    return G_SOURCE_REMOVE;
}

static void tile_task(gpointer data, gpointer user)
{
    (void)user;
    TileTask *t = data;
    TileCache *tc = t->tc;

    if (g_atomic_int_get(&tc->closing)) {
        g_free(t);
        return;
    }

    size_t len = 0;
    unsigned char *raw = db_load_tile(tc, t->layer, t->z, t->x, t->y, &len);
    gboolean from_db = (raw != NULL);

    if (!raw) {
        char url[256];
        build_tile_url(url, sizeof url, t->layer, t->z, t->x, t->y);
        raw = (unsigned char *)http_fetch(url, &len);
    }

    GdkPixbuf *pb = NULL;
    if (raw) {
        pb = decode_pixbuf(raw, len);
        if (pb && !from_db) {
            db_save_tile(tc, t->layer, t->z, t->x, t->y, raw, len);
        }
        free(raw);
    }

    char *k = tkey(t->layer, t->z, t->x, t->y);
    g_mutex_lock(&tc->lock);
    g_hash_table_remove(tc->queued, k);
    if (!pb) {
        gint64 *ts = g_new(gint64, 1);
        *ts = g_get_monotonic_time();
        g_hash_table_replace(tc->failed, g_strdup(k), ts);
    } else {
        g_hash_table_remove(tc->failed, k);
    }
    g_mutex_unlock(&tc->lock);
    g_free(k);

    if (!g_atomic_int_get(&tc->closing)) {
        ReadyItem *r = g_new(ReadyItem, 1);
        *r = (ReadyItem){ tc, t->layer, t->z, t->x, t->y, pb };
        g_idle_add(ready_idle, r);
    } else if (pb) {
        g_object_unref(pb);
    }
    g_free(t);
}

TileCache *tile_cache_new(const char *db_path, TileReady cb, gpointer user)
{
    TileCache *tc = g_new0(TileCache, 1);
    g_mutex_init(&tc->lock);
    g_mutex_init(&tc->db_lock);
    tc->mem = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, pixbuf_unref_cb);
    tc->queued = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, NULL);
    tc->failed = g_hash_table_new_full(g_str_hash, g_str_equal, g_free, g_free);
    tc->cb = cb;
    tc->user = user;

    /* 创建父目录 */
    char *dir = g_path_get_dirname(db_path);
    g_mkdir_with_parents(dir, 0755);
    g_free(dir);

    if (sqlite3_open(db_path, &tc->db) == SQLITE_OK) {
        sqlite3_exec(tc->db,
                     "PRAGMA journal_mode=WAL;"
                     "PRAGMA synchronous=NORMAL;"
                     "CREATE TABLE IF NOT EXISTS tiles ("
                     "  layer INTEGER NOT NULL,"
                     "  z INTEGER NOT NULL,"
                     "  x INTEGER NOT NULL,"
                     "  y INTEGER NOT NULL,"
                     "  ts INTEGER NOT NULL,"
                     "  data BLOB NOT NULL,"
                     "  PRIMARY KEY(layer, z, x, y)"
                     ");",
                     NULL, NULL, NULL);
    } else {
        if (tc->db) {
            sqlite3_close(tc->db);
            tc->db = NULL;
        }
    }

    tc->pool = g_thread_pool_new(tile_task, tc, 4, FALSE, NULL);
    return tc;
}

void tile_cache_free(TileCache *tc)
{
    if (!tc)
        return;
    g_atomic_int_set(&tc->closing, 1);
    g_atomic_int_set(&tc->prefetch_cancel, 1);
    g_thread_pool_free(tc->pool, TRUE, TRUE);
    if (tc->db)
        sqlite3_close(tc->db);
    g_hash_table_destroy(tc->mem);
    g_hash_table_destroy(tc->queued);
    g_hash_table_destroy(tc->failed);
    g_mutex_clear(&tc->lock);
    g_mutex_clear(&tc->db_lock);
    g_free(tc);
}

GdkPixbuf *tile_cache_get(TileCache *tc, TileLayer layer, int z, int x, int y)
{
    char *k = tkey(layer, z, x, y);
    g_mutex_lock(&tc->lock);
    GdkPixbuf *pb = g_hash_table_lookup(tc->mem, k);
    if (pb) {
        g_object_ref(pb);
        g_mutex_unlock(&tc->lock);
        g_free(k);
        return pb;
    }

    gboolean skip = g_hash_table_contains(tc->queued, k);
    if (!skip) {
        gint64 *fail_ts = g_hash_table_lookup(tc->failed, k);
        if (fail_ts && (g_get_monotonic_time() - *fail_ts) < 10 * G_USEC_PER_SEC) {
            skip = TRUE; /* 10 秒内不重复打失败的瓦片 */
        }
    }
    if (!skip) {
        g_hash_table_insert(tc->queued, k, GINT_TO_POINTER(1));
        k = NULL; /* 键交给 queued */
    }
    g_mutex_unlock(&tc->lock);
    g_free(k);

    if (!skip) {
        TileTask *t = g_new(TileTask, 1);
        *t = (TileTask){ layer, z, x, y, tc };
        g_thread_pool_push(tc->pool, t, NULL);
    }
    return NULL;
}

long tile_cache_count(TileCache *tc)
{
    if (!tc || !tc->db)
        return 0;
    long cnt = 0;
    g_mutex_lock(&tc->db_lock);
    sqlite3_stmt *st = NULL;
    if (sqlite3_prepare_v2(tc->db, "SELECT COUNT(*) FROM tiles", -1, &st, NULL) == SQLITE_OK) {
        if (sqlite3_step(st) == SQLITE_ROW)
            cnt = (long)sqlite3_column_int64(st, 0);
        sqlite3_finalize(st);
    }
    g_mutex_unlock(&tc->db_lock);
    return cnt;
}

/* ---------- 离线区域预缓存 ---------- */

typedef struct {
    TileCache *tc;
    TileLayer layer;
    double min_lat, min_lon, max_lat, max_lon;
    int z_min, z_max;
    PrefetchProgress cb;
    gpointer user;
} PrefetchJob;

typedef struct {
    PrefetchProgress cb;
    gpointer user;
    int done, total;
    gboolean finished;
} PrefetchMsg;

static gboolean prefetch_idle(gpointer ud)
{
    PrefetchMsg *m = ud;
    if (m->cb)
        m->cb(m->done, m->total, m->finished, m->user);
    g_free(m);
    return G_SOURCE_REMOVE;
}

static int lon_to_tx(double lon, int z)
{
    return (int)floor((lon + 180.0) / 360.0 * (double)(1 << z));
}

static int lat_to_ty(double lat, int z)
{
    double r = lat * M_PI / 180.0;
    return (int)floor((1.0 - asinh(tan(r)) / M_PI) / 2.0 * (double)(1 << z));
}

static gpointer prefetch_thread(gpointer ud)
{
    PrefetchJob *j = ud;
    TileCache *tc = j->tc;
    int total = 0;

    for (int z = j->z_min; z <= j->z_max; z++) {
        int max_t = (1 << z) - 1;
        int x0 = lon_to_tx(j->min_lon, z), x1 = lon_to_tx(j->max_lon, z);
        int y0 = lat_to_ty(j->max_lat, z), y1 = lat_to_ty(j->min_lat, z);
        if (x0 < 0) x0 = 0;
        if (x1 > max_t) x1 = max_t;
        if (y0 < 0) y0 = 0;
        if (y1 > max_t) y1 = max_t;
        if (x1 >= x0 && y1 >= y0)
            total += (x1 - x0 + 1) * (y1 - y0 + 1);
    }
    if (total > 600) total = 600; /* 保护单次下载上限 */

    int done = 0;
    for (int z = j->z_min; z <= j->z_max && done < total; z++) {
        int max_t = (1 << z) - 1;
        int x0 = lon_to_tx(j->min_lon, z), x1 = lon_to_tx(j->max_lon, z);
        int y0 = lat_to_ty(j->max_lat, z), y1 = lat_to_ty(j->min_lat, z);
        if (x0 < 0) x0 = 0;
        if (x1 > max_t) x1 = max_t;
        if (y0 < 0) y0 = 0;
        if (y1 > max_t) y1 = max_t;

        for (int y = y0; y <= y1 && done < total; y++) {
            for (int x = x0; x <= x1 && done < total; x++) {
                if (g_atomic_int_get(&tc->prefetch_cancel) || g_atomic_int_get(&tc->closing))
                    goto finish;
                size_t len = 0;
                unsigned char *cached = db_load_tile(tc, j->layer, z, x, y, &len);
                if (cached) {
                    free(cached);
                } else {
                    char url[256];
                    build_tile_url(url, sizeof url, j->layer, z, x, y);
                    char *raw = http_fetch(url, &len);
                    if (raw) {
                        db_save_tile(tc, j->layer, z, x, y, raw, len);
                        free(raw);
                    }
                }
                done++;
                if ((done % 4 == 0 || done == total) && !g_atomic_int_get(&tc->closing)) {
                    PrefetchMsg *m = g_new(PrefetchMsg, 1);
                    *m = (PrefetchMsg){ j->cb, j->user, done, total, FALSE };
                    g_idle_add(prefetch_idle, m);
                }
            }
        }
    }

finish:
    if (!g_atomic_int_get(&tc->closing)) {
        PrefetchMsg *m = g_new(PrefetchMsg, 1);
        *m = (PrefetchMsg){ j->cb, j->user, done, total, TRUE };
        g_idle_add(prefetch_idle, m);
    }
    g_free(j);
    return NULL;
}

void tile_cache_prefetch(TileCache *tc, TileLayer layer,
                         double min_lat, double min_lon,
                         double max_lat, double max_lon,
                         int z_min, int z_max,
                         PrefetchProgress cb, gpointer user)
{
    g_atomic_int_set(&tc->prefetch_cancel, 0);
    PrefetchJob *j = g_new(PrefetchJob, 1);
    *j = (PrefetchJob){ tc, layer, min_lat, min_lon, max_lat, max_lon, z_min, z_max, cb, user };
    g_thread_new("prefetch", prefetch_thread, j);
}

void tile_cache_prefetch_cancel(TileCache *tc)
{
    if (tc)
        g_atomic_int_set(&tc->prefetch_cancel, 1);
}
