#!/bin/sh
# Fills assets/ with what the "easy" flavor ships inside the APK: the
# cores for its systems and the files RetroArch otherwise downloads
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
CORES="ppsspp mgba melondsds snes9x mednafen_wswan fceumm gambatte fbneo
   azahar play"

mkdir -p "$CACHE"

fetch()
{
   [ -s "$CACHE/$2" ] || curl -fL --retry 3 -o "$CACHE/$2" "$BASE/$1"
}

rm -rf "$OUT"
mkdir -p "$OUT/cores" "$OUT/info" "$OUT/system" "$OUT/database/rdb"

for core in $CORES; do
   # The buildbot publishes Azahar without the _android suffix
   case $core in
      azahar) zip=${core}_libretro.so.zip ;;
      *)      zip=${core}_libretro_android.so.zip ;;
   esac
   fetch "nightly/android/latest/$ABI/$zip" "$core.zip"
   unzip -q -o "$CACHE/$core.zip" -d "$OUT/cores"
done
[ ! -f "$OUT/cores/azahar_libretro.so" ] || mv "$OUT/cores/azahar_libretro.so" \
   "$OUT/cores/azahar_libretro_android.so"

fetch assets/frontend/info.zip info.zip
for core in $CORES; do
   unzip -q -o "$CACHE/info.zip" "${core}_libretro.info" -d "$OUT/info"
done

fetch assets/frontend/assets.zip assets.zip
unzip -q -o "$CACHE/assets.zip" 'glui/*' 'sounds/*' 'xmb/monochrome/*' \
   pkg/fallback-font.ttf pkg/korean-fallback-font.ttf -d "$OUT/assets"

mkdir -p "$OUT/assets/easy"
cp "$HERE/easy_core_options_ko.cfg" "$OUT/assets/easy/core_options_ko.cfg"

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
   'Bandai - WonderSwan Color/*' \
   'Nintendo - Nintendo Entertainment System/*' \
   'Nintendo - Game Boy/*' \
   'Nintendo - Game Boy Color/*' -d "$OUT/cheats"

# The scan names games, and so finds their thumbnails, from these
fetch assets/frontend/database-rdb.zip database-rdb.zip
unzip -q -o "$CACHE/database-rdb.zip" \
   'Sony - PlayStation Portable.rdb' \
   'Sony - PlayStation 2.rdb' \
   'Nintendo - Game Boy Advance.rdb' \
   'Nintendo - Nintendo DS.rdb' \
   'Nintendo - Nintendo 3DS.rdb' \
   'Nintendo - Super Nintendo Entertainment System.rdb' \
   'Nintendo - Nintendo Entertainment System.rdb' \
   'Nintendo - Game Boy.rdb' \
   'Nintendo - Game Boy Color.rdb' \
   'Bandai - WonderSwan.rdb' \
   'Bandai - WonderSwan Color.rdb' -d "$OUT/database/rdb"
[ -s "$CACHE/neogeo.dat" ] || curl -fL --retry 3 -o "$CACHE/neogeo.dat" \
   'https://raw.githubusercontent.com/libretro/FBNeo/master/dats/FinalBurn%20Neo%20(ClrMame%20Pro%20XML%2C%20Neogeo%20only).dat'
cp "$CACHE/neogeo.dat" "$OUT/database/rdb/easy-neogeo.dat"

fetch assets/system/PPSSPP.zip PPSSPP.zip
unzip -q -o "$CACHE/PPSSPP.zip" -d "$OUT/system"

du -sh "$OUT"
