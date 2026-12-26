KernelSU Parasite v1.2
====================
Author: Gemini Helium

特点：
  - 零修改 KernelSU 内核 / kernelsu.ko / boot.img。
  - 采用 fgetpriority 同款伴生 `.ko` 热加载方式：
      ko/<kmi>_arm64_kernelsu_parasite.ko -> 安装时按 uname -r 选定为 ko/kernelsu_parasite.ko
      service.sh 从 /proc/kallsyms 读取 kallsyms_lookup_name 地址并 insmod 加载。
  - 兼容宿主启动页 singleTop/singleTask（自动选择 LAUNCH_MULTIPLE stub）、混淆版 WebUI 主题及禁用硬件加速的宿主。
  - 附带 libsu RootServerMain 覆盖层（root_assets.apk），支持寄生模式下正常读取超级用户应用列表。
  - WebUI 底栏单行显示；载荷导入支持 Android 系统自带文件选择器（KsuIO 并发预取直写 / 4 线程 ksu.spawn 分片并行解码合并 / 4 路预取 exec 回退）。

覆盖 KMI（arm64 GKI 5.10–6.18）：
  android12-5.10, android13-5.10, android13-5.15, android14-5.15,
  android14-6.1, android15-6.6, android16-6.12,
  android17-6.18-kg5, android17-6.18-kg6

授权双模式：
  1. 伴生 LKM 单 UID 模式（默认推荐，双模式符号兼容）
     - 通过 /sys/module/kernelsu_parasite/parameters/uid (0600, root) 仅注册单个应用 UID (10000-19999)。
     - multi_sig：优先解析 ksu_register_manager / ksu_unregister_manager_by_signature_index + do_track_throne（兼容 track_throne）。
     - single_appid：自动回退原版 tiann/KernelSU 的 ksu_set_manager_appid (传入 uid % 100000) + track_throne；启用期间会临时顶掉官方管理器 appid，清零/卸载时写 -1 并调用 track_throne(false) 尝试恢复。
     - 通过 kretprobe + workqueue 在重扫后自动恢复；卸载模块时 rmmod 自动注销，不留内核痕迹。
  2. dynamic-manager 兼容回退开关（可选，仅限支持 KSU_IOCTL_DYNAMIC_MANAGER 的分支内核）
     - 若 kernelsu_parasite.ko 未加载或目标内核符号缺失，可开启此开关读取宿主 APK v2 签名注册。
     - 受内核 apk_sign.c 限制：仅单 v2 签名块、无 v1 MANIFEST.MF、无 v3 等未知块、证书 256-1024 字节。
     - WebUI 会提前执行 dm-check 并警告共用同一签名的其他应用。

紧急恢复：
  echo 0 > /sys/module/kernelsu_parasite/parameters/uid
  rmmod kernelsu_parasite
  [ -f /data/adb/kernelsu_parasite/dm_owned ] && /data/adb/modules/kernelsu_parasite/bin/parasite_ctl dm-clear
  sed -i 's/^enabled=1/enabled=0/' /data/adb/kernelsu_parasite/config.conf
  am force-stop <host_pkg>
