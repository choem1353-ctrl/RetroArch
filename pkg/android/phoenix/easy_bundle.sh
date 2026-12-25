#!/bin/sh
# Fills assets/ with what the "easy" flavor ships inside the APK: the
# cores for its five systems and the files RetroArch otherwise downloads
# on first run. The first start extracts assets/ into the app's data
# folder. Nothing fetched here is committed.
#
#    sh easy_bundle.sh [download-cache-dir]
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
OUT="$HERE/assets"
CACHE=${1:-"$HERE/build/easy_bundle"}
BASE=https://buildbot.libretro.com
ABI=arm64-v8a
CORES="ppsspp mgba melondsds snes9x mednafen_wswan"

mkdir -p "$CACHE"

fetch()
{
   [ -s "$CACHE/$2" ] || curl -fL --retry 3 -o "$CACHE/$2" "$BASE/$1"
}

rm -rf "$OUT"
mkdir -p "$OUT/cores" "$OUT/info" "$OUT/system"

for core in $CORES; do
   fetch "nightly/android/latest/$ABI/${core}_libretro_android.so.zip" "$core.zip"
   unzip -q -o "$CACHE/$core.zip" -d "$OUT/cores"
done

fetch assets/frontend/info.zip info.zip
for core in $CORES; do
   unzip -q -o "$CACHE/info.zip" "${core}_libretro.info" -d "$OUT/info"
done

fetch assets/frontend/assets.zip assets.zip
unzip -q -o "$CACHE/assets.zip" 'glui/*' 'sounds/*' 'xmb/monochrome/*' \
   pkg/fallback-font.ttf pkg/korean-fallback-font.ttf -d "$OUT/assets"

fetch assets/frontend/overlays.zip overlays.zip
unzip -q -o "$CACHE/overlays.zip" 'gamepads/flat/*' 'gamepads/neo-retropad/*' \
   'gamepads/Named_Overlays/*' \
   -d "$OUT/overlays"

fetch assets/frontend/autoconfig.zip autoconfig.zip
unzip -q -o "$CACHE/autoconfig.zip" 'android/*' -d "$OUT/autoconfig"

fetch assets/frontend/cheats.zip cheats.zip
unzip -q -o "$CACHE/cheats.zip" \
   'Sony - PlayStation Portable/*' \
   'Nintendo - Game Boy Advance/*' \
   'Nintendo - Nintendo DS/*' \
   'Nintendo - Super Nintendo Entertainment System/*' \
   'Bandai - WonderSwan/*' \
   'Bandai - WonderSwan Color/*' -d "$OUT/cheats"

fetch assets/system/PPSSPP.zip PPSSPP.zip
unzip -q -o "$CACHE/PPSSPP.zip" -d "$OUT/system"

du -sh "$OUT"
