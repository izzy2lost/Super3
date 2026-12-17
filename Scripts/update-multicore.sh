#!/usr/bin/env bash
# Updates the Model 1 / Model 2 / System 32 core (Cores/Supermodel) to the
# latest DirtBagXon/model3emu-code-sinden "main" branch (Supermodel with Model 1,
# Model 2 and System 32), or to the given commit or branch.
#
#   Scripts/update-multicore.sh            # latest main
#   Scripts/update-multicore.sh <commit>   # a given commit
#
# Only Src, Config, Assets and the license/readme are kept (Docs is 75 MB of
# manuals). Cores/patches/*.patch are applied on top, then the Android default
# settings are regenerated. The Model 3 core (Cores/Libretro-Supermodel, Src/)
# is not touched.
set -euo pipefail

cd "$(dirname "$0")/.."
REMOTE=dirtbag
URL=https://github.com/DirtBagXon/model3emu-code-sinden.git
REF="${1:-$REMOTE/main}"
DEST=Cores/Supermodel

git remote get-url "$REMOTE" >/dev/null 2>&1 || git remote add "$REMOTE" "$URL"
git fetch --no-tags "$REMOTE"
COMMIT=$(git rev-parse --verify "$REF^{commit}")

rm -rf "$DEST"
mkdir -p "$DEST/Docs"
git archive "$COMMIT" Src Config Assets README.md | tar -x -C "$DEST"
for f in LICENSE.txt README.txt FORKINFO.txt; do
  git show "$COMMIT:Docs/$f" > "$DEST/Docs/$f" 2>/dev/null || rm -f "$DEST/Docs/$f"
done

for p in Cores/patches/*.patch; do
  [ -e "$p" ] || continue
  echo "Applying $p"
  git apply --directory="$DEST" "$p"
done

python3 Scripts/gen-multicore-default-config.py
python3 Scripts/gen-multicore-input-defaults.py

cat > "$DEST/SOURCE.txt" <<TXT
Sega Model 1, Model 2 and System 32 core for SUPER3 (Android).

Source: $URL
Branch: main
Commit: $COMMIT ($(git log -1 --format=%cs "$COMMIT"))

Only Src, Config, Assets and Docs/LICENSE.txt, README.txt, FORKINFO.txt of that
commit are here. Local changes are the patches in Cores/patches, applied on
top. Update with Scripts/update-multicore.sh, not by hand.
TXT
echo "Cores/Supermodel is now at $COMMIT"
