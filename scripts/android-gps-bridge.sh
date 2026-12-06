#!/usr/bin/env bash
# 在安卓手机 Termux 中运行此脚本, 把手机真实 GPS 实时推送到 Thor Ubuntu 手机的 gmap (UDP 5001)
# 前提: 安卓已安装 Termux:API App, 且在 Termux 中执行过 pkg install termux-api python
# 用法: ./android-gps-bridge.sh 192.168.2.83

THOR_IP="${1:-192.168.2.83}"
PORT="${2:-5001}"

echo "正在通过 Termux GPS 向 ${THOR_IP}:${PORT} 推送实时位置 (Ctrl+C 退出)..."
python3 - "$THOR_IP" "$PORT" <<'PY'
import json, socket, subprocess, sys, time

host, port = sys.argv[1], int(sys.argv[2])
sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)

while True:
    try:
        out = subprocess.check_output(["termux-location", "-p", "gps", "-r", "last"], timeout=5)
        d = json.loads(out)
        lat = d["latitude"]
        lon = d["longitude"]
        spd = d.get("speed", 0.0)
        brg = d.get("bearing", -1.0)
        msg = f"{lat:.7f},{lon:.7f},{spd:.2f},{brg:.1f}\n".encode()
        sock.sendto(msg, (host, port))
        print(f"发送 GPS: {lat:.6f}, {lon:.6f} 速度={spd*3.6:.1f}km/h 航向={brg:.0f}")
    except Exception as e:
        print("等待 GPS 定位:", e)
    time.sleep(1.0)
PY
