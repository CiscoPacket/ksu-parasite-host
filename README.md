# ksu-parasite-host

Host an uninstalled KernelSU / `manager-spoofed` APK inside any chosen Android app without modifying the host app's APK or patching `kernelsu.ko` / `boot.img`.

## Architecture

- **Companion LKM (`ko/kernelsu_parasite.ko`)**: Lightweight `arm64` kernel module (GKI `5.10–6.18`, loaded hot via `service.sh` + `kallsyms_lookup_name_fn`, same deployment pattern as `fgetpriority`). Uses `__nocfi` indirect calls with dual-mode symbol compatibility:
  - `multi_sig`: resolves `ksu_register_manager` / `ksu_unregister_manager_by_signature_index` (multi-signature forks) and attaches a `kretprobe` + workqueue on `do_track_throne` (fallback `track_throne`).
  - `single_appid`: falls back to upstream `tiann/KernelSU`'s `ksu_set_manager_appid` (storing `uid % 100000`) with a `kretprobe` + workqueue on `track_throne`; temporarily replaces an installed official manager while active and restores it via `track_throne(false)` on clear/unload.
- **Zero-kernel-change fallback (`dynamic-manager`)**: Optional toggle in WebUI / `config.conf` (`fallback_dm=1`). Only available on KernelSU forks implementing `KSU_IOCTL_DYNAMIC_MANAGER` (`'K'`, `103`). When `kernelsu_parasite.ko` is not loaded, verifies the host APK against `apk_sign.c` rules (single v2 signing block, no v1 `META-INF/MANIFEST.MF`, no unknown/v3 blocks, cert `256–1024` bytes), scans installed apps for shared certificates, and registers via `KSU_IOCTL_DYNAMIC_MANAGER` only with a module-owned marker (`dm_owned`).
- **Zygisk loader (`native/`, `java/`)**: Activates strictly for the single configured host app main process (`DLCLOSE_MODULE_LIBRARY` on all other apps). Transfers `manager.apk` and `loader.dex` over `SCM_RIGHTS`, bind-mounts extracted native libraries read-only inside the host's private mount namespace, and loads the manager via `InMemoryDexClassLoader` + isolated `AssetManager` (`ApkAssets.loadFromFd`) + `IPackageManager` / `IActivityTaskManager` proxies.
- **WebUI (`module/webroot/`)**: Offline Material 3 Expressive interface (Status / Host Picker / Payload & Logs).

## Supported KMIs (`arm64`)

`android12-5.10`, `android13-5.10`, `android13-5.15`, `android14-5.15`, `android14-6.1`, `android15-6.6`, `android16-6.12`, `android17-6.18-kg5`, `android17-6.18-kg6`

## Usage

1. Download `kernelsu-parasite-v1.2.zip` from GitHub Actions Artifacts and flash in KernelSU Manager (requires Zygisk Next / NeoZygisk on `arm64-v8a`).
2. Open the module WebUI.
3. Under **载荷**, import an official or `manager-spoofed` APK.
4. Under **宿主**, pick any regular app (UID `10000–19999`) and enable the toggle.
5. Force-stop and reopen the host app.

## Emergency recovery

```sh
echo 0 > /sys/module/kernelsu_parasite/parameters/uid
rmmod kernelsu_parasite
[ -f /data/adb/kernelsu_parasite/dm_owned ] && /data/adb/modules/kernelsu_parasite/bin/parasite_ctl dm-clear
sed -i 's/^enabled=1/enabled=0/' /data/adb/kernelsu_parasite/config.conf
am force-stop <host_pkg>
```

## License

GPL-2.0 (see [LICENSE](LICENSE)).
