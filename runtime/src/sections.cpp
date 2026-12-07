// sections.cpp -- the generated overlay/section table, handed to librecomp.
#include "librecomp/overlays.hpp"
#include "recomp_overlays.inl"

void register_game_overlays() {
    recomp::overlays::register_overlays(
        { section_table, ARRLEN(section_table), num_sections },
        { overlay_sections_by_index, ARRLEN(overlay_sections_by_index) });
}
