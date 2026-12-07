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
- [ ] M0 ROM built and verified (needs the ROM from the user)
- [ ] M1 symbols/overlay map for the recompiler
- [ ] M2 boots to the title screen on qemu
- [ ] M3 renders on the console
- [ ] M4 playable match, audio, pads
- [ ] M5 AGSP Game Tool entry

## Status
Repo cloned and plan written; waiting on the ROM.
