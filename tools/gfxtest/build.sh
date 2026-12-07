#!/bin/sh
# host build of the renderer test (needs Mesa EGL/GLES2 at run time)
R=$(cd "$(dirname "$0")/../../runtime" && pwd); NM=$R/third_party/n64modernruntime
g++ -std=c++20 -O1 -g -w -I$R/include -I$NM/ultramodern/include -I$NM/librecomp/include -I$NM/thirdparty -I$R/platform -I$R/src -I$R/third_party/gl -I${EGLH:-/tmp/eglh} \
  -include $R/include/remix_decls.h "$(dirname "$0")/harness.cpp" $R/src/renderer_gles.cpp -o "${1:-/tmp/gfxtest}" \
  /usr/lib/x86_64-linux-gnu/libEGL.so.1 /usr/lib/x86_64-linux-gnu/libGLESv2.so.2
