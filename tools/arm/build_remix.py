#!/usr/bin/env python3
"""Build the console executable.  build_remix.py GENDIR OUTDIR [SDLDIR]
GENDIR is where N64Recomp wrote RecompiledFuncs (funcs_*.c, funcs.h, lookup.cpp, recomp_overlays.inl), after postfix.sh.
Objects are cached in OUTDIR/obj and rebuilt when the source is newer."""
import os, sys, subprocess, glob, concurrent.futures as cf
ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
gen, out = os.path.abspath(sys.argv[1]), os.path.abspath(sys.argv[2])
sdl = sys.argv[3] if len(sys.argv) > 3 else "/home/claude/arm/sdl"
RT = os.path.join(ROOT, "runtime"); NM = os.path.join(RT, "third_party", "n64modernruntime")
ZIG = [sys.executable, "-m", "ziglang"]
TARGET = ["-target", "arm-linux-gnueabihf.2.29", "-mcpu=cortex_a7", "-mfloat-abi=hard", "-mfpu=neon-vfpv4"]
INC = ["-I" + RT + "/include", "-I" + NM + "/ultramodern/include", "-I" + NM + "/librecomp/include", "-I" + NM + "/librecomp/include/librecomp",
       "-I" + NM + "/librecomp/src", "-I" + NM + "/thirdparty", "-I" + NM + "/thirdparty/concurrentqueue", "-I" + RT + "/platform", "-I" + RT + "/src", "-I" + RT + "/third_party/gl",
       "-I" + gen, "-I" + sdl, "-I" + sdl + "/include", "-I" + sdl + "/include/SDL2"]
os.makedirs(out + "/obj", exist_ok=True)
jobs = []
def add(src, kind, opt="-O2"):
    o = os.path.join(out, "obj", os.path.relpath(src, "/").replace("/", "_") + ".o")
    jobs.append((src, o, kind, opt))
add(gen + "/lookup.cpp", "c++")
for f in glob.glob(NM + "/ultramodern/src/*.cpp") + glob.glob(NM + "/librecomp/src/*.cpp"):
    if os.path.basename(f) in ("recomp.cpp", "heap.cpp") or "mod" in os.path.basename(f): continue
    add(f, "c++")
for f in glob.glob(RT + "/src/*.cpp"): add(f, "c++")
add(RT + "/rsp/aspMain.cpp", "c++", "-O2"); add(RT + "/rsp/audio_native.cpp", "c++", "-O3")
for f in glob.glob(RT + "/platform/*.c"):
    add(f, "c")
for f in sorted(glob.glob(gen + "/funcs_*.c")): add(f, "c", os.environ.get("REMIX_GENOPT", "-O2"))
# a changed runtime header rebuilds everything
HDR = max(os.path.getmtime(os.path.join(d, f)) for r in (RT + "/include", RT + "/src", RT + "/platform", NM) for d, _, fs in os.walk(r) for f in fs if f.endswith((".h", ".hpp", ".inl", ".inc")))
def build(j):
    src, o, kind, opt = j
    if os.path.exists(o) and os.path.getmtime(o) >= max(os.path.getmtime(src), HDR, os.path.getmtime(os.path.join(gen, "recomp_overlays.inl")) if src.endswith("sections.cpp") else 0): return None
    cmd = [] + ZIG + ["cc" if kind == "c" else "c++"] + TARGET + [opt, "-fno-omit-frame-pointer", "-w", *(["-DNDEBUG"] if "funcs_" in src else []), "-fno-strict-aliasing", *(["-finstrument-functions"] if (os.environ.get("REMIX_INSTR") and "funcs_" in src) else []), *(["-DREMIX_TRACE_MQ"] if os.environ.get("REMIX_TRACE_MQ") else []), *(["-DREMIX_TRACE_SCHED"] if os.environ.get("REMIX_TRACE_SCHED") else []), "-include", RT + "/include/remix_decls.h"] + INC
    if kind == "c++": cmd += ["-std=c++20", "-fexceptions"]
    else: cmd += ["-std=gnu11"]
    cmd += ["-c", src, "-o", o]
    r = subprocess.run(cmd, capture_output=True, text=True)
    return (src, r.stderr) if r.returncode else None
fails = []
with cf.ThreadPoolExecutor(os.cpu_count() or 4) as ex:
    for r in ex.map(build, jobs):
        if r: fails.append(r)
for s, e in fails[:6]: print("FAILED", s); print(e[:2500])
if fails: print(len(fails), "failed"); sys.exit(1)
objs = [j[1] for j in jobs]
r = subprocess.run([sys.executable, os.path.join(os.path.dirname(__file__), "link_arm.py"), out + "/remix.arm", sdl] + objs)
sys.exit(r.returncode)
