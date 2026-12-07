// renderer_null.cpp -- takes the display lists and draws nothing; for bring-up and headless runs.
#include <cstdio>
#include "renderer.h"
extern "C" {
#include "arm_glue.h"
}
using namespace ultramodern::renderer;
namespace {
class NullRenderer : public RendererContext {
public:
    NullRenderer() { setup_result = SetupResult::Success; chosen_api = GraphicsApi::Auto; }
    bool valid() override { return true; }
    bool update_config(const GraphicsConfig&, const GraphicsConfig&) override { return true; }
    void enable_instant_present() override {}
    void send_dl(const OSTask*) override { dls++; }
    void send_dummy_workload(uint32_t) override {}
    void update_screen() override {
        if (++frames % 600 == 0) arm_log("null renderer: %u frames, %u display lists\n", frames, dls);
        arm_frame_presented();
    }
    void shutdown() override {}
    uint32_t get_display_framerate() const override { return 60; }
    float get_resolution_scale() const override { return 1.0f; }
private:
    uint32_t frames = 0, dls = 0;
};
}
std::unique_ptr<RendererContext> make_renderer(uint8_t*, WindowHandle) { return std::make_unique<NullRenderer>(); }
