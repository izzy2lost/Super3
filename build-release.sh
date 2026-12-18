#!/usr/bin/env bash
# Builds a signed release of the Android app:
#   dist/Super3-<version>-<code>.aab  for Google Play
#   dist/Super3-<version>-<code>.apk  for one last test on a device
# Both come from the same release build and the same signing key.
#
# Usage: ./build-release.sh [--clean] [--install]
#   --clean    clean build (rebuilds the native cores from scratch)
#   --install  install the APK on the connected device with adb afterwards
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ANDROID_DIR="$ROOT/android"
KEY_PROPS="$ANDROID_DIR/key.properties"
DIST="$ROOT/dist"

CLEAN=0
INSTALL=0
for arg in "$@"; do
  case "$arg" in
    --clean) CLEAN=1 ;;
    --install) INSTALL=1 ;;
    -h|--help) sed -n '2,10p' "$0"; exit 0 ;;
    *) echo "Unknown option: $arg" >&2; exit 2 ;;
  esac
done

die() { echo "error: $*" >&2; exit 1; }
prop() { sed -n "s/^[[:space:]]*$1[[:space:]]*=[[:space:]]*//p" "$2" | tail -n1; }

# --- Signing key -------------------------------------------------------------
# Without a complete key.properties Gradle silently builds unsigned outputs, so
# check it here rather than finding out at upload time.
[[ -f "$KEY_PROPS" ]] || die "$KEY_PROPS is missing (storeFile, storePassword, keyAlias, keyPassword)"
for k in storeFile storePassword keyAlias keyPassword; do
  v="$(prop "$k" "$KEY_PROPS")"
  [[ -n "$v" && "$v" != REPLACE_ME ]] || die "$k is not set in $KEY_PROPS"
done
STORE_FILE="$(prop storeFile "$KEY_PROPS")"
[[ "$STORE_FILE" = /* ]] || STORE_FILE="$ANDROID_DIR/app/$STORE_FILE"
[[ -f "$STORE_FILE" ]] || die "keystore not found: $STORE_FILE"

# --- SDK tools ---------------------------------------------------------------
SDK_DIR="${ANDROID_HOME:-${ANDROID_SDK_ROOT:-$(prop sdk.dir "$ANDROID_DIR/local.properties")}}"
[[ -d "$SDK_DIR" ]] || die "Android SDK not found (set ANDROID_HOME or sdk.dir in local.properties)"
APKSIGNER="$(ls -d "$SDK_DIR"/build-tools/*/apksigner 2>/dev/null | sort -V | tail -n1)"
[[ -x "$APKSIGNER" ]] || die "apksigner not found under $SDK_DIR/build-tools"

# --- Version -----------------------------------------------------------------
GRADLE_FILE="$ANDROID_DIR/app/build.gradle.kts"
VERSION_CODE="$(sed -nE 's/^[[:space:]]*versionCode[[:space:]]*=[[:space:]]*([0-9]+).*/\1/p' "$GRADLE_FILE" | head -n1)"
VERSION_NAME="$(sed -nE 's/^[[:space:]]*versionName[[:space:]]*=[[:space:]]*"([^"]+)".*/\1/p' "$GRADLE_FILE" | head -n1)"
[[ -n "$VERSION_CODE" && -n "$VERSION_NAME" ]] || die "could not read versionCode/versionName from $GRADLE_FILE"
BASE="Super3-$VERSION_NAME-$VERSION_CODE"

echo "Building $BASE (release, signed with $(basename "$STORE_FILE"))"
if [[ -n "$(git -C "$ROOT" status --porcelain 2>/dev/null)" ]]; then
  echo "warning: the working tree has uncommitted changes"
fi

# --- Build -------------------------------------------------------------------
cd "$ANDROID_DIR"
TASKS=(:app:bundleRelease :app:assembleRelease)
(( CLEAN )) && TASKS=(clean "${TASKS[@]}")
./gradlew "${TASKS[@]}"

AAB_OUT="$ANDROID_DIR/app/build/outputs/bundle/release/app-release.aab"
APK_OUT="$ANDROID_DIR/app/build/outputs/apk/release/app-release.apk"
[[ -f "$AAB_OUT" ]] || die "AAB not produced: $AAB_OUT"
[[ -f "$APK_OUT" ]] || die "signed APK not produced (only an unsigned one?): $APK_OUT"

# --- Verify signatures -------------------------------------------------------
echo
echo "Verifying signatures..."
APK_INFO="$("$APKSIGNER" verify --verbose --print-certs "$APK_OUT" 2>/dev/null)" \
  || die "APK signature check failed"
grep -E "^Verified using|certificate DN" <<<"$APK_INFO" | grep -v ": false" | sort -u
jarsigner -verify "$AAB_OUT" >/dev/null 2>&1 || die "AAB signature check failed"
APK_CERT="$(sed -n 's/.*certificate SHA-256 digest: //p' <<<"$APK_INFO" | head -n1)"
AAB_CERT="$(keytool -printcert -jarfile "$AAB_OUT" | sed -n 's/^[[:space:]]*SHA256: //p' | head -n1 | tr -d ':' | tr 'A-F' 'a-f')"
[[ "$APK_CERT" == "$AAB_CERT" ]] || die "APK and AAB are signed with different certificates"
echo "AAB and APK share the same signing certificate."

# --- Copy to dist/ -----------------------------------------------------------
mkdir -p "$DIST"
cp -f "$AAB_OUT" "$DIST/$BASE.aab"
cp -f "$APK_OUT" "$DIST/$BASE.apk"
(cd "$DIST" && sha256sum "$BASE.aab" "$BASE.apk" > "$BASE.sha256")

echo
echo "Release $VERSION_NAME (versionCode $VERSION_CODE):"
echo "  Play upload:  $DIST/$BASE.aab ($(du -h "$DIST/$BASE.aab" | cut -f1))"
echo "  Test APK:     $DIST/$BASE.apk ($(du -h "$DIST/$BASE.apk" | cut -f1))"

if (( INSTALL )); then
  echo
  echo "Installing the APK on the connected device..."
  adb install -r "$DIST/$BASE.apk"
fi
