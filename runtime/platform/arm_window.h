/* arm_window.h -- the SDL window and GLES2 context on the console's KMSDRM display. */
#ifndef ARM_WINDOW_H
#define ARM_WINDOW_H

/* Open the window (full screen at the display's own mode) and make the ES2 context current. Returns 0, and the
 * drawable's size. */
int arm_window_open(int *w, int *h);
/* "LOADING", and let go of the context so that the renderer's thread can take it with arm_window_open(). */
void arm_window_loading(void);
/* The way out: arm_window_quit() (any thread) waits until the drawing thread, in arm_window_quit_check(), has shown black and
 * stopped. The screen then stays on until the next program shows something (arm_hold_screen(): the helper process). */
void arm_window_quit(void);
void arm_window_quit_check(void);
int arm_hold_screen(int argc, char **argv);
/* Flip. The swap interval is one (the display's vertical blank) unless ssbx.ini says `novsync`. */
void arm_window_swap(void);
/* Resolve a GL entry point the shim does not export (extensions). */
void *arm_window_proc(const char *name);

#endif
