# 高德风格原生 C 导航地图 (小米 12S Ultra / Thor 原生 Ubuntu)

专为 **小米 12S Ultra (thor, Ubuntu 26.04 LTS, ARM64, 1440×3200 @ 2x)** 编写的**纯原生 C 语言 (C11 + GTK3 + Cairo/PangoCairo + libcurl + SQLite3)** 手机导航地图应用。

## 为什么不用直接抽取安卓高德离线数据库？

实测检查安卓端 `/sdcard/Android/data/com.autonavi.minimap/` 发现：
- `gb_v6.ans` 头部为 `DICE-AM`，`ld_v6.ans` 及 `.db` 文件均为高德自研 DICE 引擎 / 加密专有二进制格式，无法被外部原生 C 程序直接解析。
- 而直接从原生 C 访问高德高清瓦片 + 实时路况 + 中文导航路由，不仅**零容器开销、原生 60fps 触控流畅度、1440×3200 Retina 锐利渲染**，还支持 SQLite 本地离线缓存。

## 核心功能

- **高德高清 Retina 中文地图**：直接拉取高德 `scale=2` (512×512) 高分屏矢量风格瓦片，在 Thor `GDK_SCALE=2` 屏幕上点对点锐利显示；支持**标准地图 / 卫星影像+路网标注**一键切换。
- **高德实时路况图层**：一键叠加红/黄/绿实时交通拥堵路况。
- **SQLite 离线地图缓存**：所有浏览过的瓦片自动持久化到 `~/.cache/gmap/tiles.db`（WAL 模式）；点击右侧 **「缓存」** 可一键离线预下载当前视野（当前级到 +2 级）。
- **精确 WGS-84 ↔ GCJ-02 坐标系纠偏**：内置高精度火星坐标系正反解算法，POI 搜索、路线折线与 GPS 定位全部精准贴合高德道路。
- **中文 POI 搜索 & 地图点选**：支持就近偏置搜索（Photon），也支持直接点击地图任意位置逆地理编码获取中文地名，一键「到这里去」。
- **中文 Turn-by-Turn 导航 + 语音播报**：
  - 支持 **驾车 / 步行 / 骑行** 三种出行模式（Valhalla `zh-CN` 主引擎 + OSRM 自动热备）。
  - 高德风格顶部绿色导航大卡片：实时转向图标、下一路口距离、中文路名指引、剩余距离/预计到达时间 ETA、实时车速。
  - 集成 `espeak-ng -v cmn` + PipeWire (`pw-play`) 非阻塞中文语音播报。
  - 内置 **「模拟导航」**（直接演练完整行驶、视角跟随与语音播报）和 **「实景导航」**。
- **多源精准定位（室外卫星 GPS + 室内 Wi-Fi BSSID）**：
  - **本机 ModemManager GPS（D-Bus）**：免 root 自动发现高通基带并按需开启 `GPS_RAW + GPS_NMEA`（1 秒刷新），解析多星座 NMEA（`$xxGGA` / `$xxRMC` / `$GNGNS` / `$xxGSV` 可见与使用卫星数），退出软件时自动恢复省电状态。
  - **本机 Wi-Fi BSSID 室内精准定位**：免 root 通过 `NetworkManager` D-Bus 采集周围真实扫描到的 Wi-Fi BSSID 与信号强度，调用 Apple 中国区 WPS（`gs-loc-cn.apple.com`，失败回退国际节点）按信号功率加权解算室内位置（实测精度约 20~90 米，自动转换 GCJ-02），解决 Ubuntu 默认 BeaconDB 在国内无覆盖而退化为 25 km IP 定位的问题。
  - **GeoClue2 融合与外部 UDP 5001**：支持通过系统 `GeoClue2` D-Bus 获取融合定位，同时保留 **UDP 5001** 外部 GPS 监听（支持标准 NMEA `$GPRMC/$GPGGA/$GNGNS` 与 `lat,lon[,speed[,bearing]]`）。
  - **四级精度优先级防覆盖**：`本机卫星 GPS / UDP > Wi-Fi BSSID 定位 > GeoClue 粗略网络定位 > IP 城市级兜底`，低精度来源绝不会覆盖高精度位置；地图上以**蓝点 + 真实精度蓝圈**标识精准定位，以**橙点 + 大橙圈**提示粗略定位。
  - **右侧「定位」按钮**：点击立即触发 Wi-Fi 重新扫描定位与本机 GPS 刷新；拿到精准坐标后自动居中放大并显示精度，搜星期间实时提示可见卫星数与状态。

## 编译与安装

```bash
sudo apt install -y gcc pkg-config libgtk-3-dev libglib2.0-dev libcurl4-openssl-dev libsqlite3-dev espeak-ng
make
sudo install -m 0755 gmap /usr/local/bin/gmap
./gmap
```

> **小米 12S Ultra（SM8475）本机定位前置说明**：
> - 若要使本机 ModemManager GPS 正常工作，需安装带 `AFW` 客户端鉴权补丁的 `libqmi`（`1.38.0-1thor1`）与 `ModemManager`（`1.25.95-1ubuntu1thor2`）。
> - 若需同时启用 `GeoClue2` 融合定位，需开启桌面定位开关并在 `/etc/geoclue/geoclue.conf` 中放行 `org.local.gmap`：
>   ```bash
>   gsettings set org.gnome.system.location enabled true
>   ```
>   ```ini
>   [org.local.gmap]
>   allowed=true
>   system=false
>   users=
>   ```

运行核心网络与算法自检：

```bash
make test
```

## 安卓手机 GPS 桥接 (可选)

在安卓手机 Termux（已装 Termux:API）上运行：

```bash
./scripts/android-gps-bridge.sh <Thor的IP，如 192.168.2.83>
```
