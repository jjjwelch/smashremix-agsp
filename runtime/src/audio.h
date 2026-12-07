// audio.h -- audio output
#pragma once
#include <cstddef>
#include <cstdint>
void audio_start();
void audio_stop();
void audio_queue_samples(int16_t* samples, size_t n);
size_t audio_frames_remaining();
void audio_set_frequency(uint32_t hz);
