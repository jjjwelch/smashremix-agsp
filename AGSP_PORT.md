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
- [ ] M1 symbols/overlay map for the recompiler
- [ ] M2 boots to the title screen on qemu
- [ ] M3 renders on the console
- [ ] M4 playable match, audio, pads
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
