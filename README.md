# 高德地图跑在小米 Thor 原生 Ubuntu 上

目标设备:小米 12S Ultra(thor),原生 Ubuntu(24.04/26.04,内核 7.2.10-thor),ARM64。
不用 Waydroid。选定方案:**redroid(Docker 里的安卓容器)+ scrcpy 显示**。

## 为什么是 redroid

- Waydroid 需要 LXC + Wayland 合成器深度集成,依赖重、和桌面绑定死;redroid 只是 Docker 容器,`docker run` 就起,scrcpy 一个窗口看,不满意 `docker rm` 就删,干净。
- ARM64 主机跑 ARM64 镜像,**原生执行,没有指令翻译**,高德的 arm64 so 直接跑。
- 安卓数据放宿主机目录(`/data` 挂载),容器随便重建,数据不丢。
- 高德 APK 已从三星(Android 12)上抽出,和 Android 12 的 redroid 镜像正好匹配。

## 前提:内核必须支持 binderfs

redroid 官方要求的内核特性:**binderfs、ashmem/memfd、ION/DMA-BUF Heaps、IPv6、4K 页**。
7.x 内核默认有 memfd 和 DMA-BUF heaps,关键看 **binder**:

```bash
grep -qw binderfs /proc/filesystems || grep -qw binder /proc/filesystems
```

thor 是自编译内核,大概率默认没开 binder。如果上面命令没输出,需要在内核 config 里打开
`CONFIG_ANDROID=y`、`CONFIG_ANDROID_BINDER_IPC=y`、`CONFIG_ANDROID_BINDERFS=y` 重编。
(顺带 `CONFIG_ION`/DMA-BUF heaps 一般已开,不用动。)

## 部署

1. 把这个目录连同 `apk/` 传到手机(scp 走手机上已监听的 ssh):

   ```bash
   # 在三星 Termux 上执行,IP 换成手机实际 IP
   scp -r ~/pypro/amap-ubuntu user@<手机IP>:~/
   ```

2. 在手机 Ubuntu 上执行:

   ```bash
   sudo apt update && sudo apt install -y docker.io adb scrcpy
   cd ~/amap-ubuntu
   sudo ./setup-redroid.sh
   ```

   脚本会:起 redroid 容器 → 等 boot 完成 → `adb install-multiple` 装高德 → 提示后续命令。

3. 日常使用:

   ```bash
   scrcpy -s localhost:5555          # 弹窗显示高德,支持触摸;scrcpy>=2.0 还带声音
   ```

   想要更贴近"手机 App"的感觉,可在 Phosh/GNOME 里给这条命令建个 .desktop。

## 已知限制

- **GPU 软渲染**:脚本默认 `androidboot.redroid_gpu_mode=guest`(SwiftShader)。
  Adreno 直通需要容器里有完整 mesa/GBM 栈,pmOS 类移植基本没有,别指望硬件加速。
  地图平移缩放会有点钝,但可用;以后想折腾可试 `=host`。
- **GPS**:redroid 没有模拟器 console,`adb emu geo fix` 不可用。
  - 地图浏览/搜索:高德自带的网络定位(WiFi/基站)在容器里就能工作,够用。
  - 真导航:要么装容器内模拟定位 App(开发者选项 → 选择模拟位置信息应用),
    要么导航这种场景老实回安卓——这台机器是双系统的话,按需求切。
- **风控**:国产 App 普遍检测容器/无 SIM 环境。高德目前不封,但登录态异常时先怀疑这个。
- 内核若没开 binder 又不想重编:退回**网页版**(浏览器开 amap.com,Geoclue 可喂定位),
  功能够浏览和路线规划,没有语音导航。

## apk/ 目录

从三星 `pm path com.autonavi.minimap` 抽出的拆分 APK(base + arm64_v8a + xxhdpi + zh),
重抽方法:

```bash
# Termux 上
mkdir -p apk && cd apk
pm path com.autonavi.minimap | sed 's/package://' | xargs -n1 cp -v
```

体积约 250MB,已进 .gitignore,不要提交。
