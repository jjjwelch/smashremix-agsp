// smash_pad.h -- from a modern pad to what Smash Remix expects, by what is on screen (the same rules as the SSB-X port).
//
//                  in a match                      in menus
//   Cross          jump (C-up)                     confirm (A)
//   Square         attack (A)                      confirm (A)
//   Circle         special (B)                     back (B)
//   Triangle       smash attack                    -
//   right stick    smash attack that way           C buttons (costumes)
//   D-pad          taunt                           D-pad (character variants, menus)
//   L1 / R1        L (taunt) / R (grab)            L / R
//   L2, R2         Z (shield)                      Z
//   Options        Start                           Start
//
// The game has no smash button: a smash is Attack pressed together with a flick of the stick. The smash button does both for a moment, the way
// the stick is held or else the way the fighter last moved.
#pragma once
#include <cmath>
#include <cstdint>
#include <cstdlib>
extern "C" {
#include "pad.h"
}

class SmashPad {
public:
    void apply(const uint8_t* rdram, int port, const PadState& in, uint16_t* buttons, float* x, float* y) {
        enum { A = 0x8000, DPAD = 0x0F00, L = 0x0020, CU = 8, CD = 4, CL = 2, CR = 1 };
        const int where = place(rdram);
        uint32_t b = in.buttons; float sx = in.x, sy = in.y;
        P& p = pads[port & 3];
        if (where == MENU) {
            if (b & CU) b = (b & ~CU) | A;
            if (in.ry > 0.5f) b |= CU; if (in.ry < -0.5f) b |= CD;
            if (in.rx < -0.5f) b |= CL; if (in.rx > 0.5f) b |= CR;
            p.wait = p.left = 0; p.sel = p.rs = true;            // nothing held over into the match
        } else {
            if (where == FIGHT && (b & DPAD)) b |= L;
            if (fabsf(sx) > 0.3f) p.facing = sx > 0 ? 1.f : -1.f;
            const bool rs = in.rx * in.rx + in.ry * in.ry > 0.36f;
            if (rs && !p.rs) start(p, in.rx, in.ry, sx, sy);
            else if (in.sel && !p.sel) { if (fabsf(sx) > 0.3f || fabsf(sy) > 0.3f) start(p, sx, sy, sx, sy); else start(p, p.facing, 0, 0, 0); }
            p.rs = rs; p.sel = in.sel;
            if (p.wait > 0) { p.wait--; sx = sy = 0; }
            else if (p.left > 0) { p.left--; b |= A; sx = p.dx; sy = p.dy; }
            else if (rs || in.sel) b |= A;
        }
        *buttons = (uint16_t)b; *x = sx; *y = sy;
    }
private:
    enum { MENU, FIGHT, TRAINING };
    struct P { float facing = 1, dx = 0, dy = 0; int wait = 0, left = 0; bool sel = false, rs = false; } pads[4];
    static void start(P& p, float x, float y, float sx, float sy) {
        if (fabsf(x) >= fabsf(y)) { p.dx = x > 0 ? 1.f : -1.f; p.dy = 0; p.facing = p.dx; } else { p.dx = 0; p.dy = y > 0 ? 1.f : -1.f; }
        p.left = 6;                                     // game frames
        // walking that way already: a flick only counts from the middle, so let go for two frames. (Running, it is the dash attack.)
        const float along = sx * p.dx + sy * p.dy;
        p.wait = along > 0.2f && along < 0.85f ? 2 : 0;
    }
    static uint32_t byte(const uint8_t* m, uint32_t a) { return m[(a & 0xFFFFFF) ^ 3]; }
    static int place(const uint8_t* m) {
        const uint32_t scene = byte(m, 0x800A4AD0), info = *(const uint32_t*)(m + 0xA50E8), status = (info >> 24) == 0x80 ? byte(m, info + 0x11) : 0xFF;
        static uint32_t last = ~0u; static const bool log = getenv("REMIX_PADLOG") != nullptr;
        if (log && last != (scene << 8 | status)) { last = scene << 8 | status; arm_log("pad: scene %02x match status %u info %08x\n", scene, status, info); }
        if (log && (info >> 24) == 0x80 && status <= 3) {           // what player 1's fighter is doing
            auto w = [m](uint32_t a) { return *(const uint32_t*)(m + (a & 0xFFFFFC)); };
            const uint32_t g = w(info + 0x20 + 0x58), f = (g >> 24) == 0x80 ? w(g + 0x84) : 0, st = (f >> 24) == 0x80 ? w(f + 0x24) : 0; static uint32_t lst = 0;
            if (st != lst) { lst = st; arm_log("pad: fighter %u status 0x%X\n", w(f + 8), st); }
        }
        switch (scene) {
            case 0x36: return TRAINING;                 // its pause menu and shortcuts use the D-pad
            case 0x16: case 0x35: case 0x34: case 0x77: return FIGHT;
            case 0x01: return status <= 3 ? FIGHT : MENU;
        }
        return MENU;
    }
};
