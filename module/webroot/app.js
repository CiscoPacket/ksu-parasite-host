(function () {
  "use strict";

  const CFG_DIR = "/data/adb/kernelsu_parasite";
  const CFG_FILE = `${CFG_DIR}/config.conf`;
  const META_FILE = `${CFG_DIR}/manager.conf`;
  const APK_FILE = `${CFG_DIR}/manager.apk`;
  const NATIVE_DIR = `${CFG_DIR}/native/arm64-v8a`;
  const LOG_FILE = `${CFG_DIR}/parasite.log`;
  const MOD_DIR = "/data/adb/modules/kernelsu_parasite";
  const KO_PATH = `${MOD_DIR}/ko/kernelsu_parasite.ko`;
  const CTL = `${MOD_DIR}/bin/parasite_ctl`;
  const PKG_RE = /^[a-zA-Z0-9_]+(\.[a-zA-Z0-9_]+)+$/;

  const isPreview = typeof window.ksu === "undefined";

  const state = {
    kernel: {
      supported: false, uid: 0, ksu_version: 0, kmi: "", ko_loaded: false, ko_status: "",
      dm_active: false, dm_size: 0, dm_hash: "", dm_owned: false, error: "",
    },
    ko: { exists: false, path: KO_PATH },
    config: { enabled: false, host_pkg: "", host_uid: 0, auto_load_ko: true, fallback_dm: false },
    meta: { manager_pkg: "", app_class: "", main_activity: "" },
    apps: [],
    filter: "user",
    search: "",
    activeTab: "status",
  };

  function shQuote(v) {
    return `'${String(v).replace(/'/g, `'\\''`)}'`;
  }

  function exec(cmd) {
    if (isPreview) return mockExec(cmd);
    return new Promise((resolve) => {
      const cb = `__bks_cb_${Date.now()}_${Math.floor(Math.random() * 1e6)}`;
      window[cb] = (errno, stdout, stderr) => {
        delete window[cb];
        resolve({ errno, stdout: String(stdout || ""), stderr: String(stderr || "") });
      };
      try {
        window.ksu.exec(cmd, "{}", cb);
      } catch (e) {
        delete window[cb];
        resolve({ errno: -1, stdout: "", stderr: String(e) });
      }
    });
  }

  function mockExec(cmd) {
    if (cmd.includes(" status")) {
      return Promise.resolve({
        errno: 0,
        stdout: '{"supported":true,"uid":10234,"ksu_version":35012,"kmi":"android15-6.6","ko_loaded":true,"ko_status":"uid=10234 reg=1 unreg=1 rp=1 mark=1","dm_active":false,"dm_size":0,"dm_hash":"","dm_owned":false,"error":""}',
        stderr: "",
      });
    }
    if (cmd.includes("kernelsu_parasite.ko")) {
      return Promise.resolve({ errno: 0, stdout: "exists\n", stderr: "" });
    }
    if (cmd.includes("dm-check")) {
      return Promise.resolve({
        errno: 0,
        stdout: '{"ok":true,"compatible":true,"size":716,"hash":"abcd1234","has_v1":false,"unexpected_block":false,"v2_blocks":1,"error":"","shared_count":0,"shared_pkgs":[]}',
        stderr: "",
      });
    }
    if (cmd.includes("cat " + shQuote(CFG_FILE))) {
      return Promise.resolve({
        errno: 0,
        stdout: "enabled=0\nhost_pkg=com.example.notes\nhost_uid=10234\nauto_load_ko=1\nfallback_dm=1\n",
        stderr: "",
      });
    }
    if (cmd.includes("cat " + shQuote(META_FILE))) {
      return Promise.resolve({
        errno: 0,
        stdout: "manager_pkg=abcxyz.defghi.jklmno\napp_class=abcxyz.defghi.jklmno.App\nmain_activity=abcxyz.defghi.jklmno.Main\n",
        stderr: "",
      });
    }
    if (cmd.includes("packages.list")) {
      return Promise.resolve({
        errno: 0,
        stdout: "com.example.notes 10234\ncom.example.calc 10240\ncom.android.calculator2 10112\n",
        stderr: "",
      });
    }
    if (cmd.includes("tail ")) {
      return Promise.resolve({ errno: 0, stdout: "[preview] kmi=android15-6.6 fallback_dm=1\n", stderr: "" });
    }
    return Promise.resolve({ errno: 0, stdout: "ok\n", stderr: "" });
  }

  function parseKv(text) {
    const out = {};
    for (const line of String(text || "").split(/\r?\n/)) {
      const idx = line.indexOf("=");
      if (idx > 0) out[line.slice(0, idx).trim()] = line.slice(idx + 1).trim();
    }
    return out;
  }

  let toastTimer = null;
  function toast(msg) {
    const el = document.getElementById("snackbar");
    el.textContent = msg;
    el.hidden = false;
    clearTimeout(toastTimer);
    toastTimer = setTimeout(() => { el.hidden = true; }, 3200);
  }

  function confirmDialog(title, body) {
    return new Promise((resolve) => {
      const back = document.getElementById("dialogBackdrop");
      document.getElementById("dialogTitle").textContent = title;
      document.getElementById("dialogBody").textContent = body;
      back.hidden = false;
      const done = (val) => {
        back.hidden = true;
        document.getElementById("dialogCancel").onclick = null;
        document.getElementById("dialogConfirm").onclick = null;
        resolve(val);
      };
      document.getElementById("dialogCancel").onclick = () => done(false);
      document.getElementById("dialogConfirm").onclick = () => done(true);
    });
  }

  function switchTab(tab) {
    state.activeTab = tab;
    const titles = { status: "寄生状态", apps: "选择宿主", payload: "载荷与日志" };
    document.getElementById("pageTitle").textContent = titles[tab] || "KernelSU Parasite";
    document.querySelectorAll(".tab-panel").forEach((p) => p.classList.toggle("active", p.id === `tab-${tab}`));
    document.querySelectorAll(".nav-pill").forEach((b) => {
      const active = b.dataset.tab === tab;
      b.classList.toggle("active", active);
      b.setAttribute("aria-selected", String(active));
    });
    if (tab === "apps" && state.apps.length === 0) loadApps();
    if (tab === "payload") loadLogs();
  }

  function renderStatus() {
    const k = state.kernel;
    const chip = document.getElementById("kernelChip");
    if (k.supported) {
      chip.textContent = `伴生 .ko 已加载 (KSU v${k.ksu_version})`;
      chip.className = "status-chip ok";
    } else if (k.error === "ko_not_loaded") {
      chip.textContent = state.config.fallback_dm ? "回退兼容模式" : "伴生 .ko 未加载";
      chip.className = state.config.fallback_dm ? "status-chip warn" : "status-chip err";
    } else {
      chip.textContent = k.error || "驱动状态异常";
      chip.className = "status-chip err";
    }

    const modeChip = document.getElementById("modeChip");
    if (k.supported && k.uid > 0) {
      modeChip.textContent = `单 UID: ${k.uid}`;
      modeChip.className = "status-chip ok";
    } else if (k.dm_active) {
      modeChip.textContent = k.dm_owned ? "dynamic-manager 已启用" : "外部 dynamic-manager";
      modeChip.className = "status-chip warn";
    } else {
      modeChip.textContent = "未授权";
      modeChip.className = "status-chip subtle";
    }
    document.getElementById("previewChip").hidden = !isPreview;

    const host = state.config.host_pkg;
    document.getElementById("heroHeadline").textContent = host ? host : "未配置宿主";
    const subParts = [];
    if (state.config.enabled && host) subParts.push("寄生已启用");
    else if (host) subParts.push("已选宿主，当前暂停");
    else subParts.push("导入 KernelSU APK 并选择一个普通应用作为宿主");
    if (state.meta.manager_pkg) subParts.push(`载荷: ${state.meta.manager_pkg}`);
    document.getElementById("heroSub").textContent = subParts.join(" · ");

    document.getElementById("enableToggle").checked = !!state.config.enabled;
    document.getElementById("autoKoToggle").checked = !!state.config.auto_load_ko;
    document.getElementById("fallbackDmToggle").checked = !!state.config.fallback_dm;

    if (k.supported && k.uid > 0) {
      document.getElementById("kernelUidText").textContent = `单 UID 授权: UID ${k.uid}`;
    } else if (k.dm_active) {
      const shortHash = (k.dm_hash || "").slice(0, 12);
      document.getElementById("kernelUidText").textContent = `dynamic-manager: size=${k.dm_size} hash=${shortHash}…`;
    } else {
      document.getElementById("kernelUidText").textContent = "未授权";
    }

    document.getElementById("hostInfoText").textContent = host ? `${host} (UID ${state.config.host_uid || "?"})` : "未选择";
    document.getElementById("restartHostBtn").disabled = !host;
    document.getElementById("syncUidBtn").disabled = !host || (!k.supported && !state.config.fallback_dm);

    document.getElementById("kmiText").textContent = `${k.kmi || "未知"}${k.ko_loaded ? " · kernelsu_parasite.ko 已加载" : " · 未加载"}`;
    const koStatus = document.getElementById("koStatusText");
    if (k.supported && k.ko_status) {
      koStatus.textContent = `${state.ko.path} (${k.ko_status})`;
    } else if (state.ko.exists) {
      koStatus.textContent = `${state.ko.path} (已就绪，点击右上加载)`;
    } else {
      koStatus.textContent = k.kmi ? `未找到匹配 ko/kernelsu_parasite.ko (KMI: ${k.kmi})` : "未找到 ko/kernelsu_parasite.ko";
    }
    document.getElementById("loadKoBtn").disabled = !state.ko.exists;

    document.getElementById("metaPkg").textContent = state.meta.manager_pkg || "未导入";
    document.getElementById("metaActivity").textContent = state.meta.main_activity || "—";
    document.getElementById("metaApp").textContent = state.meta.app_class || "—";
  }

  async function locateHostApk(pkg) {
    if (!pkg || !PKG_RE.test(pkg)) return "";
    const r = await exec(`pm path ${shQuote(pkg)} 2>/dev/null | sed -n 's/^package://p'`);
    const lines = (r.stdout || "").split(/\r?\n/).map((s) => s.trim()).filter(Boolean);
    return lines.find((l) => l.endsWith("/base.apk")) || lines[0] || "";
  }

  async function runDmCheck(pkg) {
    const apk = await locateHostApk(pkg);
    if (!apk && !isPreview) return { ok: false, compatible: false, error: "host_apk_not_found", shared_count: 0, shared_pkgs: [] };
    const r = await exec(`pm list packages -f 2>/dev/null | ${shQuote(CTL)} dm-check ${shQuote(pkg)} ${shQuote(apk || "/data/app/mock/base.apk")}`);
    try {
      return JSON.parse((r.stdout || "").trim());
    } catch {
      return { ok: false, compatible: false, error: "parse_error", shared_count: 0, shared_pkgs: [] };
    }
  }

  function formatDmError(err) {
    switch (err) {
      case "cert_size_out_of_range": return "证书大小不在 256–1024 字节范围内（内核 apk_sign.c / dynamic_manager.c 限制）";
      case "has_v1_signature": return "该 APK 含 v1 签名 (META-INF/MANIFEST.MF)，会被内核 apk_sign.c 拒绝";
      case "unexpected_sig_block": return "该 APK 含 v3 或未知签名块，会被内核 apk_sign.c 拒绝";
      case "bad_v2_block_count": return "APK v2 签名块数量不是 1";
      case "no_v2_sig_block": return "该 APK 没有 APK v2 签名块";
      default: return err || "未知签名错误";
    }
  }

  async function applyAuth(next) {
    if (!next.enabled || !next.host_pkg) {
      if (state.kernel.supported) await exec(`${shQuote(CTL)} clear`);
      if (state.kernel.dm_owned) await exec(`${shQuote(CTL)} dm-clear`);
      return true;
    }

    if (state.kernel.supported) {
      if (state.kernel.dm_owned) await exec(`${shQuote(CTL)} dm-clear`);
      const sr = await exec(`${shQuote(CTL)} set ${next.host_uid}`);
      if (sr.errno !== 0) {
        toast(`单 UID 授权失败: ${sr.stderr || sr.stdout}`);
        return false;
      }
      return true;
    }

    if (next.fallback_dm) {
      const apk = await locateHostApk(next.host_pkg);
      if (!apk && !isPreview) {
        toast("未找到宿主 APK 路径");
        return false;
      }
      const dr = await exec(`${shQuote(CTL)} dm-set ${shQuote(apk || "/data/app/mock/base.apk")}`);
      if (dr.errno !== 0) {
        toast(`dynamic-manager 启用失败: ${(dr.stderr || dr.stdout || "").trim()}`);
        return false;
      }
      return true;
    }

    toast("内核未支持单 UID ioctl，且未开启 dynamic-manager 回退");
    return false;
  }

  async function saveConfig(next, applyNow = true) {
    const content = [
      `enabled=${next.enabled ? "1" : "0"}`,
      `host_pkg=${next.host_pkg || ""}`,
      `host_uid=${Number(next.host_uid) || 0}`,
      `auto_load_ko=${next.auto_load_ko ? "1" : "0"}`,
      `fallback_dm=${next.fallback_dm ? "1" : "0"}`,
    ].join("\n") + "\n";
    const cmd = `mkdir -p ${shQuote(CFG_DIR)} && printf %s ${shQuote(content)} > ${shQuote(CFG_FILE + ".tmp")} && chmod 0600 ${shQuote(CFG_FILE + ".tmp")} && mv ${shQuote(CFG_FILE + ".tmp")} ${shQuote(CFG_FILE)}`;
    const r = await exec(cmd);
    if (r.errno !== 0) {
      toast(`保存配置失败: ${r.stderr || r.errno}`);
      return false;
    }
    state.config = {
      enabled: !!next.enabled,
      host_pkg: next.host_pkg || "",
      host_uid: Number(next.host_uid) || 0,
      auto_load_ko: !!next.auto_load_ko,
      fallback_dm: !!next.fallback_dm,
    };
    let ok = true;
    if (applyNow) ok = await applyAuth(state.config);
    await refreshStatus();
    return ok;
  }

  async function confirmDynamicManagerIfNeeded(pkg) {
    if (state.kernel.supported || !state.config.fallback_dm) return true;
    toast("正在校验宿主 APK v2 签名与共享证书…");
    const chk = await runDmCheck(pkg);
    if (!chk.compatible) {
      toast(`无法回退: ${formatDmError(chk.error)}`);
      return false;
    }
    if (chk.shared_count > 0) {
      const sample = (chk.shared_pkgs || []).slice(0, 6).join("\n");
      return await confirmDialog(
        "检测到共享签名证书",
        `共有 ${chk.shared_count} 个其他应用与 ${pkg} 共用同一签名证书（size=${chk.size}）。\n启用 dynamic-manager 后这些应用也会获得 manager 权限：\n${sample}${chk.shared_count > 6 ? "\n…" : ""}\n确定继续？`
      );
    }
    return true;
  }

  async function refreshStatus() {
    const [stRes, cfgRes, metaRes] = await Promise.all([
      exec(`${shQuote(CTL)} status`),
      exec(`cat ${shQuote(CFG_FILE)} 2>/dev/null || true`),
      exec(`cat ${shQuote(META_FILE)} 2>/dev/null || true`),
    ]);
    try {
      state.kernel = JSON.parse((stRes.stdout || "").trim());
    } catch {
      state.kernel = {
        supported: false, uid: 0, ksu_version: 0, kmi: "", ko_loaded: false, ko_status: "",
        dm_active: false, dm_size: 0, dm_hash: "", dm_owned: false, error: "parse_error",
      };
    }

    const cfg = parseKv(cfgRes.stdout);
    state.config = {
      enabled: cfg.enabled === "1",
      host_pkg: cfg.host_pkg || "",
      host_uid: Number(cfg.host_uid) || 0,
      auto_load_ko: cfg.auto_load_ko !== "0",
      fallback_dm: cfg.fallback_dm === "1",
    };

    const meta = parseKv(metaRes.stdout);
    state.meta = {
      manager_pkg: meta.manager_pkg || "",
      app_class: meta.app_class || "",
      main_activity: meta.main_activity || "",
    };

    const kr = await exec(`[ -f ${shQuote(KO_PATH)} ] && echo exists || true`);
    state.ko = { exists: (kr.stdout || "").trim() === "exists", path: KO_PATH };
    renderStatus();
  }

  async function loadApps() {
    const listEl = document.getElementById("appList");
    listEl.innerHTML = '<div class="empty-state">正在读取应用列表…</div>';

    let userSet = null;
    if (!isPreview && window.ksu && typeof window.ksu.pm === "function") {
      try {
        const pm = window.ksu.pm();
        const raw = await pm.listPackages("user");
        const arr = typeof raw === "string" ? JSON.parse(raw) : raw;
        if (Array.isArray(arr)) userSet = new Set(arr);
      } catch { /* fallback below */ }
    }
    if (!userSet && !isPreview) {
      const r = await exec("pm list packages -3 2>/dev/null | sed 's/^package://'");
      userSet = new Set((r.stdout || "").split(/\r?\n/).map((s) => s.trim()).filter(Boolean));
    }

    const pkgListRes = await exec("awk '$2 >= 10000 && $2 <= 19999 { print $1, $2 }' /data/system/packages.list 2>/dev/null");
    const items = [];
    for (const line of (pkgListRes.stdout || "").split(/\r?\n/)) {
      const parts = line.trim().split(/\s+/);
      if (parts.length < 2) continue;
      const pkg = parts[0];
      const uid = Number(parts[1]);
      if (!PKG_RE.test(pkg) || uid < 10000 || uid > 19999) continue;
      const isUser = isPreview ? !pkg.startsWith("com.android.") : (userSet ? userSet.has(pkg) : true);
      items.push({ pkg, uid, isUser, label: pkg });
    }

    if (!isPreview && window.ksu && typeof window.ksu.pm === "function" && items.length > 0) {
      try {
        const pm = window.ksu.pm();
        const infoRaw = await pm.getPackagesInfo(JSON.stringify(items.slice(0, 400).map((i) => i.pkg)));
        const infos = typeof infoRaw === "string" ? JSON.parse(infoRaw) : infoRaw;
        if (Array.isArray(infos)) {
          const map = new Map(infos.map((x) => [x.packageName, x.appLabel || x.label]));
          for (const it of items) {
            if (map.get(it.pkg)) it.label = map.get(it.pkg);
          }
        }
      } catch { /* keep package name */ }
    }

    items.sort((a, b) => a.label.localeCompare(b.label, "zh-CN"));
    state.apps = items;
    renderApps();
  }

  function renderApps() {
    const listEl = document.getElementById("appList");
    const q = state.search.trim().toLowerCase();
    const filtered = state.apps.filter((a) => {
      if (state.filter === "user" && !a.isUser) return false;
      if (q && !a.pkg.toLowerCase().includes(q) && !a.label.toLowerCase().includes(q) && !String(a.uid).includes(q)) return false;
      return true;
    });
    if (filtered.length === 0) {
      listEl.innerHTML = '<div class="empty-state">没有匹配的应用</div>';
      return;
    }
    listEl.innerHTML = "";
    for (const app of filtered) {
      const row = document.createElement("div");
      const selected = state.config.host_pkg === app.pkg;
      row.className = "list-row" + (selected ? " selected" : "");
      const text = document.createElement("div");
      text.className = "row-text";
      const t = document.createElement("div");
      t.className = "row-title";
      t.textContent = app.label;
      const d = document.createElement("div");
      d.className = "row-desc mono";
      d.textContent = `${app.pkg} · UID ${app.uid}`;
      text.appendChild(t);
      text.appendChild(d);

      const btn = document.createElement("button");
      btn.className = selected ? "filled-btn" : "tonal-btn";
      btn.textContent = selected ? "当前宿主" : "选为宿主";
      btn.onclick = async () => {
        const ok = await confirmDialog(
          "切换寄生宿主",
          `将 ${app.label} (${app.pkg}, UID ${app.uid}) 设为 KernelSU 宿主？不会修改该应用的 APK。`
        );
        if (!ok) return;
        if (!(await confirmDynamicManagerIfNeeded(app.pkg))) return;
        const saved = await saveConfig({ ...state.config, enabled: true, host_pkg: app.pkg, host_uid: app.uid }, true);
        if (saved) {
          toast(`已设为宿主: ${app.pkg}，强停重开生效`);
          renderApps();
        }
      };
      row.appendChild(text);
      row.appendChild(btn);
      listEl.appendChild(row);
    }
  }

  function setImportProgress(msg) {
    const el = document.getElementById("importProgress");
    if (!el) return;
    if (!msg) {
      el.hidden = true;
      el.textContent = "";
    } else {
      el.hidden = false;
      el.textContent = msg;
    }
  }

  function readBlobBase64(blob) {
    return new Promise((resolve, reject) => {
      const reader = new FileReader();
      reader.onload = () => {
        const res = String(reader.result || "");
        const comma = res.indexOf(",");
        resolve(comma >= 0 ? res.slice(comma + 1) : res);
      };
      reader.onerror = () => reject(reader.error || new Error("读取文件失败"));
      reader.readAsDataURL(blob);
    });
  }

  function getKsuOutputStream() {
    if (isPreview || !window.ksu || typeof window.ksu.io !== "function") return null;
    try {
      const io = window.ksu.io();
      if (io && typeof io.FileOutputStream === "function") {
        const fos = io.FileOutputStream();
        if (fos && typeof fos.open === "function" && typeof fos.write === "function" && typeof fos.close === "function") {
          return fos;
        }
      }
    } catch { /* fallback to exec */ }
    return null;
  }

  function spawnAsync(cmd) {
    return new Promise((resolve, reject) => {
      const cb = `__bks_sp_${Date.now()}_${Math.floor(Math.random() * 1e6)}`;
      const errLines = [];
      let settled = false;
      const cleanup = () => {
        setTimeout(() => { delete window[cb]; }, 500);
      };
      const finish = (code, errMsg) => {
        if (settled) return;
        settled = true;
        cleanup();
        if (code === 0) resolve();
        else reject(new Error(errMsg || errLines.join("\n").trim() || `spawn exit=${code}`));
      };
      window[cb] = {
        stdout: { emit() {} },
        stderr: {
          emit(ev, data) {
            if (ev === "data" && data) errLines.push(String(data));
          },
        },
        emit(ev, val) {
          if (ev === "exit") {
            finish(Number(val));
          } else if (ev === "error") {
            const msg = val && val.message ? String(val.message) : String(val || "");
            finish(val && typeof val.exitCode === "number" ? val.exitCode : -1, msg);
          }
        },
      };
      try {
        window.ksu.spawn(cmd, "", "{}", cb);
      } catch (e) {
        finish(-1, e && e.message ? e.message : String(e));
      }
    });
  }

  function hasKsuSpawn() {
    return !isPreview && typeof window.ksu !== "undefined" && typeof window.ksu.spawn === "function";
  }

  function buildFinalizeImportCmd(srcExpr) {
    const tmpApk = `${APK_FILE}.tmp`;
    return [
      `set -e`,
      `SRC=${srcExpr}`,
      `[ -f "$SRC" ] || { echo "APK不存在" >&2; exit 1; }`,
      `mkdir -p ${shQuote(CFG_DIR)} ${shQuote(NATIVE_DIR)}`,
      `chmod 0700 ${shQuote(CFG_DIR)}`,
      `META=$(unzip -p "$SRC" AndroidManifest.xml | ${shQuote(CTL)} parse-axml)`,
      `if [ "$SRC" != ${shQuote(tmpApk)} ]; then cp "$SRC" ${shQuote(tmpApk)}; fi`,
      `chmod 0644 ${shQuote(tmpApk)} && mv ${shQuote(tmpApk)} ${shQuote(APK_FILE)}`,
      `rm -rf ${shQuote(NATIVE_DIR)}/*`,
      `unzip -o -j "$SRC" 'lib/arm64-v8a/*.so' -d ${shQuote(NATIVE_DIR)} >/dev/null`,
      `chmod 0755 ${shQuote(NATIVE_DIR)} ${shQuote(NATIVE_DIR)}/*.so`,
      `chcon -R u:object_r:apk_data_file:s0 ${shQuote(NATIVE_DIR)} 2>/dev/null || true`,
      `printf '%s\n' "$META" > ${shQuote(META_FILE + ".tmp")} && chmod 0600 ${shQuote(META_FILE + ".tmp")} && mv ${shQuote(META_FILE + ".tmp")} ${shQuote(META_FILE)}`,
      `printf '%s\n' "$META"`,
    ].join("\n");
  }

  async function importApkFile(file) {
    if (!file) return;
    if (!String(file.name || "").toLowerCase().endsWith(".apk")) {
      toast("请选择 .apk 文件");
      return;
    }
    if (file.size <= 0 || file.size > 200 * 1024 * 1024) {
      toast("APK 文件大小异常");
      return;
    }
    const pickBtn = document.getElementById("pickApkBtn");
    const manualBtn = document.getElementById("importApkBtn");
    pickBtn.disabled = true;
    manualBtn.disabled = true;
    const tmpApk = `${APK_FILE}.tmp`;
    const partsDir = `${CFG_DIR}/.apk_parts`;
    // 768 KB is an exact multiple of 3 bytes (1 MB base64, no intermediate '=' padding).
    const CHUNK_BYTES = 768 * 1024;
    const WORKERS = 4;
    const totalChunks = Math.ceil(file.size / CHUNK_BYTES);
    const totalMb = (file.size / (1024 * 1024)).toFixed(1);
    let moved = false;
    let usedParts = false;
    let fos = null;
    let streamId = "";
    try {
      setImportProgress(`准备导入 ${file.name} (${totalMb} MB)…`);
      if (isPreview) {
        setImportProgress(`预览模式：已模拟选择 ${file.name} (${totalMb} MB)`);
        toast("预览模式：已验证系统文件选择器回调");
        return;
      }
      const prep = await exec(
        `set -e\nmkdir -p ${shQuote(CFG_DIR)} ${shQuote(NATIVE_DIR)}\nchmod 0700 ${shQuote(CFG_DIR)}`
      );
      if (prep.errno !== 0) {
        throw new Error((prep.stderr || prep.stdout || "无法创建目录").trim());
      }

      fos = getKsuOutputStream();
      if (fos) {
        try {
          streamId = fos.open(tmpApk, false) || "";
        } catch {
          fos = null;
          streamId = "";
        }
      }

      const sliceB64 = (idx) => {
        const start = idx * CHUNK_BYTES;
        const end = Math.min(start + CHUNK_BYTES, file.size);
        return readBlobBase64(file.slice(start, end));
      };

      if (fos && streamId) {
        // Pipeline 4 concurrent FileReader reads/base64 encodes with in-process SuFileOutputStream writes.
        const pending = new Map();
        const fill = (fromIdx) => {
          for (let j = fromIdx; j < Math.min(totalChunks, fromIdx + WORKERS); j++) {
            if (!pending.has(j)) pending.set(j, sliceB64(j));
          }
        };
        let written = 0;
        for (let i = 0; i < totalChunks; i++) {
          fill(i);
          const b64 = await pending.get(i);
          pending.delete(i);
          fill(i + 1);
          if (!fos.write(streamId, b64)) {
            throw new Error("KsuIO 写入失败");
          }
          const chunkLen = Math.min(CHUNK_BYTES, file.size - i * CHUNK_BYTES);
          written += chunkLen;
          const pct = Math.min(100, Math.round((written / file.size) * 100));
          const curMb = (written / (1024 * 1024)).toFixed(1);
          setImportProgress(`并发直写 ${file.name}: ${pct}% (${curMb}/${totalMb} MB)`);
          await new Promise((r) => setTimeout(r, 0));
        }
        if (typeof fos.flush === "function") fos.flush(streamId);
        fos.close(streamId);
        streamId = "";
      } else if (hasKsuSpawn() && totalChunks > 1) {
        // True multi-threaded root import: N parallel ksu.spawn() workers decode into isolated part files.
        usedParts = true;
        const initParts = await exec(
          `set -e\nrm -rf ${shQuote(partsDir)}\nmkdir -p ${shQuote(partsDir)}\nchmod 0700 ${shQuote(partsDir)}`
        );
        if (initParts.errno !== 0) {
          throw new Error((initParts.stderr || initParts.stdout || "无法创建分片目录").trim());
        }
        const workerCount = Math.min(WORKERS, totalChunks);
        let nextIdx = 0;
        let bytesDone = 0;
        let aborted = false;
        let firstErr = null;
        const worker = async () => {
          while (!aborted) {
            const idx = nextIdx++;
            if (idx >= totalChunks) break;
            try {
              const start = idx * CHUNK_BYTES;
              const end = Math.min(start + CHUNK_BYTES, file.size);
              const b64 = await sliceB64(idx);
              if (aborted) break;
              const partPath = `${partsDir}/p_${idx}`;
              await spawnAsync(`base64 -d > ${shQuote(partPath)} <<'__BKS_B64__'\n${b64}\n__BKS_B64__`);
              bytesDone += end - start;
              const pct = Math.min(100, Math.round((bytesDone / file.size) * 100));
              const curMb = (bytesDone / (1024 * 1024)).toFixed(1);
              setImportProgress(`多线程写入 (${workerCount} 线程) ${file.name}: ${pct}% (${curMb}/${totalMb} MB)`);
            } catch (err) {
              if (!firstErr) firstErr = err;
              aborted = true;
              break;
            }
          }
        };
        await Promise.all(Array.from({ length: workerCount }, () => worker()));
        if (firstErr) throw firstErr;

        setImportProgress(`正在合并分片 (${totalChunks} 片)…`);
        const partList = Array.from({ length: totalChunks }, (_, i) => shQuote(`${partsDir}/p_${i}`)).join(" ");
        const mergeRes = await exec(
          `set -e\ncat ${partList} > ${shQuote(tmpApk)}\nchmod 0600 ${shQuote(tmpApk)}\nrm -rf ${shQuote(partsDir)}`
        );
        if (mergeRes.errno !== 0) {
          throw new Error((mergeRes.stderr || mergeRes.stdout || "合并分片失败").trim());
        }
        usedParts = false;
      } else {
        // Sequential exec fallback with 4-slot FileReader prefetch pipeline.
        const initTmp = await exec(`set -e\n: > ${shQuote(tmpApk)}\nchmod 0600 ${shQuote(tmpApk)}`);
        if (initTmp.errno !== 0) {
          throw new Error((initTmp.stderr || initTmp.stdout || "无法创建临时文件").trim());
        }
        const pending = new Map();
        const fill = (fromIdx) => {
          for (let j = fromIdx; j < Math.min(totalChunks, fromIdx + WORKERS); j++) {
            if (!pending.has(j)) pending.set(j, sliceB64(j));
          }
        };
        let written = 0;
        for (let i = 0; i < totalChunks; i++) {
          fill(i);
          const b64 = await pending.get(i);
          pending.delete(i);
          fill(i + 1);
          const wr = await exec(
            `base64 -d >> ${shQuote(tmpApk)} <<'__BKS_B64__'\n${b64}\n__BKS_B64__`
          );
          if (wr.errno !== 0) {
            throw new Error((wr.stderr || wr.stdout || "写入 APK 分片失败").trim());
          }
          const chunkLen = Math.min(CHUNK_BYTES, file.size - i * CHUNK_BYTES);
          written += chunkLen;
          const pct = Math.min(100, Math.round((written / file.size) * 100));
          const curMb = (written / (1024 * 1024)).toFixed(1);
          setImportProgress(`正在写入 ${file.name}: ${pct}% (${curMb}/${totalMb} MB)`);
        }
      }
      setImportProgress(`正在解析清单并提取 native 库…`);
      // Parse manifest and extract libs from tmpApk before overwriting manager.apk.
      const fin = await exec([
        `set -e`,
        `TMP=${shQuote(tmpApk)}`,
        `META=$(unzip -p "$TMP" AndroidManifest.xml | ${shQuote(CTL)} parse-axml)`,
        `rm -rf ${shQuote(NATIVE_DIR)}/*`,
        `unzip -o -j "$TMP" 'lib/arm64-v8a/*.so' -d ${shQuote(NATIVE_DIR)} >/dev/null`,
        `chmod 0755 ${shQuote(NATIVE_DIR)} ${shQuote(NATIVE_DIR)}/*.so`,
        `chcon -R u:object_r:apk_data_file:s0 ${shQuote(NATIVE_DIR)} 2>/dev/null || true`,
        `chmod 0644 "$TMP" && mv "$TMP" ${shQuote(APK_FILE)}`,
        `printf '%s\n' "$META" > ${shQuote(META_FILE + ".tmp")} && chmod 0600 ${shQuote(META_FILE + ".tmp")} && mv ${shQuote(META_FILE + ".tmp")} ${shQuote(META_FILE)}`,
        `printf '%s\n' "$META"`,
      ].join("\n"));
      if (fin.errno !== 0) {
        throw new Error((fin.stderr || fin.stdout || "解析或解压 APK 失败").trim());
      }
      moved = true;
      await refreshStatus();
      setImportProgress(`已导入: ${file.name} (${totalMb} MB)`);
      toast("APK 与 native 库导入完成");
    } catch (e) {
      const msg = (e && e.message) ? e.message : String(e);
      setImportProgress(`导入失败: ${msg}`);
      toast(`导入失败: ${msg}`);
    } finally {
      if (fos && streamId) {
        try { fos.close(streamId); } catch { /* ignore */ }
      }
      if (!isPreview && (!moved || usedParts)) {
        await exec(`rm -rf ${shQuote(partsDir)} ${moved ? "" : shQuote(tmpApk)}`);
      }
      pickBtn.disabled = false;
      manualBtn.disabled = false;
    }
  }

  async function importApk(apkPath) {
    const p = (apkPath || "").trim();
    if (!p.startsWith("/") || !p.endsWith(".apk")) {
      toast("请输入有效的 APK 绝对路径");
      return;
    }
    const btn = document.getElementById("importApkBtn");
    const pickBtn = document.getElementById("pickApkBtn");
    btn.disabled = true;
    pickBtn.disabled = true;
    try {
      setImportProgress(`正在导入 ${p}…`);
      const r = await exec(buildFinalizeImportCmd(shQuote(p)));
      if (r.errno !== 0) {
        const msg = (r.stderr || r.stdout || "").trim();
        setImportProgress(`导入失败: ${msg}`);
        toast(`导入失败: ${msg}`);
        return;
      }
      await refreshStatus();
      setImportProgress(`已导入: ${p}`);
      toast("APK 与 native 库导入完成");
    } finally {
      btn.disabled = false;
      pickBtn.disabled = false;
    }
  }

  async function loadLogs() {
    const r = await exec(`tail -n 200 ${shQuote(LOG_FILE)} 2>/dev/null || true`);
    document.getElementById("logView").textContent = (r.stdout || "").trim() || "暂无日志";
  }

  function bindEvents() {
    document.querySelectorAll(".nav-pill").forEach((b) => {
      b.onclick = () => switchTab(b.dataset.tab);
    });
    document.getElementById("refreshBtn").onclick = async () => {
      await refreshStatus();
      if (state.activeTab === "apps") await loadApps();
      if (state.activeTab === "payload") await loadLogs();
      toast("已刷新");
    };
    document.getElementById("enableToggle").onchange = async (e) => {
      const checked = e.target.checked;
      if (checked && !state.config.host_pkg) {
        e.target.checked = false;
        toast("请先在「宿主」页选择一个应用");
        switchTab("apps");
        return;
      }
      if (checked && !state.kernel.supported && state.config.fallback_dm) {
        if (!(await confirmDynamicManagerIfNeeded(state.config.host_pkg))) {
          e.target.checked = false;
          return;
        }
      }
      await saveConfig({ ...state.config, enabled: checked }, true);
      toast(checked ? "已启用寄生模式" : "已暂停寄生模式");
    };
    document.getElementById("autoKoToggle").onchange = async (e) => {
      await saveConfig({ ...state.config, auto_load_ko: e.target.checked }, false);
      toast(e.target.checked ? "开机将自动尝试加载匹配 .ko" : "已关闭自动加载 .ko");
    };
    document.getElementById("fallbackDmToggle").onchange = async (e) => {
      const checked = e.target.checked;
      if (checked && state.config.host_pkg && !state.kernel.supported) {
        const chk = await runDmCheck(state.config.host_pkg);
        if (!chk.compatible) {
          e.target.checked = false;
          toast(`宿主不兼容 dynamic-manager: ${formatDmError(chk.error)}`);
          return;
        }
        if (chk.shared_count > 0) {
          const sample = (chk.shared_pkgs || []).slice(0, 6).join("\n");
          const ok = await confirmDialog(
            "检测到共享签名证书",
            `共有 ${chk.shared_count} 个其他应用与 ${state.config.host_pkg} 共用签名：\n${sample}\n确定开启回退？`
          );
          if (!ok) {
            e.target.checked = false;
            return;
          }
        }
      }
      await saveConfig({ ...state.config, fallback_dm: checked }, state.config.enabled && !state.kernel.supported);
      toast(checked ? "已开启 dynamic-manager 兼容回退" : "已关闭 dynamic-manager 回退");
    };
    document.getElementById("loadKoBtn").onclick = async () => {
      if (!state.ko.exists) return;
      const cmd = [
        `PATH=/data/adb/ksu/bin:$PATH`,
        `KO=${shQuote(KO_PATH)}`,
        `kptr_set=$(cat /proc/sys/kernel/kptr_restrict 2>/dev/null || echo 2)`,
        `echo 1 > /proc/sys/kernel/kptr_restrict`,
        `addr=$(grep " kallsyms_lookup_name$" /proc/kallsyms | awk '{print "0x"$1}' | head -n1)`,
        `echo "$kptr_set" > /proc/sys/kernel/kptr_restrict`,
        `[ -n "$addr" ] && [ "$addr" != "0x0" ] || { echo "kallsyms_lookup_name not found" >&2; exit 1; }`,
        `lsmod | grep -q '^kernelsu_parasite ' && rmmod kernelsu_parasite || true`,
        `insmod "$KO" kallsyms_lookup_name_fn="$addr" || ksud insmod "$KO" kallsyms_lookup_name_fn="$addr"`,
      ].join("\n");
      const r = await exec(cmd);
      await refreshStatus();
      if (r.errno === 0 && state.config.enabled && state.config.host_pkg) {
        await applyAuth(state.config);
        await refreshStatus();
      }
      toast(r.errno === 0 ? "kernelsu_parasite.ko 已加载并同步授权" : `加载失败: ${(r.stderr || r.stdout || "").trim()}`);
    };
    document.getElementById("syncUidBtn").onclick = async () => {
      if (!state.config.host_pkg) return;
      const ok = await applyAuth(state.config);
      await refreshStatus();
      if (ok) toast("授权已同步");
    };
    document.getElementById("restartHostBtn").onclick = async () => {
      if (!state.config.host_pkg || !PKG_RE.test(state.config.host_pkg)) return;
      await exec(`am force-stop ${shQuote(state.config.host_pkg)}`);
      toast(`已强停 ${state.config.host_pkg}，重新打开生效`);
    };
    document.getElementById("clearAllBtn").onclick = async () => {
      const ok = await confirmDialog("清除寄生配置", "将清除当前宿主设置及本模块创建的内核授权/回退，不删除已导入的 manager.apk。确定继续？");
      if (!ok) return;
      await saveConfig({ ...state.config, enabled: false, host_pkg: "", host_uid: 0 }, true);
      toast("已清除宿主与授权");
    };
    document.getElementById("appSearch").oninput = (e) => {
      state.search = e.target.value;
      renderApps();
    };
    document.querySelectorAll(".filter-chip").forEach((c) => {
      c.onclick = () => {
        document.querySelectorAll(".filter-chip").forEach((x) => x.classList.remove("active"));
        c.classList.add("active");
        state.filter = c.dataset.filter;
        renderApps();
      };
    });
    const apkFileInput = document.getElementById("apkFileInput");
    document.getElementById("pickApkBtn").onclick = () => {
      apkFileInput.value = "";
      apkFileInput.click();
    };
    apkFileInput.onchange = (e) => {
      const f = e.target.files && e.target.files[0];
      if (f) importApkFile(f);
    };
    document.getElementById("importApkBtn").onclick = () => importApk(document.getElementById("apkPathInput").value);
    document.getElementById("reloadLogBtn").onclick = loadLogs;
    document.getElementById("clearLogBtn").onclick = async () => {
      await exec(`: > ${shQuote(LOG_FILE)}`);
      await loadLogs();
      toast("日志已清空");
    };
  }

  async function init() {
    if (!isPreview && window.ksu && typeof window.ksu.enableInsets === "function") {
      try { window.ksu.enableInsets(true); } catch { /* ignore */ }
    }
    bindEvents();
    await refreshStatus();
  }

  init();
})();
