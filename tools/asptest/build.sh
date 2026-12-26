#!/bin/sh
# builds /tmp/asptest (PC) and /tmp/asptest.arm (console code, run it with qemu-arm)
cd "$(dirname "$0")/../.."; R=runtime; NM=$R/third_party/n64modernruntime
INC="-I$R/include -I$NM/ultramodern/include -I$NM/librecomp/include -I$NM/librecomp/include/librecomp -I$NM/librecomp/src -I$NM/thirdparty -I$R/platform -I$R/src -include $R/include/remix_decls.h"
SRC="tools/asptest/main.cpp $R/rsp/aspMain.cpp $R/rsp/audio_native.cpp"
g++ -std=c++20 -O2 -w -msse4.1 $INC $SRC -o /tmp/asptest
python3 -m ziglang c++ -target arm-linux-gnueabihf.2.29 -mcpu=cortex_a7 -mfloat-abi=hard -mfpu=neon-vfpv4 -std=c++20 -O2 -w -fno-strict-aliasing $INC $SRC -o /tmp/asptest.arm
