/* pad.h -- the console's pads as N64 controllers */
#ifndef PAD_H
#define PAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void pad_poll(void);
int pad_count(void);
/* the state of the pad on port `port`, before the game's own rules (smash_pad.h): N64 button bits, `sel` the smash button, x/y the stick and
 * rx/ry the second stick (-1..1, up is +). 0 if no such pad. */
typedef struct { uint16_t buttons; int sel; float x, y, rx, ry; } PadState;
int pad_state(int port, PadState *p);
extern int pad_reach;
#ifdef __cplusplus
}
#endif
#endif
