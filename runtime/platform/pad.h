/* pad.h -- the console's pads as N64 controllers */
#ifndef PAD_H
#define PAD_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void pad_poll(void);
int pad_count(void);
/* the state of the pad on port `port`: N64 button bits, stick -1..1 (up is +). 0 if no such pad. */
int pad_get(int port, uint16_t *buttons, float *x, float *y);
#ifdef __cplusplus
}
#endif
#endif
