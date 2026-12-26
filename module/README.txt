BakaSU Parasite v1.2
====================

特点：
  - 零修改 BakaSU 内核 / kernelsu.ko / boot.img。
  - 采用 fgetpriority 同款伴生 `.ko` 热加载方式：
      ko/<kmi>_arm64_bakasu_parasite.ko -> 安装时按 uname -r 选定为 ko/bakasu_parasite.ko
      service.sh 从 /proc/kallsyms 读取 kallsyms_lookup_name 地址并 insmod 加载。
  - 同时保留零 `.ko` / 零改内核的 dynamic-manager 兼容回退开关。

覆盖 KMI（arm64 GKI 5.10–6.18）：
  android12-5.10, android13-5.10, android13-5.15, android14-5.15,
  android14-6.1, android15-6.6, android16-6.12,
  android17-6.18-kg5, android17-6.18-kg6

授权双模式：
  1. 伴生 LKM 单 UID 模式（默认推荐）
     - 通过 /sys/module/bakasu_parasite/parameters/uid (0600, root) 仅注册单个应用 UID (10000-19999)。
     - 通过 do_track_throne 的 kretprobe + workqueue 在重扫后自动恢复该 UID。
     - 卸载模块时 rmmod 自动注销，不留内核痕迹。
  2. dynamic-manager 兼容回退开关（可选）
     - 若 bakasu_parasite.ko 未加载或目标内核符号缺失，可开启此开关读取宿主 APK v2 签名注册。
     - 受内核 apk_sign.c 限制：仅单 v2 签名块、无 v1 MANIFEST.MF、无 v3 等未知块、证书 256-1024 字节。
     - WebUI 会提前执行 dm-check 并警告共用同一签名的其他应用。

紧急恢复：
  echo 0 > /sys/module/bakasu_parasite/parameters/uid
  rmmod bakasu_parasite
  [ -f /data/adb/bakasu_parasite/dm_owned ] && /data/adb/modules/bakasu_parasite/bin/parasite_ctl dm-clear
  sed -i 's/^enabled=1/enabled=0/' /data/adb/bakasu_parasite/config.conf
  am force-stop <host_pkg>
