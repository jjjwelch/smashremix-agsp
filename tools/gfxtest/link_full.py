#!/usr/bin/env python3
"""link_full.py GENDIR BUILDDIR OUT -- the console program (build_remix.py's objects) with an off-screen Mesa context instead of SDL's video half, for
qemu-arm: the test screen and pads of the Super Smash Bros. port (SSB-X-AGSP tools/arm/test/testsdl.c; SSBX=its folder, EGLH=EGL headers).
Run it with SDL_VIDEODRIVER=dummy; SB_SHOT, SB_PAD, SB_PACE, SB_FRAMES, SB_HOME as there."""
import glob, os, re, subprocess, sys
gen, bd, out = sys.argv[1:4]; X = os.environ.get("SSBX", "/home/claude/ssb-x-agsp"); src = os.path.join(X, "tools/arm/test/testsdl.c")
Z = [sys.executable, "-m", "ziglang"]; T = ["-target", "arm-linux-gnueabihf.2.29", "-mcpu=cortex_a7", "-mfloat-abi=hard", "-mfpu=neon-vfpv4"]; sdl = "/home/claude/arm/sdl"
w = os.path.join(bd, "test"); os.makedirs(w, exist_ok=True)
o = os.path.join(w, "testsdl.o")
subprocess.check_call(Z + ["cc"] + T + ["-O2", "-w", "-D_GNU_SOURCE", "-include", "pthread.h", "-I" + os.environ.get("EGLH", "/tmp/eglh"), "-I" + os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../runtime/third_party/gl"), "-I" + os.path.join(os.path.dirname(os.path.abspath(__file__)), "../../runtime/platform"), "-I" + sdl, "-I" + sdl + "/include", "-I" + sdl + "/include/SDL2", "-c", src, "-o", o])
names = sorted(set(re.findall(r"\bTS_(\w+)\(", open(src).read()))); red = sum([["--redefine-sym", "SDL_%s=TS_%s" % (n, n)] for n in names], [])
objs = [o]
for f in glob.glob(bd + "/obj/*.o") + [bd + "/link/gl_shim.o"]:
    m = re.search(r"(funcs_\d+\.c)\.o$", f)
    if m and not os.path.exists(os.path.join(gen, m[1])): continue        # left from an older code generation
    if re.search(r"platform_(arm_window|pad)\.c\.o|gl_shim", f):
        n = os.path.join(w, os.path.basename(f)); subprocess.check_call(["arm-linux-gnueabihf-objcopy"] + red + [f, n]); f = n
    objs.append(f)
r = subprocess.run(Z + ["c++"] + T + ["-o", out] + objs + [sdl + "/libSDL2.a", "-L" + bd + "/link", "-Wl,--no-as-needed", "-l:libmali.so.1", "-Wl,--gc-sections", "-lm", "-lpthread", "-ldl", "-lrt"], capture_output=True, text=True)
print(r.stderr[-2500:] if r.returncode else "linked " + out); sys.exit(r.returncode)
