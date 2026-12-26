#!/usr/bin/env bash
set -euo pipefail

ROOT="$(cd "$(dirname "$0")" && pwd)"
OUT_DIR="${OUT_DIR:-$ROOT/out}"
STAGE="$ROOT/.stage"
rm -rf "$STAGE"
mkdir -p "$STAGE/zygisk" "$STAGE/bin" "$STAGE/webroot" "$STAGE/classes" "$STAGE/rootclasses" "$STAGE/rootdex" "$STAGE/rootassets/assets" "$OUT_DIR"

NDK="${ANDROID_NDK_HOME:-${ANDROID_NDK_ROOT:-}}"
SDK="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}"
if [[ -z "$NDK" || -z "$SDK" ]]; then
  echo "ANDROID_NDK_HOME and ANDROID_HOME must be set" >&2
  exit 1
fi

HOST_TAG="$(ls "$NDK/toolchains/llvm/prebuilt" | head -n 1)"
CLANGXX="$NDK/toolchains/llvm/prebuilt/$HOST_TAG/bin/aarch64-linux-android30-clang++"

ANDROID_JAR="$(find "$SDK/platforms" -name android.jar | sort -V | tail -n 1)"
D8="$(find "$SDK/build-tools" -name d8 | sort -V | tail -n 1)"

echo "[1/5] Compile loader.dex"
javac -source 1.8 -target 1.8 -cp "$ANDROID_JAR" -d "$STAGE/classes" \
  "$ROOT"/java/src/io/kernelsu/parasite/*.java
"$D8" --min-api 28 --output "$STAGE" "$STAGE"/classes/io/kernelsu/parasite/*.class
mv "$STAGE/classes.dex" "$STAGE/loader.dex"

echo "[2/5] Compile root_assets.apk (libsu RootServerMain overlay)"
javac -source 1.8 -target 1.8 -cp "$ANDROID_JAR" -d "$STAGE/rootclasses" \
  "$ROOT"/rootmain/src/com/topjohnwu/superuser/internal/*.java
"$D8" --min-api 28 --output "$STAGE/rootdex" \
  "$STAGE"/rootclasses/com/topjohnwu/superuser/internal/*.class
(cd "$STAGE/rootdex" && zip -0 "$STAGE/rootassets/assets/main.jar" classes.dex)
(cd "$STAGE/rootassets" && zip -0 "$STAGE/root_assets.apk" assets/main.jar)

echo "[3/5] Compile zygisk/arm64-v8a.so"
"$CLANGXX" -std=c++17 -O2 -Wall -Wextra -fPIC -shared \
  -fno-exceptions -fno-rtti -fvisibility=hidden -static-libstdc++ \
  "-Wl,-soname,libkernelsu_parasite.so" \
  "-Wl,-z,max-page-size=16384" \
  "-Wl,--version-script=$ROOT/native/exports.map" \
  "$ROOT/native/parasite_zygisk.cpp" \
  -llog -o "$STAGE/zygisk/arm64-v8a.so"

echo "[4/5] Compile bin/parasite_ctl"
"$CLANGXX" -std=c++17 -O2 -Wall -Wextra -fPIE -pie \
  -fno-exceptions -fno-rtti -static-libstdc++ \
  "-Wl,-z,max-page-size=16384" \
  "$ROOT/native/parasite_ctl.cpp" \
  -o "$STAGE/bin/parasite_ctl"

echo "[5/5] Package module zip"
cp "$ROOT/module/module.prop" "$ROOT/module/customize.sh" "$ROOT/module/service.sh" \
   "$ROOT/module/uninstall.sh" "$ROOT/module/README.txt" "$STAGE/"
chmod 0755 "$STAGE/customize.sh" "$STAGE/service.sh" "$STAGE/uninstall.sh" \
  "$STAGE/bin/parasite_ctl" "$STAGE/zygisk/arm64-v8a.so"
cp "$ROOT"/module/webroot/* "$STAGE/webroot/"

EXTRA_ITEMS=()
if compgen -G "$ROOT/module/ko/*.ko" > /dev/null; then
  mkdir -p "$STAGE/ko"
  cp "$ROOT"/module/ko/*.ko "$STAGE/ko/"
  chmod 0644 "$STAGE/ko/"*.ko
  EXTRA_ITEMS+=(ko)
fi

(cd "$STAGE" && zip -r9 "$OUT_DIR/kernelsu-parasite-v1.2.zip" \
  module.prop customize.sh service.sh uninstall.sh README.txt \
  loader.dex root_assets.apk zygisk bin webroot "${EXTRA_ITEMS[@]}")

rm -rf "$STAGE"
echo "Built: $OUT_DIR/kernelsu-parasite-v1.2.zip"
