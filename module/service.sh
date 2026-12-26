#!/system/bin/sh
PATH=/data/adb/ksu/bin:$PATH
MODDIR="${0%/*}"
KO="$MODDIR/ko/kernelsu_parasite.ko"
CFG_DIR="/data/adb/kernelsu_parasite"
CFG="$CFG_DIR/config.conf"
CTL="$MODDIR/bin/parasite_ctl"
LOG="$CFG_DIR/parasite.log"
DM_OWNED="$CFG_DIR/dm_owned"

log_msg() {
    printf '[%s] service: %s\n' "$(date '+%Y-%m-%d %H:%M:%S')" "$1" >> "$LOG"
}

get_cfg() {
    grep "^$1=" "$CFG" 2>/dev/null | head -n 1 | cut -d= -f2-
}

write_cfg() {
    {
        printf 'enabled=%s\n' "$1"
        printf 'host_pkg=%s\n' "$2"
        printf 'host_uid=%s\n' "$3"
        printf 'auto_load_ko=%s\n' "$4"
        printf 'fallback_dm=%s\n' "$5"
    } > "$CFG.tmp" && chmod 0600 "$CFG.tmp" && mv "$CFG.tmp" "$CFG"
}

load_ko() {
    [ -f "$KO" ] || return 1
    kptr_set=$(cat /proc/sys/kernel/kptr_restrict 2>/dev/null || echo 2)
    echo 1 > /proc/sys/kernel/kptr_restrict
    addr=$(grep " kallsyms_lookup_name$" /proc/kallsyms | awk '{print "0x"$1}' | head -n1)
    echo "$kptr_set" > /proc/sys/kernel/kptr_restrict

    if [ -z "$addr" ] || [ "$addr" = "0x0" ] || [ "$addr" = "0x0000000000000000" ]; then
        log_msg "failed to resolve kallsyms_lookup_name address"
        return 1
    fi

    if lsmod | grep -q '^kernelsu_parasite '; then
        rmmod kernelsu_parasite >> "$LOG" 2>&1
    fi

    if ! insmod "$KO" kallsyms_lookup_name_fn="$addr" >> "$LOG" 2>&1; then
        ksud insmod "$KO" kallsyms_lookup_name_fn="$addr" >> "$LOG" 2>&1 || return 1
    fi
    return 0
}

[ -x "$CTL" ] || exit 0
[ -f "$CFG" ] || exit 0

if [ -d "$CFG_DIR/native/arm64-v8a" ]; then
    chmod 0755 "$CFG_DIR/native" "$CFG_DIR/native/arm64-v8a" 2>/dev/null
    chmod 0755 "$CFG_DIR/native/arm64-v8a/"*.so 2>/dev/null
    chcon -R u:object_r:apk_data_file:s0 "$CFG_DIR/native/arm64-v8a" 2>/dev/null
fi

enabled="$(get_cfg enabled)"
host_pkg="$(get_cfg host_pkg)"
auto_load_ko="$(get_cfg auto_load_ko)"
fallback_dm="$(get_cfg fallback_dm)"
[ -n "$auto_load_ko" ] || auto_load_ko="1"
[ -n "$fallback_dm" ] || fallback_dm="0"

if [ "$auto_load_ko" = "1" ] && [ -f "$KO" ]; then
    if load_ko; then
        log_msg "loaded $KO successfully"
    else
        log_msg "failed to load $KO"
    fi
fi

status_json="$("$CTL" status 2>/dev/null)"

if [ "$enabled" != "1" ] || [ -z "$host_pkg" ]; then
    "$CTL" clear >/dev/null 2>&1
    [ -f "$DM_OWNED" ] && "$CTL" dm-clear >/dev/null 2>&1
    exit 0
fi

i=0
while [ ! -s /data/system/packages.list ] && [ "$i" -lt 20 ]; do
    sleep 1
    i=$((i + 1))
done

host_uid="$(awk -v p="$host_pkg" '$1 == p { print $2; exit }' /data/system/packages.list 2>/dev/null)"
case "$host_uid" in
    ''|*[!0-9]*)
        log_msg "host pkg not found in packages.list: $host_pkg"
        "$CTL" clear >/dev/null 2>&1
        [ -f "$DM_OWNED" ] && "$CTL" dm-clear >/dev/null 2>&1
        exit 0
        ;;
esac

if [ "$host_uid" -lt 10000 ] || [ "$host_uid" -gt 19999 ]; then
    log_msg "refusing non-app uid=$host_uid for $host_pkg"
    "$CTL" clear >/dev/null 2>&1
    [ -f "$DM_OWNED" ] && "$CTL" dm-clear >/dev/null 2>&1
    exit 0
fi

write_cfg "1" "$host_pkg" "$host_uid" "$auto_load_ko" "$fallback_dm"

if printf '%s' "$status_json" | grep -q '"supported":true'; then
    [ -f "$DM_OWNED" ] && "$CTL" dm-clear >/dev/null 2>&1
    if "$CTL" set "$host_uid" >> "$LOG" 2>&1; then
        log_msg "kernelsu_parasite.ko mode registered host=$host_pkg uid=$host_uid"
    else
        log_msg "failed to write uid=$host_uid to kernelsu_parasite.ko"
    fi
elif [ "$fallback_dm" = "1" ]; then
    apk_path="$(pm path "$host_pkg" 2>/dev/null | sed -n 's/^package://p' | grep '/base\.apk$' | head -n 1)"
    if [ -z "$apk_path" ]; then
        apk_path="$(pm path "$host_pkg" 2>/dev/null | sed -n 's/^package://p' | head -n 1)"
    fi
    if [ -n "$apk_path" ] && [ -f "$apk_path" ]; then
        if "$CTL" dm-set "$apk_path" >> "$LOG" 2>&1; then
            log_msg "dynamic-manager fallback registered host=$host_pkg apk=$apk_path"
        else
            log_msg "dynamic-manager fallback failed for host=$host_pkg apk=$apk_path"
        fi
    else
        log_msg "dynamic-manager fallback: failed to locate base.apk for $host_pkg"
    fi
else
    log_msg "kernelsu_parasite.ko not loaded and fallback_dm=0; host=$host_pkg not authorized"
fi
