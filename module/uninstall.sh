#!/system/bin/sh
PATH=/data/adb/ksu/bin:$PATH
MODDIR="${0%/*}"
DM_OWNED="/data/adb/kernelsu_parasite/dm_owned"

if [ -x "$MODDIR/bin/parasite_ctl" ]; then
    "$MODDIR/bin/parasite_ctl" clear >/dev/null 2>&1
    [ -f "$DM_OWNED" ] && "$MODDIR/bin/parasite_ctl" dm-clear >/dev/null 2>&1
fi

if lsmod | grep -q '^kernelsu_parasite '; then
    rmmod kernelsu_parasite >/dev/null 2>&1
fi

rm -rf /data/adb/kernelsu_parasite
