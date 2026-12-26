#!/system/bin/sh
SKIPUNZIP=0

export MODULE_HOT_INSTALL_REQUEST="true"
export MODULE_HOT_RUN_SCRIPT="service.sh"

if [ "$ARCH" != "arm64" ]; then
    abort "! KernelSU Parasite only supports arm64-v8a devices."
fi

CFG_DIR="/data/adb/kernelsu_parasite"
mkdir -p "$CFG_DIR/native/arm64-v8a"
chmod 0700 "$CFG_DIR"
chmod 0755 "$CFG_DIR/native" "$CFG_DIR/native/arm64-v8a"

if [ ! -f "$CFG_DIR/config.conf" ]; then
    cat > "$CFG_DIR/config.conf" <<'EOF'
enabled=0
host_pkg=
host_uid=0
auto_load_ko=1
fallback_dm=0
EOF
    chmod 0600 "$CFG_DIR/config.conf"
fi

# Match KMI (adapted from fgetpriority/uidfake pattern, with android17-6.18 -kg5/-kg6 support)
kmi_from_uname() {
    _r="$(uname -r)"
    _branch="$(echo "$_r" | grep -oE 'android[0-9]+' | head -n1)"
    _ver="$(echo "$_r" | grep -oE '^[0-9]+\.[0-9]+' | head -n1)"
    _gen="$(echo "$_r" | grep -oE 'android[0-9]+-[0-9]+' | head -n1 | cut -d- -f2)"

    if [ -n "$_branch" ] && [ -n "$_ver" ]; then
        _base="${_branch}-${_ver}"
        if [ "$_base" = "android17-6.18" ]; then
            if [ -n "$_gen" ] && [ "$_gen" -le 5 ] 2>/dev/null; then
                echo "android17-6.18-kg5"
            else
                echo "android17-6.18-kg6"
            fi
            return
        fi
        echo "$_base"
        return
    fi

    _cands=""
    for _c in $(ls "$MODPATH/ko" 2>/dev/null | sed 's/_arm64_kernelsu_parasite\.ko$//' | sort -u); do
        case "$_c" in
            *-"$_ver"|*-"$_ver"-kg*) _cands="$_cands $_c" ;;
        esac
    done
    _cands="${_cands# }"
    [ "$(echo "$_cands" | wc -w)" -gt 1 ] && ui_print "! $(uname -r) fits $_cands; taking the first"
    echo "${_cands%% *}"
}

KMI="$(kmi_from_uname)"
if [ -z "$KMI" ] && command -v ksud >/dev/null 2>&1; then
    KMI="$(ksud boot-info current-kmi 2>/dev/null)"
fi

SRC=""
if [ -n "$KMI" ] && [ -f "$MODPATH/ko/${KMI}_arm64_kernelsu_parasite.ko" ]; then
    SRC="$MODPATH/ko/${KMI}_arm64_kernelsu_parasite.ko"
elif [ "$KMI" = "android17-6.18-kg5" ] || [ "$KMI" = "android17-6.18-kg6" ]; then
    [ -f "$MODPATH/ko/android17-6.18_arm64_kernelsu_parasite.ko" ] && SRC="$MODPATH/ko/android17-6.18_arm64_kernelsu_parasite.ko"
fi

if [ -n "$SRC" ]; then
    cp -f "$SRC" "$MODPATH/ko/kernelsu_parasite.ko"
    for f in "$MODPATH"/ko/*_arm64_kernelsu_parasite.ko; do
        [ -e "$f" ] && rm -f "$f"
    done
    ui_print "- Matched LKM: $(uname -r) -> $(basename "$SRC")"
elif [ -d "$MODPATH/ko" ]; then
    _want_ver="$(uname -r | grep -oE '^[0-9]+\.[0-9]+' | head -n1)"
    for _f in "$MODPATH"/ko/*-"$_want_ver"*_arm64_kernelsu_parasite.ko; do
        [ -e "$_f" ] || continue
        cp -f "$_f" "$MODPATH/ko/kernelsu_parasite.ko.try"
        break
    done
    ui_print "! No matching kernelsu_parasite.ko for $(uname -r) (KMI ${KMI:-unknown})."
    ui_print "! You can still enable zero-kernel dynamic-manager fallback in WebUI."
else
    ui_print "! No bundled ko/ directory; using dynamic-manager fallback mode unless .ko is installed."
fi

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/bin/parasite_ctl" 0 0 0755
set_perm "$MODPATH/zygisk/arm64-v8a.so" 0 0 0755
set_perm "$MODPATH/service.sh" 0 0 0755
set_perm "$MODPATH/uninstall.sh" 0 0 0755
[ -f "$MODPATH/ko/kernelsu_parasite.ko" ] && chmod 0644 "$MODPATH/ko/kernelsu_parasite.ko"

ui_print "- Installed KernelSU Parasite v1.2"
ui_print "- Config dir: $CFG_DIR (preserved on upgrade)"
ui_print "- Open WebUI in KernelSU Manager to import manager.apk and pick a host app."
