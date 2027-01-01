# Smash Remix AGSP port (native ARM, RK3036 console)

Goal: Smash Remix as its own native game (`Games/Native/Smash Remix/Smash Remix.arm`) on the RK3036 console
(2x Cortex-A7, Mali-400 GLES2, KMSDRM, glibc <= 2.29, static SDL2, ALSA).

## Why this is not the SSB-X port
SSB-X runs the ssb64 decomp (C). Smash Remix is MIPS assembly patched into the N64 ROM (`main.asm` + 404 `src/*.asm`,
loaded at 0x80400000, plus injected files), so none of it can be linked into the decomp port.

## Route (chosen by the user): static recompilation
1. Build `ssb.rom` (vanilla US ROM + `original.xdelta`, then `bass` main.asm) -- needs the user's ROM.
2. Recompile the ROM's MIPS code to C with N64Recomp (overlays included; Remix code lives at 0x80400000).
3. Runtime for the recompiled code: reuse the SSB-X / SM64 port layers -- GLES2 RDP-to-GL backend, ALSA audio,
   SDL pad layer with buttons.txt, Home-hold quit, full-screen picture, drm_shim.c, ssbx.ini style config.
4. Package in the AGSP Game Tool as a separate game.

## Milestones
- [x] M0 ROM built: `sh tools/arm/build_rom.sh` (xdelta3 + patched ARM9/bass v14) -> `ssb64asm.z64`, 65,536,000 bytes,
      header "SMASH REMIX". Header CRC is not fixed (not needed to run under a recompiler/emulator that skips the IPL check).
- [x] M1 symbols/overlay map for the recompiler
- [x] M2 boots to the title screen on qemu
- [x] M3 GLES2 renderer (F3DEX2 HLE, RDP combiner/blender as generated shaders); renders title, menus, a match (verified headless)
- [ ] M4 playable match on the console: runs 5,000+ frames headless on qemu (menus, tutorial match, data screens); needs real-hardware check (speed, pads, audio)
- [ ] M5 AGSP Game Tool entry

## Status
M0 done with the user's vanilla US ROM (sha1 e2929e10...). The repo's bass.exe (v14 with extra directives) is Windows-only and
wine crashes in this sandbox, so tools/arm/ holds a Linux build recipe: ARM9/bass branch v14 + a patch adding `read8/16/32`,
`export` and case-insensitive file names (the sources were written on Windows).
Next (M1): function discovery for N64Recomp. It needs a symbol list (function addresses/sizes) for the vanilla main binary
(0x80000400, ROM 0x1000), the fixed-address code overlays, and the Remix code at 0x80400000 (ROM 0x02C00000). The decomp's symbol
list is not reachable from this sandbox yet; the bass `-sym` output gives Remix's own labels.

## M1 findings (symbols and recompiler)
- Decomp with symbols: https://github.com/VetriTheRetri/ssb-decomp-re (cloned to /home/claude/ssb-decomp in the session).
  `smashbrothers.us.yaml` (splat) lists the segments: main binary at ROM 0x1000 / vram 0x80000400, and the fixed-address code
  overlays (symbols/ovl0,1,2,8.txt); `symbols/symbols_us.txt` has ~10,400 names/addresses but NO sizes.
- N64Recomp (https://github.com/N64Recomp/N64Recomp) reaches the sandbox. Current master has `symbols_file_path` in its toml
  (metadata without an ELF); the plan is a generator script that turns splat yaml + symbol lists into that file, computing
  function sizes from the next symbol inside each code segment, and adds the Remix code (ROM 0x02C00000 -> vram 0x80400000)
  from bass's `-sym` output.
- Remix patches vanilla code/overlays in place through `OS.patch_start(origin, base)` hooks: the recompiler must run on the
  *patched* ROM (ssb64asm.z64), which is what we have.

## The big risks (be honest about these)
1. Recompiled MIPS code needs a runtime: libultra HLE (threads, message queues, scheduler, DMA), the RSP graphics
   microcode (F3DEX2 display lists) and audio microcode, and an RDP renderer. The stock runtime renderer (RT64) needs
   Vulkan/D3D12; the console has Mali-400 GLES2, so a new GLES2 display-list renderer is required (the PVR backend of the
   SSB-X port is a different input format and cannot be reused as is).
2. Speed on 2x Cortex-A7 is unknown until it renders; Remix is heavier than vanilla.
3. Remix needs 8 MB RAM (expansion pak) and a larger ROM (62.5 MB): memory on the console must be checked.

## M1 status (recompile)
- `tools/recomp/gen_symbols.py --decomp <ssb-decomp-re> --rom <rom.z64> --out <dir>` writes `symbols.toml` for N64Recomp
  (69 sections: entry, main, scmanager, ovl0..ovl65; ~7,100 functions). Function starts come from the decomp's symbols
  (segment-attributed for overlays that share a vram range), jal targets, function pointers (data words, lui/addiu pairs),
  with guessed starts dropped when a jump table or a branch spans them; RSP microcode blobs (`textbin`) are excluded.
- N64Recomp (built in /home/claude/n64recomp/build, `cmake --target N64RecompCLI`) recompiles the **vanilla** US ROM with no
  errors: 7,099 functions, 143 C files, 37 MB. Config used: `[input] entrypoint=0x80000400, symbols_file_path, rom_file_path,
  output_func_path`.
- On the Remix ROM (ssb64asm.z64) the vanilla sections go through but the entrypoint fails: Remix patches it to jump into its
  own code at 0x8046F368. Next: add a Remix section (ROM 0x2C00000 -> vram 0x80400000). `bass -sym` gives 22,828 labels there
  (9,547 in 0x804xxxxx, 12,236 in 0x805xxxxx) but the block mixes code and data, so function starts need a code/data
  classifier (top-level labels such as `OS.float_to_int_`, decode check, jr ra pairing).
- Then the runtime: libultra HLE, F3DEX2 + audio microcode, GLES2 renderer (see risks above).


## M1 for Remix: done (recompiles clean)

`ssb64asm.z64` (Remix) now recompiles with no errors: 63 MB of C, 3,300 functions in the Remix block plus the patched vanilla code.

How, because Remix is a different animal from a normal ROM:
- The block at 0x80400000 mixes code and data. `tools/recomp/remix_section.py` finds function starts by recursive descent from
  call targets, `name_` labels and function pointers (not from labels alone), rejects anything that does not decode, and
  merges or cuts overlapping descents.
- Remix patches vanilla code with inline hooks (`j hook` ... `j back`), which jump into the *middle* of other functions.
  N64Recomp cannot express that, so `tools/recomp/n64recomp-remix.patch` adds (a) a `<func>__at_<addr>` variant per mid-function
  entry point (the function body with a `goto` to that label), (b) tail calls into those variants, (c) run-time lookup for
  overlay-ambiguous targets (Remix hooks land in overlays that share addresses), (d) jump tables that live in the Remix block,
  (e) traps instead of errors for data words inside code, (f) `N64R_KEEP_GOING=1` to list every failure at once.
- `tools/recomp/iterate.sh` regenerates symbols.toml and re-runs the recompiler, harvesting extra function starts from its
  errors until it converges (2 passes).

Run-time must provide: `recomp_unhandled_instruction(vram)`, `LOOKUP_FUNC(vram)` that also knows the `__at_` variants of the
currently loaded overlay, and the shared overlay tables (generated from symbols.toml in M2).

## M2 for Remix: the recompiled game boots (headless)

Under qemu-arm (null renderer, dummy SDL) the recompiled Remix ROM boots, runs its threads, loads files, runs the audio
microcode (RSPRecomp output) and issues one graphics display list per frame, steady at 60 VI/s. Notes for whoever continues:

* `tools/arm/build_remix.py GENDIR OUTDIR` builds `remix.arm` (zig, ARM32 hard-float). GENDIR is N64Recomp's output after
  `tools/recomp/postfix.sh GENDIR` (fixes writes to $zero, redirects the three chip-register reads into scratch RAM, adds
  scheduler yields to the audio flag getters).
* ultramodern switches game threads only when one blocks, so busy-waits on a higher-priority thread need a yield
  (`yield_self_1ms`), and retrace/audio ticks are coalesced (a slow frame must not fill the scheduler's 8-slot queue: the
  game sends its tasks with NOBLOCK and would lose them).
* Overlays register when the DMA that reads their first bytes arrives (`load_overlays` in `do_dma`); the game reads big
  overlays in 64 KB pieces.
* Debug aids: `REMIX_SAMPLE=1` (per-thread stack sampler into remix.log; resolve with llvm-addr2line on the unstripped exe),
  `REMIX_TRACE_MQ=1` / `REMIX_TRACE_SCHED=1` at build time (message-queue and scheduler traces).
* Next: M3, the F3DEX2 display-list interpreter and GLES2 renderer (`runtime/src/renderer_null.cpp` is the stub it replaces).


## Runtime-driven loop (how the last gaps were closed)
Static analysis cannot find every entry point of Remix-hooked code, so the build is iterated against the running game:
`tools/recomp/cycle.sh [ADDR | "ADDR SECTION" ...]` appends function starts to `extra.txt`, regenerates (iterate.sh + postfix.sh),
rebuilds the ARM binary and runs it headless under qemu, printing the first `Failed to find function`. Jump-table targets that cannot be
split off become mid-function entry points (`__at_`, `midforce.txt` / scoped `nosplit.txt`).
Recompiler problems found and fixed this way (all in tools/recomp):
- chunks that fall through into the next split function (fallthrough.py)
- Remix `jal` used as a jump (the callee restores $ra and returns from the caller's caller) -> tailchunks.py checks $sp after such calls
- hook-return flag (remix_hook_tail) so a hook that ran the rest of the hooked function makes the hook site return
- overlay-scoped splits and scoped no-split lists (overlays share addresses)
`tools/recomp/debug_sp.py` wraps calls to report unbalanced stack pointers: the fastest way to find a corrupting chunk.

## Running it
`Smash Remix.arm` expects `remix.z64` (the built Remix ROM, `sh tools/arm/build_rom.sh`) in its folder; `remix.ini` (renderheight, renderwidth, stretch, border, perf=1, novsync: app/data/remix/README.txt in the Game Tool)
and `buttons.txt` are optional. Env aids: REMIX_FAKEPAD=1|2 (scripted pad), REMIX_DUMP=n,n (display-list dumps for tools/gfxtest),
REMIX_NULLGFX, REMIX_TRACE_OVL.

### Recompiler label fix (player select / demo hang)
N64Recomp emitted at most one branch label per instruction, and labels pointing *outside* the function (tail-call `j` targets, the mid-entry label) sorted first. Every real label was then emitted one or more instructions late, e.g. a loop back-edge skipped its pointer increment and spun forever (`Combo_improve_meter___begin_loop`). The patch now keeps only in-function labels and emits all labels due at an instruction. Also added `0x805215E8` (section 69) as a function start.

### Picture size (December 27)
`renderheight`/`renderwidth` (0: as wide as it is shown) replace `renderscale`, which still works alone. `stretch=1` fills the screen, `border=0` crops the
game's ten black pixels (from the scissors a picture used, so a scene that uses more keeps it). Pictures over 640x480 are 16-bit (`rgb565`).
gfxtest: GT_WIN=1280x720 GT_renderheight=720 GT_stretch=1 GT_border=0.

### The drawing on a thread of its own (fix48)
At 1280x720 fix47 drew 18-23 pictures a second and the game fell to 50 of its 60 steps: one thread read the list, drew it and waited for the screen, with the
game waiting behind it, and each picture was drawn into a texture and then copied. Now (`runtime/src/renderer_gles.cpp`):
* The graphics thread only reads the lists into a `Frame` (vertices, indices, states; textures and shaders by number) and reports them done. When the video
  interface shows that frame buffer, the Frame goes to the drawing thread, which owns GL. One may wait; while one does, the next lists are left out
  (`busy()` in ultramodern's events.cpp), so the game always makes its 60 steps. `frameskip=0`: nothing is left out, the game waits.
* fix49: a list is read even while a picture waits, and takes its place, unless the one being drawn has only just begun. Leaving it out whenever one waited
  gave 40 pictures a second in menus that take 16 ms (seen in fix48's log; SB_WORK=14 in the test program shows it: 36 before, 59 after).
* Drawn as large as it is shown, a picture goes straight to the window; smaller, to one texture and from there to the window.
* A picture starts with a full clear and the depth is discarded: nothing old is read back into the Mali's tiles.
* Fewer draws (a fight 120 -> 59, stage strips 95 -> 33): viewports are worked into the vertices, solid depth-tested draws with the same state are joined,
  rectangles outside the scissor go, and rectangles that differ only in their picture (background strips, texts, icons) are put on a common sheet.
* Tests: gfxtest pictures of 100 saved lists, single, repeated and in sequence, equal the old ones but for the fighter in the magnifying glass (placed
  to a fraction of a pixel now); -fsanitize=thread is clean with GT_renderthread=1; `tools/gfxtest/link_full.py` runs the whole program under
  qemu-arm with an off-screen screen (SB_PACE=3: a screen that shows 20 pictures a second).
* On the console fix48 made all 60 steps a second at 1280x720, with 33-39 pictures (fix47: 50 steps, 18-20 pictures).
* On the console fix49 made 45-48 pictures a second in fights and 45-55 in menus at 1280x720, all 60 steps.

### Building it again from nothing (January 1, 2027: gives the released fix49's program, function for function)
1. `roms/ssb.rom` (the vanilla US ROM), `sh tools/arm/build_rom.sh` -> `ssb64asm.z64`; then the labels: `bass -create -o x.z64 -sym /tmp/remix.sym main.asm`.
2. N64Recomp (598ce20) with `tools/recomp/n64recomp-remix.patch`, `ninja N64RecompCLI`; the decomp (2a299c082).
3. `gen_symbols.py --decomp DIR --rom ssb64asm.z64 --out W` -- the **Remix** ROM, not the vanilla one: with that, eleven overlays come out with other
   function starts. Its `symbols.toml` is `symbols.vanilla.toml` for what follows; `tools/recomp/inputs/*` and `us.toml` (from `us.toml.example`) go into W.
4. `iterate.sh W W/symbols.vanilla.toml ssb64asm.z64 /tmp/remix.sym` (one pass, 0 errors), `postfix.sh W/RecompiledFuncs`, `build_remix.py W/RecompiledFuncs OUT SDL`.

### Finer textures (fix50)
`remixhd.dat`, made by `tools/arm/hdpack.py PACK remixhd.dat --max 128 --times 4 --not "^Ports|^rt64"` from a texture pack for emulators (GhostlyDark's SSB Reloaded, which
has pictures for Remix too), is looked up when a texture is first used: by the sum of its texels in the N64's memory, and its palette's. `hdtextures=0`: without.
`texlog=1`: every texture, and whether there is a finer one. They don't go on the common sheets: a fight has about 20 more draws.
