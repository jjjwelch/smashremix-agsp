#!/bin/sh
# Build the Smash Remix ROM on Linux (the repo's own tools are Windows .exe files).
#   roms/ssb.rom (your vanilla US SSB64 ROM, sha1 e2929e10fccc0aa84e5776227e798abc07cedabf) -> ssb64asm.z64
# Needs: xdelta3, g++, git. The assembler is ARM9/bass branch v14 plus the three directives Remix's bass.exe adds
# (read8/16/32, export) and case-insensitive file names (the source was written on Windows): see bass-v14-remix.patch.
set -e
cd "$(dirname "$0")/../.."
BASS=${BASS:-/tmp/bass14/bass/bass}
if [ ! -x "$BASS" ]; then
  rm -rf /tmp/bass14
  git clone -q --depth 1 -b v14 https://github.com/ARM9/bass /tmp/bass14
  (cd /tmp/bass14 && git apply "$OLDPWD/tools/arm/bass-v14-remix.patch")
  (cd /tmp/bass14/bass && make compiler="g++ -std=gnu++17 -include $OLDPWD/tools/arm/bass_pre.hpp -fpermissive -w")
fi
[ -f roms/original.z64 ] || xdelta3 -d -f -s roms/ssb.rom original.xdelta roms/original.z64
"$BASS" -create -o ssb64asm.z64 main.asm
ls -la ssb64asm.z64
