// start.h -- what main.cpp needs from start.cpp
#pragma once
#include "librecomp/game.hpp"
bool recomp_load_rom(const char* path);
void recomp_run(const recomp::Configuration& cfg, void (*pump)(void*), void* pump_data);
void register_game_overlays();
