# Smash Remix for the AGSP console

*Smash Remix*, the big mod of *Super Smash Bros.* (N64), as a native ARM game for the AGSP, an RK3036 retro console (two Cortex-A7 cores at 1.2 GHz, Mali-400 graphics, 32-bit ARM Linux). The mod is N64 machine code, so its ROM is translated to C ahead of time ([N64Recomp](https://github.com/N64Recomp/N64Recomp)) and compiled for the console. It is a game of its own, next to the [Super Smash Bros. port](https://github.com/jjjwelch/SSB-X-AGSP).

**Status:** finished, tested on the console, and in the AGSP Game Tool.

The console port is on the [`agsp-arm-port`](https://github.com/jjjwelch/smashremix-agsp/tree/agsp-arm-port) branch. The default branch is the project it was made from.

## You need your own ROM

*Super Smash Bros.* **US v1.0**, `.z64`, SHA-1 `e2929e10fccc0aa84e5776227e798abc07cedabf`. The AGSP Game Tool makes the Smash Remix ROM from it with the mod's patch. The translated code fits one exact version of the mod: SHA-1 `aceb63b18ebcd0ad36bf0470768d897e81f2d6f8`. No ROM is in this repository.

## What it does

* Smash Remix 2.0.1 with its fighters, stages, modes and options
* The game keeps its full speed; pictures are left out where the console can't keep up
* 320x240 as it comes, up to 1280x720 in `remix.ini`: about 45 to 55 pictures a second at 720 on the console
* Can fill a 16:9 screen (`stretch=1`) and leave out the N64's black border (`border=0`)
* Progress is kept in a save folder

## Getting it onto the console

The [AGSP Game Tool](https://github.com/jjjwelch/AGSPGameTool) (Windows) makes the finished game folder from your ROM. Copy it to `Games/Native/` on the SD card and start it from the Native Launcher.

## Controls

| Game | Standard / PlayStation pad | The console's own joystick |
| --- | --- | --- |
| Attack | X / Square | A |
| Special | B / Circle | B |
| Jump (A in the menus) | A / Cross | stick up |
| Smash attack | Y / Triangle, or the right stick | |
| Shield | L2 or R2 | Menu (left bumper) |
| Grab | R1 | Trigger (right bumper) |
| L | L1 | Select |
| Taunt; character variants in the menus | D-pad | |

Player 1 is the first pad that is plugged in or paired; the console's own joystick comes after those. Any button can be moved on the
[AGSP Game Tool](https://github.com/jjjwelch/AGSPGameTool)'s Controls tab, which writes a `buttons.txt` next to the game. Hold **Home** (the PS button) for about a second to leave.

## Settings

`remix.ini` next to the game: `renderheight` (240, 480 or 720), `renderwidth`, `stretch`, `border`, `frameskip` and more, explained in the README that comes with the game.

## How it is put together

* [`tools/recomp`](https://github.com/jjjwelch/smashremix-agsp/tree/agsp-arm-port/tools/recomp) finds the functions in the patched ROM and drives the translation
* [`runtime`](https://github.com/jjjwelch/smashremix-agsp/tree/agsp-arm-port/runtime) is what the translated game runs on: the N64's system calls, a display list reader and OpenGL ES 2 renderer with a drawing thread, sound, pads
* [`tools/arm`](https://github.com/jjjwelch/smashremix-agsp/tree/agsp-arm-port/tools/arm) builds the mod's ROM and the console program

[AGSP_PORT.md](https://github.com/jjjwelch/smashremix-agsp/blob/agsp-arm-port/AGSP_PORT.md) is the full record of how it was done.

## Building

```
sh tools/arm/build_rom.sh                     # the mod's ROM, from your own
tools/recomp/iterate.sh                       # translate it to C
python3 tools/arm/build_remix.py GENDIR OUT   # remix.arm
```

[AGSP_PORT.md](https://github.com/jjjwelch/smashremix-agsp/blob/agsp-arm-port/AGSP_PORT.md) says what each step needs. The compiler is `pip install ziglang`; the static SDL2 all these ports use is built by [`build_sdl.sh`](https://github.com/jjjwelch/Diddy-Kong-Racing-X-AGSP/blob/agsp-arm-port/tools/arm/build_sdl.sh).

## Where it comes from

[Smash Remix](https://github.com/JSsixtyfour/smashremix), organized by The_Smashfather and made by its team.

The mod's own README, with all its features and options, is kept as [README.smashremix.md](README.smashremix.md).
