#pragma once
#include <cstdint>
// runs one audio command list (addresses are physical); 0 = done, otherwise 1 + the offset of a command it does not know
int audio_native_run(uint8_t* rdram, uint32_t data, uint32_t list, uint32_t bytes);
void audio_native_reset();
