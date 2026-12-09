#ifndef GMAP_GPS_H
#define GMAP_GPS_H

#include <glib.h>

typedef enum {
    LOC_SRC_NONE    = 0,
    LOC_SRC_IP      = 1, /* 城市级 IP 粗略定位 (最低优先级) */
    LOC_SRC_NETWORK = 2, /* GeoClue 基站/网络粗略定位 (精度 > 200m) */
    LOC_SRC_WIFI    = 3, /* 本机 Wi-Fi BSSID 定位 (室内 20~150m 精准定位) */
    LOC_SRC_GPS     = 4, /* 本机 ModemManager GPS 卫星 / GeoClue 高精度 / UDP:5001 */
} LocQuality;

typedef struct {
    gboolean valid;
    double lat;        /* GCJ-02 */
    double lon;        /* GCJ-02 */
    double speed_mps;  /* 米/秒 */
    double bearing;    /* 航向角 0..360, <0 表示未知 */
    double accuracy_m; /* 定位精度(米), <0 表示未知 */
    int satellites;    /* 参与定位/可见卫星数, <0 表示未知 */
    LocQuality quality;
    char source[32];   /* "本机GPS", "GeoClue高精度", "网络定位", "UDP/NMEA" */
} GpsFix;

typedef struct {
    gboolean modem_available;
    gboolean gps_active;
    gboolean nmea_receiving;
    gboolean has_gps_fix;
    int satellites_in_view;
    int satellites_used;
    char last_utc[16];
    char status_text[128];
} GpsStatus;

typedef void (*GpsCallback)(const GpsFix *fix, gpointer user);

typedef struct GpsListener GpsListener;

/* 启动后台多源定位引擎:
 * 1. Linux 本机 ModemManager D-Bus GPS (自动开启 GPS_RAW + GPS_NMEA)
 * 2. Linux 本机 GeoClue2 D-Bus (高精度融合定位 + 辅助回退)
 * 3. 外部 UDP 端口 (默认 5001, 支持 NMEA $GPRMC/$GPGGA/$GNGNS 与 "lat,lon[,spd[,brg]]")
 */
GpsListener *gps_listener_start(int udp_port, GpsCallback cb, gpointer user);
void gps_listener_stop(GpsListener *g);

/* 立即触发一次本机 GPS / GeoClue 刷新(点击"定位"按钮时调用) */
void gps_listener_request_refresh(GpsListener *g);

/* 查询当前本机 GPS 硬件状态与搜星信息 */
void gps_listener_get_status(GpsListener *g, GpsStatus *out);

#endif
