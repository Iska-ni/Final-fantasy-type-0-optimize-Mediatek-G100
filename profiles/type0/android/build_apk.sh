#!/usr/bin/env bash
# Packs the Type-0 shell APK (arm64-v8a) without Gradle, like the upstream packager.
# It carries no game data and no recompiled game code.
#
#   build_apk.sh <native build dir containing libtype0shell.so> <output.apk>
#
# Needs ANDROID_HOME (build-tools + a platform) and ANDROID_NDK (for llvm-strip), plus a JDK.
# KEYSTORE/KEYSTORE_PASS/KEY_ALIAS sign with your own key so later builds install over earlier
# ones; without them a throwaway key is generated (then you must uninstall before updating).
# If libtype0game.so exists in $GAME_LIB_DIR it is packed too (private builds only).
set -euo pipefail

build_dir="$(cd "$1" && pwd)"
output="$2"
here="$(cd "$(dirname "$0")" && pwd)"
sdk="${ANDROID_HOME:?set ANDROID_HOME}"
build_tools="${ANDROID_BUILD_TOOLS_DIR:-$(ls -d "$sdk"/build-tools/* | sort -V | tail -1)}"
platform="$(ls -d "$sdk"/platforms/android-* | sort -V | tail -1)"
android_jar="$platform/android.jar"
[[ -f "$android_jar" && -d "$build_tools" ]] || { echo "SDK components missing" >&2; exit 1; }
[[ -f "$build_dir/libtype0shell.so" ]] || { echo "libtype0shell.so not found in $build_dir" >&2; exit 1; }

work="$build_dir/apk"
rm -rf "$work"
mkdir -p "$work/classes" "$work/dex" "$work/lib/arm64-v8a"

echo "compiling Java"
find "$here/java" -name '*.java' -print0 | xargs -0 javac -nowarn --release 11 -classpath "$android_jar" -d "$work/classes"
find "$work/classes" -name '*.class' -print0 | xargs -0 "$build_tools/d8" --release --min-api 29 --lib "$android_jar" --output "$work/dex"

echo "linking resources"
"$build_tools/aapt2" compile --no-crunch --dir "$here/res" -o "$work/res.zip"
version_name="${VERSION_NAME:-0.1.0-shell}"
version_code="${VERSION_CODE:-${GITHUB_RUN_NUMBER:-1}}"
"$build_tools/aapt2" link -I "$android_jar" --manifest "$here/AndroidManifest.xml" \
    --min-sdk-version 29 --target-sdk-version 35 --version-name "$version_name" \
    --version-code "$version_code" -o "$work/unsigned.apk" "$work/res.zip"

echo "adding native libraries"
cp "$build_dir/libtype0shell.so" "$work/lib/arm64-v8a/"
if [[ -n "${GAME_LIB_DIR:-}" && -f "$GAME_LIB_DIR/libtype0game.so" ]]; then
    cp "$GAME_LIB_DIR/libtype0game.so" "$work/lib/arm64-v8a/"
    echo "packed libtype0game.so (private build)"
fi
strip="$(ls -d "$ANDROID_NDK"/toolchains/llvm/prebuilt/*/bin/llvm-strip | head -1)"
"$strip" --strip-unneeded "$work/lib/arm64-v8a"/*.so
(cd "$work" && cp dex/classes.dex . && zip -q unsigned.apk classes.dex && zip -q -D -r -9 unsigned.apk lib)

"$build_tools/zipalign" -f -P 16 4 "$work/unsigned.apk" "$work/aligned.apk"
keystore="${KEYSTORE:-$build_dir/throwaway.keystore}"
password="${KEYSTORE_PASS:-throwaway}"
alias="${KEY_ALIAS:-throwaway}"
if [[ ! -f "$keystore" ]]; then
    [[ -n "${KEYSTORE:-}" ]] && { echo "keystore $keystore not found" >&2; exit 1; }
    keytool -genkeypair -keystore "$keystore" -storepass throwaway -keypass throwaway -alias throwaway \
        -keyalg RSA -keysize 2048 -validity 3650 -dname "CN=Type-0 shell throwaway" > /dev/null 2>&1
fi
export T0_KEYPASS="$password"
"$build_tools/apksigner" sign --ks "$keystore" --ks-pass env:T0_KEYPASS --key-pass env:T0_KEYPASS \
    --ks-key-alias "$alias" --out "$output" "$work/aligned.apk"
echo "wrote $output ($(du -h "$output" | cut -f1)) version $version_name ($version_code)"
