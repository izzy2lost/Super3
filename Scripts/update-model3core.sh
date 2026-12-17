#!/usr/bin/env bash
# Updates the Model 3 core sources (Cores/Libretro-Supermodel) to the latest
# libretro/Libretro-Supermodel "master" branch, or to the given commit or branch.
#
#   Scripts/update-model3core.sh            # latest master
#   Scripts/update-model3core.sh <commit>   # a given commit
#
# That repository is Supermodel (Model 3) with an ARM64 PowerPC JIT and
# renderer fixes, wrapped as a libretro core. Only the emulator is used here:
# Src without its libretro front end (Src/OSD/libretro), Config, and the
# license. The Android front end is android/app/src/main/cpp/model3core.
# Cores/patches-model3/*.patch are applied on top.
#
# Src/ (the original Model 3 core) is not touched: it is still built when
# SUPER3_MODEL3_CORE=legacy is passed to CMake.
set -euo pipefail

cd "$(dirname "$0")/.."
REMOTE=libretro-supermodel
URL=https://github.com/libretro/Libretro-Supermodel.git
DEST=Cores/Libretro-Supermodel

git remote get-url "$REMOTE" >/dev/null 2>&1 || git remote add "$REMOTE" "$URL"
git fetch --no-tags "$REMOTE"
REF="${1:-$REMOTE/master}"
COMMIT=$(git rev-parse --verify "$REF^{commit}")

rm -rf "$DEST"
mkdir -p "$DEST/Docs"
git archive "$COMMIT" Src Config | tar -x -C "$DEST"
rm -rf "$DEST/Src/OSD/libretro"
for f in LICENSE.txt README.md THIRD_PARTY_NOTICES.txt; do
  git show "$COMMIT:Docs/$f" > "$DEST/Docs/$f" 2>/dev/null || rm -f "$DEST/Docs/$f"
done

for p in Cores/patches-model3/*.patch; do
  [ -e "$p" ] || continue
  echo "Applying $p"
  git apply --directory="$DEST" "$p"
done

python3 Scripts/gen-multicore-default-config.py model3

cat > "$DEST/SOURCE.txt" <<TXT
Sega Model 3 core for SUPER3 (Android), with the ARM64 PowerPC JIT.

Source: $URL
Branch: master
Commit: $COMMIT ($(git log -1 --format=%cs "$COMMIT"))

Only Src (without its libretro front end, Src/OSD/libretro), Config and
Docs/LICENSE.txt, README.md, THIRD_PARTY_NOTICES.txt of that commit are here.
Local changes are the patches in Cores/patches-model3, applied on top. Update
with Scripts/update-model3core.sh, not by hand.
TXT
echo "$DEST is now at $COMMIT"
