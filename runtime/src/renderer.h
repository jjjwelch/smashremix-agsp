// renderer.h -- the graphics back end
#pragma once
#include <memory>
#include "ultramodern/renderer_context.hpp"
std::unique_ptr<ultramodern::renderer::RendererContext> make_renderer(uint8_t* rdram, ultramodern::renderer::WindowHandle window);
