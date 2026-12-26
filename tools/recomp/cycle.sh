#!/bin/bash
# one turn of the runtime-driven loop: add function starts (args: hex addrs, optionally "ADDR SECTION" quoted), regenerate, rebuild, run headless
# usage: cycle.sh [ADDR ...]
set -e
R=$(cd "$(dirname "$0")/../.." && pwd); W=/tmp/recomp_remix
export PATH=/home/claude/n64recomp/build:$PATH
rm -f /tmp/lost_starts.txt
for a in "$@"; do echo "$a" >> $W/extra.txt; done
"$R/tools/recomp/iterate.sh" $W $W/symbols.vanilla.toml $R/ssb64asm.z64 /tmp/remix.sym 2>&1 | tail -1
[ -s /tmp/lost_starts.txt ] && echo "LOST STARTS: $(tr "\n" " " < /tmp/lost_starts.txt)"
"$R/tools/recomp/postfix.sh" $W/RecompiledFuncs > /tmp/postfix.log 2>&1
touch $R/runtime/src/sections.cpp
python3 $R/tools/arm/build_remix.py $W/RecompiledFuncs /tmp/rb 2>&1 | tail -1
cd /tmp/rb/run && rm -f remix.log
set +e
REMIX_FAKEPAD=${PAD:-1} REMIX_DUMP=${DUMP:-} LD_LIBRARY_PATH=/tmp/rb/link timeout -s KILL ${T:-100} qemu-arm -L /usr/arm-linux-gnueabihf /tmp/rb/remix.arm >/tmp/run.log 2>&1
grep -a "Failed to find\|CRASH: signal\|CRASH: pc\|switch" remix.log | head -4 | cut -c1-180
tail -1 remix.log | cut -c1-100
