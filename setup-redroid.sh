#!/usr/bin/env bash
# 在小米 thor 原生 Ubuntu 上部署高德:redroid 容器 + 侧载高德拆分 APK
# 用法:sudo ./setup-redroid.sh
# 可用环境变量覆盖:REDROID_IMAGE CONTAINER PORT W H DPI DATA_DIR
set -euo pipefail

REDROID_IMAGE="${REDROID_IMAGE:-redroid/redroid:12.0.0_64only-latest}"
CONTAINER="${CONTAINER:-amap-redroid}"
PORT="${PORT:-5555}"
W="${W:-720}" H="${H:-1600}" DPI="${DPI:-320}"
DATA_DIR="${DATA_DIR:-/var/lib/redroid-amap}"
APK_DIR="$(cd "$(dirname "$0")" && pwd)/apk"

[[ $EUID -eq 0 ]] || { echo "请用 sudo 运行"; exit 1; }

echo "== [1/5] 内核检查 =="
if grep -qw binderfs /proc/filesystems || grep -qw binder /proc/filesystems; then
    echo "  binder: OK"
else
    echo "  内核没有 binder 支持,需要在 7.2.10-thor config 打开:
     CONFIG_ANDROID=y
     CONFIG_ANDROID_BINDER_IPC=y
     CONFIG_ANDROID_BINDERFS=y
  重编内核后重试。"
    exit 1
fi
grep -qw ashmem /proc/misc \
    && echo "  ashmem: OK" \
    || echo "  ashmem: 无(Android 11+ 镜像用 memfd,正常)"

ls "$APK_DIR"/base.apk >/dev/null 2>&1 \
    || { echo "缺少 $APK_DIR/base.apk,先把 apk/ 目录传到手机(见 README)"; exit 1; }

echo "== [2/5] 安装工具 =="
need=()
command -v docker >/dev/null  || need+=(docker.io)
command -v adb >/dev/null     || need+=(adb)
command -v scrcpy >/dev/null  || need+=(scrcpy)
if ((${#need[@]})); then
    apt-get update
    apt-get install -y "${need[@]}"
fi

echo "== [3/5] 启动 redroid($REDROID_IMAGE) =="
mkdir -p "$DATA_DIR"
docker pull "$REDROID_IMAGE"
docker rm -f "$CONTAINER" >/dev/null 2>&1 || true
docker run -itd --privileged --name "$CONTAINER" \
    -v "$DATA_DIR:/data" \
    -p "$PORT:5555" \
    "$REDROID_IMAGE" \
    androidboot.redroid_width="$W" \
    androidboot.redroid_height="$H" \
    androidboot.redroid_dpi="$DPI" \
    androidboot.redroid_gpu_mode=guest

echo "== [4/5] 等 Android 启动完成 =="
adb connect "localhost:$PORT"
booted=""
for _ in $(seq 1 60); do
    b=$(adb -s "localhost:$PORT" shell getprop sys.boot_completed 2>/dev/null | tr -d '\r')
    if [[ "$b" == "1" ]]; then booted=1; break; fi
    sleep 2
done
[[ -n "$booted" ]] || { echo "boot 超时,查看日志:docker logs $CONTAINER"; exit 1; }
echo "  Android 已启动"

echo "== [5/5] 安装高德 =="
adb -s "localhost:$PORT" install-multiple \
    "$APK_DIR"/base.apk \
    "$APK_DIR"/split_config.arm64_v8a.apk \
    "$APK_DIR"/split_config.xxhdpi.apk \
    "$APK_DIR"/split_config.zh.apk

echo
echo "完成。日常使用:"
echo "  scrcpy -s localhost:$PORT        # 显示高德窗口,支持触摸和声音"
echo "  docker stop $CONTAINER           # 停止"
echo "  重新启动容器:docker start $CONTAINER(数据在 $DATA_DIR,不会丢)"
echo
echo "提示:GPS 需要容器内装模拟定位 App(见 README 已知限制);"
echo "     地图浏览用高德自带网络定位即可。"
