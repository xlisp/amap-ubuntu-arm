#ifndef GMAP_GPS_H
#define GMAP_GPS_H

#include <glib.h>

typedef struct {
    gboolean valid;
    double lat;        /* GCJ-02 */
    double lon;        /* GCJ-02 */
    double speed_mps;  /* 米/秒 */
    double bearing;    /* 航向角 0..360, <0 表示未知 */
    char source[24];   /* "UDP/NMEA", "IP", "模拟" */
} GpsFix;

typedef void (*GpsCallback)(const GpsFix *fix, gpointer user);

typedef struct GpsListener GpsListener;

/* 启动后台 UDP GPS 监听线程 (端口默认 5001, 支持 NMEA $GPRMC/$GPGGA 和 "lat,lon[,spd[,brg]]") */
GpsListener *gps_listener_start(int udp_port, GpsCallback cb, gpointer user);
void gps_listener_stop(GpsListener *g);

#endif
