/* pad.c -- the console's pads as N64 controllers. Which pad button is which N64 button comes from buttons.txt
 * (arm_padmap.h; the AGSP Game Tool's Controls tab writes it) or the built-in layout. Every pad SDL reports is a
 * player: the i-th pad is port i. */
#define _GNU_SOURCE
#include <SDL.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "arm_glue.h"
#include "pad.h"

#define PADS 4
#define MAXSRC 8

typedef struct {
    SDL_JoystickID id;
    SDL_GameController *gc;
    SDL_Joystick *js;
    int stock;
    int kind;       /* K_CONSOLE, K_PS4 or K_PAD: the buttons.txt section */
    int idx;        /* SDL's device index (for the log) */
    uint32_t prev;
} Src;

static Src sSrc[MAXSRC];
static int sSrcN;
static int sSeen = -1;

#include "arm_padmap.h"

static int IsStock(int idx)
{
    const char *n = SDL_JoystickNameForIndex(idx);

    return (n && (strstr(n, "ShanWan") || strstr(n, "Shanwan") || strstr(n, "SHANWAN"))) ||
           SDL_JoystickGetDeviceVendor(idx) == 0x20bc;
}

static void CloseSources(void)
{
    int i;

    for (i = 0; i < sSrcN; i++)
    {
        if (sSrc[i].gc)
            SDL_GameControllerClose(sSrc[i].gc);
        else if (sSrc[i].js)
            SDL_JoystickClose(sSrc[i].js);
    }
    sSrcN = 0;
}

static void Rescan(void)
{
    int i, n = SDL_NumJoysticks();

    if (!sMapsLoaded)
        load_maps();
    CloseSources();
    for (i = 0; i < n && sSrcN < MAXSRC; i++)
    {
        Src *s = &sSrc[sSrcN];

        memset(s, 0, sizeof(*s));
        s->stock = IsStock(i);
        s->idx = i;
        s->kind = s->stock ? K_CONSOLE : (SDL_JoystickGetDeviceVendor(i) == 0x054c ? K_PS4 : K_PAD);
        if (SDL_IsGameController(i))
            s->gc = SDL_GameControllerOpen(i);
        if (s->kind == K_PS4 && s->gc && !sHaveButtonsFile)
            s->kind = K_PAD;
        s->js = s->gc ? SDL_GameControllerGetJoystick(s->gc) : SDL_JoystickOpen(i);
        if (!s->js)
            continue;
        s->id = SDL_JoystickInstanceID(s->js);
        sSrcN++;
    }
    /* player 1 is the first external pad (if any), the console's own pads follow: the OS lists them in a boot-dependent order */
    {
        Src tmp[MAXSRC];
        int k, m = 0;

        for (k = 0; k < sSrcN; k++)
            if (sSrc[k].kind != K_CONSOLE) tmp[m++] = sSrc[k];
        for (k = 0; k < sSrcN; k++)
            if (sSrc[k].kind == K_CONSOLE) tmp[m++] = sSrc[k];
        memcpy(sSrc, tmp, sizeof(Src) * sSrcN);
    }
    if (sSeen != n)
    {
        arm_log("pad: %d joystick(s) seen\n", n);
        for (i = 0; i < n; i++)
            arm_log("pad: #%d \"%s\" %04x:%04x is a gamecontroller: %d (%s)\n", i,
                    SDL_JoystickNameForIndex(i) ? SDL_JoystickNameForIndex(i) : "?", SDL_JoystickGetDeviceVendor(i),
                    SDL_JoystickGetDeviceProduct(i), SDL_IsGameController(i) ? 1 : 0,
                    IsStock(i) ? "[console]" : (SDL_JoystickGetDeviceVendor(i) == 0x054c ? "[ps4]" : "[pad]"));
        for (i = 0; i < sSrcN; i++)
        {
            char *map = sSrc[i].gc ? SDL_GameControllerMapping(sSrc[i].gc) : NULL;
            arm_log("pad: player %d is #%d, layout [%s]%s%.240s\n", i + 1, sSrc[i].idx, sSecName[sSrc[i].kind], map ? ", SDL: " : "", map ? map : "");
            if (map) SDL_free(map);
        }
        sSeen = n;
    }
}

/* SDL joystick state is only current after its event pump; the main thread calls this a few hundred times a second */
void pad_poll(void)
{
    static uint64_t lastCheck, lastPump;
    uint64_t now = arm_now_ms();

    if (now != lastPump && SDL_WasInit(SDL_INIT_EVENTS))
    {
        lastPump = now;
        SDL_PumpEvents();
        SDL_JoystickUpdate();
        SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    }
    if (sSeen < 0 || (now - lastCheck > 1000 && SDL_NumJoysticks() != sSrcN && SDL_WasInit(SDL_INIT_JOYSTICK)))
    {
        lastCheck = now;
        if (SDL_WasInit(SDL_INIT_JOYSTICK))
            Rescan();
    }
}

int pad_count(void)
{
    return sSrcN;
}

/* N64 pad bits, as OSContPad.button */
#define N_A     0x8000
#define N_B     0x4000
#define N_Z     0x2000
#define N_START 0x1000
#define N_DU    0x0800
#define N_DD    0x0400
#define N_DL    0x0200
#define N_DR    0x0100
#define N_L     0x0020
#define N_R     0x0010
#define N_CU    0x0008
#define N_CD    0x0004
#define N_CL    0x0002
#define N_CR    0x0001

static float Axis(int v, int dead)
{
    int a = abs(v);
    float out;

    if (a < dead)
        return 0.0f;
    out = (float)(a - dead) / (float)(30500 - dead);      /* the edge is reached a little early: sticks wear, and corners fall short */
    if (out > 1.0f)
        out = 1.0f;
    return v < 0 ? -out : out;
}

int pad_reach;      /* how far any stick was pushed since the last look (for the log), 0..32767 */

int pad_state(int port, PadState *p)
{
    Src *s;
    const Map *m;
    int sx, sy, rx, ry, i, k;
    static const struct { unsigned act; uint16_t bit; } T[] = {
        { PM_A, N_A }, { PM_B, N_B }, { PM_Z, N_Z }, { PM_L, N_L }, { PM_R, N_R }, { PM_START, N_START },
        { PM_CU, N_CU }, { PM_CD, N_CD }, { PM_CL, N_CL }, { PM_CR, N_CR },
        { PM_DU, N_DU }, { PM_DD, N_DD }, { PM_DL, N_DL }, { PM_DR, N_DR },
    };

    memset(p, 0, sizeof(*p));
    if (port < 0 || port >= sSrcN)
        return 0;
    s = &sSrc[port];
    m = &sMap[s->kind];
    for (k = 0; k < NACT; k++)
    {
        if (!list_down(s, &m->act[k]))
            continue;
        if (sActs[k].mask == PM_SEL)
            p->sel = 1;
        for (i = 0; i < (int)(sizeof(T) / sizeof(T[0])); i++)
            if (sActs[k].mask == T[i].act)
                p->buttons |= T[i].bit;
    }
    src_stick(s, m->stick, &sx, &sy);
    p->x = Axis(sx, 5000);
    p->y = -Axis(sy, 5000);
    if (abs(sx) > pad_reach) pad_reach = abs(sx);
    if (abs(sy) > pad_reach) pad_reach = abs(sy);
    src_stick(s, m->stick2, &rx, &ry);
    p->rx = Axis(rx, 5000);
    p->ry = -Axis(ry, 5000);
    log_presses(s);
    return 1;
}
