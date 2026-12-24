#!/usr/bin/env bash
# Packs dist/n64.zip: .n64 holds the player and its assets; .emuhub holds the default title.
# Q2 Pod starts .n64/q2-n64: the player itself, a MIPS ELF (Emu Hub and the App Store check
# that, and only mark that one file executable). It logs to q2-n64/q2-n64.log on the card.
set -euo pipefail
cd "$(dirname "$0")/.."
dsrc="${DAEDALUS_SRC:-deps/daedalus}"
[ -f dist/.n64/q2-n64 ] || { echo "Build first (tools/build.sh)" >&2; exit 1; }
pkg=dist/pkg
stage=$pkg/.n64
rm -rf "$pkg"
mkdir -p "$stage/licenses"
cp dist/.n64/q2-n64 "$stage/q2-n64"
chmod 755 "$stage/q2-n64"
cp q2app "$stage/q2app"
cp "$dsrc/Data/roms.ini" "$stage/roms.ini"
cp COPYING "$stage/licenses/GPL-2.0.txt"
cp "$dsrc/copying.txt" "$stage/licenses/DaedalusX64-COPYING.txt"
cp src/SysQ2/FONT-LICENSE "$stage/licenses/Liberation-Fonts.txt"
# The owner's boot intro, if this tree has one (see README, Boot intro).
[ -f intro/intro.q2v ] && cp intro/intro.q2v "$stage/intro.q2v"
# The cartridge-insert scene (tools/make-slot-scene.py); without it the console is drawn.
[ -f art/slot.q2s ] && cp art/slot.q2s "$stage/slot.q2s"
# The languages Q2 Pod can be set to (tools/langpack.py).
python3 tools/langpack.py check
mkdir -p "$stage/lang"
cp lang/*.q2l "$stage/lang/"
# The app's icon (tools/icon.py), where Q2 Pod shows card apps' icons.
cp art/icon.png art/icon-40.png "$stage/"
# Manual installs get the shared title immediately; app-only installers use the bundled copy.
mkdir -p "$pkg/.emuhub/q2-n64"
cp art/title.png "$stage/title.png"
cp art/title.png "$pkg/.emuhub/q2-n64/title.png"
cp fonts/OFL-Exo2.txt "$stage/licenses/Exo2-OFL.txt"
rm -f dist/n64.zip
(cd "$pkg" && zip -qrX ../n64.zip .n64 .emuhub)
ls -l dist/n64.zip
